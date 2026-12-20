#ifndef PEERIA_VIDEO_LINK_RESOLVER_H
#define PEERIA_VIDEO_LINK_RESOLVER_H

#include <QHash>
#include <QObject>
#include <QString>

class ProcessRunner;

/* Resolves a video-platform page URL to a directly playable stream URL.
 *
 * Direct media URLs are returned immediately.  Known platform pages use the
 * optional external yt-dlp executable via a fixed argument list; when yt-dlp
 * is missing or fails the caller falls back to opening the original page in
 * the user's browser. */
class VideoLinkResolver : public QObject {
    Q_OBJECT
public:
    explicit VideoLinkResolver(QObject *parent = nullptr);
    ~VideoLinkResolver() override;

    void resolve(const QString &url);
    QString ytDlpPath() const;

signals:
    void resolved(const QString &url, const QString &streamUrl,
                  const QString &mediaKind, const QString &title,
                  const QString &error);

private:
    struct CacheEntry {
        QString streamUrl;
        QString mediaKind;
        qint64 expiresAt = 0;
    };
    QHash<QString, CacheEntry> m_cache;
    QHash<QString, QString> m_pending;
};

#endif
