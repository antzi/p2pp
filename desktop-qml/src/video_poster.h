#ifndef PEERIA_VIDEO_POSTER_H
#define PEERIA_VIDEO_POSTER_H

#include <QImage>
#include <QList>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>

class QMediaPlayer;
class QProcess;
class QTimer;
class QVideoSink;

/* Asynchronous cached poster-frame extraction for video thumbnails.
 *
 * Loading a QMediaPlayer inside every feed/gallery thumbnail is expensive
 * for large videos (one decoder pipeline per visible card).  Instead we
 * extract one small JPEG frame per file, cache it on disk keyed by the file
 * path/size/mtime and let QML render the cached image.  Native Qt Multimedia
 * is used first; if it fails or times out a bounded ffmpeg fallback is used.
 */
class VideoPosterCache : public QObject {
    Q_OBJECT
public:
    explicit VideoPosterCache(QObject *parent = nullptr,
                              const QString &cacheDir = QString());
    ~VideoPosterCache() override;

    /* Returns a cached poster file URL or starts asynchronous extraction and
       returns an empty string (posterReady fires when the frame is saved). */
    Q_INVOKABLE QString posterUrl(const QString &source);

    QString cacheDir() const { return m_cacheDir; }
    QString cacheKeyForFile(const QString &path) const;
    QString posterPathForFile(const QString &path) const;
    void pruneCache();
    void setCacheLimits(int maxFiles, qint64 maxBytes);
    void setMaxConcurrent(int maxConcurrent);
    int maxConcurrent() const { return m_maxConcurrent; }

signals:
    void posterReady(const QString &source, const QString &url);

private:
    struct Job {
        QString source;
        QString path;
        QString key;
        QString cachePath;
        QMediaPlayer *player = nullptr;
        QVideoSink *sink = nullptr;
        QTimer *timer = nullptr;
        QProcess *ffmpeg = nullptr;
        bool finished = false;
        bool fallbackStarted = false;
        bool usingFfmpeg = false;
    };

    QString normalizeLocalPath(const QString &source) const;
    void enqueueJob(const QString &source, const QString &path,
                    const QString &key, const QString &cachePath);
    void startNextJob();
    void startPlayer(Job *job);
    void startFfmpegFallback(Job *job);
    void finishJob(Job *job, bool success);
    void cleanupJob(Job *job);
    bool savePosterImage(const QImage &image, const QString &cachePath) const;

    QString m_cacheDir;
    int m_maxConcurrent = 2;
    int m_active = 0;
    int m_maxCacheFiles = 256;
    qint64 m_maxCacheBytes = 32LL * 1024 * 1024;
    QQueue<Job *> m_queue;
    QList<Job *> m_activeJobs;
    QSet<QString> m_pendingKeys;
    QSet<QString> m_failedKeys;
};

#endif
