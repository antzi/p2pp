#ifndef PEERIA_LINK_PREVIEW_SERVICE_H
#define PEERIA_LINK_PREVIEW_SERVICE_H

#include <QHash>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QVariantMap>

#include "link_preview.h"

class QNetworkAccessManager;

/* Asynchronous, cached OpenGraph/oEmbed link preview fetcher with URL safety
   guards.  Requests are only made for links in loaded feed/message content
   and can be disabled completely in Settings. */
class LinkPreviewService : public QObject {
    Q_OBJECT
public:
    explicit LinkPreviewService(QObject *parent = nullptr,
                                const QString &cacheDir = QString());
    ~LinkPreviewService() override;

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);
    Q_INVOKABLE void requestPreview(const QString &url, bool force = false);
    QVariantMap preview(const QString &url) const;
    QString cacheDir() const { return m_cacheDir; }
    void setCacheLimits(int maxEntries, qint64 maxBytes);
    void pruneCache();

    /* Test hook: bypass DNS/private-IP blocking for an explicitly configured
       localhost fixture (only honoured when PEERIA_ALLOW_PRIVATE_PREVIEWS=1). */
    void setAllowPrivateForTests(bool allow) { m_allowPrivate = allow; }

signals:
    void enabledChanged();
    void previewUpdated(const QString &url, const QVariantMap &preview);

private:
    struct PendingRequest {
        QString url;
        QString key;
        QString displayUrl;
    };
    struct Inflight {
        QString url;
        QString key;
        int redirects = 0;
        int stage = 0; /* 0 metadata, 1 image */
        peeria::links::LinkPlatform platform;
        peeria::links::LinkPreviewData data;
        bool usedOembed = false;
    };

    QString normalizeInputUrl(const QString &url) const;
    bool validateFetchUrl(const QString &url, QString &error) const;
    QString cachePathForKey(const QString &key, const QString &suffix) const;
    bool loadCached(const QString &url, const QString &key, QVariantMap &out) const;
    void saveCached(const QString &key, const QVariantMap &preview,
                    const QByteArray &imageBytes, const QString &imageExt);
    void startNext();
    void fetchMetadata(const QString &url, const QString &key);
    void fetchImage(const QString &url, const QString &key,
                    peeria::links::LinkPreviewData data);
    void finishPreview(const QString &url, const QString &key,
                       const QVariantMap &preview);
    void failPreview(const QString &url, const QString &key,
                     const QString &error);
    void fetchUrl(const QString &url, int redirects, int maxBytes,
                  bool wantJson,
                  std::function<void(bool ok, const QByteArray &body,
                                     const QString &contentType,
                                     const QString &finalUrl,
                                     const QString &error)> done);
    static QVariantMap previewToMap(const QString &url,
                                    const peeria::links::LinkPreviewData &data,
                                    const QString &imageFileUrl,
                                    const QString &state,
                                    const QString &error);
    static bool parseStoredPreview(const QString &url, const QJsonObject &obj,
                                   const QString &imagePath,
                                   QVariantMap &out);

    QNetworkAccessManager *m_nam = nullptr;
    QString m_cacheDir;
    bool m_enabled = true;
    bool m_allowPrivate = false;
    int m_maxConcurrent = 3;
    int m_active = 0;
    int m_maxCacheEntries = 256;
    qint64 m_maxCacheBytes = 64LL * 1024 * 1024;
    QHash<QString, QVariantMap> m_previews;
    QSet<QString> m_pending;
    QQueue<PendingRequest> m_queue;
};

#endif
