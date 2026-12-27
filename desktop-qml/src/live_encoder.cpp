#include "live_encoder.h"
#include "live_events.h"

#include <QAudioDevice>
#include <QAudioInput>
#include <QCamera>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QMediaFormat>
#include <QMediaRecorder>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <memory>

namespace {

class TestFileLiveEncoder : public LiveEncoder {
public:
    explicit TestFileLiveEncoder(const QString &path, QObject *parent)
        : LiveEncoder(parent), m_path(path)
    {
        m_timer.setInterval(50);
        connect(&m_timer, &QTimer::timeout, this, &TestFileLiveEncoder::pump);
    }
    ~TestFileLiveEncoder() override { stop(); }

    bool start(const QString &, QString &error) override
    {
        m_file.setFileName(m_path);
        if (!m_file.open(QIODevice::ReadOnly)) {
            error = QStringLiteral("cannot open test live media: %1").arg(m_path);
            return false;
        }
        m_running = true;
        m_timer.start();
        return true;
    }

    void stop() override
    {
        m_timer.stop();
        if (m_file.isOpen())
            m_file.close();
        m_running = false;
    }

    bool isRunning() const override { return m_running; }

private:
    void pump()
    {
        if (!m_running)
            return;
        const QByteArray data = m_file.read(16 * 1024);
        if (data.isEmpty()) {
            m_timer.stop();
            m_running = false;
            emit finished();
            return;
        }
        emit chunkReady(data);
    }

    QString m_path;
    QFile m_file;
    QTimer m_timer;
    bool m_running = false;
};

class ProcessLiveEncoder : public LiveEncoder {
public:
    explicit ProcessLiveEncoder(QObject *parent) : LiveEncoder(parent)
    {
        connect(&m_process, &QProcess::readyReadStandardOutput, this, [this]() {
            const QByteArray data = m_process.readAllStandardOutput();
            if (!data.isEmpty())
                emit chunkReady(data);
        });
        connect(&m_process, &QProcess::errorOccurred, this,
                [this](QProcess::ProcessError) {
                    if (!m_running)
                        return;
                    emit errorOccurred(QStringLiteral("live encoder failed: %1")
                                           .arg(m_process.errorString()));
                });
        connect(&m_process,
                QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this](int code, QProcess::ExitStatus) {
                    const bool was_running = m_running;
                    m_running = false;
                    if (was_running)
                        emit finished();
                    Q_UNUSED(code);
                });
    }
    ~ProcessLiveEncoder() override { stop(); }

    bool start(const QString &mediaKind, QString &error) override
    {
        m_mediaKind = mediaKind;
        QString command = qEnvironmentVariable("PEERIA_LIVE_ENCODER");
        if (!command.trimmed().isEmpty()) {
            command.replace(QStringLiteral("{media}"), mediaKind);
#ifdef Q_OS_WIN
            m_process.start(QStringLiteral("cmd"),
                            {QStringLiteral("/c"), command});
#else
            m_process.start(QStringLiteral("/bin/sh"),
                            {QStringLiteral("-c"), command});
#endif
        } else {
            const QString ffmpeg =
                QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
            if (ffmpeg.isEmpty()) {
                error = QStringLiteral("ffmpeg is not available");
                return false;
            }
            QStringList args{QStringLiteral("-hide_banner"),
                             QStringLiteral("-loglevel"),
                             QStringLiteral("error")};
#ifdef Q_OS_LINUX
            const QString videoDevice =
                qEnvironmentVariable("PEERIA_LIVE_VIDEO_DEVICE",
                                     QStringLiteral("/dev/video0"));
            const QString audioDevice =
                qEnvironmentVariable("PEERIA_LIVE_AUDIO_DEVICE",
                                     QStringLiteral("default"));
            if (mediaKind == QLatin1String("audio")) {
                args << QStringLiteral("-f") << QStringLiteral("pulse")
                     << QStringLiteral("-i") << audioDevice;
            } else {
                args << QStringLiteral("-f") << QStringLiteral("v4l2")
                     << QStringLiteral("-framerate") << QStringLiteral("30")
                     << QStringLiteral("-video_size")
                     << QStringLiteral("1280x720")
                     << QStringLiteral("-i") << videoDevice
                     << QStringLiteral("-f") << QStringLiteral("pulse")
                     << QStringLiteral("-i") << audioDevice
                     << QStringLiteral("-c:v") << QStringLiteral("libvpx")
                     << QStringLiteral("-b:v") << QStringLiteral("1200k")
                     << QStringLiteral("-deadline") << QStringLiteral("realtime")
                     << QStringLiteral("-cpu-used") << QStringLiteral("8")
                     << QStringLiteral("-c:a") << QStringLiteral("libopus")
                     << QStringLiteral("-b:a") << QStringLiteral("64k");
            }
            if (mediaKind == QLatin1String("audio")) {
                args << QStringLiteral("-c:a") << QStringLiteral("libopus")
                     << QStringLiteral("-b:a") << QStringLiteral("64k");
            }
            args << QStringLiteral("-f") << QStringLiteral("webm")
                 << QStringLiteral("-live") << QStringLiteral("1")
                 << QStringLiteral("-cluster_time_limit")
                 << QStringLiteral("500")
                 << QStringLiteral("-");
#else
            // Non-Linux hosts should provide PEERIA_LIVE_ENCODER with their
            // platform capture command (avfoundation/dshow/gdigrab, Android
            // MediaCodec bridge, etc.).
            error = QStringLiteral(
                "set PEERIA_LIVE_ENCODER for live capture on this platform");
            return false;
#endif
            m_process.start(ffmpeg, args);
        }
        if (!m_process.waitForStarted(3000)) {
            error = QStringLiteral("failed to start live encoder: %1")
                        .arg(m_process.errorString());
            return false;
        }
        m_running = true;
        return true;
    }

    void stop() override
    {
        if (!m_running)
            return;
        m_running = false;
        if (m_process.state() != QProcess::NotRunning) {
            m_process.terminate();
            if (!m_process.waitForFinished(1200)) {
                m_process.kill();
                m_process.waitForFinished(500);
            }
        }
    }

    bool isRunning() const override { return m_running; }

private:
    QProcess m_process;
    QString m_mediaKind;
    bool m_running = false;
};

class QtFileLiveEncoder : public LiveEncoder {
public:
    QtFileLiveEncoder(const QString &path, QObject *parent)
        : LiveEncoder(parent), m_path(path)
    {
        m_poll.setInterval(150);
        connect(&m_poll, &QTimer::timeout, this, &QtFileLiveEncoder::pump);
    }
    ~QtFileLiveEncoder() override { stop(); }

    bool start(const QString &mediaKind, QString &error) override
    {
        QDir().mkpath(QFileInfo(m_path).absolutePath());
        QFile::remove(m_path);
        m_mediaKind = mediaKind;
        const QAudioDevice audio = QMediaDevices::defaultAudioInput();
        if (audio.isNull()) {
            error = QStringLiteral("no microphone capture device is available");
            return false;
        }
        m_audio = std::make_unique<QAudioInput>(audio);
        m_capture.setAudioInput(m_audio.get());
        if (mediaKind != QLatin1String("audio")) {
            const QCameraDevice video = QMediaDevices::defaultVideoInput();
            if (video.isNull()) {
                error = QStringLiteral("no camera capture device is available");
                return false;
            }
            m_camera = std::make_unique<QCamera>(video);
            m_capture.setCamera(m_camera.get());
        }
        m_recorder = std::make_unique<QMediaRecorder>();
        m_capture.setRecorder(m_recorder.get());
        QMediaFormat format;
        format.setFileFormat(QMediaFormat::WebM);
        format.setAudioCodec(QMediaFormat::AudioCodec::Opus);
        if (mediaKind != QLatin1String("audio"))
            format.setVideoCodec(QMediaFormat::VideoCodec::VP8);
        m_recorder->setMediaFormat(format);
        m_recorder->setQuality(QMediaRecorder::LowQuality);
        m_recorder->setOutputLocation(QUrl::fromLocalFile(m_path));
        connect(m_recorder.get(), &QMediaRecorder::errorOccurred, this,
                [this](QMediaRecorder::Error, const QString &message) {
                    if (!m_running)
                        return;
                    emit errorOccurred(message.isEmpty()
                                           ? QStringLiteral("media recorder error")
                                           : message);
                });
        m_recorder->record();
        if (!m_recorder->isAvailable()) {
            error = QStringLiteral("media recorder is not available");
            return false;
        }
        m_offset = 0;
        m_file.setFileName(m_path);
        m_running = true;
        m_poll.start();
        return true;
    }

    void stop() override
    {
        m_poll.stop();
        if (m_recorder)
            m_recorder->stop();
        flushRemaining();
        if (m_capture.recorder())
            m_capture.setRecorder(nullptr);
        if (m_capture.camera())
            m_capture.setCamera(nullptr);
        if (m_capture.audioInput())
            m_capture.setAudioInput(nullptr);
        m_file.close();
        m_recorder.reset();
        m_camera.reset();
        m_audio.reset();
        m_running = false;
    }

    bool isRunning() const override { return m_running; }

private:
    void pump()
    {
        if (!m_running || !m_file.isOpen())
            m_file.setFileName(m_path);
        if (!m_file.isOpen() && !m_file.open(QIODevice::ReadOnly))
            return;
        if (!m_file.seek(m_offset))
            return;
        while (true) {
            const QByteArray data = m_file.read(
                static_cast<qint64>(peeria::live::kMaxLiveChunkBytes));
            if (data.isEmpty())
                break;
            m_offset += static_cast<quint64>(data.size());
            emit chunkReady(data);
        }
    }

    void flushRemaining()
    {
        if (!m_file.isOpen())
            m_file.setFileName(m_path);
        if (!m_file.open(QIODevice::ReadOnly))
            return;
        if (!m_file.seek(m_offset))
            return;
        while (true) {
            const QByteArray data = m_file.read(
                static_cast<qint64>(peeria::live::kMaxLiveChunkBytes));
            if (data.isEmpty())
                break;
            m_offset += static_cast<quint64>(data.size());
            emit chunkReady(data);
        }
        m_file.close();
    }

    QString m_path;
    QString m_mediaKind;
    std::unique_ptr<QAudioInput> m_audio;
    std::unique_ptr<QCamera> m_camera;
    std::unique_ptr<QMediaRecorder> m_recorder;
    QMediaCaptureSession m_capture;
    QTimer m_poll;
    QFile m_file;
    quint64 m_offset = 0;
    bool m_running = false;
};

} // namespace

LiveEncoder *createLiveEncoder(const QString &dataDir, QObject *parent,
                               QString &error)
{
    error.clear();
    const QString testMedia = qEnvironmentVariable("PEERIA_LIVE_TEST_MEDIA");
    if (!testMedia.isEmpty() && QFileInfo::exists(testMedia))
        return new TestFileLiveEncoder(testMedia, parent);
    if (!qEnvironmentVariable("PEERIA_LIVE_ENCODER").trimmed().isEmpty() ||
        !QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
        return new ProcessLiveEncoder(parent);
    const QString path = QDir(dataDir).filePath(
        QStringLiteral("live-capture-%1.webm")
            .arg(QDateTime::currentMSecsSinceEpoch()));
    return new QtFileLiveEncoder(path, parent);
}
