#ifndef PEERIA_LIVE_ENCODER_H
#define PEERIA_LIVE_ENCODER_H

#include <QByteArray>
#include <QObject>
#include <QString>

/* Pluggable live capture encoder. Implementations emit bounded encoded chunks
   (fragmented WebM/VP8/VP9+Opus or hardware equivalents) as they become
   available. LiveController signs, hash-chains and relays each chunk. */
class LiveEncoder : public QObject {
    Q_OBJECT
public:
    explicit LiveEncoder(QObject *parent = nullptr) : QObject(parent) {}
    ~LiveEncoder() override = default;

    virtual bool start(const QString &mediaKind, QString &error) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;

signals:
    void chunkReady(const QByteArray &data);
    void errorOccurred(const QString &message);
    void finished();
};

/* Chooses a test-file encoder (PEERIA_LIVE_TEST_MEDIA), a command/ffmpeg
   process encoder (PEERIA_LIVE_ENCODER or ffmpeg in PATH), or the Qt
   Multimedia QMediaRecorder fallback. */
LiveEncoder *createLiveEncoder(const QString &dataDir, QObject *parent,
                               QString &error);

#endif
