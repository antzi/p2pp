#include "video_poster.h"

#include <algorithm>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMediaPlayer>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>

namespace {

int maxPosterDimension()
{
    return 320;
}

} // namespace

VideoPosterCache::VideoPosterCache(QObject *parent, const QString &cacheDir)
    : QObject(parent)
{
    if (!cacheDir.isEmpty()) {
        m_cacheDir = cacheDir;
    } else {
        QString base = qEnvironmentVariable("PEERIA_POSTER_CACHE_DIR");
        if (base.isEmpty()) {
            base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
            if (base.isEmpty())
                base = QDir::homePath() + QStringLiteral("/.cache");
            base += QStringLiteral("/peeria/posters");
        }
        m_cacheDir = base;
    }
    QDir().mkpath(m_cacheDir);
}

VideoPosterCache::~VideoPosterCache()
{
    for (Job *job : m_activeJobs) {
        if (job->finished)
            continue;
        job->finished = true;
        if (job->player)
            QObject::disconnect(job->player, nullptr, nullptr, nullptr);
        if (job->sink)
            QObject::disconnect(job->sink, nullptr, nullptr, nullptr);
        if (job->timer)
            QObject::disconnect(job->timer, nullptr, nullptr, nullptr);
        if (job->ffmpeg)
            QObject::disconnect(job->ffmpeg, nullptr, nullptr, nullptr);
        if (job->player) job->player->deleteLater();
        if (job->sink) job->sink->deleteLater();
        if (job->timer) job->timer->deleteLater();
        if (job->ffmpeg) {
            job->ffmpeg->kill();
            job->ffmpeg->deleteLater();
        }
        delete job;
    }
    m_activeJobs.clear();
    while (!m_queue.isEmpty()) {
        Job *job = m_queue.dequeue();
        delete job;
    }
}

QString VideoPosterCache::normalizeLocalPath(const QString &source) const
{
    QString path = source.trimmed();
    if (path.startsWith(QStringLiteral("file://")))
        path = QUrl(path).toLocalFile();
    if (path.isEmpty())
        return QString();
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile())
        return QString();
    const QString canonical = fi.canonicalFilePath();
    return canonical.isEmpty() ? fi.absoluteFilePath() : canonical;
}

QString VideoPosterCache::cacheKeyForFile(const QString &path) const
{
    const QString local = normalizeLocalPath(path);
    if (local.isEmpty())
        return QString();
    const QFileInfo fi(local);
    QByteArray material = local.toUtf8();
    material += "|";
    material += QByteArray::number(fi.size());
    material += "|";
    material += QByteArray::number(fi.lastModified().toMSecsSinceEpoch());
    return QString::fromLatin1(
        QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex());
}

QString VideoPosterCache::posterPathForFile(const QString &path) const
{
    const QString key = cacheKeyForFile(path);
    if (key.isEmpty())
        return QString();
    return m_cacheDir + QLatin1Char('/') + key + QStringLiteral(".jpg");
}

void VideoPosterCache::setCacheLimits(int maxFiles, qint64 maxBytes)
{
    m_maxCacheFiles = qMax(1, maxFiles);
    m_maxCacheBytes = qMax<qint64>(1024, maxBytes);
}

void VideoPosterCache::setMaxConcurrent(int maxConcurrent)
{
    m_maxConcurrent = qBound(1, maxConcurrent, 8);
    startNextJob();
}

void VideoPosterCache::pruneCache()
{
    QDir dir(m_cacheDir);
    if (!dir.exists())
        return;
    const QFileInfoList files = dir.entryInfoList(
        QStringList{QStringLiteral("*.jpg")}, QDir::Files, QDir::NoSort);
    QList<QFileInfo> ordered;
    ordered.reserve(files.size());
    for (const QFileInfo &fi : files) {
        if (fi.fileName().endsWith(QStringLiteral(".tmp.jpg")))
            continue;
        ordered.append(fi);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const QFileInfo &a, const QFileInfo &b) {
                  return a.lastModified() < b.lastModified();
              });
    qint64 total = 0;
    for (const QFileInfo &fi : ordered)
        total += fi.size();
    int count = ordered.size();
    for (const QFileInfo &fi : ordered) {
        if (count <= m_maxCacheFiles && total <= m_maxCacheBytes)
            break;
        const qint64 size = fi.size();
        if (QFile::remove(fi.absoluteFilePath())) {
            total -= size;
            --count;
        }
    }
}

QString VideoPosterCache::posterUrl(const QString &source)
{
    const QString path = normalizeLocalPath(source);
    if (path.isEmpty())
        return QString();
    const QString key = cacheKeyForFile(path);
    if (key.isEmpty())
        return QString();
    const QString cachePath = m_cacheDir + QLatin1Char('/') + key + QStringLiteral(".jpg");
    const QFileInfo cached(cachePath);
    if (cached.exists() && cached.size() > 0)
        return QUrl::fromLocalFile(cached.absoluteFilePath()).toString();
    if (m_failedKeys.contains(key) || m_pendingKeys.contains(key))
        return QString();
    m_pendingKeys.insert(key);
    enqueueJob(source, path, key, cachePath);
    return QString();
}

void VideoPosterCache::enqueueJob(const QString &source, const QString &path,
                                  const QString &key, const QString &cachePath)
{
    Job *job = new Job;
    job->source = source;
    job->path = path;
    job->key = key;
    job->cachePath = cachePath;
    m_queue.enqueue(job);
    startNextJob();
}

void VideoPosterCache::startNextJob()
{
    while (m_active < m_maxConcurrent && !m_queue.isEmpty()) {
        Job *job = m_queue.dequeue();
        if (!QFileInfo::exists(job->cachePath)) {
            ++m_active;
            m_activeJobs.append(job);
            startPlayer(job);
        } else {
            m_pendingKeys.remove(job->key);
            const QString url = QUrl::fromLocalFile(job->cachePath).toString();
            const QString source = job->source;
            delete job;
            emit posterReady(source, url);
        }
    }
}

void VideoPosterCache::startPlayer(Job *job)
{
    auto *player = new QMediaPlayer(this);
    auto *sink = new QVideoSink(this);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    job->player = player;
    job->sink = sink;
    job->timer = timer;

    player->setVideoSink(sink);
    player->setSource(QUrl::fromLocalFile(job->path));

    QObject::connect(player, &QMediaPlayer::mediaStatusChanged, this,
                     [this, job](QMediaPlayer::MediaStatus status) {
        if (job->finished || job->usingFfmpeg)
            return;
        if (status == QMediaPlayer::LoadedMedia ||
            status == QMediaPlayer::BufferedMedia) {
            job->player->setPosition(0);
            job->player->play();
        } else if (status == QMediaPlayer::InvalidMedia) {
            startFfmpegFallback(job);
        }
    });
    QObject::connect(player, &QMediaPlayer::errorOccurred, this,
                     [this, job](QMediaPlayer::Error, const QString &) {
        if (job->finished || job->usingFfmpeg)
            return;
        startFfmpegFallback(job);
    });
    QObject::connect(sink, &QVideoSink::videoFrameChanged, this,
                     [this, job](const QVideoFrame &frame) {
        if (job->finished || job->usingFfmpeg || !frame.isValid())
            return;
        const QImage image = frame.toImage();
        if (image.isNull())
            return;
        if (savePosterImage(image, job->cachePath))
            finishJob(job, true);
    });
    QObject::connect(timer, &QTimer::timeout, this, [this, job]() {
        if (job->finished)
            return;
        if (!job->usingFfmpeg) {
            startFfmpegFallback(job);
        } else {
            finishJob(job, false);
        }
    });
    timer->start(12000);
}

void VideoPosterCache::startFfmpegFallback(Job *job)
{
    if (job->finished || job->fallbackStarted)
        return;
    job->fallbackStarted = true;
    job->usingFfmpeg = true;
    if (job->player) {
        QObject::disconnect(job->player, nullptr, nullptr, nullptr);
        job->player->stop();
        job->player->deleteLater();
        job->player = nullptr;
    }
    if (job->sink) {
        QObject::disconnect(job->sink, nullptr, nullptr, nullptr);
        job->sink->deleteLater();
        job->sink = nullptr;
    }
    QString ffmpeg = qEnvironmentVariable("PEERIA_FFMPEG_BIN");
    if (ffmpeg.isEmpty())
        ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
        finishJob(job, false);
        return;
    }
    const QString tmp = job->cachePath + QStringLiteral(".tmp.jpg");
    QFile::remove(tmp);
    auto *proc = new QProcess(this);
    job->ffmpeg = proc;
    QObject::connect(proc, &QProcess::finished, this,
                     [this, job, tmp](int exitCode, QProcess::ExitStatus) {
        if (job->finished)
            return;
        if (exitCode == 0 && QFileInfo::exists(tmp) &&
            QFileInfo(tmp).size() > 0) {
            QFile::remove(job->cachePath);
            const bool renamed = QFile::rename(tmp, job->cachePath);
            if (!renamed) {
                QFile::remove(tmp);
                finishJob(job, false);
                return;
            }
            finishJob(job, true);
        } else {
            QFile::remove(tmp);
            finishJob(job, false);
        }
    });
    QObject::connect(proc, &QProcess::errorOccurred, this,
                     [this, job](QProcess::ProcessError) {
        if (!job->finished && job->ffmpeg &&
            job->ffmpeg->state() == QProcess::NotRunning)
            finishJob(job, false);
    });
    if (job->timer) {
        job->timer->start(20000);
    }
    proc->start(ffmpeg, {
        QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
        QStringLiteral("error"), QStringLiteral("-y"),
        QStringLiteral("-ss"), QStringLiteral("0"),
        QStringLiteral("-i"), job->path,
        QStringLiteral("-frames:v"), QStringLiteral("1"),
        QStringLiteral("-an"), QStringLiteral("-vf"),
        QStringLiteral("scale=320:320:force_original_aspect_ratio=decrease"),
        QStringLiteral("-q:v"), QStringLiteral("5"), tmp
    });
}

bool VideoPosterCache::savePosterImage(const QImage &image,
                                       const QString &cachePath) const
{
    if (image.isNull())
        return false;
    const int limit = maxPosterDimension();
    QImage out = image;
    if (out.width() > limit || out.height() > limit)
        out = out.scaled(limit, limit, Qt::KeepAspectRatio,
                         Qt::SmoothTransformation);
    QDir().mkpath(m_cacheDir);
    QSaveFile file(cachePath);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (!out.save(&file, "JPG", 82)) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

void VideoPosterCache::cleanupJob(Job *job)
{
    if (!job)
        return;
    if (job->timer) {
        QObject::disconnect(job->timer, nullptr, nullptr, nullptr);
        job->timer->stop();
        job->timer->deleteLater();
    }
    if (job->player) {
        QObject::disconnect(job->player, nullptr, nullptr, nullptr);
        job->player->stop();
        job->player->deleteLater();
    }
    if (job->sink) {
        QObject::disconnect(job->sink, nullptr, nullptr, nullptr);
        job->sink->deleteLater();
    }
    if (job->ffmpeg) {
        QObject::disconnect(job->ffmpeg, nullptr, nullptr, nullptr);
        if (job->ffmpeg->state() != QProcess::NotRunning) {
            job->ffmpeg->kill();
            job->ffmpeg->waitForFinished(200);
        }
        job->ffmpeg->deleteLater();
    }
    m_activeJobs.removeAll(job);
    if (m_active > 0)
        --m_active;
    delete job;
    startNextJob();
}

void VideoPosterCache::finishJob(Job *job, bool success)
{
    if (!job || job->finished)
        return;
    job->finished = true;
    m_pendingKeys.remove(job->key);
    QString url;
    if (success && QFileInfo::exists(job->cachePath) &&
        QFileInfo(job->cachePath).size() > 0) {
        url = QUrl::fromLocalFile(job->cachePath).toString();
        pruneCache();
    } else {
        m_failedKeys.insert(job->key);
    }
    const QString source = job->source;
    cleanupJob(job);
    if (!source.isEmpty())
        emit posterReady(source, url);
}
