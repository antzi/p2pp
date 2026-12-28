#include "link_preview_service.h"

#include <QAbstractSocket>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace links = peeria::links;

namespace {
constexpr int kMetadataMaxBytes = 512 * 1024;
constexpr int kImageMaxBytes = 4 * 1024 * 1024;
constexpr qint64 kCacheTtlSeconds = 24 * 3600;
constexpr int kMaxRedirects = 4;

QString imageExtensionForType(const QString &contentType)
{
    const QString ct = contentType.toLower();
    if (ct.contains("png")) return QStringLiteral(".png");
    if (ct.contains("webp")) return QStringLiteral(".webp");
    if (ct.contains("gif")) return QStringLiteral(".gif");
    if (ct.contains("bmp")) return QStringLiteral(".bmp");
    return QStringLiteral(".jpg");
}

bool looksLikeImage(const QByteArray &data)
{
    const unsigned char *d = reinterpret_cast<const unsigned char *>(data.constData());
    if (data.size() < 12) return false;
    if (d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return true;
    if (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return true;
    if (std::memcmp(d, "GIF8", 4) == 0) return true;
    if (std::memcmp(d, "RIFF", 4) == 0 && std::memcmp(d + 8, "WEBP", 4) == 0) return true;
    if (d[0] == 'B' && d[1] == 'M') return true;
    return false;
}
} // namespace

LinkPreviewService::LinkPreviewService(QObject *parent, const QString &cacheDir)
    : QObject(parent), m_nam(new QNetworkAccessManager(this))
{
    if (!cacheDir.isEmpty()) {
        m_cacheDir = cacheDir;
    } else {
        m_cacheDir = qEnvironmentVariable("PEERIA_LINK_PREVIEW_CACHE_DIR");
        if (m_cacheDir.isEmpty()) {
            QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
            if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.cache");
            m_cacheDir = base + QStringLiteral("/peeria/link-previews");
        }
    }
    QDir().mkpath(m_cacheDir);
    m_allowPrivate = qEnvironmentVariable("PEERIA_ALLOW_PRIVATE_PREVIEWS") == QLatin1String("1");
}

LinkPreviewService::~LinkPreviewService() = default;

void LinkPreviewService::setEnabled(bool enabled)
{
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    emit enabledChanged();
    if (enabled) {
        const QStringList keys = m_previews.keys();
        for (const QString &url : keys) {
            const QVariantMap current = m_previews.value(url);
            if (current.value(QStringLiteral("state")).toString() == QLatin1String("disabled"))
                requestPreview(url, true);
        }
    }
}

void LinkPreviewService::setCacheLimits(int maxEntries, qint64 maxBytes)
{
    m_maxCacheEntries = qMax(16, maxEntries);
    m_maxCacheBytes = qMax<qint64>(1024 * 1024, maxBytes);
}

QString LinkPreviewService::normalizeInputUrl(const QString &url) const
{
    QString s = url.trimmed();
    if (s.startsWith(QStringLiteral("file:")))
        return QString();
    return QString::fromStdString(links::normalizeUrlForCache(s.toStdString()));
}

bool LinkPreviewService::validateFetchUrl(const QString &url, QString &error) const
{
    if (m_allowPrivate) {
        links::UrlParts parts;
        std::string err;
        if (!links::parseUrl(url.toStdString(), parts, &err)) {
            error = QString::fromStdString(err);
            return false;
        }
        error.clear();
        return true;
    }
    std::string err;
    if (!links::isSafeHttpUrl(url.toStdString(), &err)) {
        error = QString::fromStdString(err);
        return false;
    }
    error.clear();
    return true;
}

QString LinkPreviewService::cachePathForKey(const QString &key, const QString &suffix) const
{
    return m_cacheDir + QLatin1Char('/') + key + suffix;
}

QVariantMap LinkPreviewService::preview(const QString &url) const
{
    const QString norm = normalizeInputUrl(url);
    auto it = m_previews.constFind(norm);
    if (it != m_previews.constEnd()) return it.value();
    return previewToMap(norm, links::LinkPreviewData(), QString(),
                        m_enabled ? QStringLiteral("idle") : QStringLiteral("disabled"),
                        QString());
}

void LinkPreviewService::requestPreview(const QString &url, bool force)
{
    const QString norm = normalizeInputUrl(url);
    if (norm.isEmpty()) return;
    if (!m_enabled && !force) {
        auto existing = m_previews.constFind(norm);
        if (existing != m_previews.constEnd() &&
            existing.value().value(QStringLiteral("state")).toString() ==
                QLatin1String("disabled"))
            return;
        QVariantMap idle = previewToMap(norm, links::LinkPreviewData(), QString(),
                                        QStringLiteral("disabled"), QString());
        m_previews.insert(norm, idle);
        emit previewUpdated(norm, idle);
        return;
    }
    if (m_pending.contains(norm)) return;
    if (!force) {
        auto existing = m_previews.constFind(norm);
        if (existing != m_previews.constEnd()) {
            const QVariantMap map = existing.value();
            const QString state = map.value(QStringLiteral("state")).toString();
            if (state == QLatin1String("loading") || state == QLatin1String("ready") ||
                state == QLatin1String("error"))
                return;
        }
    }
    const std::string key = links::urlCacheKey(norm.toStdString());
    if (key.empty()) return;
    if (!force) {
        QVariantMap cached;
        if (loadCached(norm, QString::fromStdString(key), cached)) {
            m_previews.insert(norm, cached);
            emit previewUpdated(norm, cached);
            return;
        }
    }
    QString urlError;
    if (!validateFetchUrl(norm, urlError)) {
        failPreview(norm, QString::fromStdString(key), urlError);
        return;
    }
    QVariantMap loading = previewToMap(norm, links::LinkPreviewData(), QString(),
                                       QStringLiteral("loading"), QString());
    m_previews.insert(norm, loading);
    emit previewUpdated(norm, loading);
    m_pending.insert(norm);
    PendingRequest req;
    req.url = norm;
    req.key = QString::fromStdString(key);
    req.displayUrl = url;
    m_queue.enqueue(req);
    startNext();
}

void LinkPreviewService::startNext()
{
    while (m_active < m_maxConcurrent && !m_queue.isEmpty()) {
        const PendingRequest req = m_queue.dequeue();
        ++m_active;
        fetchMetadata(req.url, req.key);
    }
}

void LinkPreviewService::fetchMetadata(const QString &url, const QString &key)
{
    links::LinkPlatform platform;
    const bool isPlatform = links::detectVideoPlatform(url.toStdString(), platform);
    if (isPlatform && platform.direct_media) {
        links::LinkPreviewData data;
        data.url = url.toStdString();
        data.resolved_url = data.url;
        data.host = QUrl(url).host().toStdString();
        data.site_name = data.host;
        data.platform = platform.id;
        data.platform_label = platform.label;
        data.video_id = platform.video_id;
        data.media_kind = platform.media_kind;
        data.direct_media = true;
        const QString name = QUrl(url).fileName();
        data.title = name.isEmpty() ? platform.label : name.toStdString();
        QVariantMap out = previewToMap(url, data, QString(), QStringLiteral("ready"), QString());
        m_pending.remove(url);
        if (m_active > 0) --m_active;
        m_previews.insert(url, out);
        emit previewUpdated(url, out);
        startNext();
        return;
    }

    auto finishMetadata = [this, url, key](const links::LinkPreviewData &data) {
        QVariantMap ready = previewToMap(url, data, QString(), QStringLiteral("ready"), QString());
        m_previews.insert(url, ready);
        saveCached(key, ready, QByteArray(), QString());
        m_pending.remove(url);
        if (m_active > 0) --m_active;
        emit previewUpdated(url, ready);
        startNext();
    };

    auto fetchPageFallback = [this, url, key, finishMetadata]() {
        fetchUrl(url, 0, kMetadataMaxBytes, false,
                 [this, url, key, finishMetadata](bool ok, const QByteArray &body,
                                                  const QString &, const QString &finalUrl,
                                                  const QString &error) {
            if (!ok) {
                failPreview(url, key, error);
                if (m_active > 0) --m_active;
                m_pending.remove(url);
                startNext();
                return;
            }
            links::LinkPreviewData data;
            links::parseHtmlPreview(finalUrl.toStdString(), body.toStdString(), data);
            if (data.host.empty()) data.host = QUrl(finalUrl).host().toStdString();
            if (data.title.empty() && data.description.empty() && data.image_url.empty())
                data.title = data.host;
            if (!data.image_url.empty()) {
                fetchImage(url, key, data);
                return;
            }
            finishMetadata(data);
        });
    };

    auto proceedWithPlatform = [this, url, key, finishMetadata, fetchPageFallback](
                                   links::LinkPlatform platform) {
        const std::string canonical = platform.canonical_url.empty()
            ? url.toStdString() : platform.canonical_url;
        const QString parseBase = QString::fromStdString(canonical);
        auto applyOEmbed = [this, url, key, platform, parseBase, finishMetadata](
                               const QByteArray &body) -> bool {
            links::LinkPreviewData data;
            if (!links::parseOEmbedJson(parseBase.toStdString(), body.toStdString(), data))
                return false;
            data.url = url.toStdString();
            data.resolved_url = parseBase.toStdString();
            links::applyPlatform(data, platform);
            if (data.image_url.empty() && !platform.thumbnail_url.empty())
                data.image_url = platform.thumbnail_url;
            if (!data.image_url.empty())
                fetchImage(url, key, data);
            else
                finishMetadata(data);
            return true;
        };
        if (platform.id == "peertube" && !platform.api_url.empty()) {
            fetchUrl(QString::fromStdString(platform.api_url), 0, kMetadataMaxBytes, true,
                     [this, url, key, platform, parseBase, finishMetadata, fetchPageFallback](
                         bool ok, const QByteArray &body, const QString &,
                         const QString &, const QString &) {
                if (ok) {
                    links::LinkPreviewData data;
                    if (links::parsePeerTubeJson(parseBase.toStdString(), body.toStdString(), data)) {
                        links::applyPlatform(data, platform);
                        data.url = url.toStdString();
                        data.resolved_url = parseBase.toStdString();
                        if (data.image_url.empty() && !platform.thumbnail_url.empty())
                            data.image_url = platform.thumbnail_url;
                        if (!data.image_url.empty()) {
                            fetchImage(url, key, data);
                            return;
                        }
                        finishMetadata(data);
                        return;
                    }
                }
                fetchPageFallback();
            });
            return;
        }
        if (!platform.oembed_url.empty()) {
            fetchUrl(QString::fromStdString(platform.oembed_url), 0, kMetadataMaxBytes, true,
                     [this, url, key, applyOEmbed, fetchPageFallback](
                         bool ok, const QByteArray &body, const QString &,
                         const QString &, const QString &) {
                if (ok && applyOEmbed(body))
                    return;
                fetchPageFallback();
            });
            return;
        }
        fetchPageFallback();
    };

    if (isPlatform && platform.resolve_redirect) {
        fetchUrl(url, 0, kMetadataMaxBytes, false,
                 [this, url, key, proceedWithPlatform, fetchPageFallback](
                     bool ok, const QByteArray &, const QString &,
                     const QString &finalUrl, const QString &) {
            if (ok) {
                links::LinkPlatform resolved;
                if (links::detectVideoPlatform(finalUrl.toStdString(), resolved) &&
                    !resolved.resolve_redirect) {
                    proceedWithPlatform(resolved);
                    return;
                }
            }
            Q_UNUSED(url);
            Q_UNUSED(key);
            fetchPageFallback();
        });
        return;
    }
    if (isPlatform)
        proceedWithPlatform(platform);
    else
        fetchPageFallback();
}

void LinkPreviewService::fetchImage(const QString &url, const QString &key,
                                    links::LinkPreviewData data)
{
    QString imageError;
    if (data.image_url.empty() ||
        !validateFetchUrl(QString::fromStdString(data.image_url), imageError)) {
        QVariantMap ready = previewToMap(url, data, QString(), QStringLiteral("ready"), QString());
        saveCached(key, ready, QByteArray(), QString());
        m_previews.insert(url, ready);
        m_pending.remove(url);
        if (m_active > 0) --m_active;
        emit previewUpdated(url, ready);
        startNext();
        return;
    }
    fetchUrl(QString::fromStdString(data.image_url), 0, kImageMaxBytes, false,
             [this, url, key, data](bool ok, const QByteArray &body,
                                    const QString &contentType, const QString &,
                                    const QString &) {
        QString imageFileUrl;
        if (ok && !body.isEmpty() && body.size() <= kImageMaxBytes &&
            (contentType.startsWith(QStringLiteral("image/"), Qt::CaseInsensitive) ||
             looksLikeImage(body))) {
            const QString ext = imageExtensionForType(contentType);
            const QString imagePath = cachePathForKey(key, ext);
            QFile f(imagePath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(body);
                f.close();
                imageFileUrl = QUrl::fromLocalFile(imagePath).toString();
            }
        }
        QVariantMap ready = previewToMap(url, data, imageFileUrl,
                                         QStringLiteral("ready"), QString());
        saveCached(key, ready, QByteArray(), QString()); // image saved separately
        m_previews.insert(url, ready);
        m_pending.remove(url);
        if (m_active > 0) --m_active;
        emit previewUpdated(url, ready);
        startNext();
    });
}

void LinkPreviewService::finishPreview(const QString &url, const QString &key,
                                       const QVariantMap &preview)
{
    m_previews.insert(url, preview);
    saveCached(key, preview, QByteArray(), QString());
    m_pending.remove(url);
    if (m_active > 0) --m_active;
    emit previewUpdated(url, preview);
    startNext();
}

void LinkPreviewService::failPreview(const QString &url, const QString &key,
                                     const QString &error)
{
    links::LinkPreviewData data;
    data.url = url.toStdString();
    data.host = QUrl(url).host().toStdString();
    QVariantMap out = previewToMap(url, data, QString(), QStringLiteral("error"), error);
    m_previews.insert(url, out);
    /* Do not persist transient failures: a later app launch or click-to-load
       should retry instead of showing a stale error for 24 hours. */
    if (!key.isEmpty())
        QFile::remove(cachePathForKey(key, QStringLiteral(".json")));
    m_pending.remove(url);
    emit previewUpdated(url, out);
}

void LinkPreviewService::fetchUrl(
    const QString &url, int redirects, int maxBytes, bool wantJson,
    std::function<void(bool, const QByteArray &, const QString &, const QString &, const QString &)> done)
{
    QString urlError;
    if (!validateFetchUrl(url, urlError)) {
        done(false, QByteArray(), QString(), url, urlError);
        return;
    }
    const QString host = QUrl(url).host();
    const QString cleanHost = host.startsWith('[') && host.endsWith(']')
        ? host.mid(1, host.size() - 2) : host;
    /* Literal IPs don't need DNS; hostnames are resolved and checked. */
    QHostAddress literal;
    if (literal.setAddress(cleanHost)) {
        std::string literalErr;
        if (!m_allowPrivate && links::isBlockedAddress(cleanHost.toStdString(), &literalErr)) {
            done(false, QByteArray(), QString(), url, QString::fromStdString(literalErr));
            return;
        }
        auto sendRequest = [this, url, redirects, maxBytes, wantJson, done]() {
            QNetworkRequest req{QUrl(url)};
            req.setRawHeader("User-Agent", "Peeria/0.1 link-preview");
            req.setRawHeader("Accept", wantJson ? "application/json,text/json,*/*;q=0.5"
                                                : "text/html,application/xhtml+xml,*/*;q=0.5");
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
            req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
            req.setAttribute(QNetworkRequest::Http2DirectAttribute, false);
            QNetworkReply *reply = m_nam->get(req);
            auto *timer = new QTimer(reply);
            timer->setSingleShot(true);
            QObject::connect(timer, &QTimer::timeout, reply, &QNetworkReply::abort);
            timer->start(8000);
            auto body = std::make_shared<QByteArray>();
            auto tooLarge = std::make_shared<bool>(false);
            QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, body, tooLarge, maxBytes]() {
                if (*tooLarge) return;
                QByteArray chunk = reply->read(64 * 1024);
                if (body->size() + chunk.size() > maxBytes) {
                    *tooLarge = true;
                    reply->abort();
                    return;
                }
                body->append(chunk);
            });
            QObject::connect(reply, &QNetworkReply::finished, this,
                             [this, reply, timer, body, tooLarge, url, redirects, maxBytes,
                              wantJson, done]() {
                timer->stop();
                reply->deleteLater();
                if (*tooLarge) {
                    done(false, QByteArray(), QString(), url, QStringLiteral("response too large"));
                    return;
                }
                const QVariant redir = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
                if (redir.isValid()) {
                    if (redirects >= kMaxRedirects) {
                        done(false, QByteArray(), QString(), url, QStringLiteral("too many redirects"));
                        return;
                    }
                    QUrl next = redir.toUrl();
                    if (next.isRelative())
                        next = reply->url().resolved(next);
                    const QString nextStr = next.toString();
                    QString rerr;
                    if (!validateFetchUrl(nextStr, rerr)) {
                        done(false, QByteArray(), QString(), nextStr, rerr);
                        return;
                    }
                    fetchUrl(nextStr, redirects + 1, maxBytes, wantJson, done);
                    return;
                }
                if (reply->error() != QNetworkReply::NoError) {
                    done(false, QByteArray(), QString(), url, reply->errorString());
                    return;
                }
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (status < 200 || status >= 300) {
                    done(false, QByteArray(), QString(), url,
                         QStringLiteral("HTTP %1").arg(status));
                    return;
                }
                QByteArray rest = reply->readAll();
                if (body->size() + rest.size() > maxBytes) {
                    done(false, QByteArray(), QString(), url, QStringLiteral("response too large"));
                    return;
                }
                body->append(rest);
                const QString ct = reply->header(QNetworkRequest::ContentTypeHeader).toString();
                done(true, *body, ct, reply->url().toString(), QString());
            });
        };
        sendRequest();
        return;
    }
    const QString captured = url;
    QHostInfo::lookupHost(cleanHost, this,
        [this, captured, redirects, maxBytes, wantJson, done, cleanHost](const QHostInfo &info) {
        if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
            done(false, QByteArray(), QString(), captured,
                 QStringLiteral("DNS lookup failed: %1").arg(info.errorString()));
            return;
        }
        QHostAddress selected;
        for (const QHostAddress &addr : info.addresses()) {
            const QString ip = addr.toString();
            if (!m_allowPrivate && links::isBlockedAddress(ip.toStdString(), nullptr)) {
                done(false, QByteArray(), QString(), captured,
                     QStringLiteral("address resolves to a private/local network"));
                return;
            }
            if (selected.isNull() ||
                (selected.protocol() != QAbstractSocket::IPv4Protocol &&
                 addr.protocol() == QAbstractSocket::IPv4Protocol))
                selected = addr;
        }
        if (selected.isNull()) {
            done(false, QByteArray(), QString(), captured,
                 QStringLiteral("DNS lookup returned no usable address"));
            return;
        }
        /* Pin the validated address for this request while keeping the
           original hostname in the Host header and TLS peer verification. */
        const QUrl originalUrl(captured);
        QUrl directUrl = originalUrl;
        directUrl.setHost(selected.toString());
        QNetworkRequest req{directUrl};
        QString hostHeader = originalUrl.host();
        if (hostHeader.contains(QLatin1Char(':')) &&
            !hostHeader.startsWith(QLatin1Char('[')))
            hostHeader = QLatin1Char('[') + hostHeader + QLatin1Char(']');
        if (originalUrl.port() != -1)
            hostHeader += QLatin1Char(':') + QString::number(originalUrl.port());
        req.setRawHeader("Host", hostHeader.toLatin1());
        if (originalUrl.scheme() == QLatin1String("https"))
            req.setPeerVerifyName(cleanHost);
        req.setRawHeader("User-Agent", "Peeria/0.1 link-preview");
        req.setRawHeader("Accept", wantJson ? "application/json,text/json,*/*;q=0.5"
                                            : "text/html,application/xhtml+xml,*/*;q=0.5");
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
        /* HTTP/2 derives :authority from the URL host (the pinned IP) and
           ignores raw Host headers, so HTTPS virtual hosts answer 403/404.
           HTTP/1.1 preserves both Host and TLS SNI/peer verification. */
        req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
        req.setAttribute(QNetworkRequest::Http2DirectAttribute, false);
        QNetworkReply *reply = m_nam->get(req);
        auto *timer = new QTimer(reply);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, reply, &QNetworkReply::abort);
        timer->start(8000);
        auto body = std::make_shared<QByteArray>();
        auto tooLarge = std::make_shared<bool>(false);
        QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, body, tooLarge, maxBytes]() {
            if (*tooLarge) return;
            QByteArray chunk = reply->read(64 * 1024);
            if (body->size() + chunk.size() > maxBytes) {
                *tooLarge = true;
                reply->abort();
                return;
            }
            body->append(chunk);
        });
        QObject::connect(reply, &QNetworkReply::finished, this,
                         [this, reply, timer, body, tooLarge, captured, redirects, maxBytes,
                          wantJson, done]() {
            timer->stop();
            reply->deleteLater();
            if (*tooLarge) {
                done(false, QByteArray(), QString(), captured, QStringLiteral("response too large"));
                return;
            }
            const QVariant redir = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
            if (redir.isValid()) {
                if (redirects >= kMaxRedirects) {
                    done(false, QByteArray(), QString(), captured, QStringLiteral("too many redirects"));
                    return;
                }
                QUrl next = redir.toUrl();
                if (next.isRelative())
                    next = QUrl(captured).resolved(next);
                const QString nextStr = next.toString();
                QString rerr;
                if (!validateFetchUrl(nextStr, rerr)) {
                    done(false, QByteArray(), QString(), nextStr, rerr);
                    return;
                }
                fetchUrl(nextStr, redirects + 1, maxBytes, wantJson, done);
                return;
            }
            if (reply->error() != QNetworkReply::NoError) {
                done(false, QByteArray(), QString(), captured, reply->errorString());
                return;
            }
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status < 200 || status >= 300) {
                done(false, QByteArray(), QString(), captured,
                     QStringLiteral("HTTP %1").arg(status));
                return;
            }
            QByteArray rest = reply->readAll();
            if (body->size() + rest.size() > maxBytes) {
                done(false, QByteArray(), QString(), captured, QStringLiteral("response too large"));
                return;
            }
            body->append(rest);
            const QString ct = reply->header(QNetworkRequest::ContentTypeHeader).toString();
            done(true, *body, ct, captured, QString());
        });
    });
    (void)cleanHost;
}

QVariantMap LinkPreviewService::previewToMap(const QString &url,
                                              const links::LinkPreviewData &data,
                                              const QString &imageFileUrl,
                                              const QString &state,
                                              const QString &error)
{
    QVariantMap map;
    map.insert(QStringLiteral("url"), url);
    map.insert(QStringLiteral("host"), QString::fromStdString(data.host));
    map.insert(QStringLiteral("siteName"), QString::fromStdString(data.site_name));
    map.insert(QStringLiteral("title"), QString::fromStdString(data.title));
    map.insert(QStringLiteral("description"), QString::fromStdString(data.description));
    map.insert(QStringLiteral("imageFileUrl"), imageFileUrl);
    map.insert(QStringLiteral("imageUrl"), QString::fromStdString(data.image_url));
    map.insert(QStringLiteral("platform"), QString::fromStdString(data.platform));
    map.insert(QStringLiteral("platformLabel"), QString::fromStdString(data.platform_label));
    map.insert(QStringLiteral("videoId"), QString::fromStdString(data.video_id));
    map.insert(QStringLiteral("embedUrl"), QString::fromStdString(data.embed_url));
    map.insert(QStringLiteral("authorName"), QString::fromStdString(data.author_name));
    map.insert(QStringLiteral("authorUrl"), QString::fromStdString(data.author_url));
    map.insert(QStringLiteral("providerUrl"), QString::fromStdString(data.provider_url));
    map.insert(QStringLiteral("oembedType"), QString::fromStdString(data.oembed_type));
    map.insert(QStringLiteral("cacheAge"), static_cast<qlonglong>(data.cache_age));
    map.insert(QStringLiteral("mediaKind"), QString::fromStdString(data.media_kind));
    map.insert(QStringLiteral("directMedia"), data.direct_media);
    map.insert(QStringLiteral("social"), data.social);
    map.insert(QStringLiteral("state"), state);
    map.insert(QStringLiteral("error"), error);
    return map;
}

bool LinkPreviewService::parseStoredPreview(const QString &url, const QJsonObject &obj,
                                            const QString &imagePath,
                                            QVariantMap &out)
{
    links::LinkPreviewData data;
    data.url = obj.value(QStringLiteral("url")).toString().toStdString();
    data.host = obj.value(QStringLiteral("host")).toString().toStdString();
    data.site_name = obj.value(QStringLiteral("siteName")).toString().toStdString();
    data.title = obj.value(QStringLiteral("title")).toString().toStdString();
    data.description = obj.value(QStringLiteral("description")).toString().toStdString();
    data.image_url = obj.value(QStringLiteral("imageUrl")).toString().toStdString();
    data.platform = obj.value(QStringLiteral("platform")).toString().toStdString();
    data.platform_label = obj.value(QStringLiteral("platformLabel")).toString().toStdString();
    data.video_id = obj.value(QStringLiteral("videoId")).toString().toStdString();
    data.embed_url = obj.value(QStringLiteral("embedUrl")).toString().toStdString();
    data.author_name = obj.value(QStringLiteral("authorName")).toString().toStdString();
    data.author_url = obj.value(QStringLiteral("authorUrl")).toString().toStdString();
    data.provider_url = obj.value(QStringLiteral("providerUrl")).toString().toStdString();
    data.oembed_type = obj.value(QStringLiteral("oembedType")).toString().toStdString();
    data.cache_age = obj.value(QStringLiteral("cacheAge")).toVariant().toLongLong();
    data.media_kind = obj.value(QStringLiteral("mediaKind")).toString().toStdString();
    data.direct_media = obj.value(QStringLiteral("directMedia")).toBool(false);
    data.social = obj.value(QStringLiteral("social")).toBool(false);
    QString imageFileUrl;
    const QString storedImage = obj.value(QStringLiteral("imageFile")).toString();
    if (!storedImage.isEmpty()) {
        const QString full = imagePath + QLatin1Char('/') + storedImage;
        if (QFileInfo::exists(full))
            imageFileUrl = QUrl::fromLocalFile(full).toString();
    }
    out = previewToMap(url, data, imageFileUrl,
                       obj.value(QStringLiteral("state")).toString(QStringLiteral("ready")),
                       obj.value(QStringLiteral("error")).toString());
    return true;
}

bool LinkPreviewService::loadCached(const QString &url, const QString &key,
                                    QVariantMap &out) const
{
    QFile f(cachePathForKey(key, QStringLiteral(".json")));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    const QJsonObject obj = doc.object();
    const qint64 fetched = static_cast<qint64>(obj.value(QStringLiteral("fetchedAt")).toDouble(0));
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (fetched <= 0 || now - fetched > kCacheTtlSeconds || fetched > now + 300)
        return false;
    out.clear();
    if (!parseStoredPreview(url, obj, m_cacheDir, out))
        return false;
    /* Older builds could cache errors; ignore them and retry cleanly. */
    return out.value(QStringLiteral("state")).toString() ==
           QLatin1String("ready");
}

void LinkPreviewService::saveCached(const QString &key, const QVariantMap &preview,
                                    const QByteArray &imageBytes,
                                    const QString &imageExt)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("url"), preview.value(QStringLiteral("url")).toString());
    obj.insert(QStringLiteral("host"), preview.value(QStringLiteral("host")).toString());
    obj.insert(QStringLiteral("siteName"), preview.value(QStringLiteral("siteName")).toString());
    obj.insert(QStringLiteral("title"), preview.value(QStringLiteral("title")).toString());
    obj.insert(QStringLiteral("description"), preview.value(QStringLiteral("description")).toString());
    obj.insert(QStringLiteral("imageUrl"), preview.value(QStringLiteral("imageUrl")).toString());
    obj.insert(QStringLiteral("platform"), preview.value(QStringLiteral("platform")).toString());
    obj.insert(QStringLiteral("platformLabel"), preview.value(QStringLiteral("platformLabel")).toString());
    obj.insert(QStringLiteral("videoId"), preview.value(QStringLiteral("videoId")).toString());
    obj.insert(QStringLiteral("embedUrl"), preview.value(QStringLiteral("embedUrl")).toString());
    obj.insert(QStringLiteral("mediaKind"), preview.value(QStringLiteral("mediaKind")).toString());
    obj.insert(QStringLiteral("directMedia"), preview.value(QStringLiteral("directMedia")).toBool());
    obj.insert(QStringLiteral("state"), preview.value(QStringLiteral("state")).toString());
    obj.insert(QStringLiteral("error"), preview.value(QStringLiteral("error")).toString());
    obj.insert(QStringLiteral("fetchedAt"), static_cast<double>(QDateTime::currentSecsSinceEpoch()));
    const QString imageUrl = preview.value(QStringLiteral("imageFileUrl")).toString();
    if (!imageUrl.isEmpty()) {
        const QString local = QUrl(imageUrl).toLocalFile();
        const QString base = QFileInfo(local).fileName();
        if (!base.isEmpty() && QFileInfo::exists(local))
            obj.insert(QStringLiteral("imageFile"), base);
    }
    QDir().mkpath(m_cacheDir);
    QFile f(cachePathForKey(key, QStringLiteral(".json")));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.close();
    }
    if (!imageBytes.isEmpty() && !imageExt.isEmpty()) {
        QFile img(cachePathForKey(key, imageExt));
        if (img.open(QIODevice::WriteOnly | QIODevice::Truncate))
            img.write(imageBytes);
    }
    pruneCache();
}

void LinkPreviewService::pruneCache()
{
    QDir dir(m_cacheDir);
    if (!dir.exists()) return;
    QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")},
                                            QDir::Files, QDir::NoSort);
    std::sort(files.begin(), files.end(), [](const QFileInfo &a, const QFileInfo &b) {
        return a.lastModified() < b.lastModified();
    });
    qint64 total = 0;
    for (const QFileInfo &fi : files) total += fi.size();
    int count = files.size();
    for (const QFileInfo &fi : files) {
        if (count <= m_maxCacheEntries && total <= m_maxCacheBytes)
            break;
        const qint64 sz = fi.size();
        QFile meta(fi.absoluteFilePath());
        if (meta.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(meta.readAll());
            meta.close();
            if (doc.isObject()) {
                const QString img = doc.object().value(QStringLiteral("imageFile")).toString();
                if (!img.isEmpty()) QFile::remove(m_cacheDir + QLatin1Char('/') + img);
            }
        }
        if (QFile::remove(fi.absoluteFilePath())) {
            total -= sz;
            --count;
        }
    }
}
