#include "app_controller.h"
#include "peeria_util.h"
#include "ai_assist.h"
#include "ai_service.h"
#include "catalog_client.h"
#include "catalog_protocol.h"
#include "video_poster.h"
#include "link_preview.h"
#include "link_preview_service.h"
#include "video_link_resolver.h"
#include "media_stream_server.h"
#include "worker_controller_client.h"
#include "byo_vm_client.h"
#include "qr_payload.h"
#include "qr_share.h"
#include "post_share.h"
#include "hashtags.h"
#include "peer_policy.h"
#include "moderation.h"
#include "post_activity.h"
#include "post_update.h"
#include "live_events.h"
#include "live_encoder.h"
#include "channel_manifest.h"
#include "channel_block.h"
#include "media_sanitize.h"

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.18.0"
#endif

#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QCoreApplication>
#ifndef Q_OS_ANDROID
#include <QFileDialog>
#include <QProcess>
#include <QProcessEnvironment>
#endif
#include <QImage>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QNetworkRequest>
#include <QMimeData>
#include <QRandomGenerator>
#include <QStorageInfo>
#include <QStandardPaths>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <sodium.h>
#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#include <jni.h>
#endif
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <vector>

extern "C" {
#include "p2pp/identity.h"
}

namespace {

namespace cat = peeria::catalog;
namespace live = peeria::live;
namespace ai = peeria::ai;

constexpr int kMaxStoredMessages = 5000;
constexpr qint64 kMaxMessagesFileBytes = 32 * 1024 * 1024;

template <typename T>
void trimStoredMessages(QVector<T> &messages)
{
    if (messages.size() > kMaxStoredMessages)
        messages.remove(0, messages.size() - kMaxStoredMessages);
}

struct ParsedMessage {
    QString text;
    QVariantList media;
};

bool parseAiChatMessagesJson(const QString &messagesJson,
                             std::vector<ai::AiMessage> &out, QString &error)
{
    error.clear();
    out.clear();
    QJsonParseError pe;
    const QJsonDocument doc =
        QJsonDocument::fromJson(messagesJson.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) {
        error = QStringLiteral("AI chat requires a messages array");
        return false;
    }
    const QJsonArray messages = doc.array();
    if (messages.size() > 200) {
        error = QStringLiteral("AI chat has too many messages");
        return false;
    }
    for (const QJsonValue &value : messages) {
        if (!value.isObject()) {
            error = QStringLiteral("AI chat messages must be objects");
            return false;
        }
        const QJsonObject obj = value.toObject();
        const QString role =
            obj.value(QStringLiteral("role")).toString().trimmed().toLower();
        if (role != QStringLiteral("user") &&
            role != QStringLiteral("assistant")) {
            error = QStringLiteral(
                "AI chat accepts only user and assistant messages");
            return false;
        }
        QString content = obj.value(QStringLiteral("content")).toString();
        if (content.size() > 32000)
            content = content.left(32000) + QStringLiteral("…");
        out.push_back({role.toStdString(), content.toStdString()});
    }
    return true;
}

QString lowerStr(const QString &s)
{
    return s.toLower();
}

QString canonicalPolicyNameFromJson(const QJsonValue &value)
{
    peeria::peer::AudiencePolicy parsed;
    std::string err;
    if (value.isString()) {
        if (peeria::peer::parseAudiencePolicyName(value.toString().toStdString(),
                                                  parsed, err))
            return QString::fromStdString(peeria::peer::audiencePolicyName(parsed));
    } else if (value.isObject()) {
        const QByteArray raw = QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact);
        if (peeria::peer::parseAudiencePolicyJson(raw.toStdString(), parsed, err))
            return QString::fromStdString(peeria::peer::audiencePolicyName(parsed));
    }
    return QString();
}

bool parseVersionParts(const QString &raw, QVector<int> &parts)
{
    parts.clear();
    QString v = raw.trimmed();
    if (v.startsWith(QLatin1Char('v')) || v.startsWith(QLatin1Char('V')))
        v.remove(0, 1);
    int cut = v.size();
    for (const QChar sep : {QLatin1Char('-'), QLatin1Char('+'), QLatin1Char(' ')}) {
        const int idx = v.indexOf(sep);
        if (idx >= 0 && idx < cut)
            cut = idx;
    }
    v = v.left(cut);
    if (v.isEmpty())
        return false;
    const QStringList bits = v.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    if (bits.isEmpty() || bits.size() > 4)
        return false;
    for (const QString &bit : bits) {
        if (bit.isEmpty() || bit.size() > 6)
            return false;
        bool ok = false;
        const int n = bit.toInt(&ok);
        if (!ok || n < 0)
            return false;
        parts.append(n);
    }
    return true;
}

int compareVersionParts(const QString &a, const QString &b)
{
    QVector<int> av, bv;
    if (!parseVersionParts(a, av) || !parseVersionParts(b, bv))
        return 0;
    const int n = std::max(av.size(), bv.size());
    for (int i = 0; i < n; ++i) {
        const int ai = i < av.size() ? av[i] : 0;
        const int bi = i < bv.size() ? bv[i] : 0;
        if (ai != bi)
            return ai < bi ? -1 : 1;
    }
    return 0;
}

QString mimeForName(const QString &name)
{
    const QString ext = peeriaExtension(name).toLower();
    if (ext == "jpg" || ext == "jpeg") return QStringLiteral("image/jpeg");
    if (ext == "png") return QStringLiteral("image/png");
    if (ext == "gif") return QStringLiteral("image/gif");
    if (ext == "webp") return QStringLiteral("image/webp");
    if (ext == "bmp") return QStringLiteral("image/bmp");
    if (ext == "avif") return QStringLiteral("image/avif");
    if (ext == "svg") return QStringLiteral("image/svg+xml");
    if (ext == "mp4" || ext == "m4v") return QStringLiteral("video/mp4");
    if (ext == "webm") return QStringLiteral("video/webm");
    if (ext == "ogv") return QStringLiteral("video/ogg");
    if (ext == "mov") return QStringLiteral("video/quicktime");
    if (ext == "mkv") return QStringLiteral("video/x-matroska");
    if (ext == "mp3") return QStringLiteral("audio/mpeg");
    if (ext == "m4a" || ext == "aac") return QStringLiteral("audio/mp4");
    if (ext == "wav") return QStringLiteral("audio/wav");
    if (ext == "flac") return QStringLiteral("audio/flac");
    if (ext == "ogg" || ext == "oga") return QStringLiteral("audio/ogg");
    if (ext == "opus") return QStringLiteral("audio/opus");
    if (ext == "txt" || ext == "log") return QStringLiteral("text/plain; charset=utf-8");
    if (ext == "md" || ext == "markdown") return QStringLiteral("text/markdown; charset=utf-8");
    if (ext == "csv") return QStringLiteral("text/csv; charset=utf-8");
    if (ext == "json") return QStringLiteral("application/json; charset=utf-8");
    return QStringLiteral("application/octet-stream");
}

QString kindForName(const QString &name)
{
    const QString ext = peeriaExtension(name).toLower();
    if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" ||
        ext == "webp" || ext == "bmp" || ext == "avif" || ext == "svg")
        return QStringLiteral("image");
    if (ext == "mp4" || ext == "m4v" || ext == "webm" || ext == "ogv" ||
        ext == "mov" || ext == "mkv")
        return QStringLiteral("video");
    if (ext == "mp3" || ext == "m4a" || ext == "aac" || ext == "wav" ||
        ext == "flac" || ext == "ogg" || ext == "oga" || ext == "opus")
        return QStringLiteral("audio");
    if (ext == "txt" || ext == "log" || ext == "md" || ext == "markdown" ||
        ext == "csv" || ext == "json")
        return QStringLiteral("text");
    return QStringLiteral("file");
}

QString sanitizeMediaName(const QString &name)
{
    QString out = name;
    out.replace('/', '_');
    out.replace('\\', '_');
    while (out.startsWith('.'))
        out.remove(0, 1);
    if (out.trimmed().isEmpty() || out == QLatin1String(".") || out == QLatin1String(".."))
        out = QStringLiteral("file");
    if (out.size() > 200)
        out = out.left(200);
    return out;
}

QString mediaLocalPath(const QString &path)
{
    QString clean = path.trimmed();
    if (clean.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        clean = QUrl(clean).toLocalFile();
    return clean;
}

bool publishLocalMediaFiles(cat::CatalogClient &catalog,
                            const QStringList &rawPaths,
                            const QStringList &rawNames,
                            uint64_t now,
                            std::vector<cat::FeedMediaRef> &out,
                            QString &error,
                            const QString &dataDir = QString(),
                            bool stripImageMetadata = false)
{
    struct TempFiles {
        QStringList paths;
        bool keep = false;
        ~TempFiles()
        {
            if (keep)
                return;
            for (const QString &p : paths)
                QFile::remove(p);
        }
    } tempFiles;
    std::vector<cat::ContentFileSource> sources;
    QStringList displayNames;
    std::set<std::string> usedPaths;
    for (int i = 0; i < rawPaths.size(); ++i) {
        QString clean = rawPaths.at(i).trimmed();
        if (clean.isEmpty())
            continue;
        if (clean.startsWith(QStringLiteral("file://")))
            clean = QUrl(clean).toLocalFile();
        const QFileInfo fi(clean);
        if (!fi.isFile()) {
            error = QStringLiteral("The selected media file does not exist");
            return false;
        }
        QString safe = sanitizeMediaName(rawNames.value(i).trimmed());
        QString display = rawNames.value(i).trimmed();
        if (display.isEmpty() || safe == QLatin1String("file")) {
            safe = sanitizeMediaName(fi.fileName());
            display = safe;
        }
        std::string colPath = "media/" + safe.toStdString();
        int suffix = 2;
        while (!usedPaths.insert(colPath).second)
            colPath = "media/" + std::to_string(suffix++) + "-" +
                      safe.toStdString();
        const QString mime = mimeForName(safe);
        QString sourcePath = clean;
        if (stripImageMetadata &&
            (mime == QLatin1String("image/jpeg") ||
             mime == QLatin1String("image/png") ||
             mime == QLatin1String("image/webp"))) {
            if (dataDir.isEmpty()) {
                error = QStringLiteral("data directory unavailable for metadata stripping");
                return false;
            }
            const QString sanitizedDir = dataDir + QStringLiteral("/sanitized_media");
            if (!QDir().mkpath(sanitizedDir)) {
                error = QStringLiteral("cannot create sanitized media directory");
                return false;
            }
            const QString ext = fi.suffix().trimmed();
            const QString sanitizedPath = sanitizedDir + QStringLiteral("/comment-") +
                QString::number(QRandomGenerator::global()->generate64(), 16) +
                (ext.isEmpty() ? QString() : QStringLiteral(".") + ext);
            std::string serr;
            if (!cat::stripImageMetadataFile(clean.toStdString(),
                                             mime.toStdString(),
                                             sanitizedPath.toStdString(), serr)) {
                error = QStringLiteral("Failed to strip image metadata: %1")
                            .arg(QString::fromStdString(serr));
                return false;
            }
            tempFiles.paths.append(sanitizedPath);
            sourcePath = sanitizedPath;
        }
        cat::ContentFileSource src;
        src.path = colPath;
        src.source_path = sourcePath.toStdString();
        src.mime = mime.toStdString();
        src.kind = kindForName(safe).toStdString();
        sources.push_back(std::move(src));
        displayNames.push_back(display);
    }
    if (sources.empty())
        return true;
    const QString title = sources.size() == 1
        ? displayNames.first() : QStringLiteral("Shared media");
    cat::CollectionManifest manifest;
    std::string err;
    if (!catalog.publishLocalCollection(title.toStdString(), sources, now,
                                        manifest, err)) {
        error = QString::fromStdString(err);
        return false;
    }
    tempFiles.keep = true;
    const size_t n = std::min(manifest.files.size(), sources.size());
    for (size_t i = 0; i < n; ++i) {
        const cat::CollectionFile &f = manifest.files[i];
        const cat::ContentFileSource &src = sources[i];
        QString displayName = displayNames.value(static_cast<int>(i));
        cat::FeedMediaRef ref;
        ref.collection = manifest.id;
        ref.path = f.path;
        ref.name = f.name.empty() ? displayName.toStdString() : f.name;
        ref.size = f.size;
        ref.mime = f.mime.empty() ? src.mime : f.mime;
        ref.kind = f.kind.empty() ? src.kind : f.kind;
        out.push_back(std::move(ref));
    }
    return true;
}

QString readTextLimited(const QString &path, int maxBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray data = f.read(maxBytes);
    return QString::fromUtf8(data);
}

QByteArray payloadFromJson(const QJsonObject &obj)
{
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

ParsedMessage parseMessageRaw(const QString &raw)
{
    ParsedMessage pm;
    pm.text = raw;
    if (!raw.startsWith(QLatin1Char('{')))
        return pm;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return pm;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("peeria_message")).toInt(0) != 1)
        return pm;
    pm.text = obj.value(QStringLiteral("text")).toString();
    const QJsonArray media = obj.value(QStringLiteral("media")).toArray();
    for (const QJsonValue &mv : media) {
        if (!mv.isObject())
            continue;
        const QJsonObject mo = mv.toObject();
        const QString ih = lowerStr(mo.value(QStringLiteral("infohash")).toString());
        const QString collection =
            lowerStr(mo.value(QStringLiteral("collection")).toString());
        const QString cpath = mo.value(QStringLiteral("path")).toString();
        const bool catalog = cat::isHex(collection.toStdString(), 64) &&
                             !cpath.isEmpty();
        if (!catalog && ih.size() != 40)
            continue;
        QVariantMap m;
        if (catalog) {
            m.insert(QStringLiteral("collection"), collection);
            m.insert(QStringLiteral("path"), cpath);
            m.insert(QStringLiteral("infohash"), collection + QStringLiteral(":") + cpath);
        } else {
            m.insert(QStringLiteral("infohash"), ih);
        }
        QString name = mo.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) {
            name = catalog ? cpath.section(QLatin1Char('/'), -1)
                           : ih.left(12);
        }
        m.insert(QStringLiteral("name"), name);
        m.insert(QStringLiteral("mime"),
                 mo.value(QStringLiteral("mime")).toString(mimeForName(name)));
        m.insert(QStringLiteral("kind"),
                 mo.value(QStringLiteral("kind")).toString(kindForName(name)));
        m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(
            static_cast<qulonglong>(mo.value(QStringLiteral("size")).toDouble(0))));
        pm.media.append(m);
    }
    return pm;
}

bool checkHexBytes(const QString &hex, int bytes, QByteArray *out)
{
    if (hex.size() != bytes * 2)
        return false;
    const QByteArray raw = QByteArray::fromHex(hex.toLatin1());
    if (raw.size() != bytes)
        return false;
    if (out) *out = raw;
    return true;
}

struct DesktopSignerFields {
    char rootAlg[16];
    uint8_t rootPk[32];
    char chainTokens[P2PP_MAX_ROOT_CHAIN][1024];
    size_t chainCount = 0;
    char certToken[1024];
    char signerAlg[16];
    bool deviceSigned = false;
};

bool fillDesktopSigner(p2pp_daemon_t *d, DesktopSignerFields &sf, QString &error)
{
    if (!d) {
        error = QStringLiteral("daemon unavailable");
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const bool hasRoot = p2pp_daemon_has_root_key(d) != 0;
    const bool delegated = p2pp_daemon_is_delegated_device(d) != 0;
    if (!hasRoot || delegated) {
        char cert[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert, sizeof(cert)) != 0) {
            error = QStringLiteral("device certificate unavailable");
            return false;
        }
        p2pp_device_cert_t parsed;
        const char *reason = nullptr;
        if (p2pp_device_cert_from_token(cert, &parsed) != 0 ||
            !p2pp_device_cert_verify(&parsed, now, P2PP_CLOCK_SKEW_SECONDS, &reason)) {
            error = reason ? QString::fromUtf8(reason)
                           : QStringLiteral("invalid device certificate");
            return false;
        }
        if (!p2pp_device_cert_has_capability(&parsed, "endorse")) {
            error = QStringLiteral("device certificate lacks endorse capability");
            return false;
        }
        std::snprintf(sf.rootAlg, sizeof(sf.rootAlg), "%s", parsed.root_alg);
        std::memcpy(sf.rootPk, parsed.root_pk, 32);
        std::snprintf(sf.certToken, sizeof(sf.certToken), "%s", cert);
        std::snprintf(sf.signerAlg, sizeof(sf.signerAlg), "%s", P2PP_ALG_ED25519);
        sf.deviceSigned = true;
    } else {
        const uint8_t *rootPk = p2pp_daemon_get_root_pk(d);
        if (!rootPk) {
            error = QStringLiteral("root key unavailable");
            return false;
        }
        std::snprintf(sf.rootAlg, sizeof(sf.rootAlg), "%s", P2PP_ALG_ED25519);
        std::memcpy(sf.rootPk, rootPk, 32);
        sf.certToken[0] = '\0';
        std::snprintf(sf.signerAlg, sizeof(sf.signerAlg), "%s", P2PP_ALG_ED25519);
        sf.deviceSigned = false;
    }
    const size_t chain = p2pp_daemon_root_chain_count(d);
    for (size_t i = 0; i < chain && i < P2PP_MAX_ROOT_CHAIN; i++) {
        if (p2pp_daemon_root_chain_token(d, i, sf.chainTokens[sf.chainCount],
                                         sizeof(sf.chainTokens[sf.chainCount])) == 0)
            sf.chainCount++;
    }
    return true;
}

QByteArray makeSignedEnvelopeJson(p2pp_daemon_t *d, const QString &kind,
                                  const QByteArray &payload);

void broadcastDesktopEnvelope(p2pp_daemon_t *d, const char *kind,
                              const QByteArray &payload,
                              const QString &subjectPkHex)
{
    if (!d)
        return;
    const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
    if (!identity)
        return;
    const QString selfPk = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(identity), 32).toHex());
    QByteArray wire = makeSignedEnvelopeJson(d, QString::fromUtf8(kind), payload);
    if (wire.isEmpty())
        wire = payload;
    p2pp_contact_t contacts[128];
    int count = 0;
    if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
        count = 0;
    QSet<QString> targets;
    for (int i = 0; i < count; ++i) {
        targets.insert(QString::fromLatin1(QByteArray(
            reinterpret_cast<const char *>(contacts[i].pk), 32).toHex()));
    }
    const QString subject = subjectPkHex.trimmed().toLower();
    if (checkHexBytes(subject, 32, nullptr))
        targets.insert(subject);
    targets.insert(selfPk);
    for (const QString &pkHex : targets) {
        QByteArray pk = QByteArray::fromHex(pkHex.toLatin1());
        if (pk.size() != 32)
            continue;
        p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                          wire.constData(), static_cast<size_t>(wire.size()));
    }
}

QByteArray makeSignedEnvelopeJson(p2pp_daemon_t *d, const QString &kind,
                                  const QByteArray &payload)
{
    if (!d)
        return QByteArray();
    const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
    const uint8_t *root = p2pp_daemon_get_root_pk(d);
    char certToken[1024] = {0};
    if (!identity || !root ||
        p2pp_daemon_get_device_cert_token(d, certToken, sizeof(certToken)) != 0)
        return QByteArray();
    const QString author = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(identity), 32).toHex());
    const QString rootHex = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(root), 32).toHex());
    QJsonArray chainArr;
    const size_t chainCount = p2pp_daemon_root_chain_count(d);
    for (size_t i = 0; i < chainCount; i++) {
        char tok[1024] = {0};
        if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
            chainArr.append(QString::fromUtf8(tok));
    }
    const QByteArray kindUtf8 = kind.toUtf8();
    const QByteArray authorUtf8 = author.toLatin1();
    const QByteArray rootUtf8 = rootHex.toLatin1();
    const QByteArray certUtf8(certToken);
    char *bytes = nullptr;
    size_t bytesLen = 0;
    if (p2pp_envelope_signing_bytes(
            kindUtf8.constData(), authorUtf8.constData(),
            rootUtf8.constData(), certUtf8.constData(),
            reinterpret_cast<const uint8_t *>(payload.constData()),
            static_cast<size_t>(payload.size()), &bytes, &bytesLen) != 0)
        return QByteArray();
    uint8_t sig[64];
    const int rc = p2pp_daemon_sign(
        d, reinterpret_cast<const unsigned char *>(bytes), bytesLen, sig);
    free(bytes);
    if (rc != 0)
        return QByteArray();
    char *payloadB64 = p2pp_base64url_encode(
        reinterpret_cast<const uint8_t *>(payload.constData()),
        static_cast<size_t>(payload.size()));
    if (!payloadB64)
        return QByteArray();
    QJsonObject env;
    env.insert(QStringLiteral("peeria_envelope"), 1);
    env.insert(QStringLiteral("kind"), kind);
    env.insert(QStringLiteral("author"), author);
    env.insert(QStringLiteral("root_pk"), rootHex);
    env.insert(QStringLiteral("root_chain"), chainArr);
    env.insert(QStringLiteral("device_cert"), QString::fromUtf8(certToken));
    env.insert(QStringLiteral("payload"), QString::fromUtf8(payloadB64));
    env.insert(QStringLiteral("sig_alg"), QStringLiteral("ed25519"));
    env.insert(QStringLiteral("sig"), QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(sig), 64).toHex()));
    free(payloadB64);
    return payloadFromJson(env);
}

/* 0 = not an envelope, 1 = valid envelope, -1 = malformed/invalid envelope.
   This variant preserves binary payloads (e.g. sealed own-device sync/secrets). */
int unwrapSignedEnvelopeBytes(const QString &raw, QString &kind, QString &author,
                              QByteArray &payload)
{
    const QByteArray rawBytes = raw.toUtf8();
    if (!OwnDeviceSyncCodec::looksLikeEnvelope(rawBytes))
        return 0;
    QString rootPk, error;
    if (!OwnDeviceSyncCodec::verifySignedEnvelope(rawBytes, kind, author,
                                                  rootPk, payload, error))
        return -1;
    return 1;
}

int unwrapSignedEnvelope(const QString &raw, QString &kind, QString &author,
                         QString &payload)
{
    QByteArray bytes;
    const int rc = unwrapSignedEnvelopeBytes(raw, kind, author, bytes);
    if (rc == 1)
        payload = QString::fromUtf8(bytes);
    return rc;
}

QByteArray buildStructuredMessage(const QString &text, const QVariantList &media)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("peeria_message"), 1);
    obj.insert(QStringLiteral("text"), text);
    QJsonArray arr;
    for (const QVariant &v : media) {
        const QVariantMap m = v.toMap();
        QJsonObject mo;
        const QString collection = m.value(QStringLiteral("collection")).toString();
        const QString path = m.value(QStringLiteral("path")).toString();
        if (!collection.isEmpty() && !path.isEmpty()) {
            mo.insert(QStringLiteral("collection"), collection);
            mo.insert(QStringLiteral("path"), path);
        } else {
            mo.insert(QStringLiteral("infohash"),
                      m.value(QStringLiteral("infohash")).toString());
        }
        mo.insert(QStringLiteral("name"), m.value(QStringLiteral("name")).toString());
        mo.insert(QStringLiteral("size"), static_cast<double>(
            m.value(QStringLiteral("size")).toULongLong()));
        mo.insert(QStringLiteral("mime"), m.value(QStringLiteral("mime")).toString());
        mo.insert(QStringLiteral("kind"), m.value(QStringLiteral("kind")).toString());
        arr.append(mo);
    }
    obj.insert(QStringLiteral("media"), arr);
    return payloadFromJson(obj);
}

QVariantList enrichMediaList(const QVariantList &refs,
                             const QHash<QString, QVariantMap> &info)
{
    QVariantList out;
    for (const QVariant &v : refs) {
        QVariantMap m = v.toMap();
        const QString collection =
            lowerStr(m.value(QStringLiteral("collection")).toString());
        const QString cpath = m.value(QStringLiteral("path")).toString();
        const bool catalog = cat::isHex(collection.toStdString(), 64) &&
                             !cpath.isEmpty();
        const QString ih = lowerStr(m.value(QStringLiteral("infohash")).toString());
        if (!catalog && ih.size() != 40)
            continue;
        const QString key = catalog ? collection + QStringLiteral(":") + cpath : ih;
        QString name = m.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            name = catalog ? cpath.section(QLatin1Char('/'), -1) : ih.left(12);
        if (catalog) {
            m.insert(QStringLiteral("collection"), collection);
            m.insert(QStringLiteral("path"), cpath);
        }
        m.insert(QStringLiteral("infohash"), key);
        m.insert(QStringLiteral("name"), name);
        if (m.value(QStringLiteral("mime")).toString().isEmpty())
            m.insert(QStringLiteral("mime"), mimeForName(name));
        if (m.value(QStringLiteral("kind")).toString().isEmpty())
            m.insert(QStringLiteral("kind"), kindForName(name));

        bool available = false;
        double progress = 0.0;
        QString fileUrl, filePath, textPreview;
        quint64 size = m.value(QStringLiteral("size")).toULongLong();
        auto it = info.constFind(key);
        if (it == info.constEnd() && key != ih)
            it = info.constFind(ih);
        if (it != info.constEnd()) {
            const QVariantMap &ti = it.value();
            available = ti.value(QStringLiteral("available")).toBool();
            progress = ti.value(QStringLiteral("progress")).toDouble();
            fileUrl = ti.value(QStringLiteral("fileUrl")).toString();
            filePath = ti.value(QStringLiteral("filePath")).toString();
            textPreview = ti.value(QStringLiteral("textPreview")).toString();
            if (size == 0)
                size = ti.value(QStringLiteral("size")).toULongLong();
        }
        m.insert(QStringLiteral("available"), available);
        m.insert(QStringLiteral("progress"), progress);
        m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(size));
        m.insert(QStringLiteral("fileUrl"), fileUrl);
        m.insert(QStringLiteral("filePath"), filePath);
        m.insert(QStringLiteral("textPreview"), textPreview);
        out.append(m);
    }
    return out;
}

} // namespace

#ifdef Q_OS_ANDROID
namespace {
AppController *g_androidController = nullptr;

QString androidJString(JNIEnv *env, jstring value)
{
    if (!env || !value)
        return QString();
    const char *utf = env->GetStringUTFChars(value, nullptr);
    QString out = utf ? QString::fromUtf8(utf) : QString();
    if (utf)
        env->ReleaseStringUTFChars(value, utf);
    return out;
}
} // namespace

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeFilePicked(
    JNIEnv *env, jclass, jint purpose, jboolean ok, jstring path,
    jstring name, jstring error)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const bool success = ok == JNI_TRUE;
    const QString qpath = androidJString(env, path);
    const QString qname = androidJString(env, name);
    const QString qerror = androidJString(env, error);
    QMetaObject::invokeMethod(app, [app, purpose, success, qpath, qname, qerror]() {
        app->onAndroidFilePicked(purpose, success, qpath, qname, qerror);
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeSharedContent(
    JNIEnv *env, jclass, jstring text, jstring path, jstring name)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const QString qtext = androidJString(env, text);
    const QString qpath = androidJString(env, path);
    const QString qname = androidJString(env, name);
    QMetaObject::invokeMethod(app, [app, qtext, qpath, qname]() {
        app->onAndroidSharedContent(qtext, qpath, qname);
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeFolderPicked(
    JNIEnv *env, jclass, jstring path, jstring name)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const QString qpath = androidJString(env, path);
    const QString qname = androidJString(env, name);
    QMetaObject::invokeMethod(app, [app, qpath, qname]() {
        app->onAndroidFolderPicked(qpath, qname);
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeFolderPickFailed(
    JNIEnv *env, jclass, jstring error)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const QString qerror = androidJString(env, error);
    QMetaObject::invokeMethod(app, [app, qerror]() {
        app->onAndroidFolderPickFailed(qerror);
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeQrScanned(
    JNIEnv *env, jclass, jstring payload, jstring error, jstring purpose)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const QString qpayload = androidJString(env, payload);
    const QString qerror = androidJString(env, error);
    const QString qpurpose = androidJString(env, purpose);
    QMetaObject::invokeMethod(app, [app, qpayload, qerror, qpurpose]() {
        app->onAndroidQrScanned(qpayload, qerror, qpurpose);
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_peeria_app_PeeriaActivity_nativeSharedContentBatch(
    JNIEnv *env, jclass, jstring text, jobjectArray paths, jobjectArray names)
{
    AppController *app = g_androidController;
    if (!app)
        return;
    const QString qtext = androidJString(env, text);
    QStringList qpaths, qnames;
    if (env && paths) {
        const jsize count = env->GetArrayLength(paths);
        for (jsize i = 0; i < count; ++i) {
            jobject p = env->GetObjectArrayElement(paths, i);
            qpaths.append(androidJString(env, static_cast<jstring>(p)));
            if (p)
                env->DeleteLocalRef(p);
        }
    }
    if (env && names) {
        const jsize count = env->GetArrayLength(names);
        for (jsize i = 0; i < count; ++i) {
            jobject n = env->GetObjectArrayElement(names, i);
            qnames.append(androidJString(env, static_cast<jstring>(n)));
            if (n)
                env->DeleteLocalRef(n);
        }
    }
    QMetaObject::invokeMethod(app, [app, qtext, qpaths, qnames]() {
        app->onAndroidSharedContentBatch(qtext, qpaths, qnames);
    }, Qt::QueuedConnection);
}
#endif

AppController::AppController(QObject *parent)
    : QObject(parent),
      m_torrents(new TorrentModel(this)),
      m_contacts(new ContactModel(this)),
      m_conversations(new ContactModel(this)),
      m_contactShares(new ContactShareModel(this)),
      m_feed(new FeedModel(this)),
      m_conversation(new ConversationModel(this))
{
#ifdef Q_OS_ANDROID
    g_androidController = this;
    m_iconOnlyButtons = true;
#else
    m_iconOnlyButtons = false;
#endif
    p2pp_config_t *def = p2pp_config_default();
    p2pp_config_t cfg = *def;
    std::free(def);

#ifdef Q_OS_ANDROID
    m_dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (m_dataDir.isEmpty())
        m_dataDir = QDir::homePath() + QStringLiteral("/.peeria");
#else
    const QString home = QDir::homePath();
    m_dataDir = home + QStringLiteral("/.peeria");
#endif
    QDir().mkpath(m_dataDir);
    loadAppPreferences();
#ifdef Q_OS_ANDROID
    cfg.skip_upnp = 1;
    {
        auto context = QNativeInterface::QAndroidApplication::context();
        QJniObject contextObj(context);
        QJniObject appContext = contextObj.callObjectMethod(
            "getApplicationContext", "()Landroid/content/Context;");
        jobject ctx = appContext.isValid() && appContext.object<jobject>()
            ? appContext.object<jobject>() : contextObj.object<jobject>();
        QJniEnvironment env;
        if (ctx)
            m_androidSeedContext = env->NewGlobalRef(ctx);
        if (env.checkAndClearExceptions() || !m_androidSeedContext) {
            m_onboardingError = QStringLiteral("Android Keystore context unavailable");
            if (m_androidSeedContext) {
                env->DeleteGlobalRef(static_cast<jobject>(m_androidSeedContext));
                m_androidSeedContext = nullptr;
            }
        }
    }
    cfg.seed_userdata = this;
    cfg.seed_load = &AppController::androidSeedLoadCallback;
    cfg.seed_save = &AppController::androidSeedSaveCallback;
#endif
    if (qEnvironmentVariable("PEERIA_SKIP_UPNP") == QLatin1String("1"))
        cfg.skip_upnp = 1;
    const QByteArray dataDir = m_dataDir.toUtf8();
    const QByteArray dbPath = (m_dataDir + QStringLiteral("/state.db")).toUtf8();
    const QByteArray logPath = (m_dataDir + QStringLiteral("/peeria.log")).toUtf8();
    if (m_dhtReadOnly)
        cfg.dht_read_only = 1;
    std::snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dataDir.constData());
    std::snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", dbPath.constData());
    std::snprintf(cfg.log_file, sizeof(cfg.log_file), "%s", logPath.constData());

    m_core = new CoreThread(&cfg, this);
    m_posters = new VideoPosterCache(this);
    connect(m_posters, &VideoPosterCache::posterReady, this,
            &AppController::videoPosterReady);
    m_linkPreviewService = new LinkPreviewService(this);
    m_aiService = new AiService(m_dataDir, this);
    connect(m_aiService, &AiService::configChanged, this,
            &AppController::aiConfigChanged);
    connect(m_aiService, &AiService::historyChanged, this,
            &AppController::aiHistoryChanged);
    connect(m_aiService, &AiService::configChanged, this, [this]() {
        if (m_aiService && m_aiService->syncEnabled())
            scheduleOwnStateSync();
    });
    connect(m_aiService, &AiService::historyChanged, this, [this]() {
        if (m_aiService && m_aiService->syncEnabled())
            scheduleOwnStateSync();
    });
    connect(m_aiService, &AiService::activeChanged, this,
            &AppController::aiRequestActiveChanged);
    connect(m_aiService, &AiService::requestStarted, this,
            &AppController::aiRequestStarted);
    connect(m_aiService, &AiService::delta, this, &AppController::aiDelta);
    connect(m_aiService, &AiService::done, this, &AppController::aiDone);
    connect(m_aiService, &AiService::error, this, &AppController::aiError);
    connect(m_aiService, &AiService::cancelled, this,
            &AppController::aiCancelled);
    m_workerController = new WorkerControllerClient(m_dataDir, this);
    updateAiRelayConnection();
    connect(m_workerController, &WorkerControllerClient::connectionChanged,
            this, [this]() {
        updateAiRelayConnection();
        if (m_identityAnchor == QLatin1String("server") && m_daemonReady &&
            m_core && m_core->isDelegatedDevice()) {
            setupRemotePrimaryLink();
            pollRemotePrimaryLink();
        }
    });
    m_byoVm = new ByoVmClient(m_dataDir, this);
    connect(m_byoVm, &ByoVmClient::primaryProvisioned, this,
            [this](const QString &url, const QString &token,
                   const QString &, const QString &) {
        if (!m_workerController)
            return;
        // Persist the new primary connection (mode 0600 controller.json) so a
        // Normal-mode user never has to copy/paste raw URLs or API tokens.
        m_workerController->setConnection(url, token);
        if (m_onboardingRequired) {
            // Provisioned during first-run server-held onboarding: now link
            // this app to the newly installed server as a delegated device.
            // The server root identity stays on the VM; no local root seed.
            startServerPairing(url, token, QStringLiteral("Desktop device"));
        }
    });
    connect(m_byoVm, &ByoVmClient::workerInstalled, this,
            [this](const QVariantMap &info) {
        if (!m_workerController || !m_workerController->registerByoWorker(info)) {
            if (m_byoVm) {
                m_byoVm->reportError(
                    QStringLiteral("Worker installed, but no server node "
                                   "controller is configured. Provision/connect "
                                   "a server node first, or configure it in "
                                   "Expert → Child nodes."));
            }
        }
    });
    m_videoResolver = new VideoLinkResolver(this);
    connect(m_linkPreviewService, &LinkPreviewService::previewUpdated, this,
            &AppController::onLinkPreviewUpdated);
    connect(m_videoResolver, &VideoLinkResolver::resolved, this,
            [this](const QString &url, const QString &streamUrl,
                   const QString &mediaKind, const QString &title,
                   const QString &error) {
        if (!streamUrl.isEmpty()) {
            emit videoPlaybackRequested(url, streamUrl,
                                        title.isEmpty() ? QStringLiteral("Video") : title,
                                        mediaKind.isEmpty() ? QStringLiteral("video") : mediaKind);
            return;
        }
        openExternalUrl(url);
        emit videoPlaybackFailed(url, error, true);
    });

    connect(m_core, &CoreThread::daemonReady, this, &AppController::onDaemonReady);
    connect(m_core, &CoreThread::contactsLoaded, this, &AppController::onContactsLoaded);
    connect(m_core, &CoreThread::messageReceived, this, &AppController::onMessageReceived);
    connect(m_core, &CoreThread::peerConnected, this, &AppController::onPeerConnected);
    connect(m_core, &CoreThread::peerDisconnected, this, &AppController::onPeerDisconnected);
    connect(m_core, &CoreThread::dhtStatsUpdated, this, &AppController::onDhtStatsUpdated);
    connect(m_core, &CoreThread::errorOccurred, this, &AppController::onErrorOccurred);
    connect(m_core, &CoreThread::catalogChanged, this, &AppController::refreshFeed,
            Qt::QueuedConnection);
    connect(m_core, &CoreThread::liveChanged, this,
            [this](const QString &) { emit liveChanged(); },
            Qt::QueuedConnection);
    connect(m_core, &CoreThread::liveStateChanged, this, [this](const QString &) {
        emit liveChanged();
        refreshFeed();
    }, Qt::QueuedConnection);
    m_mediaStreamServer = new LocalMediaStreamServer(m_core, m_dataDir, this);
    connect(m_core, &CoreThread::catalogChanged, m_mediaStreamServer,
            &LocalMediaStreamServer::notifyCatalogChanged, Qt::QueuedConnection);
    connect(m_core, &CoreThread::liveChanged, m_mediaStreamServer,
            [this](const QString &) { m_mediaStreamServer->notifyCatalogChanged(); },
            Qt::QueuedConnection);

    m_feedTimer = new QTimer(this);
    m_feedTimer->setInterval(2000);
    connect(m_feedTimer, &QTimer::timeout, this, &AppController::refreshFeed);

    m_catalogTimer = new QTimer(this);
    m_catalogTimer->setInterval(1000);
    connect(m_catalogTimer, &QTimer::timeout, this, &AppController::catalogTick);

    m_liveScheduleTimer = new QTimer(this);
    m_liveScheduleTimer->setSingleShot(true);
    connect(m_liveScheduleTimer, &QTimer::timeout, this, [this]() {
        const QString id = m_liveBroadcastEventId;
        if (!id.isEmpty() && !m_liveBroadcastActive)
            beginScheduledLive(id);
    });

    loadLiveSeedSettings();
    loadAutoShare();
    loadEndorsements();
    loadContactShares();
    loadContactDirectories();
    loadPersistedState();
    loadChannelSubscriptions();
    loadChannelCache();
    loadPeerPolicy();
    loadFollowStates();
    loadLinkPreviewSettings();
    const bool hasOnboardingMarker =
        QFile::exists(m_dataDir + QStringLiteral("/onboarding.json"));
    const bool hasExistingIdentity =
        QFile::exists(m_dataDir + QStringLiteral("/identity.seed")) ||
        QFile::exists(m_dataDir + QStringLiteral("/device.seed")) ||
        QFile::exists(m_dataDir + QStringLiteral("/identity.seed.enc")) ||
        QFile::exists(m_dataDir + QStringLiteral("/device.seed.enc"));
    // Fresh installs choose the identity anchor before any local identity is
    // created. Existing installations remain device-held without interruption.
    m_onboardingRequired = !hasOnboardingMarker && !hasExistingIdentity;
    if (m_onboardingRequired) {
        m_onboardingStatus =
            QStringLiteral("Choose what your identity should be linked to");
#ifdef Q_OS_ANDROID
        if (QNativeInterface::QAndroidApplication::isActivityContext()) {
            auto context = QNativeInterface::QAndroidApplication::context();
            const bool smokeOnboarding = QJniObject::callStaticMethod<jboolean>(
                "org/peeria/app/PeeriaActivity",
                "consumeSmokeOnboarding",
                "(Landroid/app/Activity;)Z", context);
            if (smokeOnboarding) {
                QTimer::singleShot(200, this, [this]() {
                    if (m_onboardingRequired)
                        completeDeviceHeldOnboarding();
                });
            }
        }
#endif
    } else {
        startCoreAfterOnboarding();
    }
#ifdef PEERIA_FDROID
    m_versionCheckStatus = QStringLiteral("Updates are managed by F-Droid");
    emit versionCheckChanged();
#else
    if (qEnvironmentVariable("PEERIA_DISABLE_UPDATE_CHECK") != QLatin1String("1")) {
        QTimer::singleShot(m_onboardingRequired ? 4000 : 1500, this,
                           &AppController::checkForUpdates);
    }
#endif
}

AppController::~AppController()
{
#ifdef Q_OS_ANDROID
    if (g_androidController == this)
        g_androidController = nullptr;
#endif
    if (m_pairPollTimer) {
        m_pairPollTimer->stop();
        m_pairPollTimer->deleteLater();
        m_pairPollTimer = nullptr;
    }
    if (m_pairNam) {
        m_pairNam->disconnect(this);
        m_pairNam->deleteLater();
        m_pairNam = nullptr;
    }
    if (!m_pairSeed.isEmpty()) {
        sodium_memzero(m_pairSeed.data(), static_cast<size_t>(m_pairSeed.size()));
        m_pairSeed.clear();
    }
    if (m_syncDebounceTimer)
        m_syncDebounceTimer->stop();
    if (m_liveScheduleTimer)
        m_liveScheduleTimer->stop();
    stopLiveCapture();
    if (m_feedTimer)
        m_feedTimer->stop();
    if (m_catalogTimer)
        m_catalogTimer->stop();
    if (m_core)
        m_core->stopAndWait();
#ifdef Q_OS_ANDROID
    if (m_androidSeedContext) {
        QJniEnvironment env;
        env->DeleteGlobalRef(static_cast<jobject>(m_androidSeedContext));
        m_androidSeedContext = nullptr;
    }
#endif
}

QString AppController::contactQrUri() const
{
    const QString clean = m_identityPkHex.trimmed().toLower();
    if (clean.size() != 64)
        return QString();
    return QString::fromStdString(peeria::qr::makeContactUri(clean.toStdString()));
}

QString AppController::contactQrDataUrl() const
{
    return qrDataUrl(contactQrUri(), 512);
}

QString AppController::qrDataUrl(const QString &text, int size) const
{
    if (text.isEmpty())
        return QString();
    const QImage image = peeria_share::renderQr(
        text, qBound(64, size, 1024), QColor("#0D1117"), QColor("#FFFFFF"),
        4, false);
    return peeria_share::imageToDataUrl(image, "PNG");
}

QString AppController::createContactCard()
{
    const QImage card = peeria_share::renderContactCard(m_profileName,
                                                        m_identityPkHex);
    if (card.isNull()) {
        toast(QStringLiteral("Could not create contact card"));
        return QString();
    }
    QDir().mkpath(m_dataDir + QStringLiteral("/share"));
    m_contactCardPath =
        m_dataDir + QStringLiteral("/share/peeria-contact-card.png");
    if (!peeria_share::saveQrSharePng(card, m_contactCardPath)) {
        toast(QStringLiteral("Could not save contact card"));
        return QString();
    }
    QString url = QUrl::fromLocalFile(m_contactCardPath).toString();
    url += QStringLiteral("?v=") +
        QString::number(QDateTime::currentMSecsSinceEpoch());
    return url;
}

bool AppController::saveContactCardTo(const QString &targetUrl)
{
    QString target = targetUrl.trimmed();
    if (target.isEmpty())
        return false;
    if (target.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        target = QUrl(target).toLocalFile();
    if (target.isEmpty())
        return false;
    if (QFileInfo(target).suffix().isEmpty())
        target += QStringLiteral(".png");
    const QImage card = peeria_share::renderContactCard(m_profileName,
                                                        m_identityPkHex);
    if (!peeria_share::saveQrSharePng(card, target)) {
        toast(QStringLiteral("Could not save contact card"));
        return false;
    }
    m_contactCardPath = target;
    toast(QStringLiteral("Contact card saved"));
    return true;
}

void AppController::saveContactCard()
{
#ifdef Q_OS_ANDROID
    shareContactCard();
    return;
#else
    const QString target = QFileDialog::getSaveFileName(
        nullptr, QStringLiteral("Save contact card"),
        QDir::homePath() + QStringLiteral("/peeria-contact-card.png"),
        QStringLiteral("PNG image (*.png)"));
    if (target.isEmpty())
        return;
    saveContactCardTo(target);
#endif
}

void AppController::shareContactCard()
{
    QString path = m_contactCardPath;
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        const QString url = createContactCard();
        if (url.isEmpty())
            return;
        path = m_contactCardPath;
    }
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Sharing requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject pathStr = QJniObject::fromString(path);
    QJniObject titleStr =
        QJniObject::fromString(QStringLiteral("Peeria contact card"));
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "shareImage",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;)V",
        context, pathStr.object<jstring>(), titleStr.object<jstring>());
#else
    Q_UNUSED(path);
    toast(QStringLiteral("Use Save image to export the contact card"));
#endif
}

static QImage loadPostSharePreview(const QVariantMap &post,
                                   VideoPosterCache *posters)
{
    if (!post.isEmpty()) {
        const QVariantList links = post.value(QStringLiteral("links")).toList();
        for (const QVariant &v : links) {
            const QVariantMap link = v.toMap();
            QString image = link.value(QStringLiteral("imageFileUrl")).toString();
            if (image.isEmpty())
                continue;
            if (image.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
                image = QUrl(image).toLocalFile();
            if (QFileInfo(image).isFile()) {
                QImage img(image);
                if (!img.isNull())
                    return img;
            }
        }
        const QVariantList media = post.value(QStringLiteral("media")).toList();
        for (const QVariant &v : media) {
            const QVariantMap m = v.toMap();
            const QString kind = m.value(QStringLiteral("kind")).toString();
            if (!m.value(QStringLiteral("available")).toBool())
                continue;
            QString path = m.value(QStringLiteral("filePath")).toString();
            if (path.isEmpty()) {
                const QString fileUrl = m.value(QStringLiteral("fileUrl")).toString();
                if (fileUrl.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
                    path = QUrl(fileUrl).toLocalFile();
            }
            if (path.isEmpty() || !QFileInfo(path).isFile())
                continue;
            if (kind == QLatin1String("image")) {
                QImage img(path);
                if (!img.isNull())
                    return img;
            } else if (kind == QLatin1String("video") && posters) {
                // Only reuse an already-cached poster thumbnail; never start
                // asynchronous extraction just to render a share card.
                const QString posterPath = posters->posterPathForFile(path);
                if (!posterPath.isEmpty() && QFileInfo(posterPath).isFile()) {
                    QImage img(posterPath);
                    if (!img.isNull())
                        return img;
                }
            }
        }
    }
    return QImage();
}

static QImage buildPostShareCardImage(const QVariantMap &info,
                                      const QVariantMap &post,
                                      VideoPosterCache *posters)
{
    return peeria_share::renderPostCard(
        info.value(QStringLiteral("authorName")).toString(),
        info.value(QStringLiteral("authorPk")).toString(),
        info.value(QStringLiteral("text")).toString(),
        info.value(QStringLiteral("timestampText")).toString(),
        info.value(QStringLiteral("uri")).toString(),
        info.value(QStringLiteral("downloadUrl")).toString(),
        loadPostSharePreview(post, posters));
}

QVariantMap AppController::postShareInfo(const QString &postId) const
{
    const QString cleanId = lowerStr(postId.trimmed());
    QVariantMap info;
    info.insert(QStringLiteral("postId"), cleanId);
    info.insert(QStringLiteral("shareable"), false);
    info.insert(QStringLiteral("downloadUrl"),
                QString::fromLatin1(peeria::share::kPeeriaDownloadUrl));
    if (!peeria::qr::isHex(cleanId.toStdString(), 64)) {
        info.insert(QStringLiteral("reason"),
                    QStringLiteral("This post cannot be shared because its ID is invalid."));
        return info;
    }
    const QVariantMap post = postDetail(cleanId);
    if (post.isEmpty() || post.value(QStringLiteral("id")).toString().isEmpty()) {
        info.insert(QStringLiteral("reason"),
                    QStringLiteral("This post is not available locally."));
        return info;
    }
    const QString authorPk = lowerStr(post.value(QStringLiteral("authorPk")).toString());
    const QString policy = post.value(QStringLiteral("commentPolicy"),
                                      QStringLiteral("anyone")).toString();
    const bool validIds = peeria::qr::isHex(authorPk.toStdString(), 64) &&
                          peeria::qr::isHex(cleanId.toStdString(), 64);
    const bool shareable = validIds &&
        peeria::share::isPostExternallyShareable(policy.toStdString());
    const QString authorName = post.value(QStringLiteral("authorName")).toString();
    const QString text = post.value(QStringLiteral("text")).toString();
    const qint64 ts = post.value(QStringLiteral("timestamp")).toLongLong();
    const QString timestampText = ts > 0
        ? QDateTime::fromSecsSinceEpoch(ts).toString(QStringLiteral("yyyy-MM-dd HH:mm"))
        : QString();
    info.insert(QStringLiteral("authorPk"), authorPk);
    info.insert(QStringLiteral("authorName"), authorName);
    info.insert(QStringLiteral("text"), text);
    info.insert(QStringLiteral("timestamp"), ts);
    info.insert(QStringLiteral("timestampText"), timestampText);
    info.insert(QStringLiteral("commentPolicy"), policy);
    info.insert(QStringLiteral("shareable"), shareable);
    info.insert(QStringLiteral("uri"),
                QString::fromStdString(peeria::qr::makePostUri(
                    authorPk.toStdString(), cleanId.toStdString())));
    info.insert(QStringLiteral("shareText"),
                QString::fromStdString(peeria::share::buildPostShareText(
                    authorName.toStdString(), authorPk.toStdString(),
                    text.toStdString(), timestampText.toStdString(),
                    cleanId.toStdString())));
    if (!shareable) {
        info.insert(QStringLiteral("reason"),
                    QStringLiteral("Restricted-audience posts cannot be shared outside Peeria."));
    }
    return info;
}

void AppController::copyPostShareText(const QString &postId)
{
    const QVariantMap info = postShareInfo(postId);
    if (!info.value(QStringLiteral("shareable")).toBool()) {
        QString reason = info.value(QStringLiteral("reason")).toString();
        if (reason.isEmpty())
            reason = QStringLiteral("This post cannot be shared externally");
        toast(reason);
        return;
    }
    copyText(info.value(QStringLiteral("shareText")).toString());
}

bool AppController::savePostShareCardTo(const QString &postId,
                                        const QString &targetUrl)
{
    const QVariantMap info = postShareInfo(postId);
    if (!info.value(QStringLiteral("shareable")).toBool()) {
        QString reason = info.value(QStringLiteral("reason")).toString();
        if (reason.isEmpty())
            reason = QStringLiteral("This post cannot be shared externally");
        toast(reason);
        return false;
    }
    QString target = targetUrl.trimmed();
    if (target.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        target = QUrl(target).toLocalFile();
    if (target.isEmpty())
        return false;
    if (QFileInfo(target).suffix().isEmpty())
        target += QStringLiteral(".png");
    const QVariantMap post = postDetail(info.value(QStringLiteral("postId")).toString());
    const QImage card = buildPostShareCardImage(info, post, m_posters);
    if (card.isNull() || !peeria_share::saveQrSharePng(card, target)) {
        toast(QStringLiteral("Could not create post share card"));
        return false;
    }
    toast(QStringLiteral("Post card saved"));
    return true;
}

void AppController::sharePostCard(const QString &postId)
{
    const QVariantMap info = postShareInfo(postId);
    if (!info.value(QStringLiteral("shareable")).toBool()) {
        QString reason = info.value(QStringLiteral("reason")).toString();
        if (reason.isEmpty())
            reason = QStringLiteral("This post cannot be shared externally");
        toast(reason);
        return;
    }
    const QString cleanId = info.value(QStringLiteral("postId")).toString();
    const QVariantMap post = postDetail(cleanId);
    const QImage card = buildPostShareCardImage(info, post, m_posters);
    if (card.isNull()) {
        toast(QStringLiteral("Could not create post share card"));
        return;
    }
#ifdef Q_OS_ANDROID
    const QString path = m_dataDir + QStringLiteral("/share/peeria-post-") +
                         cleanId + QStringLiteral(".png");
    if (!peeria_share::saveQrSharePng(card, path)) {
        toast(QStringLiteral("Could not create post share card"));
        return;
    }
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Sharing requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject pathStr = QJniObject::fromString(path);
    QJniObject titleStr = QJniObject::fromString(QStringLiteral("Share Peeria post"));
    QJniObject textStr = QJniObject::fromString(
        info.value(QStringLiteral("shareText")).toString());
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "sharePost",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        context, pathStr.object<jstring>(), titleStr.object<jstring>(),
        textStr.object<jstring>());
#else
    const QString target = QFileDialog::getSaveFileName(
        nullptr, QStringLiteral("Save post share card"),
        QDir::homePath() + QStringLiteral("/peeria-post-card.png"),
        QStringLiteral("PNG image (*.png)"));
    if (!target.isEmpty())
        savePostShareCardTo(cleanId, target);
#endif
}

bool AppController::contactExists(const QString &pkHex) const
{
    const QString key = pkHex.trimmed().toLower();
    return m_contactNames.contains(key) ||
           (m_contacts && m_contacts->containsPk(key));
}

void AppController::scanQrCode(const QString &purpose)
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("QR scanning requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject purposeStr = QJniObject::fromString(purpose);
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "startQrScanner",
        "(Landroid/app/Activity;Ljava/lang/String;)V",
        context, purposeStr.object<jstring>());
#else
    Q_UNUSED(purpose);
    toast(QStringLiteral("QR scanning is only available in the Android app"));
#endif
}

void AppController::onAndroidQrScanned(const QString &payload,
                                      const QString &error,
                                      const QString &purpose)
{
    if (error == QLatin1String("cancelled"))
        return;
    if (!error.isEmpty()) {
        toast(error);
        return;
    }
    const peeria::qr::Payload parsed =
        peeria::qr::parsePayload(payload.toStdString());
    if (parsed.type == peeria::qr::Payload::Type::Invalid) {
        toast(QString::fromStdString(parsed.error.empty()
                                         ? "Unrecognized QR code"
                                         : parsed.error));
        return;
    }
    if (parsed.type == peeria::qr::Payload::Type::Post) {
        if (!parsed.error.empty()) {
            toast(QString::fromStdString(parsed.error));
            return;
        }
        const QString postId = QString::fromStdString(parsed.post_id);
        const QString authorPk = QString::fromStdString(parsed.identity_id);
        const QVariantMap detail = postDetail(postId);
        if (!detail.isEmpty() &&
            detail.value(QStringLiteral("authorPk")).toString().toLower() == authorPk) {
            emit postLinkOpenRequested(postId);
            return;
        }
        toast(QStringLiteral(
            "This post is not available on this device yet. Open its preview or ask the author to re-share it from Peeria."));
        return;
    }
    if (parsed.type == peeria::qr::Payload::Type::Contact) {
        if (purpose == QLatin1String("pair")) {
            toast(QStringLiteral(
                "This is a contact QR code, not a device-linking QR code. "
                "Scan it from People → Add person to add a contact."));
            return;
        }
        if (m_onboardingRequired) {
            toast(QStringLiteral("Finish setting up Peeria before adding contacts"));
            return;
        }
        const QString pk = QString::fromStdString(parsed.identity_id);
        if (pk == m_identityPkHex.trimmed().toLower()) {
            toast(QStringLiteral("This is your own contact QR code"));
            return;
        }
        if (m_contacts && m_contacts->containsPk(pk)) {
            toast(QStringLiteral("This person is already in your contacts"));
            return;
        }
        emit contactQrScanned(pk);
        return;
    }
    /* Pairing payload. */
    if (purpose == QLatin1String("contact")) {
        toast(QStringLiteral(
            "This is a device-linking QR code, not a contact QR code."));
        return;
    }
    if (!parsed.error.empty()) {
        toast(QStringLiteral("Pairing QR is invalid or expired: %1")
                  .arg(QString::fromStdString(parsed.error)));
        return;
    }
    if (!m_onboardingRequired) {
        toast(QStringLiteral(
            "Device linking from a pairing QR is only available during first-run setup"));
        return;
    }
    emit pairQrScanned(payload.trimmed());
}

void AppController::pairFromQrPayload(const QString &payload,
                                      const QString &deviceName)
{
    if (m_onboardingBusy) {
        toast(QStringLiteral("Pairing is already in progress"));
        return;
    }
    if (!m_onboardingRequired) {
        toast(QStringLiteral(
            "Device linking from a pairing QR is only available during first-run setup"));
        return;
    }
    const peeria::qr::Payload parsed =
        peeria::qr::parsePayload(payload.toStdString());
    if (parsed.type != peeria::qr::Payload::Type::Pair) {
        toast(QString::fromStdString(parsed.error.empty()
                                         ? "Not a device-linking QR code"
                                         : parsed.error));
        return;
    }
    if (!parsed.error.empty()) {
        toast(QStringLiteral("Pairing QR is invalid or expired: %1")
                  .arg(QString::fromStdString(parsed.error)));
        return;
    }
    startServerPairingWithSession(
        QString::fromStdString(parsed.server),
        QString(),
        deviceName,
        QString::fromStdString(parsed.code),
        QString::fromStdString(parsed.secret),
        QString::fromStdString(parsed.identity_id));
}

QString AppController::cleanDisplayName(const QString &pkHex, const QString &name)
{
    const QString trimmed = name.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    return pkHex.left(8);
}

QString AppController::peerDisplayName(const QString &pkHex) const
{
    const QString key = lowerStr(pkHex);
    if (key.isEmpty())
        return QString();
    const QString contact = m_contactNames.value(key).trimmed();
    if (!contact.isEmpty())
        return contact;
    const QString profile = m_peerProfileNames.value(key).trimmed();
    if (!profile.isEmpty())
        return profile;
    return key.left(8);
}

bool AppController::currentPeerIsContact() const
{
    return !m_currentPeerPk.isEmpty() && m_contactNames.contains(m_currentPeerPk);
}

void AppController::syncCurrentPeer()
{
    if (m_currentPeerPk.isEmpty()) {
        if (!m_currentPeerName.isEmpty()) {
            m_currentPeerName.clear();
            emit currentPeerChanged();
        }
        return;
    }
    const QString newName = peerDisplayName(m_currentPeerPk);
    if (newName != m_currentPeerName) {
        m_currentPeerName = newName;
        emit currentPeerChanged();
    } else {
        /* Contact-status and profile-name bindings also listen to this. */
        emit currentPeerChanged();
    }
}

void AppController::rebuildConversationList()
{
    if (!m_conversations)
        return;
    const QString self = lowerStr(m_identityPkHex);
    QHash<QString, int> lastIndex;
    QHash<QString, qint64> lastEpoch;
    QHash<QString, QString> lastPreview;
    for (int i = 0; i < m_messages.size(); ++i) {
        const StoredMessage &sm = m_messages.at(i);
        if (!checkHexBytes(sm.peerPkHex, 32, nullptr) ||
            lowerStr(sm.peerPkHex) == self)
            continue;
        const ParsedMessage parsed = parseMessageRaw(sm.text);
        const QString preview = parsed.text.isEmpty()
                                    ? QStringLiteral("[media]") : parsed.text;
        lastIndex[sm.peerPkHex] = i;
        lastEpoch[sm.peerPkHex] = sm.epoch;
        lastPreview[sm.peerPkHex] = preview;
    }

    QVector<ContactEntry> contacts;
    QSet<QString> contactSet;
    QStringList ordered = m_contactOrder;
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd();
         ++it) {
        if (!ordered.contains(it.key()))
            ordered.append(it.key());
    }
    QSet<QString> requestPeers;
    for (const QString &pk : ordered) {
        if (!m_contactNames.contains(pk) || pk == self ||
            !checkHexBytes(pk, 32, nullptr))
            continue;
        if (contactSet.contains(pk) || isPeerBlocked(pk))
            continue;
        contactSet.insert(pk);
        ContactEntry e;
        e.pk = QByteArray::fromHex(pk.toLatin1());
        e.name = m_contactNames.value(pk);
        e.autoDownload = m_contactAutoDownload.value(pk, false);
        contacts.append(e);
        if (lastEpoch.contains(pk) && !isDirectMessageAllowed(pk)) {
            const qint64 declined = m_declinedRequests.value(pk, 0);
            if (declined < lastEpoch.value(pk))
                requestPeers.insert(pk);
        }
    }

    QStringList extraPks;
    for (auto it = lastIndex.constBegin(); it != lastIndex.constEnd(); ++it) {
        if (contactSet.contains(it.key()) || isPeerBlocked(it.key()))
            continue;
        const qint64 latest = lastEpoch.value(it.key(), 0);
        if (!isDirectMessageAllowed(it.key())) {
            const qint64 declined = m_declinedRequests.value(it.key(), 0);
            if (declined >= latest)
                continue; /* declined request is hidden, not blocked */
            requestPeers.insert(it.key());
        }
        extraPks.append(it.key());
    }
    std::sort(extraPks.begin(), extraPks.end(), [&](const QString &a, const QString &b) {
        if (lastEpoch.value(a) != lastEpoch.value(b))
            return lastEpoch.value(a) > lastEpoch.value(b);
        return a < b;
    });
    QVector<ContactEntry> extras;
    for (const QString &pk : extraPks) {
        ContactEntry e;
        e.pk = QByteArray::fromHex(pk.toLatin1());
        e.name = m_peerProfileNames.value(pk).trimmed();
        e.autoDownload = false;
        extras.append(e);
    }

    m_conversations->setConversations(contacts, extras);
    m_conversations->setRequestPeers(requestPeers);
    for (auto it = lastPreview.constBegin(); it != lastPreview.constEnd(); ++it)
        m_conversations->setLastMessage(it.key(), it.value());
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it) {
        m_conversations->setUnread(it.key(), it.value());
        if (m_contacts)
            m_contacts->setUnread(it.key(), it.value());
    }
    emit currentPeerChanged();
}

void AppController::onDaemonReady()
{
    m_identityPkHex = QString::fromLatin1(m_core->identityPkHex());
    m_devicePkHex = QString::fromLatin1(m_core->devicePkHex());
    m_delegatedDevice = m_core->isDelegatedDevice();
    m_deviceCertDaysLeft = m_core->deviceCertDaysLeft();
    m_deviceCertSerial = m_core->deviceCertSerial();
    m_profileName = m_core->profileName();
    m_daemonReady = true;
    {
        QFile df(m_dataDir + QStringLiteral("/devices.json"));
        if (df.open(QIODevice::ReadOnly)) {
            OwnDeviceDirectoryState dir;
            QString derr;
            const QByteArray raw = df.readAll();
            if (OwnDeviceSyncCodec::verifyDeviceDirectory(
                    raw, m_identityPkHex, dir, derr))
                m_ownDirectory = dir;
        }
        if (m_ownDirectory.valid)
            scheduleOwnStateSync();
    }
    emit identityPkHexChanged();
    emit profileNameChanged();
    emit daemonReadyChanged();
    refreshEndorsementSummary();

    m_core->postAction([this](p2pp_daemon_t *d) {
        int en = 0, rec = 0;
        char folder[1024] = {0};
        const bool hadCoreConfig =
            p2pp_daemon_get_auto_share(d, &en, folder, sizeof(folder), &rec) == 0 && en != 0;
        const QString f = QString::fromUtf8(folder);
        /* Retire the core's legacy torrent auto-share; desktop publishes
           catalog collections/feed posts instead. */
        p2pp_daemon_set_auto_share(d, 0, "", 0);
        if (hadCoreConfig && !m_autoShareConfigLoaded) {
            QMetaObject::invokeMethod(this, [this, en, f, rec]() {
                m_autoShareEnabled = en != 0;
                m_autoShareFolder = f;
                m_autoShareRecursive = rec != 0;
                m_autoShareConfigLoaded = true;
                saveAutoShare();
                emit autoShareChanged();
            }, Qt::QueuedConnection);
        }
    });

    if (m_feedTimer)
        m_feedTimer->start();
    if (m_catalogTimer)
        m_catalogTimer->start();
    setupRemotePrimaryLink();
    if (m_core && m_core->isCatalogReady()) {
        QVector<QPair<std::string, uint64_t>> raws;
        const uint64_t nowU = static_cast<uint64_t>(std::time(nullptr));
        for (auto it = m_followStates.constBegin(); it != m_followStates.constEnd(); ++it) {
            if (!it.value().raw.isEmpty())
                raws.append({it.value().raw.toStdString(), nowU});
        }
        if (!raws.isEmpty()) {
            m_core->postCatalogAction([raws](p2pp_daemon_t *,
                                             cat::CatalogClient &catalog) {
                for (const auto &item : raws) {
                    bool changed = false;
                    std::string err;
                    catalog.store().applyFollowRecordEnvelope(item.first, item.second,
                                                              changed, nullptr, err);
                }
            });
        }
    }
    refreshFeed();
    refreshRetentionSettings();
    if (!m_channelSubscriptions.isEmpty())
        refreshChannels();
}

void AppController::catalogTick()
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction([this](p2pp_daemon_t *, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        bool changed = false;
        std::string err;
        if (catalog.identityReady()) {
            cat::FeedHead before;
            cat::FeedHead after;
            const bool had_before =
                catalog.store().head(catalog.identity().identity_pk, before, err);
            if (catalog.flushPending(now, err) && had_before &&
                catalog.store().head(catalog.identity().identity_pk, after, err) &&
                after.head_seq != before.head_seq)
                changed = true;
        }
        catalog.runMaintenance(now);
        if (changed) {
            QMetaObject::invokeMethod(this, [this]() { refreshFeed(); },
                                      Qt::QueuedConnection);
        }
    });
    scanAutoShareFolder();
}

void AppController::onContactsLoaded(const QVector<ContactEntry> &list)
{
    m_contactNames.clear();
    m_contactAutoDownload.clear();
    m_contactOrder.clear();
    for (const ContactEntry &c : list) {
        const QString pk = QString::fromLatin1(c.pk.toHex());
        m_contactNames.insert(pk, c.name);
        m_contactAutoDownload.insert(pk, c.autoDownload);
        m_contactOrder.append(pk);
    }

    m_contacts->setContacts(list);
    rebuildConversationList();
    for (int i = m_messages.size() - 1; i >= 0; --i) {
        const StoredMessage &sm = m_messages.at(i);
        if (!m_contactNames.contains(sm.peerPkHex))
            continue;
        bool seen = false;
        for (int j = i + 1; j < m_messages.size(); ++j)
            if (m_messages.at(j).peerPkHex == sm.peerPkHex)
                seen = true;
        if (seen)
            continue;
        const ParsedMessage parsed = parseMessageRaw(sm.text);
        m_contacts->setLastMessage(
            sm.peerPkHex, parsed.text.isEmpty() ? QStringLiteral("[media]")
                                                : parsed.text);
    }
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it) {
        m_contacts->setUnread(it.key(), it.value());
        m_conversations->setUnread(it.key(), it.value());
    }
    refreshEndorsementSummary();
    syncCurrentPeer();
    refreshFeed();
    if (m_daemonReady && m_core && m_core->isCatalogReady()) {
        const QString self = lowerStr(m_identityPkHex);
        if (checkHexBytes(self, 32, nullptr)) {
            QStringList missingFollows;
            for (const ContactEntry &c : list) {
                const QString pk = QString::fromLatin1(c.pk.toHex());
                if (!checkHexBytes(pk, 32, nullptr) || pk == self)
                    continue;
                const auto it = m_followStates.constFind(followStateKey(self, pk));
                if (it == m_followStates.constEnd() ||
                    it.value().action != QLatin1String("follow"))
                    missingFollows.append(pk);
            }
            for (const QString &pk : missingFollows)
                sendOwnFollowRecord(pk, QStringLiteral("follow"));
        }
    }
}

void AppController::onMessageReceived(const QByteArray &senderPk, const QString &msg)
{
    Q_UNUSED(senderPk);
    const QString transportPeer = QString::fromLatin1(senderPk.toHex());
    QString peer = transportPeer;
    QString body = msg;
    QString kind, author;
    QByteArray payloadBytes;
    const int env = unwrapSignedEnvelopeBytes(msg, kind, author, payloadBytes);
    if (env < 0)
        return;
    if (env == 1) {
        if (author.size() != 64)
            return;
        if (!transportPeer.isEmpty() && author != transportPeer)
            return;
        peer = author;
        if (kind == QLatin1String("directory")) {
            handleDirectoryEnvelope(author, payloadBytes);
            return;
        }
        if (kind == QLatin1String("sync")) {
            handleSyncEnvelope(author, payloadBytes);
            return;
        }
        if (kind == QLatin1String("own_share")) {
            handleOwnShareEnvelope(author, payloadBytes);
            return;
        }
        const QString payload = QString::fromUtf8(payloadBytes);
        if (kind == QLatin1String("event"))
            return;
        if (kind == QLatin1String("endorsement")) {
            applyEndorsementToken(payload, QString());
            scheduleOwnStateSync();
            return;
        }
        if (kind == QLatin1String("withdrawal")) {
            applyEndorsementToken(QString(), payload);
            scheduleOwnStateSync();
            return;
        }
        if (kind == QLatin1String("contact_share")) {
            handleContactShareEnvelope(author, payloadBytes);
            return;
        }
        if (kind == QLatin1String("peeria-follow-v1") ||
            kind == QLatin1String("peeria-unfollow-v1")) {
            handleIncomingFollowEnvelope(msg.trimmed(), payloadBytes);
            return;
        }
        if (kind == QLatin1String("profile")) {
            QJsonParseError perr;
            const QJsonDocument pdoc = QJsonDocument::fromJson(payload.toUtf8(), &perr);
            if (perr.error == QJsonParseError::NoError && pdoc.isObject() &&
                pdoc.object().value(QStringLiteral("peeria_profile")).toInt(0) == 1) {
                const QString name = pdoc.object().value(QStringLiteral("name")).toString().trimmed();
                const QString self = lowerStr(m_identityPkHex);
                if (!name.isEmpty() && author == self) {
                    m_profileName = name;
                    emit profileNameChanged();
                    m_core->postAction([name](p2pp_daemon_t *d) {
                        p2pp_daemon_set_profile_name(d, name.toUtf8().constData());
                    });
                    toast(QStringLiteral("Profile updated by linked device"));
                }
            }
            return;
        }
        if (kind != QLatin1String("message"))
            return;
        body = payload;
    }
    if (body.startsWith(QStringLiteral("peeria-endorsement-v1."))) {
        applyEndorsementToken(body, QString());
        return;
    }
    if (body.startsWith(QStringLiteral("peeria-endorsement-withdrawal-v1."))) {
        applyEndorsementToken(QString(), body);
        return;
    }
    if (isPeerBlocked(peer))
        return;
    const bool directAllowed = isDirectMessageAllowed(peer);
    StoredMessage sm;
    sm.peerPkHex = peer;
    sm.text = body;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.outgoing = false;
    sm.epoch = static_cast<qint64>(QDateTime::currentSecsSinceEpoch());
    m_messages.append(sm);
    trimStoredMessages(m_messages);
    savePersistedMessages();
    scheduleOwnStateSync();

    const ParsedMessage parsed = parseMessageRaw(body);
    const QString preview = parsed.text.isEmpty() ? QStringLiteral("[media]") : parsed.text;
    rebuildConversationList();
    m_contacts->setLastMessage(peer, preview);
    m_conversations->setLastMessage(peer, preview);
    if (directAllowed) {
        const QString notifyName = peerDisplayName(peer);
        emit notificationRequested(notifyName, preview.left(180));
    }
    if (m_currentPeerPk == peer) {
        rebuildConversation();
    } else {
        /* Incoming messages from non-contacts are real message requests:
           surface them in Messages and count unread until opened. */
        const int unread = m_unread.value(peer, 0) + 1;
        m_unread.insert(peer, unread);
        m_contacts->setUnread(peer, unread);
        m_conversations->setUnread(peer, unread);
        updateUnreadTotal();
    }
    refreshFeed();
}

void AppController::onPeerConnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    ++m_peerCount;
    if (m_ownDirectory.valid)
        scheduleOwnStateSync();
    emit networkStatsChanged();
}

void AppController::onPeerDisconnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    if (m_peerCount > 0)
        --m_peerCount;
    if (m_peerCount == 0)
        m_lastSentSyncDigest.clear();
    emit networkStatsChanged();
}

void AppController::onDhtStatsUpdated(int good, int dubious, int cached, int incoming)
{
    Q_UNUSED(dubious);
    Q_UNUSED(cached);
    Q_UNUSED(incoming);
    if (m_dhtGood != good) {
        m_dhtGood = good;
        emit networkStatsChanged();
    }
}

void AppController::onErrorOccurred(const QString &error)
{
    toast(QStringLiteral("Error: %1").arg(error));
}

void AppController::updateUnreadTotal()
{
    int total = 0;
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it)
        total += it.value();
    if (total != m_unreadTotal) {
        m_unreadTotal = total;
        emit unreadTotalChanged();
    }
}

void AppController::loadPersistedState()
{
    m_messages.clear();
    m_readState.clear();
    m_removedContacts.clear();
    QFile mf(m_dataDir + QStringLiteral("/messages.json"));
    if (mf.open(QIODevice::ReadOnly) && mf.size() <= kMaxMessagesFileBytes) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(mf.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            const QJsonArray arr = doc.array();
            const int start = arr.size() > kMaxStoredMessages
                                  ? arr.size() - kMaxStoredMessages
                                  : 0;
            for (int i = start; i < arr.size(); ++i) {
                if (!arr.at(i).isObject())
                    continue;
                const QJsonObject o = arr.at(i).toObject();
                const QString peer =
                    lowerStr(o.value(QStringLiteral("peer")).toString());
                if (!checkHexBytes(peer, 32, nullptr))
                    continue;
                StoredMessage sm;
                sm.peerPkHex = peer;
                sm.text = o.value(QStringLiteral("text")).toString();
                sm.outgoing = o.value(QStringLiteral("outgoing")).toBool(false);
                sm.status = o.value(QStringLiteral("status")).toString();
                sm.epoch = static_cast<qint64>(
                    o.value(QStringLiteral("ts")).toDouble(0));
                sm.timestamp = o.value(QStringLiteral("timestamp")).toString();
                if (sm.timestamp.isEmpty() && sm.epoch > 0)
                    sm.timestamp = QDateTime::fromSecsSinceEpoch(sm.epoch)
                                       .toString(QStringLiteral("hh:mm"));
                m_messages.append(sm);
            }
        }
    }
    QFile rf(m_dataDir + QStringLiteral("/read_state.json"));
    if (rf.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(rf.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                const QString pk = lowerStr(it.key());
                if (!checkHexBytes(pk, 32, nullptr))
                    continue;
                const quint64 ts = static_cast<quint64>(it.value().toDouble(0));
                if (ts > 0)
                    m_readState.insert(pk, ts);
            }
        }
    }
    QFile rf2(m_dataDir + QStringLiteral("/removed_contacts.json"));
    if (rf2.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(rf2.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                const QString pk = lowerStr(v.toString());
                if (checkHexBytes(pk, 32, nullptr))
                    m_removedContacts.insert(pk);
            }
        }
    }
}

void AppController::savePersistedMessages() const
{
    QDir().mkpath(m_dataDir);
    QJsonArray arr;
    const int start =
        m_messages.size() > kMaxStoredMessages
            ? m_messages.size() - kMaxStoredMessages
            : 0;
    for (int i = start; i < m_messages.size(); ++i) {
        const StoredMessage &sm = m_messages.at(i);
        QJsonObject o;
        o.insert(QStringLiteral("peer"), sm.peerPkHex);
        o.insert(QStringLiteral("text"), sm.text);
        o.insert(QStringLiteral("ts"), static_cast<qint64>(sm.epoch));
        o.insert(QStringLiteral("outgoing"), sm.outgoing);
        o.insert(QStringLiteral("status"), sm.status);
        o.insert(QStringLiteral("timestamp"), sm.timestamp);
        arr.append(o);
    }
    QFile f(m_dataDir + QStringLiteral("/messages.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::saveReadState() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject obj;
    for (auto it = m_readState.constBegin(); it != m_readState.constEnd(); ++it)
        obj.insert(it.key(), static_cast<qint64>(it.value()));
    QFile f(m_dataDir + QStringLiteral("/read_state.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::saveRemovedContacts() const
{
    QDir().mkpath(m_dataDir);
    QStringList list = m_removedContacts.values();
    list.sort();
    QJsonArray arr;
    for (const QString &pk : list)
        arr.append(pk);
    QFile f(m_dataDir + QStringLiteral("/removed_contacts.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::handleOwnShareEnvelope(const QString &author,
                                           const QByteArray &payload)
{
    // Primary delivers a root-signed recovery share sealed to this device's
    // certificate key. Full cryptographic validation happens in promote-device
    // (offline); here we accept only a share addressed to this same
    // identity/device and extending our chain, then store ciphertext mode-0600.
    const QString self = lowerStr(m_identityPkHex);
    const QString ownDevice = lowerStr(m_devicePkHex);
    if (!m_delegatedDevice || lowerStr(author) != self || ownDevice.isEmpty())
        return;
    QJsonParseError serr;
    const QJsonDocument sdoc = QJsonDocument::fromJson(payload, &serr);
    if (serr.error != QJsonParseError::NoError || !sdoc.isObject())
        return;
    const QJsonObject sobj = sdoc.object();
    if (sobj.value(QStringLiteral("format")).toString() !=
            QLatin1String("peeria-own-device-share-v1") ||
        lowerStr(sobj.value(QStringLiteral("identity_id")).toString()) != self ||
        lowerStr(sobj.value(QStringLiteral("recipient_device_pk")).toString()) !=
            ownDevice ||
        sobj.value(QStringLiteral("recovery_ciphertext")).toString().isEmpty())
        return;
    const int rootSeq = sobj.value(QStringLiteral("root_seq")).toInt(-1);
    QFile existing(m_dataDir + QStringLiteral("/own_recovery_share.json"));
    if (existing.open(QIODevice::ReadOnly)) {
        const QJsonDocument edoc = QJsonDocument::fromJson(existing.readAll());
        if (edoc.isObject() &&
            edoc.object().value(QStringLiteral("root_seq")).toInt(0) > rootSeq)
            return;
    }
    QDir().mkpath(m_dataDir);
    QFile out(m_dataDir + QStringLiteral("/own_recovery_share.json"));
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    out.write(QJsonDocument(sobj).toJson(QJsonDocument::Indented));
    out.close();
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::handleDirectoryEnvelope(const QString &author,
                                            const QByteArray &payload)
{
    const QString self = lowerStr(m_identityPkHex);
    if (self.isEmpty() || lowerStr(author) != self)
        return;
    OwnDeviceDirectoryState dir;
    QString error;
    if (!OwnDeviceSyncCodec::verifyDeviceDirectory(payload, self, dir, error))
        return;
    if (m_ownDirectory.valid) {
        if (dir.revision < m_ownDirectory.revision)
            return;
        if (dir.revision == m_ownDirectory.revision) {
            if (dir.rawJson == m_ownDirectory.rawJson)
                return;
            return;
        }
    }
    m_ownDirectory = dir;
    QDir().mkpath(m_dataDir);
    QFile f(m_dataDir + QStringLiteral("/devices.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(dir.rawJson);
        if (!dir.rawJson.endsWith('\n'))
            f.write("\n");
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    m_lastSentSyncDigest.clear();
    scheduleOwnStateSync();
}

void AppController::handleSyncEnvelope(const QString &author,
                                       const QByteArray &payload)
{
    if (!m_core || !m_daemonReady || payload.isEmpty())
        return;
    const QString self = lowerStr(m_identityPkHex);
    if (self.isEmpty() || lowerStr(author) != self)
        return;
    QByteArray plain;
    if (!m_core->openDeviceSealed(payload, plain))
        return;
    QByteArray full;
    bool complete = false;
    QString error;
    if (!OwnDeviceSyncCodec::acceptSealedChunk(plain, m_syncChunks, full,
                                               complete, error))
        return;
    if (complete && !full.isEmpty())
        applyOwnSyncState(full);
}

void AppController::applyOwnSyncState(const QByteArray &json)
{
    if (m_applyingSyncState)
        return;
    OwnDeviceSyncState state;
    QString error;
    if (!OwnDeviceSyncCodec::parseState(json, state, error))
        return;
    m_applyingSyncState = true;
    const QString self = lowerStr(m_identityPkHex);

    if (!state.profileName.isEmpty() && state.profileName != m_profileName) {
        m_profileName = state.profileName;
        emit profileNameChanged();
        m_core->postAction([name = state.profileName](p2pp_daemon_t *d) {
            p2pp_daemon_set_profile_name(d, name.toUtf8().constData());
        });
    }

    bool contactsChanged = false;
    for (const QJsonValue &cv : state.contacts) {
        const QJsonObject c = cv.toObject();
        const QString pk = lowerStr(c.value(QStringLiteral("pk")).toString());
        if (!checkHexBytes(pk, 32, nullptr) || pk == self)
            continue;
        const QString name = c.value(QStringLiteral("name")).toString().trimmed();
        const bool autoDl = c.value(QStringLiteral("auto_download")).toBool(false);
        m_contactAutoDownload.insert(pk, autoDl);
        const QByteArray pkBytes = QByteArray::fromHex(pk.toLatin1());
        m_core->postAction([pkBytes, name, autoDl](p2pp_daemon_t *d) {
            p2pp_daemon_add_contact(
                d, reinterpret_cast<const uint8_t *>(pkBytes.constData()),
                name.toUtf8().constData());
            p2pp_daemon_set_contact_auto_download(
                d, reinterpret_cast<const uint8_t *>(pkBytes.constData()),
                autoDl ? 1 : 0);
        });
        contactsChanged = true;
    }
    for (const QString &rawPk : state.removedContacts) {
        const QString pk = lowerStr(rawPk);
        if (!checkHexBytes(pk, 32, nullptr) || pk == self)
            continue;
        const QByteArray pkBytes = QByteArray::fromHex(pk.toLatin1());
        m_core->postAction([pkBytes](p2pp_daemon_t *d) {
            p2pp_daemon_remove_contact(
                d, reinterpret_cast<const uint8_t *>(pkBytes.constData()));
        });
        m_contactNames.remove(pk);
        m_contactAutoDownload.remove(pk);
        m_contactOrder.removeAll(pk);
        m_unread.remove(pk);
        if (m_removedContacts.insert(pk) != m_removedContacts.end())
            saveRemovedContacts();
        contactsChanged = true;
    }
    if (contactsChanged) {
        rebuildConversationList();
        refreshEndorsementSummary();
        syncCurrentPeer();
        m_core->refreshContacts();
    }

    bool readChanged = false;
    for (auto it = state.readState.constBegin(); it != state.readState.constEnd();
         ++it) {
        if (it.value() > m_readState.value(it.key(), 0)) {
            m_readState.insert(it.key(), it.value());
            readChanged = true;
        }
    }
    if (readChanged)
        saveReadState();

    bool messagesAdded = false;
    QSet<QString> touchedPeers;
    for (const QJsonValue &mv : state.messages) {
        const QJsonObject m = mv.toObject();
        const QString peer = lowerStr(m.value(QStringLiteral("peer")).toString());
        if (!checkHexBytes(peer, 32, nullptr))
            continue;
        const QString text = m.value(QStringLiteral("text")).toString();
        if (text.isEmpty())
            continue;
        const qint64 ts = static_cast<qint64>(
            m.value(QStringLiteral("ts")).toDouble(0));
        const bool outgoing = m.value(QStringLiteral("outgoing")).toBool(false);
        bool duplicate = false;
        for (const StoredMessage &existing : m_messages) {
            if (existing.peerPkHex != peer || existing.text != text ||
                existing.outgoing != outgoing)
                continue;
            if (ts > 0 && existing.epoch > 0) {
                const qint64 diff = existing.epoch > ts ? existing.epoch - ts
                                                        : ts - existing.epoch;
                if (diff <= 5) {
                    duplicate = true;
                    break;
                }
            } else if (ts == existing.epoch) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;
        StoredMessage sm;
        sm.peerPkHex = peer;
        sm.text = text;
        sm.outgoing = outgoing;
        sm.epoch = ts > 0 ? ts : static_cast<qint64>(
            QDateTime::currentSecsSinceEpoch());
        sm.timestamp = QDateTime::fromSecsSinceEpoch(sm.epoch)
                           .toString(QStringLiteral("hh:mm"));
        sm.status = outgoing ? QStringLiteral("sent") : QString();
        m_messages.append(sm);
        trimStoredMessages(m_messages);
        messagesAdded = true;
        touchedPeers.insert(peer);
        if (!outgoing && sm.epoch >
                static_cast<qint64>(m_readState.value(peer, 0)) &&
            peer != m_currentPeerPk) {
            const int unread = m_unread.value(peer, 0) + 1;
            m_unread.insert(peer, unread);
        }
    }
    if (messagesAdded)
        rebuildConversationList();
    for (const QString &peer : touchedPeers) {
        for (int i = m_messages.size() - 1; i >= 0; --i) {
            if (m_messages.at(i).peerPkHex != peer)
                continue;
            const ParsedMessage parsed = parseMessageRaw(m_messages.at(i).text);
            const QString preview = parsed.text.isEmpty()
                                        ? QStringLiteral("[media]") : parsed.text;
            m_contacts->setLastMessage(peer, preview);
            m_conversations->setLastMessage(peer, preview);
            break;
        }
    }
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it) {
        m_contacts->setUnread(it.key(), it.value());
        m_conversations->setUnread(it.key(), it.value());
    }
    for (const QJsonValue &ev : state.endorsements) {
        const QJsonObject e = ev.toObject();
        const QString token = e.value(QStringLiteral("token")).toString();
        const QString withdrawal =
            e.value(QStringLiteral("withdrawal_token")).toString();
        if (!token.isEmpty() || !withdrawal.isEmpty())
            applyEndorsementToken(token, withdrawal);
    }
    if (!state.retention.isEmpty() && m_core && m_core->isCatalogReady()) {
        const std::string raw =
            QJsonDocument(state.retention).toJson(QJsonDocument::Compact).toStdString();
        m_core->postCatalogAction([this, raw](p2pp_daemon_t *,
                                              cat::CatalogClient &catalog) {
            bool changed = false;
            std::string err;
            if (catalog.applyRetentionSettingsSyncJson(raw, changed, err) && changed) {
                const std::string json = catalog.retentionSettingsJson();
                QMetaObject::invokeMethod(this, [this, json]() {
                    m_retentionSettingsJson =
                        QString::fromStdString(json).trimmed();
                    QJsonParseError rerr;
                    const QJsonDocument rdoc = QJsonDocument::fromJson(
                        m_retentionSettingsJson.toUtf8(), &rerr);
                    const bool hasConflicts =
                        rerr.error == QJsonParseError::NoError &&
                        !rdoc.object().value(QStringLiteral("conflicts"))
                             .toArray().isEmpty();
                    m_retentionStatus = hasConflicts
                        ? QStringLiteral("Retention settings synced from linked device — override conflicts detected")
                        : QStringLiteral("Retention policy synced from linked device");
                    emit retentionSettingsChanged();
                    scheduleOwnStateSync();
                }, Qt::QueuedConnection);
            }
        });
    }
    if (state.hasRetentionInventory && !state.retentionInventory.isEmpty() &&
        m_core && m_core->isCatalogReady()) {
        const std::string raw =
            QJsonDocument(state.retentionInventory).toJson(QJsonDocument::Compact).toStdString();
        const std::string from = lowerStr(state.fromDevice).toStdString();
        m_core->postCatalogAction([this, raw, from](p2pp_daemon_t *,
                                                    cat::CatalogClient &catalog) {
            bool changed = false;
            std::string err;
            if (catalog.applyRetentionInventorySyncJson(from, raw, changed, err) &&
                changed) {
                const std::string invSync = catalog.retentionInventorySyncJson();
                const std::string invAgg = catalog.retentionInventoryJson();
                QMetaObject::invokeMethod(this, [this, invSync, invAgg]() {
                    m_retentionInventorySyncJson =
                        QString::fromStdString(invSync).trimmed();
                    m_retentionInventoryJson =
                        QString::fromStdString(invAgg).trimmed();
                    emit retentionSettingsChanged();
                }, Qt::QueuedConnection);
            }
        });
    }
    if (state.hasPeerPolicy)
        applyPeerPolicySync(state.peerPolicy);
    if (state.hasChannels) {
        QVariantList updatedSubs;
        for (const QJsonValue &v : state.channels) {
            if (!v.isObject())
                continue;
            const QJsonObject o = v.toObject();
            const std::string canon = peeria::hashtags::canonicalize(
                o.value(QStringLiteral("tag")).toString().toStdString());
            if (!peeria::hashtags::isValidCanonical(canon))
                continue;
            QVariantMap m;
            m.insert(QStringLiteral("tag"), QString::fromStdString(canon));
            m.insert(QStringLiteral("includeInMainFeed"),
                     o.value(QStringLiteral("include_in_main_feed")).toBool(false));
            m.insert(QStringLiteral("muted"),
                     o.value(QStringLiteral("muted")).toBool(false));
            qint64 existingSeen = 0;
            qint64 existingAdded = 0;
            qint64 existingSync = 0;
            bool existingPush = false;
            QVariantMap existingSources;
            for (const QVariant &ov : m_channelSubscriptions) {
                const QVariantMap om = ov.toMap();
                if (om.value(QStringLiteral("tag")).toString() ==
                    m.value(QStringLiteral("tag")).toString()) {
                    existingSeen = om.value(QStringLiteral("lastSeen")).toLongLong();
                    existingAdded = om.value(QStringLiteral("addedAt")).toLongLong();
                    existingSync = om.value(QStringLiteral("lastSyncAt")).toLongLong();
                    existingPush = om.value(QStringLiteral("push")).toBool();
                    existingSources = om.value(QStringLiteral("sources")).toMap();
                    break;
                }
            }
            m.insert(QStringLiteral("push"),
                     o.contains(QStringLiteral("push"))
                         ? o.value(QStringLiteral("push")).toBool(false)
                         : existingPush);
            m.insert(QStringLiteral("addedAt"),
                     o.contains(QStringLiteral("added_at"))
                         ? static_cast<qint64>(o.value(QStringLiteral("added_at")).toDouble(0))
                         : existingAdded);
            m.insert(QStringLiteral("lastSeen"),
                     o.contains(QStringLiteral("last_seen"))
                         ? static_cast<qint64>(o.value(QStringLiteral("last_seen")).toDouble(0))
                         : existingSeen);
            m.insert(QStringLiteral("cacheLimit"),
                     qBound(10, o.value(QStringLiteral("cache_limit")).toInt(m_channelCacheLimit), 2000));
            m.insert(QStringLiteral("lastSyncAt"),
                     o.contains(QStringLiteral("last_sync_at"))
                         ? static_cast<qint64>(o.value(QStringLiteral("last_sync_at")).toDouble(0))
                         : existingSync);
            m.insert(QStringLiteral("sources"),
                     o.contains(QStringLiteral("sources"))
                         ? o.value(QStringLiteral("sources")).toObject().toVariantMap()
                         : existingSources);
            updatedSubs.append(m);
        }
        if (updatedSubs != m_channelSubscriptions) {
            m_channelSubscriptions = updatedSubs;
            saveChannelSubscriptions();
            emit channelSubscriptionsChanged();
        }
    }
    if (state.hasChannelBlocks) {
        QStringList rawBlocks;
        for (const QJsonValue &v : state.channelBlocks) {
            if (v.isString() && !v.toString().isEmpty())
                rawBlocks.append(v.toString());
        }
        if (!rawBlocks.isEmpty() && m_core && m_core->isCatalogReady()) {
            m_core->postCatalogAction([this, rawBlocks](
                                          p2pp_daemon_t *,
                                          cat::CatalogClient &catalog) {
                const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
                bool changed = false;
                for (const QString &raw : rawBlocks) {
                    std::string err;
                    (void)catalog.store().applyChannelBlockEnvelope(
                        raw.toStdString(), now, changed, nullptr, err);
                }
                QMetaObject::invokeMethod(this, [this]() {
                    refreshFeed();
                    refreshChannels();
                }, Qt::QueuedConnection);
            });
        }
    }
    if (state.hasFollowRecords) {
        bool followChanged = false;
        for (const QJsonValue &v : state.followRecords) {
            if (!v.isObject())
                continue;
            const QJsonObject o = v.toObject();
            const QString follower = lowerStr(o.value(QStringLiteral("follower")).toString());
            const QString followee = lowerStr(o.value(QStringLiteral("followee")).toString());
            const QString action = o.value(QStringLiteral("action")).toString();
            const qint64 seq = static_cast<qint64>(o.value(QStringLiteral("seq")).toDouble(0));
            const QString raw = o.value(QStringLiteral("raw")).toString();
            if (!checkHexBytes(follower, 32, nullptr) ||
                !checkHexBytes(followee, 32, nullptr) || raw.isEmpty() || seq <= 0)
                continue;
            const QString key = followStateKey(follower, followee);
            if (m_followStates.contains(key) && m_followStates.value(key).seq > seq)
                continue;
            if (m_followStates.contains(key) &&
                m_followStates.value(key).seq == seq &&
                m_followStates.value(key).raw == raw)
                continue;
            m_followStates.insert(key, FollowState{action, seq, raw});
            followChanged = true;
            if (m_core && m_core->isCatalogReady()) {
                const std::string rawStd = raw.toStdString();
                const uint64_t nowU = static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch());
                m_core->postCatalogAction([rawStd, nowU](p2pp_daemon_t *,
                                                          cat::CatalogClient &catalog) {
                    bool changed = false;
                    std::string err;
                    catalog.store().applyFollowRecordEnvelope(rawStd, nowU, changed,
                                                              nullptr, err);
                });
            }
        }
        if (followChanged) {
            saveFollowStates();
            emit peerPolicyChanged();
            rebuildConversationList();
        }
    }
    if (messagesAdded) {
        savePersistedMessages();
        if (m_currentPeerPk.isEmpty() || touchedPeers.contains(m_currentPeerPk))
            rebuildConversation();
    }
    if (state.hasAiSync && m_aiService && m_aiService->syncEnabled()) {
        bool aiChanged = false;
        QString aiError;
        const QByteArray aiRaw =
            QJsonDocument(state.aiSync).toJson(QJsonDocument::Compact);
        if (m_aiService->applySyncStateJson(aiRaw, aiChanged, aiError)) {
            if (aiChanged)
                scheduleOwnStateSync();
        }
    }
    updateUnreadTotal();
    m_applyingSyncState = false;
    if (messagesAdded)
        refreshFeed();
}

void AppController::scheduleOwnStateSync()
{
    if (!m_daemonReady || !m_core || !m_delegatedDevice)
        return;
    if (!m_syncDebounceTimer) {
        m_syncDebounceTimer = new QTimer(this);
        m_syncDebounceTimer->setSingleShot(true);
        m_syncDebounceTimer->setInterval(350);
        connect(m_syncDebounceTimer, &QTimer::timeout, this,
                &AppController::sendOwnStateSyncNow);
    }
    m_syncDebounceTimer->start();
}

void AppController::sendOwnStateSyncNow()
{
    if (!m_daemonReady || !m_core || !m_delegatedDevice ||
        !m_ownDirectory.valid || m_peerCount <= 0)
        return;
    QVector<QByteArray> encPks;
    const QString ownDevice = lowerStr(m_devicePkHex);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    for (const OwnDeviceDirectoryEntry &e : m_ownDirectory.devices) {
        if (e.revoked || e.devicePk == ownDevice || e.encPk.size() != 32)
            continue;
        if (e.expiresAt > 0 && static_cast<qint64>(e.expiresAt) < now)
            continue;
        encPks.append(e.encPk);
    }
    if (encPks.isEmpty())
        return;

    OwnDeviceSyncState state;
    state.fromDevice = lowerStr(m_devicePkHex);
    // The primary/root device owns the profile name; delegated devices only
    // apply it. Build state from the desktop's current local view.
    const QString self = lowerStr(m_identityPkHex);
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd();
         ++it) {
        const QString pk = lowerStr(it.key());
        if (!checkHexBytes(pk, 32, nullptr) || pk == self)
            continue;
        QJsonObject c;
        c.insert(QStringLiteral("pk"), pk);
        c.insert(QStringLiteral("name"), it.value());
        c.insert(QStringLiteral("auto_download"),
                 m_contactAutoDownload.value(pk, false));
        state.contacts.append(c);
    }
    state.readState = m_readState;
    const int start = m_messages.size() > 500 ? m_messages.size() - 500 : 0;
    for (int i = start; i < m_messages.size(); ++i) {
        const StoredMessage &sm = m_messages.at(i);
        if (sm.epoch <= 0 || !checkHexBytes(sm.peerPkHex, 32, nullptr))
            continue;
        QJsonObject m;
        m.insert(QStringLiteral("ts"), sm.epoch);
        m.insert(QStringLiteral("peer"), sm.peerPkHex);
        m.insert(QStringLiteral("text"), sm.text);
        m.insert(QStringLiteral("outgoing"), sm.outgoing);
        state.messages.append(m);
    }
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd();
         ++it) {
        if (it.value().token.isEmpty() &&
            it.value().withdrawalToken.isEmpty())
            continue;
        QJsonObject e;
        e.insert(QStringLiteral("token"), it.value().token);
        e.insert(QStringLiteral("withdrawal_token"),
                 it.value().withdrawalToken);
        state.endorsements.append(e);
    }
    QStringList removed = m_removedContacts.values();
    removed.sort();
    state.removedContacts = removed;
    if (!m_retentionSettingsJson.isEmpty()) {
        QJsonParseError rerr;
        const QJsonDocument rdoc = QJsonDocument::fromJson(
            m_retentionSettingsJson.toUtf8(), &rerr);
        if (rerr.error == QJsonParseError::NoError && rdoc.isObject())
            state.retention = rdoc.object();
    }
    if (!m_retentionInventorySyncJson.isEmpty()) {
        QJsonParseError ierr;
        const QJsonDocument idoc = QJsonDocument::fromJson(
            m_retentionInventorySyncJson.toUtf8(), &ierr);
        if (ierr.error == QJsonParseError::NoError && idoc.isObject()) {
            state.retentionInventory = idoc.object();
            state.hasRetentionInventory = true;
        }
    }
    state.peerPolicy = peerPolicyObject();
    state.hasPeerPolicy = true;
    state.channels = channelSubscriptionsSyncArray();
    state.hasChannels = true;
    state.followRecords = followRecordsSyncArray();
    state.hasFollowRecords = true;
    state.channelBlocks = QJsonArray::fromStringList(m_channelBlockRecords);
    state.hasChannelBlocks = true;
    if (m_aiService && m_aiService->syncEnabled()) {
        const QString aiRaw = m_aiService->syncStateJson();
        QJsonParseError aerr;
        const QJsonDocument adoc = QJsonDocument::fromJson(aiRaw.toUtf8(), &aerr);
        if (aerr.error == QJsonParseError::NoError && adoc.isObject()) {
            state.aiSync = adoc.object();
            state.hasAiSync = true;
        }
    }
    const QByteArray json = OwnDeviceSyncCodec::serializeState(state);
    const QByteArray digest =
        QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex();
    if (digest == m_lastSentSyncDigest)
        return;
    m_lastSentSyncDigest = digest;
    const QVector<QByteArray> chunks =
        OwnDeviceSyncCodec::encodeSyncChunks(json);
    const QByteArray identityPk = QByteArray::fromHex(m_identityPkHex.toLatin1());
    if (identityPk.size() != 32)
        return;
    m_core->postAction([chunks, encPks, identityPk](p2pp_daemon_t *d) {
        for (const QByteArray &chunk : chunks) {
            for (const QByteArray &encPk : encPks) {
                QByteArray sealed;
                if (!OwnDeviceSyncCodec::sealToEncPk(encPk, chunk, sealed))
                    continue;
                const QByteArray wire =
                    makeSignedEnvelopeJson(d, QStringLiteral("sync"), sealed);
                if (wire.isEmpty())
                    continue;
                p2pp_send_message(
                    d,
                    reinterpret_cast<const uint8_t *>(identityPk.constData()),
                    wire.constData(), static_cast<size_t>(wire.size()));
            }
        }
    });
}

void AppController::rebuildConversation()
{
    QVector<ChatMessage> list;
    for (const StoredMessage &sm : m_messages) {
        if (sm.peerPkHex != m_currentPeerPk)
            continue;
        ChatMessage m;
        const ParsedMessage parsed = parseMessageRaw(sm.text);
        m.text = parsed.text;
        m.timestamp = sm.timestamp;
        m.status = sm.status;
        m.outgoing = sm.outgoing;
        m.media = enrichMediaList(parsed.media, m_messageMediaInfo);
        m.links = previewLinksForText(m.text);
        list.append(m);
    }
    if (m_conversation->setMessages(list))
        emit conversationReset();
}

void AppController::refreshFeed()
{
    if (!m_daemonReady || !m_core)
        return;
    if (!m_core->isCatalogReady())
        return;
    if (m_feedPending) {
        m_feedRefreshQueued = true;
        return;
    }
    m_feedPending = true;
    const QString selfPk = m_identityPkHex;
    const QHash<QString, QString> contactNames = m_contactNames;
    const QSet<QString> endorsedContacts = m_endorsedContacts;
    const QHash<QString, DirectContactShareRecord> directShares = m_directContactShares;
    const QSet<QString> dismissedShares = m_dismissedContactShares;
    const QHash<QString, ContactDirectoryInfo> contactDirectories = m_contactDirectories;
    const QString ownProfile = m_profileName;
    QStringList enabledChannelTags;
    QStringList subscribedChannelTags;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        subscribedChannelTags.append(m.value(QStringLiteral("tag")).toString());
        if (m.value(QStringLiteral("includeInMainFeed")).toBool() &&
            !m.value(QStringLiteral("muted")).toBool())
            enabledChannelTags.append(m.value(QStringLiteral("tag")).toString());
    }
    QSet<QString> cachedChannelIds;
    for (const QVariant &v : m_channelCachedPosts)
        cachedChannelIds.insert(v.toMap().value(QStringLiteral("id")).toString());
    const QSet<QString> blockedPeers = m_blockedPeers;
    QVector<QVariantMap> chatRefs;
    QSet<QString> chatKeys;
    for (const StoredMessage &sm : m_messages) {
        const ParsedMessage pm = parseMessageRaw(sm.text);
        for (const QVariant &v : pm.media) {
            QVariantMap m = v.toMap();
            const QString collection =
                lowerStr(m.value(QStringLiteral("collection")).toString());
            const QString path = m.value(QStringLiteral("path")).toString();
            if (!cat::isHex(collection.toStdString(), 64) || path.isEmpty())
                continue;
            const QString key = collection + QStringLiteral(":") + path;
            if (chatKeys.contains(key))
                continue;
            chatKeys.insert(key);
            m.insert(QStringLiteral("_peer"), sm.peerPkHex);
            chatRefs.append(m);
        }
    }

    m_core->postCatalogAction([this, selfPk, contactNames, endorsedContacts,
                               directShares, dismissedShares, contactDirectories,
                               ownProfile, chatRefs, enabledChannelTags,
                               subscribedChannelTags, cachedChannelIds,
                               blockedPeers](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) mutable {
        std::vector<cat::FeedEntry> entries;
        cat::FeedCursor next;
        std::vector<cat::FeedHead> heads;
        std::string error;
        if (!catalog.feedPage(200, cat::FeedCursor(), {}, entries, next, heads,
                              error)) {
            QMetaObject::invokeMethod(this, [this]() {
                m_feedPending = false;
                if (m_feedRefreshQueued) {
                    m_feedRefreshQueued = false;
                    QTimer::singleShot(0, this, &AppController::refreshFeed);
                }
            }, Qt::QueuedConnection);
            return;
        }
        QSet<QString> explicitChannelIds;
        if (!enabledChannelTags.isEmpty()) {
            QSet<std::string> seenIds;
            for (const cat::FeedEntry &e : entries)
                seenIds.insert(e.id);
            bool addedChannel = false;
            for (const QString &tag : enabledChannelTags) {
                std::vector<cat::FeedEntry> channelEntries;
                cat::FeedCursor channelNext;
                bool more = false;
                std::string cerr;
                if (!catalog.store().entriesByHashtag(
                        tag.toStdString(), true, 80, cat::FeedCursor(),
                        channelEntries, channelNext, more, cerr,
                        catalog.identity().identity_pk))
                    continue;
                for (const cat::FeedEntry &e : channelEntries) {
                    explicitChannelIds.insert(QString::fromStdString(e.id));
                    if (seenIds.contains(e.id))
                        continue;
                    seenIds.insert(e.id);
                    entries.push_back(e);
                    addedChannel = true;
                }
            }
            if (addedChannel) {
                std::sort(entries.begin(), entries.end(),
                          [](const cat::FeedEntry &a, const cat::FeedEntry &b) {
                              if (a.ts != b.ts)
                                  return a.ts > b.ts;
                              return a.id < b.id;
                          });
            }
        }
        if (!blockedPeers.isEmpty()) {
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                                         [&](const cat::FeedEntry &e) {
                                             return blockedPeers.contains(
                                                 QString::fromStdString(e.author));
                                         }),
                          entries.end());
        }
        QSet<QString> contactSharedPostIds;
        for (const cat::FeedEntry &e : entries) {
            if (!(e.kind == "post" || e.kind == "repost" || e.kind.empty()))
                continue;
            const QString author = QString::fromStdString(e.author);
            if (author != selfPk && !contactNames.contains(author))
                continue;
            if (!e.repost_of.empty())
                contactSharedPostIds.insert(
                    QString::fromStdString(e.repost_of).toLower());
            if (!e.extra.empty()) {
                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(
                    QByteArray::fromStdString(e.extra), &perr);
                if (perr.error == QJsonParseError::NoError && doc.isObject()) {
                    const QJsonArray ids = doc.object()
                        .value(QStringLiteral("embedded_ids")).toArray();
                    for (const QJsonValue &iv : ids) {
                        const QString id = iv.toString().toLower();
                        if (peeria::catalog::isHex(id.toStdString(), 64))
                            contactSharedPostIds.insert(id);
                    }
                }
            }
        }
        {
            QStringList newChannelRaws;
            QStringList newChannelTags;
            for (const QString &tag : subscribedChannelTags) {
                std::vector<cat::FeedEntry> chan;
                cat::FeedCursor cnext;
                bool cmore = false;
                std::string cerr;
                if (!catalog.store().entriesByHashtag(
                        tag.toStdString(), true, 80, cat::FeedCursor(), chan,
                        cnext, cmore, cerr, catalog.identity().identity_pk))
                    continue;
                for (const cat::FeedEntry &e : chan) {
                    const QString id = QString::fromStdString(e.id);
                    if (cachedChannelIds.contains(id))
                        continue;
                    if (blockedPeers.contains(QString::fromStdString(e.author)))
                        continue;
                    std::string raw;
                    std::string rerr;
                    if (!catalog.store().getEntryRawById(e.id, raw, rerr))
                        continue;
                    newChannelRaws.append(QString::fromStdString(raw).trimmed());
                    newChannelTags.append(tag);
                    cachedChannelIds.insert(id);
                }
            }
            if (!newChannelRaws.isEmpty()) {
                QMetaObject::invokeMethod(this, [this, newChannelRaws, newChannelTags]() {
                    for (int i = 0; i < newChannelRaws.size() &&
                                    i < newChannelTags.size(); ++i)
                        ingestRelayChannelEntry(newChannelRaws.at(i).toUtf8(),
                                                newChannelTags.at(i));
                }, Qt::QueuedConnection);
            }
        }
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));

        QHash<QString, QString> profileNames;
        QHash<QString, QHash<QString, int>> reactionCounts;
        QHash<QString, QString> myReaction;
        QHash<QString, QHash<QString, int>> assessmentCounts;
        QHash<QString, QHash<QString, int>> assessmentWeights;
        QHash<QString, QSet<QString>> myAssessments;
        QHash<QString, int> reshareCounts;
        QSet<QString> myReshares;
        QString selfProfileEntryId;
        QHash<QString, const cat::FeedEntry *> byId;
        for (const cat::FeedEntry &e : entries)
            byId.insert(QString::fromStdString(e.id), &e);

        /* Oldest-first so latest profile names and reaction add/remove apply. */
        for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
            const cat::FeedEntry &e = *it;
            const QString author = QString::fromStdString(e.author);
            if (e.kind == "profile") {
                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(
                    QByteArray::fromStdString(e.extra), &perr);
                if (perr.error == QJsonParseError::NoError && doc.isObject()) {
                    const QString name =
                        doc.object().value(QStringLiteral("name")).toString().trimmed();
                    if (!name.isEmpty())
                        profileNames.insert(author, name);
                }
                if (author == selfPk)
                    selfProfileEntryId = QString::fromStdString(e.id);
            } else if (e.kind == "reaction") {
                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(
                    QByteArray::fromStdString(e.extra), &perr);
                if (perr.error != QJsonParseError::NoError || !doc.isObject())
                    continue;
                const QJsonObject o = doc.object();
                const QString postId = o.value(QStringLiteral("post_id")).toString();
                const QString reaction = o.value(QStringLiteral("reaction")).toString();
                const bool remove = o.value(QStringLiteral("remove")).toBool(false);
                if (postId.isEmpty() || reaction.isEmpty())
                    continue;
                auto &counts = reactionCounts[postId];
                if (remove) {
                    if (counts.value(reaction, 0) > 0)
                        counts[reaction] -= 1;
                    if (counts.value(reaction, 0) <= 0)
                        counts.remove(reaction);
                    if (author == selfPk && myReaction.value(postId) == reaction)
                        myReaction.remove(postId);
                } else {
                    counts[reaction] = counts.value(reaction, 0) + 1;
                    if (author == selfPk)
                        myReaction[postId] = reaction;
                }
            } else if (e.kind == "post" || e.kind == "repost" || e.kind.empty()) {
                if (!e.repost_of.empty()) {
                    const QString target = QString::fromStdString(e.repost_of);
                    reshareCounts[target] = reshareCounts.value(target, 0) + 1;
                    if (author == selfPk)
                        myReshares.insert(target);
                }
            }
        }

        auto nameFor = [&](const QString &pk) -> QString {
            if (pk == selfPk) {
                const QString own = profileNames.value(pk, ownProfile).trimmed();
                return own.isEmpty() ? QStringLiteral("You") : own;
            }
            const QString prof = profileNames.value(pk).trimmed();
            if (!prof.isEmpty())
                return prof;
            const QString contact = contactNames.value(pk).trimmed();
            return contact.isEmpty() ? pk.left(8) : contact;
        };

        QHash<QString, QVariantMap> refs;
        QHash<QString, QVariantMap> mediaCache;
        QVariantList sharedMedia;
        QSet<QString> galleryKeys;
        QSet<QString> autoFetchAttempted;

        auto resolveMedia = [&](const QString &collection, const QString &path,
                                const QString &name, uint64_t size,
                                const QString &mime, const QString &kind,
                                bool addRef, bool addGallery,
                                bool allowAutoFetch) -> QVariantMap {
            const QString key = collection + QStringLiteral(":") + path;
            QVariantMap out;
            auto cached = mediaCache.constFind(key);
            const bool needResolve = cached == mediaCache.constEnd();
            if (!needResolve) {
                out = cached.value();
            } else {
                out.insert(QStringLiteral("infohash"), key);
                out.insert(QStringLiteral("collection"), collection);
                out.insert(QStringLiteral("path"), path);
                out.insert(QStringLiteral("name"), name);
                out.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(size));
                out.insert(QStringLiteral("mime"), mime);
                out.insert(QStringLiteral("kind"), kind);
                out.insert(QStringLiteral("available"), false);
                out.insert(QStringLiteral("progress"), 0.0);
                out.insert(QStringLiteral("fileUrl"), QString());
                out.insert(QStringLiteral("filePath"), QString());
                out.insert(QStringLiteral("textPreview"), QString());
                const QString mediaKind = out.value(QStringLiteral("kind")).toString();
                if ((mediaKind == QLatin1String("video") ||
                     mediaKind == QLatin1String("audio")) &&
                    m_mediaStreamServer && cat::isHex(collection.toStdString(), 64))
                    out.insert(QStringLiteral("streamUrl"),
                               m_mediaStreamServer->urlFor(collection, path));
            }
            const bool shouldFetch = allowAutoFetch &&
                                     !autoFetchAttempted.contains(key);
            if (needResolve || shouldFetch) {
                if (shouldFetch)
                    autoFetchAttempted.insert(key);
                uint64_t file_size = size;
                std::string mime_out;
                std::string local_path;
                std::string ferr;
                cat::CatalogCollectionStatus st;
                if (catalog.collectionStatus(collection.toStdString(), st, ferr)) {
                    const double progress = st.block_count > 0
                        ? double(st.blocks_present) / double(st.block_count)
                        : 0.0;
                    out.insert(QStringLiteral("progress"), progress);
                    if (shouldFetch && st.blocks_known &&
                        st.blocks_present < st.block_count) {
                        cat::CatalogFetchResult fetch;
                        std::string fetch_err;
                        catalog.fetchCollection(collection.toStdString(),
                                                {path.toStdString()}, now, fetch,
                                                fetch_err);
                    }
                }
                if (catalog.collectionFileInfo(collection.toStdString(),
                                               path.toStdString(), local_path,
                                               mime_out, file_size, ferr)) {
                    const QString local = QString::fromStdString(local_path);
                    out.insert(QStringLiteral("available"), true);
                    out.insert(QStringLiteral("progress"), 1.0);
                    out.insert(QStringLiteral("filePath"), local);
                    out.insert(QStringLiteral("fileUrl"),
                               QUrl::fromLocalFile(local).toString());
                    out.insert(QStringLiteral("size"),
                               QVariant::fromValue<qulonglong>(file_size));
                    if (!mime_out.empty())
                        out.insert(QStringLiteral("mime"),
                                   QString::fromStdString(mime_out));
                    if (out.value(QStringLiteral("kind")).toString() ==
                        QLatin1String("text")) {
                        out.insert(QStringLiteral("textPreview"),
                                   readTextLimited(local, 8192));
                    }
                }
                mediaCache.insert(key, out);
            }
            if (addRef && !refs.contains(key)) {
                QVariantMap ref;
                ref.insert(QStringLiteral("collection"), collection);
                ref.insert(QStringLiteral("path"), path);
                ref.insert(QStringLiteral("name"), out.value(QStringLiteral("name")));
                ref.insert(QStringLiteral("size"), out.value(QStringLiteral("size")));
                ref.insert(QStringLiteral("mime"), out.value(QStringLiteral("mime")));
                ref.insert(QStringLiteral("kind"), out.value(QStringLiteral("kind")));
                refs.insert(key, ref);
            }
            if (addGallery && !galleryKeys.contains(key)) {
                galleryKeys.insert(key);
                QVariantMap gallery = out;
                gallery.insert(QStringLiteral("sizeText"),
                               peeriaFormatSize(out.value(QStringLiteral("size")).toULongLong()));
                sharedMedia.append(gallery);
            }
            return out;
        };

        QHash<QString, QVariantMap> chatMediaInfo;
        for (const QVariantMap &m : chatRefs) {
            const QString collection =
                lowerStr(m.value(QStringLiteral("collection")).toString());
            const QString path = m.value(QStringLiteral("path")).toString();
            if (!cat::isHex(collection.toStdString(), 64) || path.isEmpty())
                continue;
            cat::CatalogCollectionStatus mst;
            std::string merr;
            const bool have = catalog.collectionStatus(
                collection.toStdString(), mst, merr);
            if (!have || !mst.blocks_known) {
                const QString peer = m.value(QStringLiteral("_peer")).toString();
                if (!peer.isEmpty())
                    catalog.requestCollection(peer.toStdString(),
                                              collection.toStdString());
            }
            const QVariantMap info = resolveMedia(
                collection, path, m.value(QStringLiteral("name")).toString(),
                m.value(QStringLiteral("size")).toULongLong(),
                m.value(QStringLiteral("mime")).toString(),
                m.value(QStringLiteral("kind")).toString(), false, false, true);
            chatMediaInfo.insert(collection + QStringLiteral(":") + path, info);
        }

        cat::RetentionSettings localRetentionSettings;
        std::string retentionParseError;
        if (!cat::parseRetentionSettingsJson(
                catalog.retentionSettingsJson(), localRetentionSettings,
                retentionParseError))
            localRetentionSettings = cat::defaultRetentionSettings();
        auto relationFor = [&](const QString &author) -> cat::RetentionRelation {
            if (author == selfPk) return cat::RetentionRelation::Own;
            if (endorsedContacts.contains(author))
                return cat::RetentionRelation::EndorsedContact;
            if (contactNames.contains(author))
                return cat::RetentionRelation::RegularContact;
            return cat::RetentionRelation::Unknown;
        };
        auto shareRank = [](cat::RetentionRelation relation) {
            if (relation == cat::RetentionRelation::SharedByEndorsed) return 2;
            if (relation == cat::RetentionRelation::SharedByRegular) return 1;
            return 0;
        };

        QHash<QString, QVariantList> commentsByPost;
        QHash<QString, QVariantList> moderationActionsByPost;
        QHash<QString, QVariantList> moderationGrantsByPost;
        QHash<QString, QVariantMap> retentionByPost;
        QHash<QString, QString> postAuthors;
        QHash<QString, QStringList> postMediaCollections;
        QHash<QString, qint64> postTimestamps;
        QHash<QString, cat::RetentionRelation> shareRelations;
        QHash<QString, qint64> selfShareTs;
        QSet<QString> activityPostIds;
        for (const cat::FeedEntry &e : entries) {
            if (e.kind == "post" || e.kind == "repost" || e.kind.empty()) {
                const QString id = QString::fromStdString(e.id);
                activityPostIds.insert(id);
                postAuthors.insert(id, QString::fromStdString(e.author));
                postTimestamps.insert(id, static_cast<qint64>(e.ts));
                QStringList &pcols = postMediaCollections[id];
                for (const cat::FeedMediaRef &m : e.media) {
                    const QString cid = lowerStr(QString::fromStdString(m.collection));
                    if (cat::isHex(cid.toStdString(), 64) && !pcols.contains(cid))
                        pcols.append(cid);
                }
                if (!e.repost_of.empty() &&
                    cat::isHex(lowerStr(QString::fromStdString(e.repost_of)).toStdString(), 64)) {
                    const QString target =
                        lowerStr(QString::fromStdString(e.repost_of));
                    const QString author = QString::fromStdString(e.author);
                    if (author == selfPk) {
                        selfShareTs[target] = qMax(
                            selfShareTs.value(target, 0),
                            static_cast<qint64>(e.ts));
                    } else {
                        cat::RetentionRelation rel = relationFor(author);
                        if (rel == cat::RetentionRelation::EndorsedContact)
                            rel = cat::RetentionRelation::SharedByEndorsed;
                        else if (rel == cat::RetentionRelation::RegularContact)
                            rel = cat::RetentionRelation::SharedByRegular;
                        if (shareRank(rel) >
                            shareRank(shareRelations.value(
                                target, cat::RetentionRelation::Unknown)))
                            shareRelations[target] = rel;
                    }
                }
            }
        }
        for (const QString &postKey : activityPostIds) {
            std::vector<cat::StoredPostActivity> records;
            std::string aerr;
            if (!catalog.listPostActivity(postKey.toStdString(), 1000, records,
                                          aerr))
                continue;
            if (records.empty())
                catalog.requestPostActivity(postKey.toStdString());
            catalog.requestModeration(postKey.toStdString());
            {
                std::vector<peeria::moderation::ModerationAction> actions;
                std::string merr;
                if (catalog.store().listModerationActionsForPost(
                        postKey.toStdString(), 100, actions, merr)) {
                    QVariantList actionList;
                    for (const peeria::moderation::ModerationAction &a : actions) {
                        QVariantMap am;
                        am.insert(QStringLiteral("id"), QString::fromStdString(a.id));
                        am.insert(QStringLiteral("action"), QString::fromStdString(a.action));
                        am.insert(QStringLiteral("author"), QString::fromStdString(a.author));
                        am.insert(QStringLiteral("actor"), QString::fromStdString(a.actor));
                        am.insert(QStringLiteral("postId"), QString::fromStdString(a.post_id));
                        am.insert(QStringLiteral("activityId"),
                                  QString::fromStdString(a.activity_id));
                        am.insert(QStringLiteral("targetAuthor"),
                                  QString::fromStdString(a.target_author));
                        am.insert(QStringLiteral("timestamp"),
                                  static_cast<qint64>(a.issued_at));
                        actionList.append(am);
                    }
                    moderationActionsByPost.insert(postKey, actionList);
                }
                std::vector<cat::CatalogStore::ModerationGrantStatus> grants;
                if (catalog.store().listModerationGrantsForPost(
                        postKey.toStdString(), grants, merr)) {
                    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();
                    QVariantList grantList;
                    for (const auto &gs : grants) {
                        QVariantMap gm;
                        gm.insert(QStringLiteral("id"),
                                  QString::fromStdString(gs.grant.id));
                        gm.insert(QStringLiteral("delegator"),
                                  QString::fromStdString(gs.grant.delegator));
                        gm.insert(QStringLiteral("moderator"),
                                  QString::fromStdString(gs.grant.moderator));
                        gm.insert(QStringLiteral("scope"),
                                  QString::fromStdString(gs.grant.scope));
                        gm.insert(QStringLiteral("postId"),
                                  QString::fromStdString(gs.grant.post_id));
                        gm.insert(QStringLiteral("issuedAt"),
                                  static_cast<qint64>(gs.grant.issued_at));
                        gm.insert(QStringLiteral("expiresAt"),
                                  static_cast<qint64>(gs.grant.expires_at));
                        gm.insert(QStringLiteral("revoked"), gs.revoked);
                        const bool expired = gs.grant.expires_at > 0 &&
                            static_cast<qint64>(gs.grant.expires_at) <= nowSecs;
                        gm.insert(QStringLiteral("expired"), expired);
                        gm.insert(QStringLiteral("active"),
                                  !gs.revoked && !expired);
                        grantList.append(gm);
                    }
                    moderationGrantsByPost.insert(postKey, grantList);
                }
            }
            cat::RetentionPostSignals rsig;
            rsig.author_relation = relationFor(postAuthors.value(postKey));
            rsig.share_relation = shareRelations.value(
                postKey, cat::RetentionRelation::Unknown);
            if (selfShareTs.contains(postKey)) {
                rsig.shared_by_user = true;
                rsig.shared_by_user_ts = selfShareTs.value(postKey);
            }
            rsig.post_ts = postTimestamps.value(postKey, 0);
            rsig.now = static_cast<int64_t>(now);
            QSet<QString> selfContentActive, selfAssessActive;
            QHash<QString, qint64> selfContentTs, selfAssessTs;
            for (const cat::StoredPostActivity &record : records) {
                const cat::PostActivity &a = record.activity;
                const QString author = QString::fromStdString(a.author);
                if (a.kind == "comment") {
                    if (blockedPeers.contains(author))
                        continue;
                    QVariantMap cm;
                    cm.insert(QStringLiteral("id"), QString::fromStdString(a.id));
                    cm.insert(QStringLiteral("parentId"),
                              QString::fromStdString(a.parent_id));
                    cm.insert(QStringLiteral("authorPk"), author);
                    cm.insert(QStringLiteral("authorName"), nameFor(author));
                    cm.insert(QStringLiteral("self"), author == selfPk);
                    cm.insert(QStringLiteral("fromContact"),
                              contactNames.contains(author) && author != selfPk);
                    cm.insert(QStringLiteral("fromEndorsed"),
                              endorsedContacts.contains(author) && author != selfPk);
                    cm.insert(QStringLiteral("timestamp"),
                              static_cast<qint64>(a.ts));
                    cm.insert(QStringLiteral("text"),
                              QString::fromStdString(a.text));
                    QVariantList cmedia;
                    QStringList mediaAlt;
                    if (!a.extra.empty()) {
                        QJsonParseError eerr;
                        const QJsonDocument edoc = QJsonDocument::fromJson(
                            QByteArray::fromStdString(a.extra), &eerr);
                        if (eerr.error == QJsonParseError::NoError && edoc.isObject()) {
                            const QJsonArray alts =
                                edoc.object().value(QStringLiteral("media_alt")).toArray();
                            for (const QJsonValue &av : alts)
                                mediaAlt.append(av.toString());
                        }
                    }
                    int mediaIndex = 0;
                    for (const cat::FeedMediaRef &m : a.media) {
                        /* Comment attachments are commenter-owned collections:
                           never auto-fetch them on feed refresh and do not add
                           them to the post composer's shared-media picker. */
                        QVariantMap info = resolveMedia(
                            QString::fromStdString(m.collection),
                            QString::fromStdString(m.path),
                            QString::fromStdString(m.name), m.size,
                            QString::fromStdString(m.mime),
                            QString::fromStdString(m.kind), false, false, false);
                        info.insert(QStringLiteral("commentPostId"), postKey);
                        info.insert(QStringLiteral("commentId"),
                                    QString::fromStdString(a.id));
                        info.insert(QStringLiteral("commentAuthorPk"), author);
                        info.insert(QStringLiteral("requiresLoad"),
                                    !info.value(QStringLiteral("available")).toBool());
                        if (mediaIndex < mediaAlt.size() &&
                            !mediaAlt.at(mediaIndex).trimmed().isEmpty())
                            info.insert(QStringLiteral("altText"),
                                        mediaAlt.at(mediaIndex).trimmed());
                        ++mediaIndex;
                        cmedia.append(info);
                    }
                    cm.insert(QStringLiteral("media"), cmedia);
                    commentsByPost[postKey].append(cm);
                    if (author == selfPk) {
                        rsig.commented_by_user = true;
                        rsig.commented_ts = std::max<int64_t>(
                            rsig.commented_ts, static_cast<int64_t>(a.ts));
                    }
                } else if (a.kind == "reaction") {
                    QJsonParseError rerr;
                    const QJsonDocument rdoc = QJsonDocument::fromJson(
                        QByteArray::fromStdString(a.extra), &rerr);
                    if (rerr.error != QJsonParseError::NoError || !rdoc.isObject())
                        continue;
                    const QJsonObject ro = rdoc.object();
                    const QString reaction =
                        ro.value(QStringLiteral("reaction")).toString();
                    const bool remove =
                        ro.value(QStringLiteral("remove")).toBool(false);
                    if (reaction.isEmpty())
                        continue;
                    auto &counts = reactionCounts[postKey];
                    if (remove) {
                        if (counts.value(reaction, 0) > 0)
                            counts[reaction] -= 1;
                        if (counts.value(reaction, 0) <= 0)
                            counts.remove(reaction);
                        if (author == selfPk &&
                            myReaction.value(postKey) == reaction)
                            myReaction.remove(postKey);
                    } else {
                        counts[reaction] = counts.value(reaction, 0) + 1;
                        if (author == selfPk)
                            myReaction[postKey] = reaction;
                    }
                    if (author == selfPk) {
                        if (remove) {
                            selfContentActive.remove(reaction);
                            selfContentTs.remove(reaction);
                        } else {
                            selfContentActive.insert(reaction);
                            selfContentTs[reaction] = qMax(
                                selfContentTs.value(reaction, 0),
                                static_cast<qint64>(a.ts));
                        }
                    }
                } else if (a.kind == "assessment") {
                    QJsonParseError rerr;
                    const QJsonDocument rdoc = QJsonDocument::fromJson(
                        QByteArray::fromStdString(a.extra), &rerr);
                    if (rerr.error != QJsonParseError::NoError || !rdoc.isObject())
                        continue;
                    const QJsonObject ro = rdoc.object();
                    const QString value = ro.value(QStringLiteral("reaction"))
                                              .toString(
                                                  ro.value(QStringLiteral("assessment")).toString());
                    const bool remove =
                        ro.value(QStringLiteral("remove")).toBool(false);
                    if (value.isEmpty())
                        continue;
                    auto &counts = assessmentCounts[postKey];
                    const int weight = author == selfPk ? 0 :
                        (endorsedContacts.contains(author) ? 5 :
                         (contactNames.contains(author) ? 2 : 1));
                    auto &weights = assessmentWeights[postKey];
                    if (remove) {
                        if (counts.value(value, 0) > 0)
                            counts[value] -= 1;
                        if (counts.value(value, 0) <= 0)
                            counts.remove(value);
                        if (weight > 0) {
                            if (weights.value(value, 0) > weight)
                                weights[value] -= weight;
                            else
                                weights.remove(value);
                        }
                        if (author == selfPk)
                            myAssessments[postKey].remove(value);
                    } else {
                        counts[value] = counts.value(value, 0) + 1;
                        if (weight > 0)
                            weights[value] = weights.value(value, 0) + weight;
                        if (author == selfPk)
                            myAssessments[postKey].insert(value);
                    }
                    if (author == selfPk) {
                        if (remove) {
                            selfAssessActive.remove(value);
                            selfAssessTs.remove(value);
                        } else {
                            selfAssessActive.insert(value);
                            selfAssessTs[value] = qMax(
                                selfAssessTs.value(value, 0),
                                static_cast<qint64>(a.ts));
                        }
                    }
                }
            }
            for (const QString &value : selfContentActive) {
                const qint64 ts = selfContentTs.value(value, 0);
                if (cat::isPositiveContentReaction(value.toStdString())) {
                    rsig.positive_content_reaction = true;
                    rsig.positive_reaction_ts = std::max<int64_t>(
                        rsig.positive_reaction_ts, ts);
                } else if (cat::isNegativeContentReaction(value.toStdString())) {
                    rsig.negative_content_reaction = true;
                }
            }
            for (const QString &value : selfAssessActive) {
                const qint64 ts = selfAssessTs.value(value, 0);
                if (cat::isNegativePostAssessment(value.toStdString())) {
                    rsig.negative_post_assessment = true;
                    rsig.negative_assessment_ts = std::max<int64_t>(
                        rsig.negative_assessment_ts, ts);
                } else if (cat::isPositivePostAssessment(value.toStdString())) {
                    rsig.positive_post_assessment = true;
                    rsig.positive_assessment_ts = std::max<int64_t>(
                        rsig.positive_assessment_ts, ts);
                }
            }
            const cat::RetentionOverride *postOverride = nullptr;
            auto pit = localRetentionSettings.post_overrides.find(
                postKey.toStdString());
            if (pit != localRetentionSettings.post_overrides.end())
                postOverride = &pit->second;
            const cat::RetentionOverride *authorOverride = nullptr;
            auto ait = localRetentionSettings.author_overrides.find(
                postAuthors.value(postKey).toStdString());
            if (ait != localRetentionSettings.author_overrides.end())
                authorOverride = &ait->second;
            const cat::RetentionDecision decision = cat::evaluateRetention(
                localRetentionSettings.policy, rsig, postOverride,
                authorOverride);
            QStringList reasonList;
            for (const std::string &reason : decision.reasons)
                reasonList.append(QString::fromStdString(reason));
            QVariantMap rinfo;
            rinfo.insert(QStringLiteral("keep"), decision.keep);
            rinfo.insert(QStringLiteral("evict_allowed"), decision.evict_allowed);
            rinfo.insert(QStringLiteral("protected_item"), decision.protected_item);
            rinfo.insert(QStringLiteral("availability_hold"), decision.availability_hold);
            rinfo.insert(QStringLiteral("auto_fetch"), decision.auto_fetch);
            rinfo.insert(QStringLiteral("stop_seeding"), decision.stop_seeding);
            rinfo.insert(QStringLiteral("retain_until"),
                         QVariant::fromValue<qulonglong>(decision.retain_until));
            rinfo.insert(QStringLiteral("priority"), decision.priority);
            rinfo.insert(QStringLiteral("min_complete_replicas"),
                         QVariant::fromValue<qulonglong>(decision.min_complete_replicas));
            rinfo.insert(QStringLiteral("reasons"), reasonList.join(QStringLiteral(", ")));
            QVariantList collectionPlans;
            for (const QString &cid : postMediaCollections.value(postKey)) {
                cat::RetentionPostSignals csig = rsig;
                const cat::RetentionDecision cdec = cat::evaluateRetention(
                    localRetentionSettings.policy, csig, postOverride,
                    authorOverride);
                cat::CatalogCollectionStatus cst;
                std::string cerr;
                const bool known = catalog.collectionStatus(
                    cid.toStdString(), cst, cerr);
                bool pinned = false;
                catalog.store().isCollectionPinned(cid.toStdString(), pinned,
                                                   cerr);
                const bool complete = known && cst.blocks_known &&
                                      cst.block_count > 0 &&
                                      cst.blocks_present >= cst.block_count;
                QStringList creasons;
                for (const std::string &reason : cdec.reasons)
                    creasons.append(QString::fromStdString(reason));
                QVariantMap cmap;
                cmap.insert(QStringLiteral("id"), cid);
                cmap.insert(QStringLiteral("blocks_known"), known && cst.blocks_known);
                cmap.insert(QStringLiteral("block_count"),
                            QVariant::fromValue<qulonglong>(cst.block_count));
                cmap.insert(QStringLiteral("blocks_present"),
                            QVariant::fromValue<qulonglong>(cst.blocks_present));
                cmap.insert(QStringLiteral("complete"), complete);
                cmap.insert(QStringLiteral("pinned"), pinned);
                cmap.insert(QStringLiteral("keep"), cdec.keep);
                cmap.insert(QStringLiteral("evict_allowed"), cdec.evict_allowed);
                cmap.insert(QStringLiteral("protected_item"), cdec.protected_item);
                cmap.insert(QStringLiteral("availability_hold"), cdec.availability_hold);
                cmap.insert(QStringLiteral("auto_fetch"), cdec.auto_fetch);
                cmap.insert(QStringLiteral("stop_seeding"), cdec.stop_seeding);
                cmap.insert(QStringLiteral("priority"), cdec.priority);
                cmap.insert(QStringLiteral("retain_until"),
                            QVariant::fromValue<qulonglong>(cdec.retain_until));
                cmap.insert(QStringLiteral("min_complete_replicas"),
                            QVariant::fromValue<qulonglong>(cdec.min_complete_replicas));
                cmap.insert(QStringLiteral("reasons"),
                            creasons.join(QStringLiteral(", ")));
                collectionPlans.append(cmap);
            }
            rinfo.insert(QStringLiteral("collections"), collectionPlans);
            retentionByPost.insert(postKey, rinfo);
            if (commentsByPost.contains(postKey)) {
                auto &list = commentsByPost[postKey];
                std::sort(list.begin(), list.end(),
                          [](const QVariant &av, const QVariant &bv) {
                              const QVariantMap am = av.toMap();
                              const QVariantMap bm = bv.toMap();
                              const qint64 at = am.value(QStringLiteral("timestamp")).toLongLong();
                              const qint64 bt = bm.value(QStringLiteral("timestamp")).toLongLong();
                              if (at != bt) return at < bt;
                              return am.value(QStringLiteral("id")).toString() <
                                     bm.value(QStringLiteral("id")).toString();
                          });
            }
        }

        QVariantList catalogCollections;
        {
            std::vector<cat::CollectionMeta> metas;
            std::string cerr;
            if (catalog.store().listAllCollections(128, metas, cerr)) {
                for (const cat::CollectionMeta &meta : metas) {
                    if (meta.total_size == 0)
                        continue;
                    cat::CatalogCollectionStatus st;
                    if (!catalog.collectionStatus(meta.id, st, cerr))
                        continue;
                    std::vector<uint64_t> present;
                    catalog.store().listPresentBlocks(meta.id, present, cerr);
                    uint64_t downloaded = 0;
                    if (st.manifest.block_size > 0) {
                        for (uint64_t block : present) {
                            const uint64_t start = block * st.manifest.block_size;
                            if (start >= meta.total_size)
                                continue;
                            downloaded += std::min<uint64_t>(
                                st.manifest.block_size, meta.total_size - start);
                        }
                    }
                    const bool complete =
                        st.block_count > 0 && st.blocks_present >= st.block_count;
                    bool pinned = false;
                    catalog.store().isCollectionPinned(meta.id, pinned, cerr);
                    const QString id = QString::fromStdString(meta.id);
                    QString name = QString::fromStdString(meta.title).trimmed();
                    if (name.isEmpty())
                        name = id.left(12);
                    QString kind;
                    QString fileUrl;
                    QString filePath;
                    QString textPreview;
                    std::string local_path;
                    std::string mime_out;
                    uint64_t fsize = 0;
                    for (const cat::CollectionFile &f : st.manifest.files) {
                        const QString fname = QString::fromStdString(f.name);
                        if (kind.isEmpty()) {
                            kind = QString::fromStdString(f.kind);
                            if (kind.isEmpty())
                                kind = kindForName(fname);
                        }
                        if (filePath.isEmpty() &&
                            catalog.collectionFileInfo(meta.id, f.path, local_path,
                                                       mime_out, fsize, cerr)) {
                            filePath = QString::fromStdString(local_path);
                            fileUrl = QUrl::fromLocalFile(filePath).toString();
                            if (kind.isEmpty())
                                kind = kindForName(fname);
                            if (kind == QLatin1String("text"))
                                textPreview = readTextLimited(filePath, 4096);
                        }
                    }
                    if (kind.isEmpty())
                        kind = QStringLiteral("file");
                    QVariantMap cm;
                    cm.insert(QStringLiteral("id"), id);
                    cm.insert(QStringLiteral("name"), name);
                    cm.insert(QStringLiteral("total"),
                              QVariant::fromValue<qulonglong>(meta.total_size));
                    cm.insert(QStringLiteral("downloaded"),
                              QVariant::fromValue<qulonglong>(downloaded));
                    cm.insert(QStringLiteral("complete"), complete);
                    cm.insert(QStringLiteral("seeding"), complete);
                    cm.insert(QStringLiteral("kind"), kind);
                    cm.insert(QStringLiteral("fileUrl"), fileUrl);
                    cm.insert(QStringLiteral("filePath"), filePath);
                    cm.insert(QStringLiteral("textPreview"), textPreview);
                    cm.insert(QStringLiteral("pinned"), pinned);
                    cm.insert(QStringLiteral("availability"), complete ? 1 : 0);
                    catalogCollections.append(cm);
                }
            }
        }

        QVector<FeedPost> posts;
        QHash<QString, QVariantMap> postMapsById;
        QHash<QString, QVariantMap> liveEventsCache;
        QVector<QPair<QString, FeedPost>> built;
        for (const cat::FeedEntry &e : entries) {
            if (!(e.kind == "post" || e.kind == "repost" || e.kind.empty()))
                continue;
            FeedPost post;
            post.id = QString::fromStdString(e.id);
            post.descriptorInfohash = QString();
            post.authorPk = QString::fromStdString(e.author);
            post.authorName = nameFor(post.authorPk);
            post.self = post.authorPk == selfPk;
            post.authorProfileKnown = profileNames.contains(post.authorPk);
            post.authorInContacts = post.authorPk != selfPk &&
                                    contactNames.contains(post.authorPk);
            post.timestamp = static_cast<qint64>(e.ts);
            post.text = QString::fromStdString(e.text);
            post.title = QString();
            post.repostOf = QString::fromStdString(e.repost_of);
            for (const cat::FeedMediaRef &m : e.media) {
                post.media.append(resolveMedia(
                    QString::fromStdString(m.collection),
                    QString::fromStdString(m.path),
                    QString::fromStdString(m.name), m.size,
                    QString::fromStdString(m.mime),
                    QString::fromStdString(m.kind), true, true, true));
            }
            QVariantMap liveMap;
            {
                live::LiveConfig live_cfg;
                bool live_present = false;
                std::string lerr;
                if (live::parseLiveConfigExtra(e.extra, live_cfg, live_present,
                                               lerr) &&
                    live_present) {
                    live::LiveEffectiveState leff;
                    if (catalog.getLiveEffectiveState(e.id, leff, lerr) &&
                        leff.configured) {
                        QVariantMap replayMap;
                        if (leff.replay.present) {
                            cat::CatalogCollectionStatus lst;
                            std::string serr;
                            if (!catalog.collectionStatus(
                                    leff.replay.collection, lst, serr) ||
                                !lst.blocks_known) {
                                catalog.requestCollection(
                                    post.authorPk.toStdString(),
                                    leff.replay.collection);
                            }
                            bool replay_exists = false;
                            for (const QVariant &mv : post.media) {
                                const QVariantMap mm = mv.toMap();
                                if (mm.value(QStringLiteral("collection")).toString() ==
                                        QString::fromStdString(
                                            leff.replay.collection) &&
                                    mm.value(QStringLiteral("path")).toString() ==
                                        QString::fromStdString(leff.replay.path)) {
                                    replay_exists = true;
                                    break;
                                }
                            }
                            if (!replay_exists) {
                                post.media.append(resolveMedia(
                                    QString::fromStdString(
                                        leff.replay.collection),
                                    QString::fromStdString(leff.replay.path),
                                    QString::fromStdString(leff.replay.name),
                                    leff.replay.size,
                                    QString::fromStdString(leff.replay.mime),
                                    QString::fromStdString(leff.replay.kind),
                                    true, true, true));
                            }
                            replayMap.insert(QStringLiteral("collection"),
                                             QString::fromStdString(
                                                 leff.replay.collection));
                            replayMap.insert(QStringLiteral("path"),
                                             QString::fromStdString(
                                                 leff.replay.path));
                            replayMap.insert(QStringLiteral("name"),
                                             QString::fromStdString(
                                                 leff.replay.name));
                            replayMap.insert(
                                QStringLiteral("size"),
                                QVariant::fromValue<qulonglong>(
                                    leff.replay.size));
                            replayMap.insert(QStringLiteral("mime"),
                                             QString::fromStdString(
                                                 leff.replay.mime));
                            replayMap.insert(QStringLiteral("kind"),
                                             QString::fromStdString(
                                                 leff.replay.kind));
                            replayMap.insert(
                                QStringLiteral("durationMs"),
                                QVariant::fromValue<qulonglong>(
                                    leff.replay.duration_ms));
                            replayMap.insert(
                                QStringLiteral("chunkCount"),
                                QVariant::fromValue<qulonglong>(
                                    leff.replay.chunk_count));
                            replayMap.insert(
                                QStringLiteral("finalChunkHash"),
                                QString::fromStdString(
                                    leff.replay.final_chunk_hash));
                        }
                        std::string aerr;
                        const bool allowed =
                            catalog.liveEventAllowedForLocalViewer(
                                e.id, now, aerr);
                        liveMap = liveEffectiveMap(
                            post.id,
                            QString::fromStdString(leff.config.media),
                            QString::fromStdString(leff.state),
                            static_cast<qint64>(leff.scheduled_at),
                            static_cast<qint64>(leff.started_at),
                            static_cast<qint64>(leff.ended_at),
                            leff.replay_removed, replayMap, post.self);
                        liveMap.insert(QStringLiteral("audience"),
                                       QString::fromStdString(
                                           leff.config.audience.name));
                        liveMap.insert(QStringLiteral("allowed"), allowed);
                        liveMap.insert(
                            QStringLiteral("denied"),
                            catalog.isLiveEventDenied(e.id));
                        liveMap.insert(
                            QStringLiteral("streamUrl"),
                            m_mediaStreamServer
                                ? m_mediaStreamServer->liveUrl(
                                      post.id, QString::fromStdString(
                                                   leff.config.media))
                                : QString());
                        liveMap.insert(QStringLiteral("author"), post.authorPk);
                        liveMap.insert(QStringLiteral("chunkCount"),
                                       QVariant::fromValue<qulonglong>(
                                           leff.chunk_count));
                        liveMap.insert(QStringLiteral("chunkMs"),
                                       static_cast<int>(leff.config.chunk_ms));
                        liveMap.insert(QStringLiteral("codec"),
                                       QString::fromStdString(
                                           leff.config.codec));
                        liveMap.insert(QStringLiteral("encryption"),
                                       QString::fromStdString(
                                           leff.config.encryption));
                        liveEventsCache.insert(post.id, liveMap);
                    }
                }
            }
            QVariantMap st;
            cat::PostMetadata pmeta;
            std::string pmeta_err;
            if (!e.extra.empty())
                cat::parsePostMetadataExtra(e.extra, pmeta, pmeta_err);
            {
                cat::PostMetadata effective;
                bool retracted = false;
                if (catalog.store().effectivePostMetadata(e.id, effective,
                                                           retracted,
                                                           pmeta_err)) {
                    if (retracted)
                        continue;
                    pmeta = effective;
                }
            }
            QVariantList postTags;
            if (!pmeta.hashtags.empty()) {
                for (const std::string &tag : pmeta.hashtags)
                    postTags.append(QString::fromStdString(tag));
            } else {
                for (const std::string &tag : peeria::hashtags::extractCanonical(
                         e.text, 32))
                    postTags.append(QString::fromStdString(tag));
            }
            st.insert(QStringLiteral("hashtags"), postTags);
            const QString commentPolicyName = QString::fromStdString(
                peeria::peer::audiencePolicyName(
                    pmeta.has_comment_policy ? pmeta.comment_policy
                                             : peeria::peer::defaultCommentPolicy()));
            st.insert(QStringLiteral("commentPolicy"), commentPolicyName);
            st.insert(QStringLiteral("externalShareable"),
                      peeria::share::isPostExternallyShareable(
                          commentPolicyName.toStdString()));
            st.insert(QStringLiteral("discoverable"),
                      pmeta.has_discoverable && pmeta.discoverable);
            const auto rc = reactionCounts.constFind(post.id);
            int reacted = 0;
            QVariantMap rmap;
            if (rc != reactionCounts.constEnd()) {
                for (auto rit = rc.value().constBegin();
                     rit != rc.value().constEnd(); ++rit) {
                    reacted += rit.value();
                    rmap.insert(rit.key(), rit.value());
                }
            }
            st.insert(QStringLiteral("reacted"), reacted);
            st.insert(QStringLiteral("reshared"), reshareCounts.value(post.id, 0));
            st.insert(QStringLiteral("reshares"), reshareCounts.value(post.id, 0));
            st.insert(QStringLiteral("reactions"), rmap);
            st.insert(QStringLiteral("myReaction"), myReaction.value(post.id));
            QVariantMap amap;
            auto ac = assessmentCounts.constFind(post.id);
            if (ac != assessmentCounts.constEnd()) {
                for (auto ait = ac.value().constBegin();
                     ait != ac.value().constEnd(); ++ait)
                    amap.insert(ait.key(), ait.value());
            }
            QVariantMap mymap;
            const auto &mine = myAssessments[post.id];
            for (const QString &value : mine)
                mymap.insert(value, true);
            QVariantMap wmap;
            auto wc = assessmentWeights.constFind(post.id);
            if (wc != assessmentWeights.constEnd()) {
                for (auto wit = wc.value().constBegin();
                     wit != wc.value().constEnd(); ++wit)
                    wmap.insert(wit.key(), wit.value());
            }
            st.insert(QStringLiteral("assessments"), amap);
            st.insert(QStringLiteral("assessmentWeights"), wmap);
            st.insert(QStringLiteral("myAssessments"), mymap);
            st.insert(QStringLiteral("retention"),
                      retentionByPost.value(post.id));
            st.insert(QStringLiteral("resharedByMe"), myReshares.contains(post.id));
            if (!liveMap.isEmpty())
                st.insert(QStringLiteral("live"), liveMap);
            post.stats = st;
            post.comments = commentsByPost.value(post.id);
            built.append({post.id, post});

            QVariantMap pm;
            pm.insert(QStringLiteral("id"), post.id);
            pm.insert(QStringLiteral("infohash"), QString());
            pm.insert(QStringLiteral("authorPk"), post.authorPk);
            pm.insert(QStringLiteral("authorName"), post.authorName);
            pm.insert(QStringLiteral("authorProfileKnown"), post.authorProfileKnown);
            pm.insert(QStringLiteral("authorInContacts"), post.authorInContacts);
            pm.insert(QStringLiteral("timestamp"), post.timestamp);
            pm.insert(QStringLiteral("text"), post.text);
            pm.insert(QStringLiteral("media"), post.media);
            postMapsById.insert(post.id, pm);
        }
        for (auto &pair : built) {
            FeedPost &post = pair.second;
            QVariantList embedded;
            QSet<QString> addedIds;
            if (!post.repostOf.isEmpty()) {
                auto eit = postMapsById.constFind(post.repostOf);
                if (eit != postMapsById.constEnd()) {
                    embedded.append(eit.value());
                    addedIds.insert(post.repostOf);
                }
            }
            const cat::FeedEntry *raw = byId.value(post.id, nullptr);
            if (raw && !raw->extra.empty()) {
                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(
                    QByteArray::fromStdString(raw->extra), &perr);
                if (perr.error == QJsonParseError::NoError && doc.isObject()) {
                    const QJsonArray ids =
                        doc.object().value(QStringLiteral("embedded_ids")).toArray();
                    for (const QJsonValue &iv : ids) {
                        const QString id = iv.toString();
                        if (id.isEmpty() || addedIds.contains(id))
                            continue;
                        auto eit = postMapsById.constFind(id);
                        if (eit != postMapsById.constEnd()) {
                            embedded.append(eit.value());
                            addedIds.insert(id);
                        }
                    }
                }
            }
            post.embedded = embedded;
            posts.append(post);
        }
        std::sort(posts.begin(), posts.end(),
                  [](const FeedPost &a, const FeedPost &b) {
                      if (a.timestamp != b.timestamp)
                          return a.timestamp > b.timestamp;
                      return a.id > b.id;
                  });
        QVector<FeedPost> allPosts = posts;
        QVector<FeedPost> visiblePosts;
        visiblePosts.reserve(allPosts.size());
        for (const FeedPost &post : allPosts) {
            const bool trustedAuthor =
                post.self || contactNames.contains(post.authorPk);
            if (trustedAuthor || explicitChannelIds.contains(post.id) ||
                contactSharedPostIds.contains(post.id)) {
                visiblePosts.append(post);
            }
        }

        QVector<ContactShareEntry> contactShares;
        QVector<QPair<QString, QByteArray>> directoriesToApply;
        {
            auto lookupProfile = [&](const QString &subject,
                                     const QString &hintId,
                                     QString &profileEntryId,
                                     QString &profileName,
                                     bool &profileKnown) {
                cat::FeedEntry profileEntry;
                profileKnown = false;
                std::string lookupError;
                if (catalog.store().latestEntryOfKind(subject.toStdString(),
                                                      "profile",
                                                      profileEntry,
                                                      lookupError) &&
                    profileEntry.kind == "profile" &&
                    lowerStr(QString::fromStdString(profileEntry.author)) ==
                        subject) {
                    profileKnown = true;
                }
                if (!profileKnown && !hintId.isEmpty()) {
                    cat::FeedEntry hintEntry;
                    std::string hintError;
                    if (catalog.store().getEntryById(hintId.toStdString(),
                                                     hintEntry, hintError) &&
                        hintEntry.kind == "profile" &&
                        lowerStr(QString::fromStdString(hintEntry.author)) ==
                            subject) {
                        profileEntry = hintEntry;
                        profileKnown = true;
                    }
                }
                profileEntryId = profileKnown
                    ? QString::fromStdString(profileEntry.id) : hintId;
                profileName.clear();
                if (profileKnown) {
                    std::string pn;
                    std::string pnError;
                    if (cat::parseProfileEntryName(profileEntry.extra, pn,
                                                   pnError))
                        profileName = QString::fromStdString(pn);
                }
                if (profileName.isEmpty())
                    profileName = profileNames.value(subject).trimmed();
            };

            auto makeShareEntry = [&](const QString &id,
                                      const QString &sharer,
                                      const QString &subject,
                                      const QString &profileEntryId,
                                      const QString &profileName,
                                      bool profileKnown,
                                      const QString &note,
                                      const QString &via,
                                      qint64 timestamp,
                                      bool direct) {
                ContactShareEntry entry;
                entry.id = id;
                entry.sharerPk = sharer;
                entry.sharerName = nameFor(sharer);
                entry.subjectPk = subject;
                entry.profileName = profileName;
                entry.profileEntryId = profileEntryId;
                entry.profileEntryKnown = profileKnown;
                entry.note = note;
                entry.via = via;
                entry.timestamp = timestamp;
                entry.self = sharer == selfPk;
                entry.fromContact = !entry.self && contactNames.contains(sharer);
                entry.trusted = entry.fromContact;
                entry.subjectIsContact =
                    subject == selfPk || contactNames.contains(subject);
                entry.subjectName = profileName;
                if (entry.subjectName.isEmpty() &&
                    contactNames.contains(subject))
                    entry.subjectName = contactNames.value(subject);
                if (entry.subjectName.isEmpty())
                    entry.subjectName = subject.left(8);
                Q_UNUSED(direct);
                return entry;
            };

            QVector<ContactShareEntry> candidates;
            std::vector<cat::FeedEntry> share_entries;
            cat::FeedCursor share_next;
            std::string share_error;
            if (catalog.store().pageFeedKind("contact_share", 200,
                                             cat::FeedCursor(), share_entries,
                                             share_next, share_error)) {
                for (const cat::FeedEntry &e : share_entries) {
                    const QString shareId = QString::fromStdString(e.id);
                    if (dismissedShares.contains(shareId))
                        continue;
                    cat::ContactShareInfo info;
                    std::string parse_error;
                    if (!cat::parseContactShareExtra(e.extra, info, parse_error))
                        continue;
                    const QString sharer = lowerStr(QString::fromStdString(e.author));
                    const QString subject = lowerStr(QString::fromStdString(info.subject));
                    QString profileEntryId;
                    QString profileName;
                    bool profileKnown = false;
                    lookupProfile(subject,
                                  QString::fromStdString(info.profile_entry_id),
                                  profileEntryId, profileName, profileKnown);
                    if (!profileKnown && !info.profile_entry_id.empty())
                        profileEntryId = QString::fromStdString(info.profile_entry_id);
                    if (!info.device_directory.empty()) {
                        OwnDeviceDirectoryState dir;
                        QString dirError;
                        const QByteArray raw =
                            QByteArray::fromStdString(info.device_directory);
                        if (OwnDeviceSyncCodec::verifyDeviceDirectory(
                                raw, subject, dir, dirError)) {
                            directoriesToApply.append({subject, raw});
                        }
                    }
                    ContactShareEntry entry = makeShareEntry(
                        shareId, sharer, subject, profileEntryId, profileName,
                        profileKnown, QString::fromStdString(info.note),
                        QString::fromStdString(info.via),
                        static_cast<qint64>(e.ts), false);
                    entry.deviceDirectoryKnown =
                        contactDirectories.contains(subject);
                    entry.deviceCount = contactDirectories.contains(subject)
                        ? contactDirectories.value(subject).activeDevices : 0;
                    candidates.append(entry);
                }
            }
            for (auto it = directShares.constBegin();
                 it != directShares.constEnd(); ++it) {
                const DirectContactShareRecord &rec = it.value();
                if (dismissedShares.contains(rec.id))
                    continue;
                QString profileEntryId;
                QString profileName;
                bool profileKnown = false;
                lookupProfile(rec.subject, rec.profileEntryId, profileEntryId,
                              profileName, profileKnown);
                if (!profileKnown && !rec.profileEntryId.isEmpty()) {
                    profileKnown = !rec.profileEntryRaw.isEmpty() ||
                                   !rec.profileName.isEmpty();
                    profileEntryId = rec.profileEntryId;
                    if (profileName.isEmpty())
                        profileName = rec.profileName;
                }
                ContactShareEntry entry = makeShareEntry(
                    rec.id, rec.sharer, rec.subject, profileEntryId,
                    profileName, profileKnown, rec.note, rec.via,
                    rec.timestamp, true);
                entry.deviceDirectoryKnown =
                    contactDirectories.contains(rec.subject);
                entry.deviceCount = contactDirectories.contains(rec.subject)
                    ? contactDirectories.value(rec.subject).activeDevices : 0;
                candidates.append(entry);
            }
            std::sort(candidates.begin(), candidates.end(),
                      [](const ContactShareEntry &a,
                         const ContactShareEntry &b) {
                          if (a.timestamp != b.timestamp)
                              return a.timestamp > b.timestamp;
                          return a.id > b.id;
                      });
            QSet<QString> seenShares;
            for (const ContactShareEntry &entry : candidates) {
                if (contactShares.size() >= 100)
                    break;
                const QString key = entry.sharerPk + QStringLiteral(":") +
                                    entry.subjectPk;
                if (seenShares.contains(key))
                    continue;
                seenShares.insert(key);
                contactShares.append(entry);
            }
        }

        QHash<QString, QString> discoveredContactNames;
        for (auto cit = contactNames.constBegin(); cit != contactNames.constEnd(); ++cit) {
            if (!cit.value().trimmed().isEmpty())
                continue;
            const QString pk = cit.key();
            QString pname = profileNames.value(pk).trimmed();
            if (pname.isEmpty()) {
                cat::FeedEntry profileEntry;
                std::string perr;
                if (catalog.store().latestEntryOfKind(pk.toStdString(), "profile",
                                                      profileEntry, perr) &&
                    profileEntry.kind == "profile" &&
                    lowerStr(QString::fromStdString(profileEntry.author)) == pk) {
                    std::string rawName;
                    if (cat::parseProfileEntryName(profileEntry.extra, rawName, perr))
                        pname = QString::fromStdString(rawName).trimmed();
                }
            }
            if (!pname.isEmpty())
                discoveredContactNames.insert(pk, pname);
        }

        QVariantList channelBlockList;
        QStringList channelBlockRawList;
        if (catalog.identityReady()) {
            std::vector<cat::StoredChannelBlock> blocks;
            std::string berr;
            if (catalog.store().listChannelBlocks(catalog.identity().identity_pk,
                                                  256, blocks, berr)) {
                for (const cat::StoredChannelBlock &sb : blocks) {
                    QVariantMap bm;
                    bm.insert(QStringLiteral("owner"),
                              QString::fromStdString(sb.record.owner));
                    bm.insert(QStringLiteral("action"),
                              QString::fromStdString(sb.record.action));
                    bm.insert(QStringLiteral("targetType"),
                              QString::fromStdString(sb.record.target_type));
                    bm.insert(QStringLiteral("target"),
                              QString::fromStdString(sb.record.target));
                    bm.insert(QStringLiteral("seq"),
                              static_cast<qint64>(sb.record.seq));
                    bm.insert(QStringLiteral("issuedAt"),
                              static_cast<qint64>(sb.record.issued_at));
                    channelBlockList.append(bm);
                    channelBlockRawList.append(QString::fromStdString(sb.raw));
                }
            }
        }
        QVariantList moderationAuditList;
        {
            std::vector<cat::ModerationAuditEntry> auditEntries;
            std::string aerr;
            if (catalog.store().listModerationAudit(80, "", "", "", "",
                                                    auditEntries, aerr)) {
                for (const cat::ModerationAuditEntry &e : auditEntries) {
                    QVariantMap em;
                    em.insert(QStringLiteral("kind"),
                              QString::fromStdString(e.kind));
                    em.insert(QStringLiteral("action"),
                              QString::fromStdString(e.action));
                    em.insert(QStringLiteral("actor"),
                              QString::fromStdString(e.actor));
                    em.insert(QStringLiteral("postId"),
                              QString::fromStdString(e.post_id));
                    em.insert(QStringLiteral("activityId"),
                              QString::fromStdString(e.activity_id));
                    em.insert(QStringLiteral("targetAuthor"),
                              QString::fromStdString(e.target_author));
                    em.insert(QStringLiteral("channelTag"),
                              QString::fromStdString(e.channel_tag));
                    em.insert(QStringLiteral("timestamp"),
                              static_cast<qint64>(e.issued_at));
                    em.insert(QStringLiteral("seq"),
                              static_cast<qint64>(e.seq));
                    moderationAuditList.append(em);
                }
            }
        }
        QMetaObject::invokeMethod(this,
            [this, allPosts, visiblePosts, refs, sharedMedia, chatMediaInfo,
             selfProfileEntryId, catalogCollections, contactShares,
             directoriesToApply, discoveredContactNames, profileNames,
             moderationActionsByPost, moderationGrantsByPost,
             moderationAuditList, channelBlockList,
             channelBlockRawList, liveEventsCache]() mutable {
                m_feedPending = false;
                if (m_liveEvents != liveEventsCache) {
                    m_liveEvents = liveEventsCache;
                    emit liveChanged();
                }
                for (const auto &pair : directoriesToApply)
                    applyContactDirectorySnapshot(pair.first, pair.second);
                for (ContactShareEntry &entry : contactShares) {
                    auto dit = m_contactDirectories.constFind(entry.subjectPk);
                    entry.deviceDirectoryKnown =
                        dit != m_contactDirectories.constEnd();
                    entry.deviceCount =
                        dit != m_contactDirectories.constEnd()
                            ? dit->activeDevices : 0;
                }
                m_catalogMediaRefs = refs;
                m_sharedMedia = sharedMedia;
                emit sharedMediaChanged();
                m_messageMediaInfo = chatMediaInfo;
                m_moderationActionsByPost = moderationActionsByPost;
                m_moderationGrantsByPost = moderationGrantsByPost;
                if (m_moderationAudit != moderationAuditList) {
                    m_moderationAudit = moderationAuditList;
                    emit moderationAuditChanged();
                }
                if (m_channelBlocks != channelBlockList ||
                    m_channelBlockRecords != channelBlockRawList) {
                    m_channelBlocks = channelBlockList;
                    m_channelBlockRecords = channelBlockRawList;
                    emit channelBlocksChanged();
                }
                m_sharedContactSubjects.clear();
                for (const ContactShareEntry &entry : contactShares)
                    m_sharedContactSubjects.insert(entry.subjectPk);
                m_contactShares->setShares(contactShares);
                const bool published = !selfProfileEntryId.isEmpty();
                if (m_profileEntryId != selfProfileEntryId ||
                    m_profilePublished != published) {
                    m_profileEntryId = selfProfileEntryId;
                    m_profilePublished = published;
                    emit profilePublishedChanged();
                }
                m_torrents->replaceCatalogCollections(catalogCollections);
                m_catalogAllPosts.clear();
                for (const FeedPost &post : allPosts)
                    m_catalogAllPosts.insert(post.id, post);
                for (FeedPost &post : visiblePosts) {
                    post.links = previewLinksForText(post.text);
                    for (int ei = 0; ei < post.embedded.size(); ++ei) {
                        QVariantMap emb = post.embedded.at(ei).toMap();
                        emb.insert(QStringLiteral("links"),
                                   previewLinksForText(emb.value(QStringLiteral("text")).toString()));
                        post.embedded[ei] = emb;
                    }
                }
                bool peerNamesChanged = false;
                for (auto pit = profileNames.constBegin();
                     pit != profileNames.constEnd(); ++pit) {
                    const QString pk = lowerStr(pit.key());
                    const QString nm = pit.value().trimmed();
                    if (pk.isEmpty() || nm.isEmpty())
                        continue;
                    if (m_peerProfileNames.value(pk) != nm) {
                        m_peerProfileNames.insert(pk, nm);
                        peerNamesChanged = true;
                    }
                }
                bool contactNamesChanged = false;
                for (auto nit = discoveredContactNames.constBegin();
                     nit != discoveredContactNames.constEnd(); ++nit) {
                    const QString pk = nit.key();
                    if (!m_contactNames.value(pk).trimmed().isEmpty())
                        continue;
                    const QString nm = nit.value().trimmed();
                    if (nm.isEmpty())
                        continue;
                    m_contactNames[pk] = nm;
                    const QByteArray pkBytes = QByteArray::fromHex(pk.toLatin1());
                    const bool autoDl = m_contactAutoDownload.value(pk, false);
                    m_core->postAction([pkBytes, nm, autoDl](p2pp_daemon_t *d) {
                        p2pp_daemon_add_contact(
                            d, reinterpret_cast<const uint8_t *>(pkBytes.constData()),
                            nm.toUtf8().constData());
                        p2pp_daemon_set_contact_auto_download(
                            d, reinterpret_cast<const uint8_t *>(pkBytes.constData()),
                            autoDl ? 1 : 0);
                    });
                    contactNamesChanged = true;
                }
                if (contactNamesChanged || peerNamesChanged) {
                    rebuildConversationList();
                    refreshEndorsementSummary();
                    syncCurrentPeer();
                }
                if (contactNamesChanged) {
                    m_core->refreshContacts();
                    scheduleOwnStateSync();
                }
                m_feed->setPosts(visiblePosts);
                rebuildConversation();
                if (m_feedRefreshQueued) {
                    m_feedRefreshQueued = false;
                    QTimer::singleShot(0, this, &AppController::refreshFeed);
                }
            }, Qt::QueuedConnection);
    });
}

QString AppController::videoPosterUrl(const QString &source)
{
    return m_posters ? m_posters->posterUrl(source) : QString();
}

QString AppController::linkifyText(const QString &text) const
{
    return QString::fromStdString(peeria::links::linkifyHtml(text.toStdString()));
}

QString AppController::stripLinkPreviews(const QString &text) const
{
    return QString::fromStdString(
        peeria::links::stripLinksForDisplay(text.toStdString()));
}

void AppController::openTag(const QString &tag)
{
    std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    emit searchRequested(QStringLiteral("#") +
                         QString::fromStdString(canon));
}

void AppController::openExternalUrl(const QString &url)
{
    const QString trimmed = url.trimmed();
    if (trimmed.startsWith(QStringLiteral("peeria-tag:"), Qt::CaseInsensitive)) {
        openTag(trimmed.mid(QStringLiteral("peeria-tag:").size()));
        return;
    }
    std::string err;
    if (!peeria::links::isSafeHttpUrl(trimmed.toStdString(), &err)) {
        toast(QStringLiteral("Refusing to open link: %1")
                  .arg(QString::fromStdString(err)));
        return;
    }
    if (!QDesktopServices::openUrl(QUrl(url.trimmed())))
        toast(QStringLiteral("Could not open the link in your browser"));
}

void AppController::requestLinkPreview(const QString &url)
{
    if (!m_linkPreviewService || url.trimmed().isEmpty())
        return;
    m_linkPreviewService->requestPreview(url.trimmed(), true);
}

void AppController::playVideoLink(const QString &url)
{
    const QString clean = url.trimmed();
    if (clean.isEmpty())
        return;
    std::string err;
    if (!peeria::links::isSafeHttpUrl(clean.toStdString(), &err)) {
        toast(QStringLiteral("Refusing to play link: %1").arg(QString::fromStdString(err)));
        return;
    }
    toast(QStringLiteral("Opening video…"));
    if (!m_videoResolver) return;
    m_videoResolver->resolve(clean);
}

void AppController::setLinkPreviewsEnabled(bool enabled)
{
    if (m_linkPreviewsEnabled == enabled)
        return;
    m_linkPreviewsEnabled = enabled;
    if (m_linkPreviewService)
        m_linkPreviewService->setEnabled(enabled);
    saveLinkPreviewSettings();
    emit linkPreviewsChanged();
    if (!m_linkPreviewsEnabled)
        return;
    refreshFeed();
    rebuildConversation();
}

void AppController::loadLinkPreviewSettings()
{
#ifdef PEERIA_FDROID
    /* F-Droid builds are opt-in for link previews so opening the app does not
       automatically contact third-party sites before the user enables it. */
    m_linkPreviewsEnabled = false;
#else
    m_linkPreviewsEnabled = true;
#endif
    QFile f(m_dataDir + QStringLiteral("/link_previews.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject() &&
            doc.object().contains(QStringLiteral("enabled")))
            m_linkPreviewsEnabled = doc.object().value(QStringLiteral("enabled")).toBool(m_linkPreviewsEnabled);
    }
    if (m_linkPreviewService)
        m_linkPreviewService->setEnabled(m_linkPreviewsEnabled);
}

void AppController::saveLinkPreviewSettings() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), m_linkPreviewsEnabled);
    QFile f(m_dataDir + QStringLiteral("/link_previews.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

void AppController::loadAppPreferences()
{
    m_expertMode = false;
    m_identityAnchor = QStringLiteral("devices");
    m_channelCacheLimit = 100;
    m_channelRelayProxy.clear();
    QFile f(m_dataDir + QStringLiteral("/app_preferences.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("expert_mode")))
                m_expertMode = obj.value(QStringLiteral("expert_mode")).toBool(false);
            if (obj.contains(QStringLiteral("icon_only_buttons")))
                m_iconOnlyButtons =
                    obj.value(QStringLiteral("icon_only_buttons")).toBool(m_iconOnlyButtons);
            if (obj.contains(QStringLiteral("discoverable_hashtag_posts")))
                m_discoverableHashtagPosts =
                    obj.value(QStringLiteral("discoverable_hashtag_posts")).toBool(false);
            if (obj.contains(QStringLiteral("search_messages_enabled")))
                m_searchMessagesEnabled =
                    obj.value(QStringLiteral("search_messages_enabled")).toBool(false);
            if (obj.contains(QStringLiteral("dht_read_only")))
                m_dhtReadOnly =
                    obj.value(QStringLiteral("dht_read_only")).toBool(false);
            if (obj.contains(QStringLiteral("channel_cache_limit"))) {
                const int lim = obj.value(QStringLiteral("channel_cache_limit")).toInt(100);
                m_channelCacheLimit = qBound(10, lim, 2000);
            }
            if (obj.contains(QStringLiteral("channel_relay_proxy")))
                m_channelRelayProxy =
                    obj.value(QStringLiteral("channel_relay_proxy")).toString().trimmed();
            const QString savedAnchor =
                obj.value(QStringLiteral("identity_anchor")).toString().trimmed().toLower();
            if (savedAnchor == QLatin1String("server"))
                m_identityAnchor = QStringLiteral("server");
            else if (savedAnchor == QLatin1String("devices"))
                m_identityAnchor = QStringLiteral("devices");
            m_primaryP2pHost =
                obj.value(QStringLiteral("primary_p2p_host")).toString().trimmed();
            m_primaryP2pPort =
                obj.value(QStringLiteral("primary_p2p_port")).toInt(0);
        }
    }
}

void AppController::saveAppPreferences() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject obj;
    obj.insert(QStringLiteral("expert_mode"), m_expertMode);
    obj.insert(QStringLiteral("icon_only_buttons"), m_iconOnlyButtons);
    obj.insert(QStringLiteral("discoverable_hashtag_posts"), m_discoverableHashtagPosts);
    obj.insert(QStringLiteral("search_messages_enabled"), m_searchMessagesEnabled);
    obj.insert(QStringLiteral("dht_read_only"), m_dhtReadOnly);
    obj.insert(QStringLiteral("channel_cache_limit"), m_channelCacheLimit);
    obj.insert(QStringLiteral("channel_relay_proxy"), m_channelRelayProxy);
    obj.insert(QStringLiteral("identity_anchor"), m_identityAnchor);
    obj.insert(QStringLiteral("primary_p2p_host"), m_primaryP2pHost);
    obj.insert(QStringLiteral("primary_p2p_port"), m_primaryP2pPort);
    QFile f(m_dataDir + QStringLiteral("/app_preferences.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
}

void AppController::setExpertMode(bool enabled)
{
    if (m_expertMode == enabled)
        return;
    m_expertMode = enabled;
    saveAppPreferences();
    emit expertModeChanged();
}

void AppController::setIconOnlyButtons(bool enabled)
{
    if (m_iconOnlyButtons == enabled)
        return;
    m_iconOnlyButtons = enabled;
    saveAppPreferences();
    emit iconOnlyButtonsChanged();
}

void AppController::setDiscoverableHashtagPosts(bool enabled)
{
    if (m_discoverableHashtagPosts == enabled)
        return;
    m_discoverableHashtagPosts = enabled;
    saveAppPreferences();
    emit discoverabilityChanged();
}

void AppController::setSearchMessagesEnabled(bool enabled)
{
    if (m_searchMessagesEnabled == enabled)
        return;
    m_searchMessagesEnabled = enabled;
    saveAppPreferences();
    emit searchMessagesChanged();
}

void AppController::setDhtReadOnly(bool enabled)
{
    if (m_dhtReadOnly == enabled)
        return;
    m_dhtReadOnly = enabled;
    saveAppPreferences();
    if (m_core)
        m_core->setDhtReadOnly(enabled);
    emit dhtReadOnlyChanged();
    toast(enabled ? QStringLiteral("Read-only DHT mode enabled")
                  : QStringLiteral("Read-only DHT mode disabled"));
}

void AppController::saveVersionCheckResult() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject obj;
    obj.insert(QStringLiteral("current_version"), QStringLiteral(PEERIA_VERSION));
    obj.insert(QStringLiteral("latest_version"), m_latestVersion);
    obj.insert(QStringLiteral("update_available"), m_updateAvailable);
    obj.insert(QStringLiteral("status"), m_versionCheckStatus);
    obj.insert(QStringLiteral("update_url"), m_updateUrl);
    obj.insert(QStringLiteral("source_url"), m_versionSourceUrl);
    obj.insert(QStringLiteral("checked_at"),
               static_cast<qint64>(QDateTime::currentSecsSinceEpoch()));
    QFile f(m_dataDir + QStringLiteral("/version_check.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::checkForUpdates()
{
    if (m_versionCheckBusy)
        return;
#ifdef PEERIA_FDROID
    if (qEnvironmentVariable("PEERIA_VERSION_CHECK_URL").trimmed().isEmpty()) {
        m_versionCheckStatus = QStringLiteral("Updates are managed by F-Droid");
        emit versionCheckChanged();
        return;
    }
#endif
    m_versionCheckBusy = true;
    m_versionCheckStatus = QStringLiteral("Checking for updates…");
    emit versionCheckChanged();
    if (!m_versionNam)
        m_versionNam = new QNetworkAccessManager(this);
    /* The latest published GitHub Release is the canonical version source of
       truth so builds tagged ahead of release publication are not advertised
       before their assets exist; the env override is for tests/private mirrors. */
    QString url = qEnvironmentVariable("PEERIA_VERSION_CHECK_URL").trimmed();
    if (url.isEmpty())
        url = QStringLiteral("https://api.github.com/repos/antzi/p2pp/releases/latest");
    m_versionSourceUrl = url;
    QUrl parsed(url);
    if (!parsed.isValid() || parsed.host().isEmpty() ||
        (parsed.scheme() != QLatin1String("http") &&
         parsed.scheme() != QLatin1String("https"))) {
        m_versionCheckBusy = false;
        m_versionCheckStatus = QStringLiteral("Update check URL is invalid");
        emit versionCheckChanged();
        return;
    }
    QNetworkRequest req(parsed);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Peeria-Desktop/" PEERIA_VERSION);
    req.setRawHeader("Accept",
                     "application/vnd.github+json, text/plain;q=0.9, */*;q=0.8");
    req.setTransferTimeout(7000);
    QNetworkReply *reply = m_versionNam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        m_versionCheckBusy = false;
        reply->deleteLater();
        const int httpStatus = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        m_latestVersion.clear();
        if (reply->error() != QNetworkReply::NoError ||
            httpStatus < 200 || httpStatus >= 300) {
            m_versionCheckStatus =
                QStringLiteral("Could not check for updates (offline or service unavailable)");
            m_updateAvailable = false;
            saveVersionCheckResult();
            emit versionCheckChanged();
            return;
        }
        QString latest;
        bool release_not_available = false;
        const QByteArray trimmed = raw.trimmed();
        if (trimmed.startsWith('{')) {
            QJsonParseError perr;
            const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &perr);
            if (perr.error == QJsonParseError::NoError && doc.isObject()) {
                const QJsonObject obj = doc.object();
                const bool draft = obj.value(QStringLiteral("draft")).toBool(false);
                const bool prerelease =
                    obj.value(QStringLiteral("prerelease")).toBool(false);
                const bool empty_assets =
                    obj.contains(QStringLiteral("assets")) &&
                    obj.value(QStringLiteral("assets")).isArray() &&
                    obj.value(QStringLiteral("assets")).toArray().isEmpty();
                if (draft || prerelease || empty_assets) {
                    release_not_available = true;
                } else {
                    latest = obj.value(QStringLiteral("latest_version")).toString(
                        obj.value(QStringLiteral("version")).toString(
                            obj.value(QStringLiteral("tag_name")).toString()));
                }
            }
        } else {
            latest = QString::fromUtf8(trimmed)
                         .section(QLatin1Char('\n'), 0, 0)
                         .trimmed();
        }
        if (latest.startsWith(QLatin1Char('v')) ||
            latest.startsWith(QLatin1Char('V')))
            latest.remove(0, 1);
        if (release_not_available || latest.isEmpty()) {
            m_versionCheckStatus = release_not_available
                ? QStringLiteral("Latest release is not available for download yet")
                : QStringLiteral("Could not parse latest version information");
            m_updateAvailable = false;
            saveVersionCheckResult();
            emit versionCheckChanged();
            return;
        }
        QVector<int> parts;
        if (!parseVersionParts(latest, parts)) {
            m_versionCheckStatus =
                QStringLiteral("Could not parse latest version information");
            m_updateAvailable = false;
            saveVersionCheckResult();
            emit versionCheckChanged();
            return;
        }
        const QString current = QStringLiteral(PEERIA_VERSION);
        const QString envUpdate = qEnvironmentVariable("PEERIA_UPDATE_URL").trimmed();
        if (!envUpdate.isEmpty())
            m_updateUrl = envUpdate;
        m_latestVersion = latest;
        const int cmp = compareVersionParts(current, latest);
        m_updateAvailable = cmp < 0;
        if (m_updateAvailable) {
            m_versionCheckStatus =
                QStringLiteral("Update available: v%1 (you have v%2)")
                    .arg(latest, current);
            toast(QStringLiteral("Update available: v%1 (you have v%2)")
                      .arg(latest, current));
        } else if (cmp == 0) {
            m_versionCheckStatus =
                QStringLiteral("You are running the latest version (v%1)").arg(current);
        } else {
            m_versionCheckStatus =
                QStringLiteral("Development build v%1 (latest release v%2)")
                    .arg(current, latest);
        }
        saveVersionCheckResult();
        emit versionCheckChanged();
    });
}

void AppController::refreshRetentionSettings()
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction([this](p2pp_daemon_t *, cat::CatalogClient &catalog) {
        const std::string json = catalog.retentionSettingsJson();
        const std::string role_json = catalog.retentionNodeSettingsJson();
        const std::string inv_sync = catalog.retentionInventorySyncJson();
        const std::string inv_agg = catalog.retentionInventoryJson();
        QMetaObject::invokeMethod(this, [this, json, role_json, inv_sync, inv_agg]() {
            m_retentionSettingsJson = QString::fromStdString(json).trimmed();
            QJsonParseError rerr;
            const QJsonDocument rdoc = QJsonDocument::fromJson(
                QByteArray::fromStdString(role_json), &rerr);
            if (rerr.error == QJsonParseError::NoError && rdoc.isObject()) {
                const QString role = rdoc.object().value(QStringLiteral("role")).toString();
                if (role == QLatin1String("archive") ||
                    role == QLatin1String("opportunistic") ||
                    role == QLatin1String("limited"))
                    m_retentionRole = role;
            }
            m_retentionInventorySyncJson =
                QString::fromStdString(inv_sync).trimmed();
            m_retentionInventoryJson =
                QString::fromStdString(inv_agg).trimmed();
            if (m_retentionStatus.isEmpty())
                m_retentionStatus = QStringLiteral("Retention defaults and overrides (JSON)");
            emit retentionSettingsChanged();
            if (m_delegatedDevice)
                scheduleOwnStateSync();
        }, Qt::QueuedConnection);
    });
}

void AppController::saveRetentionPolicyJson(const QString &jsonText)
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    const std::string raw = jsonText.toStdString();
    m_core->postCatalogAction([this, raw](p2pp_daemon_t *, cat::CatalogClient &catalog) {
        std::string response, err;
        const bool ok = catalog.applyRetentionPolicyRequest(raw, response, err);
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, response]() {
            if (ok) {
                m_retentionSettingsJson =
                    QString::fromStdString(response).trimmed();
                m_retentionStatus = QStringLiteral("Retention policy saved");
                emit retentionSettingsChanged();
                scheduleOwnStateSync();
                toast(QStringLiteral("Retention policy saved"));
            } else {
                m_retentionStatus =
                    QStringLiteral("Retention policy error: %1").arg(message);
                emit retentionSettingsChanged();
                toast(QStringLiteral("Retention policy failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::saveRetentionOverrideJson(const QString &scope,
                                               const QString &id,
                                               const QString &overrideJson)
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(
        overrideJson.toUtf8(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        toast(QStringLiteral("Override must be a JSON object"));
        return;
    }
    QJsonObject obj = doc.object();
    obj.insert(QStringLiteral("scope"), scope.trimmed().toLower());
    obj.insert(QStringLiteral("id"), id.trimmed().toLower());
    const std::string raw =
        QJsonDocument(obj).toJson(QJsonDocument::Compact).toStdString();
    m_core->postCatalogAction([this, raw](p2pp_daemon_t *, cat::CatalogClient &catalog) {
        std::string response, err;
        const bool ok = catalog.applyRetentionOverrideRequest(raw, response, err);
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, response]() {
            if (ok) {
                m_retentionSettingsJson =
                    QString::fromStdString(response).trimmed();
                m_retentionStatus = QStringLiteral("Retention override saved");
                emit retentionSettingsChanged();
                scheduleOwnStateSync();
                toast(QStringLiteral("Retention override saved"));
            } else {
                m_retentionStatus =
                    QStringLiteral("Retention override error: %1").arg(message);
                emit retentionSettingsChanged();
                toast(QStringLiteral("Retention override failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::clearRetentionConflicts()
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    m_core->postCatalogAction([this](p2pp_daemon_t *, cat::CatalogClient &catalog) {
        std::string response, err;
        const bool ok = catalog.clearRetentionConflictsRequest(response, err);
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, response]() {
            if (ok) {
                m_retentionSettingsJson =
                    QString::fromStdString(response).trimmed();
                m_retentionStatus = QStringLiteral("Retention conflicts dismissed");
                emit retentionSettingsChanged();
                scheduleOwnStateSync();
                toast(QStringLiteral("Retention conflicts dismissed"));
            } else {
                m_retentionStatus =
                    QStringLiteral("Retention conflicts error: %1").arg(message);
                emit retentionSettingsChanged();
                toast(QStringLiteral("Could not dismiss retention conflicts: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::setRetentionRole(const QString &roleArg)
{
    const QString role = roleArg.trimmed().toLower();
    if (role != QLatin1String("archive") &&
        role != QLatin1String("opportunistic") &&
        role != QLatin1String("limited")) {
        toast(QStringLiteral("Unknown retention role"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QJsonObject body;
    body.insert(QStringLiteral("role"), role);
    const std::string raw =
        QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString();
    m_core->postCatalogAction([this, raw, role](p2pp_daemon_t *,
                                                cat::CatalogClient &catalog) {
        std::string response, err;
        const bool ok = catalog.applyRetentionNodeRequest(raw, response, err);
        const std::string inv_sync = catalog.retentionInventorySyncJson();
        const std::string inv_agg = catalog.retentionInventoryJson();
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(
            this, [this, ok, message, role, inv_sync, inv_agg]() {
                if (ok) {
                    m_retentionRole = role;
                    m_retentionInventorySyncJson =
                        QString::fromStdString(inv_sync).trimmed();
                    m_retentionInventoryJson =
                        QString::fromStdString(inv_agg).trimmed();
                    m_retentionStatus =
                        QStringLiteral("Retention node role saved");
                    emit retentionSettingsChanged();
                    scheduleOwnStateSync();
                    toast(QStringLiteral("Retention node role saved"));
                } else {
                    m_retentionStatus =
                        QStringLiteral("Retention node role error: %1").arg(message);
                    emit retentionSettingsChanged();
                    toast(QStringLiteral("Retention node role failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
    });
}

bool AppController::setIdentityAnchor(const QString &anchor)
{
    const QString normalized = anchor.trimmed().toLower();
    // "devices" (My devices — Device-held identity) and "server"
    // (A dedicated server — Server-held identity) are the only anchors.
    // Changing anchor requires explicit identity onboarding/migration; this
    // setter only persists a valid explicit selection for integration code.
    if (normalized != QLatin1String("devices") &&
        normalized != QLatin1String("server"))
        return false;
    if (m_identityAnchor == normalized)
        return true;
    m_identityAnchor = normalized;
    saveAppPreferences();
    emit identityAnchorChanged();
    return true;
}

bool AppController::backupLocalPrimaryIdentityForMigration()
{
    QDir().mkpath(m_dataDir);
    const QStringList files = {
        QStringLiteral("identity.seed"),
        QStringLiteral("root.seed"),
        QStringLiteral("identity.seed.enc"),
        QStringLiteral("root.seed.enc"),
        QStringLiteral("device_cert.json"),
        QStringLiteral("devices.json"),
        QStringLiteral("root_chain.json"),
        QStringLiteral("own_recovery_share.json"),
    };
    for (const QString &name : files) {
        const QString path = m_dataDir + QLatin1Char('/') + name;
        if (!QFileInfo::exists(path))
            continue;
        const QString backup = path + QStringLiteral(".pre-migration.bak");
        if (QFileInfo::exists(backup) && !QFile::remove(backup))
            return false;
        if (!QFile::rename(path, backup))
            return false;
    }
    return true;
}

void AppController::moveIdentityToServer(const QString &serverUrl,
                                         const QString &apiToken,
                                         const QString &deviceName)
{
    if (m_anchorMigrationBusy) {
        toast(QStringLiteral("Identity migration is already in progress"));
        return;
    }
    if (m_onboardingBusy) {
        m_anchorMigrationError = QStringLiteral(
            "Another pairing or onboarding request is already running");
        emit anchorMigrationChanged();
        return;
    }
    if (m_delegatedDevice || m_identityAnchor == QLatin1String("server")) {
        m_anchorMigrationError =
            QStringLiteral("This app already uses a dedicated server identity");
        emit anchorMigrationChanged();
        return;
    }
    if (m_identityPkHex.size() != 64) {
        m_anchorMigrationError = QStringLiteral("No device-held identity to migrate");
        emit anchorMigrationChanged();
        return;
    }
    QString url = serverUrl.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    QString token = apiToken.trimmed();
    if (token.isEmpty())
        token = qEnvironmentVariable("PEERIA_API_TOKEN").trimmed();
    const QUrl parsed(url);
    if (url.isEmpty() || !parsed.isValid() ||
        (parsed.scheme() != QLatin1String("http") &&
         parsed.scheme() != QLatin1String("https")) ||
        parsed.host().isEmpty()) {
        m_anchorMigrationError =
            QStringLiteral("Server URL must start with http:// or https://");
        emit anchorMigrationChanged();
        return;
    }
    if (token.isEmpty()) {
        m_anchorMigrationError = QStringLiteral("Server API token is required");
        emit anchorMigrationChanged();
        return;
    }
    QString name = deviceName.trimmed();
    if (name.isEmpty()) {
#ifdef Q_OS_ANDROID
        name = QStringLiteral("Android device");
#else
        name = QStringLiteral("Desktop device");
#endif
    }
    m_anchorMigrationBusy = true;
    m_anchorMigrationError.clear();
    m_anchorMigrationStatus = QStringLiteral("Checking server identity…");
    emit anchorMigrationChanged();

    pairGetJson(url + QStringLiteral("/api/state"), token,
                [this, url, token, name](bool ok, const QJsonObject &state,
                                         const QString &err) {
        if (!ok) {
            m_anchorMigrationBusy = false;
            m_anchorMigrationStatus.clear();
            m_anchorMigrationError =
                QStringLiteral("Could not reach the server: %1").arg(err);
            emit anchorMigrationChanged();
            return;
        }
        if (state.value(QStringLiteral("delegated_device")).toBool(false)) {
            m_anchorMigrationBusy = false;
            m_anchorMigrationStatus.clear();
            m_anchorMigrationError = QStringLiteral(
                "The target is a delegated device, not a root-holding Peeria Node server");
            emit anchorMigrationChanged();
            return;
        }
        const QString serverIdentity =
            state.value(QStringLiteral("identity_pk")).toString().trimmed().toLower();
        if (serverIdentity != m_identityPkHex.trimmed().toLower()) {
            m_anchorMigrationBusy = false;
            m_anchorMigrationStatus.clear();
#ifdef Q_OS_ANDROID
            m_anchorMigrationError = QStringLiteral(
                "That server has a different identity. Export the migration bundle from "
                "Peeria desktop, restore it on the server with peeria-recovery.py "
                "restore-bundle, start the server, then try again here.");
#else
            m_anchorMigrationError = QStringLiteral(
                "That server has a different identity. Export the migration bundle, "
                "restore it on the server (stopped server: peeria-recovery.py restore-bundle "
                "--bundle <file> --data-dir <server-data-dir> --force), start the server, "
                "then try again.");
#endif
            emit anchorMigrationChanged();
            return;
        }
        if (m_onboardingBusy) {
            m_anchorMigrationBusy = false;
            m_anchorMigrationStatus.clear();
            m_anchorMigrationError = QStringLiteral(
                "Another pairing or onboarding request is already running");
            emit anchorMigrationChanged();
            return;
        }
        m_anchorMigrationStatus = QStringLiteral(
            "Server holds this identity. Pairing this device as a delegated device…");
        emit anchorMigrationChanged();
        m_pairMigrate = true;
        startServerPairingWithSession(url, token, name, QString(), QString(),
                                      QString());
    });
}

void AppController::exportMigrationBundle(const QString &passphrase,
                                          const QString &targetUrl)
{
    if (m_delegatedDevice || m_identityAnchor == QLatin1String("server")) {
        toast(QStringLiteral("This app is already a delegated server device"));
        return;
    }
    if (passphrase.trimmed().isEmpty()) {
        toast(QStringLiteral("Enter a migration passphrase first"));
        return;
    }
#ifdef Q_OS_ANDROID
    Q_UNUSED(targetUrl);
    toast(QStringLiteral(
        "Export the migration bundle from the desktop app, restore it on the "
        "Peeria Node server, then use Move identity to server here."));
#else
    QString target = targetUrl.trimmed();
    if (target.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
        target = QUrl(target).toLocalFile();
    if (target.isEmpty()) {
        toast(QStringLiteral("Choose where to save the migration bundle"));
        return;
    }
    QStringList candidates;
#ifdef PEERIA_SOURCE_SCRIPTS_DIR
    candidates << QStringLiteral(PEERIA_SOURCE_SCRIPTS_DIR "/peeria-recovery.py");
#endif
    const QString appDir = QCoreApplication::applicationDirPath();
    candidates << appDir + QStringLiteral("/../share/peeria/scripts/peeria-recovery.py")
               << appDir + QStringLiteral("/scripts/peeria-recovery.py")
               << QStringLiteral("/usr/share/peeria/scripts/peeria-recovery.py")
               << QDir::currentPath() + QStringLiteral("/scripts/peeria-recovery.py");
    QString script;
    for (const QString &candidate : candidates) {
        if (QFileInfo::exists(candidate)) {
            script = candidate;
            break;
        }
    }
    if (script.isEmpty()) {
        m_anchorMigrationError =
            QStringLiteral("peeria-recovery.py helper was not found");
        emit anchorMigrationChanged();
        return;
    }
    QDir().mkpath(QFileInfo(target).absolutePath());
    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PEERIA_BACKUP_PASSPHRASE"), passphrase);
    proc.setProcessEnvironment(env);
    proc.start(QStringLiteral("python3"),
               {script, QStringLiteral("export-local-bundle"),
                QStringLiteral("--data-dir"), m_dataDir,
                QStringLiteral("--output"), target});
    if (!proc.waitForStarted(5000)) {
        m_anchorMigrationError =
            QStringLiteral("Could not start the migration helper");
        emit anchorMigrationChanged();
        return;
    }
    if (!proc.waitForFinished(60000)) {
        proc.kill();
        proc.waitForFinished(2000);
        m_anchorMigrationError =
            QStringLiteral("Migration bundle export timed out");
        emit anchorMigrationChanged();
        return;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0 ||
        !QFileInfo::exists(target)) {
        QString detail = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        if (detail.isEmpty())
            detail = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        m_anchorMigrationError =
            QStringLiteral("Migration bundle export failed: %1")
                .arg(detail.left(300));
        emit anchorMigrationChanged();
        return;
    }
    m_anchorMigrationError.clear();
    m_anchorMigrationStatus =
        QStringLiteral("Migration bundle saved to %1").arg(target);
    emit anchorMigrationChanged();
    toast(QStringLiteral("Migration bundle saved"));
#endif
}

void AppController::restartApp()
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Restart requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "restartApp",
        "(Landroid/app/Activity;)V",
        context);
#else
    const QString program = QCoreApplication::applicationFilePath();
    const QStringList args = QCoreApplication::arguments().mid(1);
    if (!QProcess::startDetached(program, args)) {
        toast(QStringLiteral("Could not restart Peeria; close and reopen it manually"));
        return;
    }
    QCoreApplication::quit();
#endif
}

void AppController::setPrimaryLinkStatus(const QString &status, bool connected)
{
    if (m_primaryLinkStatus == status && m_primaryLinkConnected == connected)
        return;
    m_primaryLinkStatus = status;
    m_primaryLinkConnected = connected;
    emit primaryLinkStatusChanged();
}

void AppController::setupRemotePrimaryLink()
{
    const bool hasController =
        m_workerController && m_workerController->configured();
    const bool hasDirect =
        !m_primaryP2pHost.isEmpty() && m_primaryP2pPort > 0;
    if (!m_daemonReady || !m_core || !m_core->isDelegatedDevice() ||
        m_identityAnchor != QLatin1String("server") ||
        (!hasController && !hasDirect)) {
        setPrimaryLinkStatus(QString(), false);
        if (m_primaryLinkTimer)
            m_primaryLinkTimer->stop();
        return;
    }
    if (!m_primaryNam)
        m_primaryNam = new QNetworkAccessManager(this);
    if (!m_primaryLinkTimer) {
        m_primaryLinkTimer = new QTimer(this);
        m_primaryLinkTimer->setInterval(8000);
        connect(m_primaryLinkTimer, &QTimer::timeout,
                this, &AppController::pollRemotePrimaryLink);
    }
    if (!m_primaryLinkTimer->isActive())
        m_primaryLinkTimer->start();
    pollRemotePrimaryLink();
}

void AppController::connectPrimaryP2p(const QString &host, int port)
{
    if (!m_daemonReady || !m_core || host.isEmpty() ||
        port <= 0 || port > 65535)
        return;
    QString p2pHost = qEnvironmentVariable("PEERIA_PRIMARY_P2P_HOST").trimmed();
    if (p2pHost.isEmpty())
        p2pHost = host;
    int p2pPort = qEnvironmentVariableIntValue("PEERIA_PRIMARY_P2P_PORT");
    if (p2pPort <= 0)
        p2pPort = port;
    if (p2pHost.isEmpty() || p2pPort <= 0 || p2pPort > 65535) {
        setPrimaryLinkStatus(
            QStringLiteral("Dedicated server did not advertise a P2P endpoint"),
            false);
        return;
    }
    const QString target = p2pHost + QLatin1Char(':') + QString::number(p2pPort);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (target == m_lastPrimaryP2pTarget &&
        nowMs - m_lastPrimaryP2pAttemptAt < 15000) {
        return;
    }
    m_lastPrimaryP2pTarget = target;
    m_lastPrimaryP2pAttemptAt = nowMs;
    uint8_t identityPk[32];
    if (p2pp_hex_to_bytes(m_identityPkHex.toLatin1().constData(),
                          identityPk, sizeof(identityPk)) != 0) {
        setPrimaryLinkStatus(QStringLiteral("Local identity key is invalid"), false);
        return;
    }
    QByteArray hostBytes = p2pHost.toUtf8();
    const QByteArray pkBytes(reinterpret_cast<const char *>(identityPk), 32);
    const int connectPort = p2pPort;
    m_core->postAction([this, pkBytes, hostBytes, connectPort, p2pHost](
                           p2pp_daemon_t *d) {
        uint8_t pk[32];
        std::memcpy(pk, pkBytes.constData(), 32);
        const bool connected = p2pp_daemon_has_peer_identity(d, pk) != 0;
        bool initiated = false;
        if (!connected)
            initiated = p2pp_daemon_connect_contact_addr(
                d, pk, hostBytes.constData(),
                static_cast<uint16_t>(connectPort)) == 0;
        QMetaObject::invokeMethod(this, [this, connected, initiated, p2pHost,
                                         connectPort]() {
            if (connected) {
                setPrimaryLinkStatus(
                    QStringLiteral("Connected to dedicated server repository"),
                    true);
            } else if (initiated) {
                setPrimaryLinkStatus(
                    QStringLiteral("Linking to dedicated server %1:%2…")
                        .arg(p2pHost).arg(connectPort),
                    false);
            } else {
                setPrimaryLinkStatus(
                    QStringLiteral("Could not reach dedicated server %1:%2")
                        .arg(p2pHost).arg(connectPort),
                    false);
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::pollRemotePrimaryLink()
{
    if (!m_daemonReady || !m_core || !m_core->isDelegatedDevice() ||
        m_identityAnchor != QLatin1String("server") || m_primaryLinkInFlight)
        return;
    if (!m_workerController || !m_workerController->configured()) {
        if (m_primaryP2pHost.isEmpty() || m_primaryP2pPort <= 0) {
            setPrimaryLinkStatus(
                QStringLiteral("Dedicated server connection is incomplete"),
                false);
            return;
        }
        connectPrimaryP2p(m_primaryP2pHost, m_primaryP2pPort);
        return;
    }
    const QUrl controllerUrl(m_workerController->url());
    const QString token = m_workerController->token();
    if (!controllerUrl.isValid() || controllerUrl.host().isEmpty() ||
        token.isEmpty()) {
        setPrimaryLinkStatus(QStringLiteral("Dedicated server connection is incomplete"),
                             false);
        return;
    }
    QUrl stateUrl = controllerUrl;
    QString path = stateUrl.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    stateUrl.setPath(path + QStringLiteral("/api/state"));
    stateUrl.setQuery(QString());
    QNetworkRequest req(stateUrl);
    req.setRawHeader("X-Peeria-Token", token.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);
    req.setTransferTimeout(6000);
    m_primaryLinkInFlight = true;
    QNetworkReply *reply = m_primaryNam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, controllerUrl]() {
        m_primaryLinkInFlight = false;
        reply->deleteLater();
        const int httpStatus = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        QJsonObject obj;
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isObject())
            obj = doc.object();
        if (reply->error() != QNetworkReply::NoError ||
            httpStatus < 200 || httpStatus >= 300) {
            QString detail = obj.value(QStringLiteral("error")).toString();
            if (detail.isEmpty())
                detail = reply->errorString();
            setPrimaryLinkStatus(
                QStringLiteral("Dedicated server unreachable: %1").arg(detail),
                false);
            return;
        }
        const QString primaryIdentity =
            obj.value(QStringLiteral("identity_pk")).toString().trimmed().toLower();
        if (primaryIdentity != m_identityPkHex) {
            setPrimaryLinkStatus(
                QStringLiteral("Dedicated server identity does not match this device"),
                false);
            return;
        }
        if (obj.value(QStringLiteral("delegated_device")).toBool(false)) {
            setPrimaryLinkStatus(
                QStringLiteral("Dedicated server is not the identity-holding primary"),
                false);
            return;
        }
        int listenPort = obj.value(QStringLiteral("listen_port")).toInt(0);
        QString p2pHost;
        int p2pPort = 0;
        // Optional explicit P2P address for reverse-proxied controllers:
        // controller.json may carry p2p_host/p2p_port, or the environment may
        // override them for testing/custom networks.
        QFile cf(m_dataDir + QStringLiteral("/controller.json"));
        if (cf.open(QIODevice::ReadOnly)) {
            const QJsonDocument cdoc = QJsonDocument::fromJson(cf.readAll());
            if (cdoc.isObject()) {
                const QJsonObject cobj = cdoc.object();
                p2pHost = cobj.value(QStringLiteral("p2p_host")).toString().trimmed();
                p2pPort = cobj.value(QStringLiteral("p2p_port")).toInt(0);
            }
        }
        const QString envHost =
            qEnvironmentVariable("PEERIA_PRIMARY_P2P_HOST").trimmed();
        if (!envHost.isEmpty())
            p2pHost = envHost;
        if (p2pHost.isEmpty())
            p2pHost = controllerUrl.host();
        const int envPort = qEnvironmentVariableIntValue("PEERIA_PRIMARY_P2P_PORT");
        if (envPort > 0)
            p2pPort = envPort;
        if (p2pPort <= 0)
            p2pPort = listenPort;
        if (p2pHost.isEmpty() || p2pPort <= 0 || p2pPort > 65535) {
            setPrimaryLinkStatus(
                QStringLiteral("Dedicated server did not advertise a P2P endpoint"),
                false);
            return;
        }
        connectPrimaryP2p(p2pHost, p2pPort);
    });
}

void AppController::startCoreAfterOnboarding()
{
    if (m_coreStarted || !m_core)
        return;
    m_coreStarted = true;
    m_core->start();
}

void AppController::finishOnboarding(const QString &anchor)
{
    setIdentityAnchor(anchor);
    QDir().mkpath(m_dataDir);
    QJsonObject obj;
    obj.insert(QStringLiteral("v"), 1);
    obj.insert(QStringLiteral("anchor"), anchor);
    obj.insert(QStringLiteral("completed_at"),
               static_cast<qint64>(QDateTime::currentSecsSinceEpoch()));
    QFile f(m_dataDir + QStringLiteral("/onboarding.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    m_onboardingRequired = false;
    m_onboardingBusy = false;
    m_onboardingError.clear();
    m_onboardingStatus.clear();
    emit onboardingChanged();
    startCoreAfterOnboarding();
}

void AppController::completeDeviceHeldOnboarding()
{
    if (m_onboardingBusy)
        return;
    finishOnboarding(QStringLiteral("devices"));
}

void AppController::pairPostJson(
    const QString &url, const QJsonObject &body, const QString &token,
    std::function<void(bool, const QJsonObject &, const QString &)> done)
{
    if (!m_pairNam)
        m_pairNam = new QNetworkAccessManager(this);
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json"));
    if (!token.isEmpty())
        req.setRawHeader("X-Peeria-Token", token.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);
    QNetworkReply *reply = m_pairNam->post(
        req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [reply, done]() {
        reply->deleteLater();
        const QByteArray raw = reply->readAll();
        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
        const QJsonObject obj = (perr.error == QJsonParseError::NoError && doc.isObject())
                                    ? doc.object() : QJsonObject();
        const int code = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || code < 200 || code >= 300) {
            QString msg = obj.value(QStringLiteral("error")).toString();
            if (msg.isEmpty())
                msg = reply->errorString();
            if (code > 0)
                msg = QStringLiteral("HTTP %1: %2").arg(code).arg(msg);
            done(false, obj, msg);
            return;
        }
        done(true, obj, QString());
    });
}

void AppController::pairGetJson(
    const QString &url, const QString &token,
    std::function<void(bool, const QJsonObject &, const QString &)> done)
{
    if (!m_pairNam)
        m_pairNam = new QNetworkAccessManager(this);
    QNetworkRequest req{QUrl(url)};
    if (!token.isEmpty())
        req.setRawHeader("X-Peeria-Token", token.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);
    QNetworkReply *reply = m_pairNam->get(req);
    connect(reply, &QNetworkReply::finished, this, [reply, done]() {
        reply->deleteLater();
        const QByteArray raw = reply->readAll();
        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
        const QJsonObject obj = (perr.error == QJsonParseError::NoError && doc.isObject())
                                    ? doc.object() : QJsonObject();
        const int code = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || code < 200 || code >= 300) {
            QString msg = obj.value(QStringLiteral("error")).toString();
            if (msg.isEmpty())
                msg = reply->errorString();
            if (code > 0)
                msg = QStringLiteral("HTTP %1: %2").arg(code).arg(msg);
            done(false, obj, msg);
            return;
        }
        done(true, obj, QString());
    });
}

void AppController::failServerPairing(const QString &message)
{
    const bool migrating = m_pairMigrate;
    if (m_pairPollTimer)
        m_pairPollTimer->stop();
    m_pairPollInFlight = false;
    m_onboardingBusy = false;
    m_onboardingStatus.clear();
    m_onboardingError = QStringLiteral("Could not link this device: %1")
                            .arg(message.isEmpty() ? QStringLiteral("pairing failed")
                                                   : message);
    if (migrating) {
        m_anchorMigrationBusy = false;
        m_anchorMigrationStatus.clear();
        m_anchorMigrationError = m_onboardingError;
    }
    if (!m_pairSeed.isEmpty()) {
        sodium_memzero(m_pairSeed.data(), static_cast<size_t>(m_pairSeed.size()));
        m_pairSeed.clear();
    }
    m_pairDevicePk.clear();
    m_pairEncPk.clear();
    m_pairServerUrl.clear();
    m_pairToken.clear();
    m_pairName.clear();
    m_pairRequestId.clear();
    m_pairSecret.clear();
    m_pairExpectedIdentity.clear();
    m_pairFromQr = false;
    m_pairMigrate = false;
    emit onboardingChanged();
    if (migrating)
        emit anchorMigrationChanged();
}

void AppController::completeServerPairing(const QJsonObject &status)
{
    if (m_pairPollTimer)
        m_pairPollTimer->stop();
    m_pairPollInFlight = false;
    const QJsonObject device = status.value(QStringLiteral("device")).toObject();
    const QString cert = device.value(QStringLiteral("cert")).toString();
    if (cert.isEmpty()) {
        failServerPairing(QStringLiteral("approved request did not include a device certificate"));
        return;
    }
    const QString approvedIdentity =
        status.value(QStringLiteral("identity_pk")).toString().trimmed().toLower();
    if (!m_pairExpectedIdentity.isEmpty() &&
        approvedIdentity != m_pairExpectedIdentity) {
        failServerPairing(QStringLiteral(
            "the server identity does not match the pairing QR code"));
        return;
    }
    QDir().mkpath(m_dataDir);
    auto writePrivate = [this](const QString &name, const QByteArray &data) -> bool {
        const QString path = m_dataDir + QLatin1Char('/') + name;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        if (f.write(data) != data.size())
            return false;
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        return true;
    };
    QJsonObject meta;
    meta.insert(QStringLiteral("v"), 1);
    meta.insert(QStringLiteral("token"), cert);
    meta.insert(QStringLiteral("identity_pk"),
                status.value(QStringLiteral("identity_pk")).toString());
    meta.insert(QStringLiteral("root_pk"),
                device.value(QStringLiteral("root_pk")).toString(
                    status.value(QStringLiteral("root_pk")).toString()));
    meta.insert(QStringLiteral("device_pk"), m_pairDevicePk);
    meta.insert(QStringLiteral("enc_pk"), m_pairEncPk);
    meta.insert(QStringLiteral("kind"),
                device.value(QStringLiteral("kind")).toString(m_pairKind));
    meta.insert(QStringLiteral("name"),
                device.value(QStringLiteral("name")).toString(m_pairName));
    meta.insert(QStringLiteral("issued_at"),
                device.value(QStringLiteral("issued_at")).toDouble(0));
    meta.insert(QStringLiteral("expires_at"),
                device.value(QStringLiteral("expires_at")).toDouble(0));
    meta.insert(QStringLiteral("serial"),
                device.value(QStringLiteral("serial")).toString());
    const QJsonArray chain = status.value(QStringLiteral("root_chain")).isArray()
        ? status.value(QStringLiteral("root_chain")).toArray()
        : QJsonArray();
    const bool migrating = m_pairMigrate;
    if (migrating && !backupLocalPrimaryIdentityForMigration()) {
        failServerPairing(QStringLiteral("could not back up the local root identity files"));
        return;
    }
    if (saveSeedBytes("device.seed",
                      reinterpret_cast<const uint8_t *>(m_pairSeed.constData())) != 0 ||
        !writePrivate(QStringLiteral("device_cert.json"),
                      QJsonDocument(meta).toJson(QJsonDocument::Indented) + "\n") ||
        !writePrivate(QStringLiteral("root_chain.json"),
                      QJsonDocument(chain).toJson(QJsonDocument::Compact) + "\n")) {
        failServerPairing(QStringLiteral("could not write device identity files"));
        return;
    }
    const QString serverUrl = m_pairServerUrl;
    const QString token = m_pairToken;
    const int listenPort = status.value(QStringLiteral("listen_port")).toInt(0);
    if (listenPort > 0 && !serverUrl.isEmpty()) {
        const QString host = QUrl(serverUrl).host();
        if (!host.isEmpty()) {
            m_primaryP2pHost = host;
            m_primaryP2pPort = listenPort;
            saveAppPreferences();
        }
    }
    m_onboardingBusy = false;
    m_onboardingError.clear();
    m_onboardingStatus.clear();
    if (!m_pairSeed.isEmpty()) {
        sodium_memzero(m_pairSeed.data(), static_cast<size_t>(m_pairSeed.size()));
        m_pairSeed.clear();
    }
    m_pairDevicePk.clear();
    m_pairEncPk.clear();
    m_pairServerUrl.clear();
    m_pairToken.clear();
    m_pairName.clear();
    m_pairRequestId.clear();
    m_pairSecret.clear();
    m_pairExpectedIdentity.clear();
    m_pairFromQr = false;
    m_pairMigrate = false;
    if (m_workerController && !serverUrl.isEmpty() && !token.isEmpty())
        m_workerController->setConnection(serverUrl, token);
    emit onboardingChanged();
    finishOnboarding(QStringLiteral("server"));
    if (migrating) {
        m_migrationRestartRequired = true;
        m_anchorMigrationBusy = false;
        m_anchorMigrationError.clear();
        m_anchorMigrationStatus = QStringLiteral(
            "Identity moved to the server. Restart Peeria to continue as a delegated device.");
        emit anchorMigrationChanged();
    }
}

void AppController::pollServerPairing()
{
    if (!m_onboardingBusy || m_pairRequestId.isEmpty() ||
        m_pairServerUrl.isEmpty() || m_pairPollInFlight)
        return;
    if (QDateTime::currentMSecsSinceEpoch() >= m_pairDeadlineMs) {
        failServerPairing(QStringLiteral("timed out waiting for approval (request_id=%1)")
                              .arg(m_pairRequestId));
        return;
    }
    m_pairPollInFlight = true;
    QString statusUrl = m_pairServerUrl +
        QStringLiteral("/api/devices/pair/requests/") + m_pairRequestId;
    if (!m_pairSecret.isEmpty())
        statusUrl += QStringLiteral("?secret=") + m_pairSecret;
    pairGetJson(statusUrl, m_pairToken, [this](bool ok, const QJsonObject &status,
                                               const QString &err) {
        m_pairPollInFlight = false;
        if (!m_onboardingBusy)
            return;
        if (!ok) {
            failServerPairing(QStringLiteral("could not check pairing status: %1")
                                  .arg(err));
            return;
        }
        const QString state = status.value(QStringLiteral("status")).toString();
        if (state == QLatin1String("approved")) {
            completeServerPairing(status);
        } else if (state == QLatin1String("rejected")) {
            failServerPairing(QStringLiteral("pairing request was rejected by the primary device"));
        }
    });
}

void AppController::completeServerHeldOnboarding(const QString &serverUrl,
                                                 const QString &apiToken,
                                                 const QString &deviceName)
{
    if (m_onboardingBusy)
        return;
    const QString url = serverUrl.trimmed();
    QString token = apiToken.trimmed();
    if (token.isEmpty())
        token = qEnvironmentVariable("PEERIA_API_TOKEN").trimmed();
    const QString name = deviceName.trimmed().isEmpty()
#ifdef Q_OS_ANDROID
        ? QStringLiteral("Android device") : deviceName.trimmed();
#else
        ? QStringLiteral("Desktop device") : deviceName.trimmed();
#endif
    const QUrl parsed(url);
    if (url.isEmpty() || !parsed.isValid() ||
        (parsed.scheme() != QLatin1String("http") &&
         parsed.scheme() != QLatin1String("https")) ||
        parsed.host().isEmpty()) {
        m_onboardingError = QStringLiteral(
            "Server URL must start with http:// or https://");
        emit onboardingChanged();
        return;
    }
    if (token.isEmpty()) {
        m_onboardingError = QStringLiteral("Server API token is required");
        emit onboardingChanged();
        return;
    }
    startServerPairing(url, token, name);
}

void AppController::startServerPairing(const QString &serverUrl,
                                       const QString &apiToken,
                                       const QString &deviceName)
{
    QString url = serverUrl.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    QString token = apiToken.trimmed();
    if (token.isEmpty())
        token = qEnvironmentVariable("PEERIA_API_TOKEN").trimmed();
    const QString name = deviceName.trimmed().isEmpty()
#ifdef Q_OS_ANDROID
        ? QStringLiteral("Android device") : deviceName.trimmed();
#else
        ? QStringLiteral("Desktop device") : deviceName.trimmed();
#endif
    const QUrl parsed(url);
    if (url.isEmpty() || !parsed.isValid() ||
        (parsed.scheme() != QLatin1String("http") &&
         parsed.scheme() != QLatin1String("https")) ||
        parsed.host().isEmpty()) {
        m_onboardingError = QStringLiteral(
            "Server URL must start with http:// or https://");
        emit onboardingChanged();
        return;
    }
    if (token.isEmpty()) {
        m_onboardingError = QStringLiteral("Server API token is required");
        emit onboardingChanged();
        return;
    }
    startServerPairingWithSession(url, token, name, QString(), QString(),
                                  QString());
}

void AppController::startServerPairingWithSession(
    const QString &serverUrl, const QString &apiToken,
    const QString &deviceName, const QString &qrCode,
    const QString &qrSecret, const QString &expectedIdentity)
{
    if (m_onboardingBusy)
        return;
    QString url = serverUrl.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    const bool fromQr = !qrSecret.trimmed().isEmpty();
    QString token = apiToken.trimmed();
    if (!fromQr && token.isEmpty())
        token = qEnvironmentVariable("PEERIA_API_TOKEN").trimmed();
    if (fromQr)
        token.clear();
    const QString name = deviceName.trimmed().isEmpty()
#ifdef Q_OS_ANDROID
        ? QStringLiteral("Android device") : deviceName.trimmed();
#else
        ? QStringLiteral("Desktop device") : deviceName.trimmed();
#endif
    const QUrl parsed(url);
    if (url.isEmpty() || !parsed.isValid() ||
        (parsed.scheme() != QLatin1String("http") &&
         parsed.scheme() != QLatin1String("https")) ||
        parsed.host().isEmpty()) {
        m_onboardingError = QStringLiteral(
            "Server URL must start with http:// or https://");
        emit onboardingChanged();
        return;
    }
    if (!fromQr && token.isEmpty()) {
        m_onboardingError = QStringLiteral("Server API token is required");
        emit onboardingChanged();
        return;
    }
    if (fromQr) {
        const QString code = qrCode.trimmed().toLower();
        const QString secret = qrSecret.trimmed().toLower();
        bool codeOk = code.size() == 8;
        for (QChar c : code)
            if (!c.isDigit() && (c < QLatin1Char('a') || c > QLatin1Char('f')))
                codeOk = false;
        bool secretOk = secret.size() == 32;
        for (QChar c : secret)
            if (!c.isDigit() && (c < QLatin1Char('a') || c > QLatin1Char('f')))
                secretOk = false;
        if (!codeOk || !secretOk || expectedIdentity.size() != 64) {
            m_onboardingError = QStringLiteral("Pairing QR code is malformed");
            emit onboardingChanged();
            return;
        }
    }
    if (sodium_init() < 0) {
        m_onboardingError = QStringLiteral("libsodium initialization failed");
        emit onboardingChanged();
        return;
    }
    if (m_pairPollTimer) {
        m_pairPollTimer->stop();
        m_pairPollTimer->deleteLater();
        m_pairPollTimer = nullptr;
    }
    m_pairPollInFlight = false;
    m_onboardingBusy = true;
    m_onboardingError.clear();
    m_onboardingStatus = fromQr
        ? QStringLiteral("Submitting device pairing request from QR code…")
        : QStringLiteral("Linking this device to the dedicated server…");
    if (m_pairMigrate) {
        m_anchorMigrationBusy = true;
        m_anchorMigrationStatus = QStringLiteral(
            "Pairing this device with the server…");
        emit anchorMigrationChanged();
    }
    m_pairServerUrl = url;
    m_pairToken = token;
    m_pairName = name;
    m_pairSecret = fromQr ? qrSecret.trimmed().toLower() : QString();
    m_pairExpectedIdentity = fromQr
        ? expectedIdentity.trimmed().toLower()
        : (m_pairMigrate ? m_identityPkHex.trimmed().toLower() : QString());
    m_pairFromQr = fromQr;
#ifdef Q_OS_ANDROID
    m_pairKind = QStringLiteral("mobile");
#else
    m_pairKind = QStringLiteral("desktop");
#endif
    m_pairDeadlineMs = QDateTime::currentMSecsSinceEpoch() + 120000;
    emit onboardingChanged();

    if (m_pairSeed.size() != 32) {
        m_pairSeed = QByteArray(32, '\0');
        randombytes_buf(m_pairSeed.data(), static_cast<size_t>(m_pairSeed.size()));
    }
    unsigned char pk[32];
    unsigned char sk[64];
    unsigned char enc_pk[32];
    if (crypto_sign_seed_keypair(
            pk, sk,
            reinterpret_cast<const unsigned char *>(m_pairSeed.constData())) != 0 ||
        crypto_sign_ed25519_pk_to_curve25519(enc_pk, pk) != 0) {
        sodium_memzero(sk, sizeof(sk));
        failServerPairing(QStringLiteral("could not derive device key"));
        return;
    }
    sodium_memzero(sk, sizeof(sk));
    m_pairDevicePk = QByteArray(reinterpret_cast<const char *>(pk), 32).toHex();
    m_pairEncPk = QByteArray(reinterpret_cast<const char *>(enc_pk), 32).toHex();

    std::function<void(const QString &)> submitRequest;
    submitRequest = [this, url, token](const QString &codeValue) {
        QJsonObject request;
        request.insert(QStringLiteral("code"), codeValue);
        request.insert(QStringLiteral("device_pk"), m_pairDevicePk);
        request.insert(QStringLiteral("name"), m_pairName);
        request.insert(QStringLiteral("kind"), m_pairKind);
        if (!m_pairSecret.isEmpty())
            request.insert(QStringLiteral("secret"), m_pairSecret);
        pairPostJson(url + QStringLiteral("/api/devices/pair/request"), request,
                     token, [this, url, token](bool reqOk, const QJsonObject &req,
                                               const QString &reqErr) {
            if (!m_onboardingBusy)
                return;
            if (!reqOk) {
                failServerPairing(reqErr);
                return;
            }
            const QString requestId = req.value(QStringLiteral("request_id")).toString();
            if (requestId.isEmpty()) {
                failServerPairing(QStringLiteral("primary did not return a request_id"));
                return;
            }
            m_pairRequestId = requestId;
            auto beginPolling = [this]() {
                if (m_pairPollTimer) {
                    m_pairPollTimer->stop();
                    m_pairPollTimer->deleteLater();
                    m_pairPollTimer = nullptr;
                }
                m_pairPollTimer = new QTimer(this);
                m_pairPollTimer->setInterval(700);
                connect(m_pairPollTimer, &QTimer::timeout, this,
                        &AppController::pollServerPairing);
                m_pairPollTimer->start();
                pollServerPairing();
            };
            if (m_pairFromQr) {
                m_onboardingStatus = QStringLiteral(
                    "Pairing request submitted. Approve it on the primary device (Web UI → Settings → Devices & identity).");
                emit onboardingChanged();
                beginPolling();
                return;
            }
            QJsonObject approve;
            approve.insert(QStringLiteral("request_id"), requestId);
            pairPostJson(url + QStringLiteral("/api/devices/pair/approve"), approve,
                         token, [this, beginPolling](bool appOk, const QJsonObject &,
                                                     const QString &appErr) {
                if (!m_onboardingBusy)
                    return;
                if (!appOk) {
                    failServerPairing(appErr);
                    return;
                }
                m_onboardingStatus = m_pairFromQr
                    ? QStringLiteral("Pairing request submitted. Approve it on the primary device (Web UI → Settings → Devices & identity).")
                    : QStringLiteral("Device approved. Waiting for the server to issue credentials…");
                emit onboardingChanged();
                if (m_pairMigrate) {
                    m_anchorMigrationStatus = QStringLiteral(
                        "Device approved. Waiting for server credentials…");
                    emit anchorMigrationChanged();
                }
                beginPolling();
            });
        });
    };

    if (fromQr) {
        submitRequest(qrCode.trimmed().toLower());
        return;
    }
    pairPostJson(url + QStringLiteral("/api/devices/pair/start"), QJsonObject(),
                 token, [this, submitRequest](bool ok, const QJsonObject &start,
                                              const QString &err) {
        if (!m_onboardingBusy)
            return;
        if (!ok) {
            failServerPairing(err);
            return;
        }
        const QString code = start.value(QStringLiteral("code")).toString();
        if (code.isEmpty()) {
            failServerPairing(QStringLiteral("primary did not return a pairing code"));
            return;
        }
        submitRequest(code);
    });
}

QVariantMap AppController::storageStats() const
{
    QVariantMap out;
    qint64 total = 0;
    qint64 files = 0;
    QDirIterator it(m_dataDir, QDir::Files | QDir::Hidden,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (path == logFile())
            continue;
        const qint64 size = QFileInfo(path).size();
        if (size > 0) {
            total += size;
            ++files;
        }
        if (files > 20000)
            break;
    }
    const QFileInfo logInfo(logFile());
    const QFileInfo stateInfo(m_dataDir + QStringLiteral("/state.db"));
    const QFileInfo catalogInfo(m_dataDir + QStringLiteral("/catalog.db"));
    const QStorageInfo storage(m_dataDir);
    out.insert(QStringLiteral("data_bytes"), static_cast<qlonglong>(total));
    out.insert(QStringLiteral("log_bytes"),
               static_cast<qlonglong>(logInfo.exists() ? logInfo.size() : 0));
    out.insert(QStringLiteral("state_db_bytes"),
               static_cast<qlonglong>(stateInfo.exists() ? stateInfo.size() : 0));
    out.insert(QStringLiteral("catalog_db_bytes"),
               static_cast<qlonglong>(catalogInfo.exists() ? catalogInfo.size() : 0));
    out.insert(QStringLiteral("file_count"), static_cast<qlonglong>(files));
    out.insert(QStringLiteral("free_bytes"),
               static_cast<qlonglong>(storage.isValid() ? storage.bytesAvailable() : 0));
    out.insert(QStringLiteral("total_bytes"),
               static_cast<qlonglong>(storage.isValid() ? storage.bytesTotal() : 0));
    return out;
}

QString AppController::logTail(int maxLines) const
{
    QFile f(logFile());
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const qint64 limit = 128 * 1024;
    const qint64 size = f.size();
    if (size > limit)
        f.seek(size - limit);
    QString text = QString::fromUtf8(f.readAll());
    if (size > limit) {
        const int nl = text.indexOf(QLatin1Char('\n'));
        if (nl >= 0)
            text = text.mid(nl + 1);
    }
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const int bounded = qBound(1, maxLines, 400);
    if (lines.size() > bounded)
        return lines.mid(lines.size() - bounded).join(QLatin1Char('\n'));
    return lines.join(QLatin1Char('\n'));
}

void AppController::onLinkPreviewUpdated(const QString &url, const QVariantMap &preview)
{
    QVariantMap enriched = preview;
    enriched.insert(QStringLiteral("url"), url);
    if (m_feed)
        m_feed->updateLinkPreview(url, enriched);
    if (m_conversation)
        m_conversation->updateLinkPreview(url, enriched);
}

QVariantList AppController::previewLinksForText(const QString &text)
{
    QVariantList out;
    if (!m_linkPreviewService || text.trimmed().isEmpty())
        return out;
    const std::vector<std::string> urls =
        peeria::links::extractLinks(text.toStdString(), 4);
    for (const std::string &raw : urls) {
        const QString url = QString::fromStdString(
            peeria::links::normalizeUrlForCache(raw));
        m_linkPreviewService->requestPreview(url);
        QVariantMap item = m_linkPreviewService->preview(url);
        item.insert(QStringLiteral("url"), url);
        if (item.value(QStringLiteral("platform")).toString().isEmpty()) {
            peeria::links::LinkPlatform platform;
            if (peeria::links::detectVideoPlatform(raw, platform)) {
                item.insert(QStringLiteral("platform"), QString::fromStdString(platform.id));
                item.insert(QStringLiteral("platformLabel"), QString::fromStdString(platform.label));
                item.insert(QStringLiteral("videoId"), QString::fromStdString(platform.video_id));
                item.insert(QStringLiteral("mediaKind"), QString::fromStdString(platform.media_kind));
                item.insert(QStringLiteral("directMedia"), platform.direct_media);
            }
        }
        out.append(item);
    }
    return out;
}

QVariantMap AppController::localMediaPreview(const QString &path, const QString &name) const
{
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    QString displayName = name.trimmed();
    if (displayName.isEmpty())
        displayName = QFileInfo(cleanPath).fileName();
    if (displayName.isEmpty())
        displayName = QStringLiteral("file");
    const QFileInfo fi(cleanPath);
    const QString kind = kindForName(displayName);
    QVariantMap m;
    m.insert(QStringLiteral("name"), displayName);
    m.insert(QStringLiteral("kind"), kind);
    m.insert(QStringLiteral("mime"), mimeForName(displayName));
    m.insert(QStringLiteral("available"), fi.exists() && fi.isFile());
    m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(
        fi.exists() && fi.isFile() ? static_cast<qulonglong>(fi.size()) : 0));
    m.insert(QStringLiteral("filePath"), cleanPath);
    m.insert(QStringLiteral("fileUrl"),
             cleanPath.isEmpty() ? QString() : QUrl::fromLocalFile(cleanPath).toString());
    m.insert(QStringLiteral("textPreview"),
             (fi.exists() && fi.isFile() && kind == QLatin1String("text"))
                 ? readTextLimited(cleanPath, 8192)
                 : QString());
    return m;
}

void AppController::shareFile(const QString &path, const QString &name)
{
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    if (cleanPath.isEmpty()) {
        emit shareResult(QString(), QStringLiteral("No file selected"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        emit shareResult(QString(), QStringLiteral("The core is still starting up"));
        return;
    }
    QString display = sanitizeMediaName(name.trimmed());
    if (display == QLatin1String("file") && name.trimmed().isEmpty())
        display = sanitizeMediaName(QFileInfo(cleanPath).fileName());
    if (display.isEmpty())
        display = QStringLiteral("shared file");

    m_core->postCatalogAction([this, cleanPath, display](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) {
        const QFileInfo fi(cleanPath);
        if (!fi.isFile()) {
            QMetaObject::invokeMethod(this, [this]() {
                emit shareResult(QString(), QStringLiteral("The selected file does not exist"));
            }, Qt::QueuedConnection);
            return;
        }
        const QString safe = sanitizeMediaName(display);
        cat::ContentFileSource src;
        src.path = std::string("media/") + safe.toStdString();
        src.source_path = cleanPath.toStdString();
        src.mime = mimeForName(safe).toStdString();
        src.kind = kindForName(safe).toStdString();
        cat::CollectionManifest manifest;
        std::string err;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        const bool ok = catalog.publishLocalCollection(
            display.toStdString(), {src}, now, manifest, err);
        const QString result =
            ok ? QString::fromStdString(manifest.id) : QString();
        const QString error = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, result, error, display]() {
            emit shareResult(result, error);
            if (ok)
                toast(QStringLiteral("Sharing %1").arg(display));
            refreshFeed();
        }, Qt::QueuedConnection);
    });
}

void AppController::createPost(const QString &text, const QString &path, const QString &name)
{
    createPostAdvanced(text, path, name, QStringList(), QStringList(), QString());
}

int AppController::androidSeedLoadCallback(void *userdata, const char *name,
                                           uint8_t out[32])
{
    if (!userdata)
        return -1;
    return static_cast<AppController *>(userdata)->loadSeedBytes(name, out);
}

int AppController::androidSeedSaveCallback(void *userdata, const char *name,
                                           const uint8_t seed[32])
{
    if (!userdata)
        return -1;
    return static_cast<AppController *>(userdata)->saveSeedBytes(name, seed);
}

int AppController::loadSeedBytes(const char *name, uint8_t out[32])
{
    if (!name || !out)
        return -1;
#ifdef Q_OS_ANDROID
    if (!m_androidSeedContext)
        return -1;
    const QString seedName = QString::fromLatin1(name);
    QJniObject jname = QJniObject::fromString(seedName);
    QJniObject result = QJniObject::callStaticObjectMethod(
        "org/peeria/app/PeeriaSeedStore",
        "loadSeed",
        "(Landroid/content/Context;Ljava/lang/String;)[B",
        static_cast<jobject>(m_androidSeedContext),
        jname.object<jstring>());
    QJniEnvironment env;
    if (env.checkAndClearExceptions()) {
        qWarning("Android Keystore seed load failed for %s", name);
        return -1;
    }
    if (!result.isValid() || result.object<jobject>() == nullptr) {
        /* Seamless migration from raw seed files written by earlier builds. */
        QFile raw(m_dataDir + QLatin1Char('/') + seedName);
        if (!raw.exists())
            return 0;
        if (raw.size() != 32 || !raw.open(QIODevice::ReadOnly))
            return -1;
        const QByteArray data = raw.read(32);
        raw.close();
        if (data.size() != 32)
            return -1;
        if (saveSeedBytes(name,
                          reinterpret_cast<const uint8_t *>(data.constData())) != 0)
            return -1;
        raw.remove();
        std::memcpy(out, data.constData(), 32);
        return 1;
    }
    jbyteArray arr = static_cast<jbyteArray>(result.object<jobject>());
    if (env->GetArrayLength(arr) != 32)
        return -1;
    env->GetByteArrayRegion(arr, 0, 32, reinterpret_cast<jbyte *>(out));
    if (env.checkAndClearExceptions())
        return -1;
    return 1;
#else
    Q_UNUSED(name);
    Q_UNUSED(out);
    return -1;
#endif
}

int AppController::saveSeedBytes(const char *name, const uint8_t seed[32])
{
    if (!name || !seed)
        return -1;
#ifdef Q_OS_ANDROID
    if (!m_androidSeedContext)
        return -1;
    QJniEnvironment env;
    jbyteArray arr = env->NewByteArray(32);
    if (!arr)
        return -1;
    env->SetByteArrayRegion(arr, 0, 32,
                            reinterpret_cast<const jbyte *>(seed));
    QJniObject jname = QJniObject::fromString(QString::fromLatin1(name));
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaSeedStore",
        "saveSeed",
        "(Landroid/content/Context;Ljava/lang/String;[B)V",
        static_cast<jobject>(m_androidSeedContext),
        jname.object<jstring>(),
        arr);
    env->DeleteLocalRef(arr);
    if (env.checkAndClearExceptions()) {
        qWarning("Android Keystore seed save failed for %s", name);
        return -1;
    }
    return 0;
#else
    QDir().mkpath(m_dataDir);
    const QString path = m_dataDir + QLatin1Char('/') + QString::fromLatin1(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return -1;
    if (f.write(reinterpret_cast<const char *>(seed), 32) != 32)
        return -1;
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return 0;
#endif
}

void AppController::pickMediaFile(const QString &purpose)
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Document picker requires the Android activity"));
        return;
    }
    const int code = purpose == QLatin1String("message") ? 2 :
                     (purpose == QLatin1String("share") ? 3 :
                      (purpose == QLatin1String("comment") ? 4 : 1));
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "pickMedia",
        "(Landroid/app/Activity;I)V",
        context, code);
#else
    Q_UNUSED(purpose);
    toast(QStringLiteral("Document picker is only available in the Android app"));
#endif
}

void AppController::captureMediaPhoto(const QString &purpose)
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Camera capture requires the Android activity"));
        return;
    }
    const int code = purpose == QLatin1String("message") ? 2 :
                     (purpose == QLatin1String("share") ? 3 :
                      (purpose == QLatin1String("comment") ? 4 : 1));
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "capturePhoto",
        "(Landroid/app/Activity;I)V",
        context, code);
#else
    Q_UNUSED(purpose);
    toast(QStringLiteral("Camera capture is only available in the Android app"));
#endif
}

void AppController::pickAutoShareFolder()
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Folder picker requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity",
        "pickFolderTree",
        "(Landroid/app/Activity;)V",
        context);
#else
    toast(QStringLiteral("Folder picker is only available in the Android app"));
#endif
}

void AppController::openAndroidAppSettings()
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Android settings require the activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaBackgroundService",
        "openAppSettings",
        "(Landroid/app/Activity;)V",
        context);
#else
    toast(QStringLiteral("Android app settings are only available in the Android app"));
#endif
}

void AppController::openAndroidNotificationSettings()
{
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Android notification settings require the activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaBackgroundService",
        "openNotificationSettings",
        "(Landroid/app/Activity;)V",
        context);
#else
    toast(QStringLiteral("Android notification settings are only available in the Android app"));
#endif
}

void AppController::onAndroidFilePicked(int purpose, bool ok,
                                        const QString &path,
                                        const QString &name,
                                        const QString &error)
{
    const QString kind = purpose == 2 ? QStringLiteral("message") :
                         (purpose == 3 ? QStringLiteral("share") :
                          (purpose == 4 ? QStringLiteral("comment") :
                                          QStringLiteral("post")));
    if (ok && !path.isEmpty()) {
        emit mediaFilePicked(kind, path,
                             name.isEmpty() ? QFileInfo(path).fileName() : name);
    } else {
        emit mediaPickFailed(kind, error.isEmpty()
                                        ? QStringLiteral("Could not pick a file")
                                        : error);
    }
}

void AppController::onAndroidSharedContent(const QString &text,
                                           const QString &path,
                                           const QString &name)
{
    emit sharedContentReceived(text, path, name);
}

void AppController::onAndroidSharedContentBatch(const QString &text,
                                                const QStringList &paths,
                                                const QStringList &names)
{
    emit sharedContentBatchReceived(text, paths, names);
}

void AppController::onAndroidFolderPicked(const QString &path,
                                          const QString &name)
{
    emit folderPicked(path, name);
}

void AppController::onAndroidFolderPickFailed(const QString &error)
{
    emit folderPickFailed(error);
}

void AppController::createPostAdvanced(const QString &text, const QString &path,
                                       const QString &name,
                                       const QStringList &attachMediaInfohashes,
                                       const QStringList &attachPostIds,
                                       const QString &repostOfId)
{
    QStringList paths;
    QStringList names;
    if (!path.trimmed().isEmpty()) {
        paths.append(path);
        names.append(name);
    }
    createPostAdvancedMulti(text, paths, names, attachMediaInfohashes,
                            attachPostIds, repostOfId);
}

void AppController::createPostAdvancedMulti(const QString &text,
                                            const QStringList &paths,
                                            const QStringList &names,
                                            const QStringList &attachMediaInfohashes,
                                            const QStringList &attachPostIds,
                                            const QString &repostOfId,
                                            int discoverableOverride,
                                            const QString &commentPolicyOverride)
{
    QString body = text.trimmed();
    if (body.isEmpty() && paths.isEmpty() && attachMediaInfohashes.isEmpty() &&
        attachPostIds.isEmpty() && repostOfId.isEmpty()) {
        toast(QStringLiteral("Write something, attach media or share an item first"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QVector<QVariantMap> attached;
    for (const QString &key : attachMediaInfohashes) {
        auto it = m_catalogMediaRefs.constFind(key);
        if (it != m_catalogMediaRefs.constEnd())
            attached.append(it.value());
    }
    QJsonArray embeddedIds;
    for (const QString &pid : attachPostIds) {
        if (!pid.isEmpty())
            embeddedIds.append(pid);
    }

    const bool effectiveDiscoverable =
        discoverableOverride == 1 ? true :
        (discoverableOverride == 0 ? false : m_discoverableHashtagPosts);
    QString effectiveCommentPolicy = commentPolicyOverride.trimmed().toLower();
    if (effectiveCommentPolicy.isEmpty() ||
        effectiveCommentPolicy == QLatin1String("account") ||
        effectiveCommentPolicy == QLatin1String("default")) {
        effectiveCommentPolicy = m_commentPolicy;
    } else {
        peeria::peer::AudiencePolicy parsed;
        std::string perr;
        if (peeria::peer::parseAudiencePolicyName(
                effectiveCommentPolicy.toStdString(), parsed, perr)) {
            effectiveCommentPolicy =
                QString::fromStdString(peeria::peer::audiencePolicyName(parsed));
        } else {
            effectiveCommentPolicy = m_commentPolicy;
        }
    }
    m_core->postCatalogAction(
        [this, body, paths, names, attached, embeddedIds, repostOfId,
         effectiveDiscoverable, effectiveCommentPolicy](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::vector<cat::FeedMediaRef> refs;
            std::string err;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            QString localError;
            if (!publishLocalMediaFiles(catalog, paths, names, now, refs,
                                        localError)) {
                QMetaObject::invokeMethod(this, [this, localError]() {
                    toast(QStringLiteral("Failed to share media: %1").arg(localError));
                }, Qt::QueuedConnection);
                return;
            }
            for (const QVariantMap &m : attached) {
                cat::FeedMediaRef ref;
                ref.collection = m.value(QStringLiteral("collection")).toString().toStdString();
                ref.path = m.value(QStringLiteral("path")).toString().toStdString();
                ref.name = m.value(QStringLiteral("name")).toString().toStdString();
                ref.size = m.value(QStringLiteral("size")).toULongLong();
                ref.mime = m.value(QStringLiteral("mime")).toString().toStdString();
                ref.kind = m.value(QStringLiteral("kind")).toString().toStdString();
                if (!cat::isHex(ref.collection, 64) || ref.path.empty())
                    continue;
                const bool dup = std::any_of(
                    refs.begin(), refs.end(), [&](const cat::FeedMediaRef &r) {
                        return r.collection == ref.collection && r.path == ref.path;
                    });
                if (!dup)
                    refs.push_back(std::move(ref));
            }
            std::string extra;
            {
                QJsonObject o;
                if (!embeddedIds.isEmpty())
                    o.insert(QStringLiteral("embedded_ids"), embeddedIds);
                o.insert(QStringLiteral("discoverable"), effectiveDiscoverable);
                o.insert(QStringLiteral("comment_policy"), effectiveCommentPolicy);
                extra = QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
            }
            cat::FeedEntry entry;
            if (!catalog.publishEntry("post", body.toStdString(), refs,
                                      repostOfId.toStdString(), extra, entry,
                                      err)) {
                const QString message = QString::fromStdString(err);
                QMetaObject::invokeMethod(this, [this, message]() {
                    toast(QStringLiteral("Failed to share post: %1").arg(message));
                }, Qt::QueuedConnection);
                return;
            }
            const bool flushed = catalog.flushPending(now, err);
            const QString message = flushed ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, flushed, message]() {
                if (flushed) {
                    emit postShared();
                    toast(QStringLiteral("Post shared"));
                    refreshFeed();
                } else {
                    toast(QStringLiteral("Post queued; sealing will retry: %1").arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::reactToPost(const QString &postId, const QString &infohash,
                                const QString &authorPk, const QString &reaction,
                                bool remove)
{
    Q_UNUSED(infohash);
    Q_UNUSED(authorPk);
    if (postId.isEmpty() || !m_daemonReady || !m_core ||
        !m_core->isCatalogReady())
        return;
    const QString emoji = reaction.isEmpty() ? QStringLiteral("❤️") : reaction;
    m_core->postCatalogAction(
        [this, postId, emoji, remove](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            cat::PostActivity activity;
            std::string err;
            const bool ok = catalog.publishReaction(
                postId.toStdString(), emoji.toStdString(), remove, "content",
                activity, err);
            const QString message = ok ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, ok, remove, message]() {
                if (ok) {
                    toast(remove ? QStringLiteral("Reaction removed")
                                 : QStringLiteral("Reaction added"));
                    refreshFeed();
                } else {
                    toast(QStringLiteral("Reaction failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::retractComment(const QString &postId,
                                   const QString &commentId)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString cid = lowerStr(commentId.trimmed());
    if (!cat::isHex(pid.toStdString(), 64) ||
        !cat::isHex(cid.toStdString(), 64)) {
        toast(QStringLiteral("Invalid comment reference"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction(
        [this, pid, cid](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            cat::PostActivity activity;
            std::string err;
            const bool ok = catalog.publishCommentRetract(
                pid.toStdString(), cid.toStdString(), "", activity, err);
            const QString message = ok ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, ok, message]() {
                if (ok) {
                    toast(QStringLiteral("Comment retracted"));
                    refreshFeed();
                } else {
                    toast(QStringLiteral("Could not retract comment: %1")
                              .arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::createComment(const QString &postId,
                                   const QString &parentId,
                                   const QString &text)
{
    createCommentWithMedia(postId, parentId, text, QStringList(),
                           QStringList(), QStringList());
}

void AppController::createCommentWithMedia(const QString &postId,
                                           const QString &parentId,
                                           const QString &text,
                                           const QStringList &paths,
                                           const QStringList &names,
                                           const QStringList &attachMediaInfohashes,
                                           const QString &altText)
{
    const QString body = text.trimmed();
    const QString pid = lowerStr(postId.trimmed());
    const QString parent = lowerStr(parentId.trimmed());
    if (!checkHexBytes(pid, 32, nullptr)) {
        toast(QStringLiteral("Invalid post reference"));
        return;
    }
    if (!parent.isEmpty() && !checkHexBytes(parent, 32, nullptr)) {
        toast(QStringLiteral("Invalid reply reference"));
        return;
    }
    if (body.toUtf8().size() > static_cast<int>(cat::kMaxCommentTextBytes)) {
        toast(QStringLiteral("Comment is too long"));
        return;
    }
    QVector<QVariantMap> attached;
    for (const QString &key : attachMediaInfohashes) {
        auto it = m_catalogMediaRefs.constFind(key);
        if (it != m_catalogMediaRefs.constEnd())
            attached.append(it.value());
    }
    const int attachmentCount = paths.size() + attached.size();
    if (attachmentCount > static_cast<int>(cat::kMaxCommentMediaRefs)) {
        toast(QStringLiteral("Comments can include up to %1 attachments")
                  .arg(cat::kMaxCommentMediaRefs));
        return;
    }
    uint64_t totalSize = 0;
    for (const QString &rawPath : paths) {
        QString clean = rawPath.trimmed();
        if (clean.isEmpty())
            continue;
        if (clean.startsWith(QStringLiteral("file://")))
            clean = QUrl(clean).toLocalFile();
        const QFileInfo fi(clean);
        if (!fi.isFile()) {
            toast(QStringLiteral("The selected attachment does not exist"));
            return;
        }
        const uint64_t size = static_cast<uint64_t>(fi.size());
        if (size > cat::kMaxCommentMediaFileBytes ||
            size > cat::kMaxCommentMediaTotalBytes - totalSize) {
            toast(QStringLiteral("Comment attachments are too large (max %1 MiB total)")
                      .arg(cat::kMaxCommentMediaTotalBytes / (1024 * 1024)));
            return;
        }
        totalSize += size;
    }
    for (const QVariantMap &m : attached) {
        const uint64_t size = m.value(QStringLiteral("size")).toULongLong();
        if (size > cat::kMaxCommentMediaFileBytes ||
            size > cat::kMaxCommentMediaTotalBytes - totalSize) {
            toast(QStringLiteral("Comment attachments are too large (max %1 MiB total)")
                      .arg(cat::kMaxCommentMediaTotalBytes / (1024 * 1024)));
            return;
        }
        totalSize += size;
    }
    if (body.isEmpty() && paths.isEmpty() && attached.isEmpty()) {
        toast(QStringLiteral("Write a comment or attach media first"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    const QString selfPk = lowerStr(m_identityPkHex);
    const QString cleanAlt = altText.trimmed();
    m_core->postCatalogAction(
        [this, pid, parent, body, paths, names, attached, selfPk, cleanAlt](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            cat::PostActivity activity;
            std::string err;
            std::vector<std::string> proofs;
            cat::FeedEntry target;
            bool allowed = true;
            if (catalog.store().getEntryById(pid.toStdString(), target, err)) {
                err.clear();
                cat::PostMetadata meta;
                if (!target.extra.empty() &&
                    !cat::parsePostMetadataExtra(target.extra, meta, err)) {
                    allowed = false;
                }
                const std::string self = selfPk.toStdString();
                if (allowed && self != target.author) {
                    peeria::peer::AudiencePolicy policy =
                        meta.has_comment_policy ? meta.comment_policy
                                                : peeria::peer::defaultCommentPolicy();
                    if (policy.nobody) {
                        allowed = false;
                        err = "comments are disabled on this post";
                    } else if (!policy.anyone) {
                        auto addProof = [&](const std::string &follower,
                                            const std::string &followee) -> bool {
                            std::string raw;
                            bool found = false;
                            std::string ferr;
                            peeria::peer::FollowRecord rec;
                            if (!catalog.store().getFollowRecord(
                                    follower, followee, rec, found, ferr) ||
                                !found || rec.action != "follow")
                                return false;
                            if (!catalog.store().getFollowRecordRaw(
                                    follower, followee, raw, found, ferr) ||
                                !found)
                                return false;
                            proofs.push_back(std::move(raw));
                            return true;
                        };
                        if (policy.followers || policy.friends) {
                            if (!addProof(self, target.author)) {
                                allowed = false;
                                err = "only followers of this author can comment";
                            }
                        }
                        if (allowed && (policy.following || policy.friends)) {
                            if (!addProof(target.author, self)) {
                                allowed = false;
                                err = "only people this author follows can comment";
                            }
                        }
                    }
                }
            } else {
                err.clear();
            }
            bool ok = false;
            if (!allowed) {
                err = err.empty() ? "comment not allowed by post audience policy"
                                  : err;
            } else {
                const uint64_t now =
                    static_cast<uint64_t>(std::time(nullptr));
                std::vector<cat::FeedMediaRef> refs;
                QString localError;
                if (!publishLocalMediaFiles(catalog, paths, names, now, refs,
                                            localError, m_dataDir, true)) {
                    const QString message = localError;
                    QMetaObject::invokeMethod(this, [this, message]() {
                        toast(QStringLiteral("Failed to share attachment: %1")
                                  .arg(message));
                    }, Qt::QueuedConnection);
                    return;
                }
                for (const QVariantMap &m : attached) {
                    cat::FeedMediaRef ref;
                    ref.collection = m.value(QStringLiteral("collection")).toString().toStdString();
                    ref.path = m.value(QStringLiteral("path")).toString().toStdString();
                    ref.name = m.value(QStringLiteral("name")).toString().toStdString();
                    ref.size = m.value(QStringLiteral("size")).toULongLong();
                    ref.mime = m.value(QStringLiteral("mime")).toString().toStdString();
                    ref.kind = m.value(QStringLiteral("kind")).toString().toStdString();
                    if (!cat::isHex(ref.collection, 64) || ref.path.empty())
                        continue;
                    const bool dup = std::any_of(
                        refs.begin(), refs.end(), [&](const cat::FeedMediaRef &r) {
                            return r.collection == ref.collection && r.path == ref.path;
                        });
                    if (!dup)
                        refs.push_back(std::move(ref));
                }
                if (refs.size() > cat::kMaxCommentMediaRefs) {
                    err = "comment has too many media attachments";
                } else {
                    std::vector<std::string> mediaAlt;
                    if (!cleanAlt.isEmpty())
                        mediaAlt.push_back(cleanAlt.toStdString());
                    ok = catalog.publishComment(
                        pid.toStdString(), parent.toStdString(),
                        body.toStdString(), refs, activity, err, 0, proofs,
                        mediaAlt);
                }
            }
            const QString message = ok ? QString() : QString::fromStdString(err);
            const bool isReply = !parent.isEmpty();
            QMetaObject::invokeMethod(this, [this, ok, message, isReply]() {
                if (ok) {
                    toast(isReply ? QStringLiteral("Reply added")
                                  : QStringLiteral("Comment added"));
                    refreshFeed();
                } else {
                    toast(QStringLiteral("Comment not posted: %1. You can share the post with your own comment instead.")
                              .arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::assessPost(const QString &postId,
                               const QString &assessment, bool remove)
{
    if (postId.isEmpty() || assessment.isEmpty() || !m_daemonReady ||
        !m_core || !m_core->isCatalogReady())
        return;
    QVariantMap st;
    bool foundStats = false;
    if (m_feed) {
        for (const FeedPost &p : m_feed->posts()) {
            if (p.id != postId)
                continue;
            st = p.stats;
            foundStats = true;
            break;
        }
    }
    if (!foundStats) {
        auto cit = m_catalogAllPosts.constFind(postId);
        if (cit != m_catalogAllPosts.constEnd()) {
            st = cit->stats;
            foundStats = true;
        }
    }
    if (foundStats) {
        QVariantMap counts = st.value(QStringLiteral("assessments")).toMap();
        QVariantMap mine = st.value(QStringLiteral("myAssessments")).toMap();
        const int count = counts.value(assessment, 0).toInt();
        if (remove) {
            if (count <= 1)
                counts.remove(assessment);
            else
                counts.insert(assessment, count - 1);
            mine.remove(assessment);
        } else {
            counts.insert(assessment, count + 1);
            mine.insert(assessment, true);
        }
        st.insert(QStringLiteral("assessments"), counts);
        st.insert(QStringLiteral("myAssessments"), mine);
        if (m_feed)
            m_feed->updatePostStats(postId, st);
        auto cit = m_catalogAllPosts.find(postId);
        if (cit != m_catalogAllPosts.end())
            cit->stats = st;
        emit postStatsChanged(postId);
    }
    m_core->postCatalogAction(
        [this, postId, assessment, remove](p2pp_daemon_t *,
                                           cat::CatalogClient &catalog) {
            cat::PostActivity activity;
            std::string err;
            const bool ok = catalog.publishReaction(
                postId.toStdString(), assessment.toStdString(), remove, "post",
                activity, err);
            const QString message = ok ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, ok, remove, message]() {
                if (ok) {
                    toast(remove ? QStringLiteral("Assessment removed")
                                 : QStringLiteral("Assessment recorded"));
                } else {
                    toast(QStringLiteral("Assessment failed: %1").arg(message));
                }
                refreshFeed();
            }, Qt::QueuedConnection);
        });
}

void AppController::fetchCatalogMedia(const QString &collection, const QString &path)
{
    if (collection.trimmed().isEmpty() || !m_daemonReady || !m_core ||
        !m_core->isCatalogReady())
        return;
    const QString coll = collection.trimmed().toLower();
    const QString rel = path;
    m_core->postCatalogAction([this, coll, rel](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        cat::CatalogFetchResult result;
        std::string err;
        std::vector<std::string> files;
        if (!rel.isEmpty())
            files.push_back(rel.toStdString());
        const bool ok = catalog.fetchCollection(coll.toStdString(), files,
                                                now, result, err);
        QString message;
        if (ok) {
            if (result.blocks_present >= result.block_count &&
                result.requested_blocks == 0)
                message = QStringLiteral("File already available");
            else
                message = QStringLiteral("Fetching %1 block%2")
                              .arg(result.requested_blocks)
                              .arg(result.requested_blocks == 1 ? QString()
                                                                : QStringLiteral("s"));
        } else {
            message = QString::fromStdString(err);
        }
        QMetaObject::invokeMethod(this, [this, ok, message]() {
            toast(ok ? message : QStringLiteral("Fetch failed: %1").arg(message));
            refreshFeed();
        }, Qt::QueuedConnection);
    });
}

void AppController::fetchCommentAttachment(const QString &postId,
                                           const QString &commentId,
                                           const QString &collection,
                                           const QString &path)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString cid = lowerStr(commentId.trimmed());
    const QString coll = lowerStr(collection.trimmed());
    if (!cat::isHex(pid.toStdString(), 64) ||
        !cat::isHex(cid.toStdString(), 64) ||
        !cat::isHex(coll.toStdString(), 64) || path.isEmpty()) {
        toast(QStringLiteral("Invalid comment attachment reference"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction([this, pid, cid, coll, path](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        std::string err;
        std::string raw;
        cat::PostActivity activity;
        if (!catalog.store().getPostActivityRaw(cid.toStdString(), raw, err) ||
            !cat::parsePostActivityJson(raw, activity, err) ||
            activity.kind != "comment" ||
            activity.post_id != pid.toStdString()) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Comment attachment is no longer available"));
            }, Qt::QueuedConnection);
            return;
        }
        const cat::FeedMediaRef *ref = nullptr;
        for (const cat::FeedMediaRef &m : activity.media) {
            if (m.collection == coll.toStdString() &&
                m.path == path.toStdString()) {
                ref = &m;
                break;
            }
        }
        if (!ref) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Comment attachment reference not found"));
            }, Qt::QueuedConnection);
            return;
        }
        if (!catalog.store().validateCommentMediaReferences({*ref}, false, err)) {
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, message]() {
                toast(QStringLiteral("Attachment rejected: %1").arg(message));
            }, Qt::QueuedConnection);
            return;
        }
        cat::CollectionManifest manifest;
        if (!catalog.store().getCollection(coll.toStdString(), manifest, err)) {
            /* Explicit load: ask the commenter (and post author) for the
               commenter-owned collection manifest; do not fetch implicitly. */
            if (cat::isHex(activity.author, 64))
                catalog.requestCollection(activity.author, coll.toStdString());
            cat::FeedEntry post;
            std::string perr;
            if (catalog.store().getEntryById(pid.toStdString(), post, perr) &&
                cat::isHex(post.author, 64) &&
                lowerStr(QString::fromStdString(post.author)) !=
                    lowerStr(QString::fromStdString(activity.author))) {
                catalog.requestCollection(post.author, coll.toStdString());
            }
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Requested attachment metadata from its author; tap Load again shortly"));
                QTimer::singleShot(1500, this, [this]() { refreshFeed(); });
            }, Qt::QueuedConnection);
            return;
        }
        if (!catalog.store().validateCommentMediaReferences({*ref}, true, err)) {
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, message]() {
                toast(QStringLiteral("Attachment rejected: %1").arg(message));
            }, Qt::QueuedConnection);
            return;
        }
        cat::CatalogFetchResult result;
        const bool ok = catalog.fetchCollection(coll.toStdString(),
                                                {path.toStdString()}, now,
                                                result, err);
        QString message;
        if (ok) {
            if (result.blocks_present >= result.block_count &&
                result.requested_blocks == 0)
                message = QStringLiteral("Attachment already available");
            else
                message = QStringLiteral("Fetching attachment (%1 block%2)")
                              .arg(result.requested_blocks)
                              .arg(result.requested_blocks == 1 ? QString()
                                                                : QStringLiteral("s"));
        } else {
            message = QString::fromStdString(err);
        }
        QMetaObject::invokeMethod(this, [this, ok, message]() {
            toast(ok ? message
                     : QStringLiteral("Attachment fetch failed: %1").arg(message));
            refreshFeed();
        }, Qt::QueuedConnection);
    });
}

void AppController::openLocalPath(const QString &path)
{
    if (path.isEmpty())
        return;
    QString p = path;
    if (p.startsWith(QStringLiteral("file://")))
        p = QUrl(p).toLocalFile();
    QDesktopServices::openUrl(QUrl::fromLocalFile(p));
}

void AppController::addContact(const QString &pkHex, const QString &name, bool autoDownload)
{
    const QByteArray pk = QByteArray::fromHex(pkHex.trimmed().toLower().toLatin1());
    if (pk.size() != 32) {
        toast(QStringLiteral("Public key must be 64 hexadecimal characters"));
        return;
    }
    const QString nm = name.trimmed();
    m_core->postAction([pk, nm, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                nm.toUtf8().constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()), autoDownload ? 1 : 0);
    });
    const QString key = pkHex.trimmed().toLower();
    m_contactNames.insert(key, nm);
    m_contactAutoDownload.insert(key, autoDownload);
    if (!m_contactOrder.contains(key))
        m_contactOrder.append(key);
    if (m_removedContacts.remove(key))
        saveRemovedContacts();
    rebuildConversationList();
    refreshEndorsementSummary();
    syncCurrentPeer();
    m_core->refreshContacts();
    sendOwnFollowRecord(key, QStringLiteral("follow"));
    scheduleOwnStateSync();
    toast(QStringLiteral("Contact added"));
    refreshFeed();
}

void AppController::editContact(const QString &pkHex, const QString &name, bool autoDownload)
{
    const QString key = pkHex.trimmed().toLower();
    const QByteArray pk = QByteArray::fromHex(key.toLatin1());
    if (pk.size() != 32)
        return;
    const QString nm = name.trimmed();
    m_core->postAction([pk, nm, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                nm.toUtf8().constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()), autoDownload ? 1 : 0);
    });
    m_contactNames.insert(key, nm);
    m_contactAutoDownload.insert(key, autoDownload);
    if (!m_contactOrder.contains(key))
        m_contactOrder.append(key);
    if (m_removedContacts.remove(key))
        saveRemovedContacts();
    rebuildConversationList();
    refreshEndorsementSummary();
    syncCurrentPeer();
    m_core->refreshContacts();
    scheduleOwnStateSync();
    toast(QStringLiteral("Contact updated"));
    refreshFeed();
}

void AppController::removeContact(const QString &pkHex)
{
    const QString key = pkHex.trimmed().toLower();
    const QByteArray pk = QByteArray::fromHex(key.toLatin1());
    if (pk.size() != 32)
        return;
    m_core->postAction([pk](p2pp_daemon_t *d) {
        p2pp_daemon_remove_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()));
    });
    m_contactNames.remove(key);
    m_contactAutoDownload.remove(key);
    m_contactOrder.removeAll(key);
    if (m_removedContacts.insert(key) != m_removedContacts.end())
        saveRemovedContacts();
    rebuildConversationList();
    refreshEndorsementSummary();
    if (m_currentPeerPk == key && !m_conversations->containsPk(key))
        selectConversation(QString());
    else
        syncCurrentPeer();
    m_core->refreshContacts();
    sendOwnFollowRecord(key, QStringLiteral("unfollow"));
    scheduleOwnStateSync();
    toast(QStringLiteral("Contact removed"));
    refreshFeed();
}

void AppController::loadAutoShare()
{
    QFile f(m_dataDir + QStringLiteral("/autoshare.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return;
    const QJsonObject o = doc.object();
    m_autoShareEnabled = o.value(QStringLiteral("enabled")).toBool(false);
    m_autoShareFolder = o.value(QStringLiteral("folder")).toString();
    m_autoShareRecursive = o.value(QStringLiteral("recursive")).toBool(false);
    for (const QJsonValue &v : o.value(QStringLiteral("published")).toArray()) {
        if (v.isString())
            m_autoSharedKeys.insert(v.toString());
    }
    m_autoShareConfigLoaded = true;
}

void AppController::saveAutoShare() const
{
    QJsonObject o;
    o.insert(QStringLiteral("enabled"), m_autoShareEnabled);
    o.insert(QStringLiteral("folder"), m_autoShareFolder);
    o.insert(QStringLiteral("recursive"), m_autoShareRecursive);
    QJsonArray arr;
    for (const QString &key : m_autoSharedKeys)
        arr.append(key);
    o.insert(QStringLiteral("published"), arr);
    QFile f(m_dataDir + QStringLiteral("/autoshare.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void AppController::scanAutoShareFolder()
{
    if (!m_autoShareEnabled || m_autoShareFolder.trimmed().isEmpty() ||
        m_autoShareScanPending || !m_daemonReady || !m_core ||
        !m_core->isCatalogReady())
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastAutoShareScanMs > 0 && nowMs - m_lastAutoShareScanMs < 15000)
        return;
    m_lastAutoShareScanMs = nowMs;
    const QString root = m_autoShareFolder.trimmed();
    if (!QDir(root).exists())
        return;
    struct Candidate {
        QString path;
        QString rel;
        QString key;
        QString mime;
        QString kind;
    };
    QVector<Candidate> candidates;
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot | QDir::Readable,
                    m_autoShareRecursive ? QDirIterator::Subdirectories
                                         : QDirIterator::NoIteratorFlags);
    while (it.hasNext() && candidates.size() < 64) {
        const QString path = it.next();
        const QFileInfo fi(path);
        if (!fi.isFile() || fi.size() <= 0)
            continue;
        const QString rel = QDir(root).relativeFilePath(path);
        if (rel.isEmpty() || rel.startsWith(QStringLiteral("../")) ||
            rel.contains(QLatin1Char('\\')))
            continue;
        QStringList parts = rel.split(QLatin1Char('/'));
        bool skip = false;
        for (const QString &part : parts) {
            if (part.isEmpty() || part.startsWith(QLatin1Char('.'))) {
                skip = true;
                break;
            }
        }
        if (skip)
            continue;
        const QString key = rel + QStringLiteral("|") +
                            QString::number(fi.size()) + QStringLiteral("|") +
                            QString::number(fi.lastModified().toMSecsSinceEpoch());
        if (m_autoSharedKeys.contains(key))
            continue;
        Candidate c;
        c.path = path;
        c.rel = rel;
        c.key = key;
        c.mime = mimeForName(fi.fileName());
        c.kind = kindForName(fi.fileName());
        candidates.append(c);
    }
    if (candidates.isEmpty())
        return;
    m_autoShareScanPending = true;
    m_core->postCatalogAction(
        [this, candidates](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            QStringList published;
            std::string err;
            for (const Candidate &c : candidates) {
                cat::ContentFileSource src;
                src.path = c.rel.toStdString();
                src.source_path = c.path.toStdString();
                src.mime = c.mime.toStdString();
                src.kind = c.kind.toStdString();
                cat::CollectionManifest manifest;
                if (!catalog.publishLocalCollection(
                        c.rel.toStdString(), {src}, now, manifest, err))
                    continue;
                cat::FeedMediaRef ref;
                ref.collection = manifest.id;
                ref.path = c.rel.toStdString();
                ref.name = QFileInfo(c.rel).fileName().toStdString();
                if (!manifest.files.empty()) {
                    ref.size = manifest.files.front().size;
                    ref.mime = manifest.files.front().mime;
                    ref.kind = manifest.files.front().kind;
                }
                if (ref.size == 0)
                    ref.size = static_cast<uint64_t>(QFileInfo(c.path).size());
                if (ref.mime.empty())
                    ref.mime = c.mime.toStdString();
                if (ref.kind.empty())
                    ref.kind = c.kind.toStdString();
                cat::FeedEntry entry;
                if (!catalog.publishEntry("post", "", {ref}, "", "", entry, err))
                    continue;
                published.append(c.key);
            }
            bool flushed = true;
            if (!published.isEmpty())
                flushed = catalog.flushPending(now, err);
            QMetaObject::invokeMethod(this, [this, published, flushed]() {
                m_autoShareScanPending = false;
                if (!published.isEmpty()) {
                    for (const QString &key : published)
                        m_autoSharedKeys.insert(key);
                    saveAutoShare();
                    toast(QStringLiteral("Auto-shared %1 file%2")
                              .arg(published.size())
                              .arg(published.size() == 1 ? QString() : QStringLiteral("s")));
                    refreshFeed();
                }
                Q_UNUSED(flushed);
            }, Qt::QueuedConnection);
        });
}

void AppController::loadEndorsements()
{
    QFile f(m_dataDir + QStringLiteral("/endorsements.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return;
    const QJsonArray arr = doc.object().value(QStringLiteral("endorsements")).toArray();
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QString token = v.toObject().value(QStringLiteral("token")).toString();
        const QString withdrawal =
            v.toObject().value(QStringLiteral("withdrawal_token")).toString();
        if (token.isEmpty() && withdrawal.isEmpty())
            continue;
        const char *reason = nullptr;
        p2pp_endorsement_t e;
        bool haveToken = false;
        QString id;
        if (!token.isEmpty()) {
            if (!p2pp_endorsement_verify(token.toUtf8().constData(), now,
                                         P2PP_CLOCK_SKEW_SECONDS, &e, &reason))
                continue;
            id = QString::fromLatin1(e.id);
            haveToken = true;
        }
        bool haveWithdrawal = false;
        if (!withdrawal.isEmpty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_verify(
                    withdrawal.toUtf8().constData(), now,
                    P2PP_CLOCK_SKEW_SECONDS, &w, &reason)) {
                if (haveToken) {
                    if (QString::fromLatin1(w.endorsement_id) == id &&
                        std::memcmp(e.endorser_identity, w.endorser_identity, 32) == 0 &&
                        std::memcmp(e.subject_identity, w.subject_identity, 32) == 0)
                        haveWithdrawal = true;
                } else {
                    id = QString::fromLatin1(w.endorsement_id);
                    haveWithdrawal = true;
                }
            }
        }
        if (id.isEmpty() || (!haveToken && !haveWithdrawal))
            continue;
        EndorsementRecord &rec = m_endorsements[id];
        if (haveToken)
            rec.token = token;
        if (haveWithdrawal)
            rec.withdrawalToken = withdrawal;
    }
    refreshEndorsementSummary();
}

void AppController::saveEndorsements() const
{
    QJsonArray arr;
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd(); ++it) {
        if (it.value().token.isEmpty() && it.value().withdrawalToken.isEmpty())
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("token"), it.value().token);
        o.insert(QStringLiteral("withdrawal_token"), it.value().withdrawalToken);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("endorsements"), arr);
    QFile f(m_dataDir + QStringLiteral("/endorsements.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::applyEndorsementToken(const QString &token,
                                          const QString &withdrawalToken)
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const char *reason = nullptr;
    if (!token.isEmpty()) {
        p2pp_endorsement_t e;
        if (!p2pp_endorsement_verify(token.toUtf8().constData(), now,
                                     P2PP_CLOCK_SKEW_SECONDS, &e, &reason))
            return;
        const QString id = QString::fromLatin1(e.id);
        EndorsementRecord &rec = m_endorsements[id];
        rec.token = token;
        if (!rec.withdrawalToken.isEmpty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    rec.withdrawalToken.toUtf8().constData(), &w) != 0 ||
                QString::fromLatin1(w.endorsement_id) != id ||
                std::memcmp(e.endorser_identity, w.endorser_identity, 32) != 0 ||
                std::memcmp(e.subject_identity, w.subject_identity, 32) != 0)
                rec.withdrawalToken.clear();
        }
    }
    if (!withdrawalToken.isEmpty()) {
        p2pp_endorsement_withdrawal_t w;
        if (!p2pp_endorsement_withdrawal_verify(
                withdrawalToken.toUtf8().constData(), now,
                P2PP_CLOCK_SKEW_SECONDS, &w, &reason))
            return;
        const QString id = QString::fromLatin1(w.endorsement_id);
        EndorsementRecord &rec = m_endorsements[id];
        if (!rec.token.isEmpty()) {
            p2pp_endorsement_t e;
            if (p2pp_endorsement_from_token(rec.token.toUtf8().constData(), &e) != 0 ||
                std::memcmp(e.endorser_identity, w.endorser_identity, 32) != 0 ||
                std::memcmp(e.subject_identity, w.subject_identity, 32) != 0)
                return;
        }
        rec.withdrawalToken = withdrawalToken;
    }
    saveEndorsements();
    refreshEndorsementSummary();
    emit endorsementsChanged();
    if (!m_applyingSyncState)
        scheduleOwnStateSync();
}

void AppController::refreshEndorsementSummary()
{
    const QString own = lowerStr(m_identityPkHex);
    QHash<QString, QSet<QString>> subjectEndorsers;
    QHash<QString, bool> selfEndorsed;
    QSet<QString> endorsedContacts;
    QHash<QString, QString> ownIds;
    QHash<QString, uint64_t> ownIdIssued;
    QSet<QString> ownEndorserPks;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd(); ++it) {
        const EndorsementRecord &rec = it.value();
        if (rec.token.isEmpty())
            continue;
        p2pp_endorsement_t e;
        if (p2pp_endorsement_from_token(rec.token.toUtf8().constData(), &e) != 0)
            continue;
        bool withdrawn = false;
        if (!rec.withdrawalToken.isEmpty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    rec.withdrawalToken.toUtf8().constData(), &w) == 0 &&
                QString::fromLatin1(w.endorsement_id) == it.key() &&
                std::memcmp(e.endorser_identity, w.endorser_identity, 32) == 0 &&
                std::memcmp(e.subject_identity, w.subject_identity, 32) == 0)
                withdrawn = true;
        }
        const bool expired = e.expires_at != 0 &&
            now > e.expires_at + P2PP_CLOCK_SKEW_SECONDS;
        if (withdrawn || expired)
            continue;
        const QString subject = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(e.subject_identity), 32).toHex());
        const QString endorser = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(e.endorser_identity), 32).toHex());
        if (endorser == own && !subject.isEmpty()) {
            selfEndorsed[subject] = true;
            endorsedContacts.insert(subject);
            const uint64_t issued = static_cast<uint64_t>(e.issued_at);
            if (!ownIds.contains(subject) ||
                issued >= ownIdIssued.value(subject, 0)) {
                ownIds[subject] = it.key();
                ownIdIssued[subject] = issued;
            }
        } else if (m_contactNames.contains(endorser)) {
            /* Count unique trusted contacts, not duplicate endorsement tokens. */
            subjectEndorsers[subject].insert(endorser);
            if (subject == own)
                ownEndorserPks.insert(endorser);
        }
    }
    m_endorsedContacts = endorsedContacts;
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd(); ++it) {
        const QString pk = lowerStr(it.key());
        const QSet<QString> endorsers = subjectEndorsers.value(pk);
        QStringList names;
        for (const QString &epk : endorsers)
            names.append(peerDisplayName(epk));
        names.sort(Qt::CaseInsensitive);
        m_contacts->setEndorsement(pk, endorsers.size(),
                                   selfEndorsed.value(pk, false),
                                   ownIds.value(pk, QString()),
                                   names.join(QStringLiteral(", ")));
    }
    QStringList ownPks = ownEndorserPks.values();
    std::sort(ownPks.begin(), ownPks.end(), [this](const QString &a, const QString &b) {
        return peerDisplayName(a).localeAwareCompare(peerDisplayName(b)) < 0;
    });
    QVariantList ownList;
    for (const QString &pk : ownPks) {
        QVariantMap item;
        item.insert(QStringLiteral("identity"), pk);
        item.insert(QStringLiteral("name"), peerDisplayName(pk));
        ownList.append(item);
    }
    const int ownReceived = ownPks.size();
    bool changed = false;
    if (m_ownEndorsementCount != ownReceived) {
        m_ownEndorsementCount = ownReceived;
        changed = true;
    }
    if (m_ownEndorsers != ownList) {
        m_ownEndorsers = ownList;
        changed = true;
    }
    if (changed)
        emit endorsementsChanged();
}

void AppController::createEndorsement(const QString &pkHex,
                                      const QString &nameClaim,
                                      const QString &roleClaim,
                                      const QString &note)
{
    const QString subject = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(subject, 32, nullptr)) {
        toast(QStringLiteral("Invalid contact key"));
        return;
    }
    const QString nm = nameClaim.trimmed();
    const QString role = roleClaim.trimmed();
    const QString noteText = note.trimmed().left(511);
    const QString selfPk = lowerStr(m_identityPkHex);
    /* One active self endorsement per (endorser, subject): signing again
       replaces the previous claim instead of inflating contact counts. */
    QStringList previousIds;
    const uint64_t nowCheck = static_cast<uint64_t>(std::time(nullptr));
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd(); ++it) {
        const EndorsementRecord &rec = it.value();
        if (rec.token.isEmpty())
            continue;
        p2pp_endorsement_t old;
        if (p2pp_endorsement_from_token(rec.token.toUtf8().constData(), &old) != 0)
            continue;
        const QString endorser = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(old.endorser_identity), 32).toHex());
        const QString oldSubject = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(old.subject_identity), 32).toHex());
        if (endorser != selfPk || oldSubject != subject)
            continue;
        const bool expired = old.expires_at != 0 &&
            nowCheck > old.expires_at + P2PP_CLOCK_SKEW_SECONDS;
        if (expired)
            continue;
        bool withdrawn = false;
        if (!rec.withdrawalToken.isEmpty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    rec.withdrawalToken.toUtf8().constData(), &w) == 0 &&
                QString::fromLatin1(w.endorsement_id) == it.key() &&
                std::memcmp(old.endorser_identity, w.endorser_identity, 32) == 0 &&
                std::memcmp(old.subject_identity, w.subject_identity, 32) == 0)
                withdrawn = true;
        }
        if (!withdrawn)
            previousIds.append(it.key());
    }
    for (const QString &oldId : previousIds)
        withdrawEndorsementWithReason(oldId, QStringLiteral("superseded"), false);

    m_core->postAction([this, subject, nm, role, noteText, selfPk](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity)
            return;
        const QString own = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(identity), 32).toHex());
        if (own == subject)
            return;
        DesktopSignerFields sf;
        QString err;
        if (!fillDesktopSigner(d, sf, err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                toast(QStringLiteral("Endorsement failed: ") + err);
            }, Qt::QueuedConnection);
            return;
        }
        p2pp_endorsement_t e;
        std::memset(&e, 0, sizeof(e));
        std::memcpy(e.endorser_identity, identity, 32);
        std::snprintf(e.endorser_root_alg, sizeof(e.endorser_root_alg), "%s", sf.rootAlg);
        std::memcpy(e.endorser_root_pk, sf.rootPk, 32);
        const QByteArray subjectBytes = QByteArray::fromHex(subject.toLatin1());
        const QByteArray ownBytes = QByteArray::fromHex(own.toLatin1());
        std::memcpy(e.subject_identity, subjectBytes.constData(), 32);
        std::snprintf(e.subject_root_alg, sizeof(e.subject_root_alg), "%s",
                      P2PP_ALG_ED25519);
        std::memcpy(e.subject_root_pk, subjectBytes.constData(), 32);
        e.subject_chain_seq = 0;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        e.issued_at = now;
        e.expires_at = now + 730ULL * 86400ULL;
        std::snprintf(e.visibility, sizeof(e.visibility), "%s", "public");
        std::snprintf(e.note, sizeof(e.note), "%s", noteText.toUtf8().constData());
        size_t ci = 0;
        std::snprintf(e.claims[ci].type, sizeof(e.claims[ci].type), "%s",
                      "identity_verified");
        ci++;
        if (!nm.isEmpty()) {
            std::snprintf(e.claims[ci].type, sizeof(e.claims[ci].type), "%s", "name");
            std::snprintf(e.claims[ci].value, sizeof(e.claims[ci].value), "%s",
                          nm.toUtf8().constData());
            ci++;
        }
        if (!role.isEmpty()) {
            std::snprintf(e.claims[ci].type, sizeof(e.claims[ci].type), "%s", "role");
            std::snprintf(e.claims[ci].value, sizeof(e.claims[ci].value), "%s",
                          role.toUtf8().constData());
            ci++;
        }
        e.claim_count = ci;
        e.root_chain_count = sf.chainCount;
        for (size_t i = 0; i < sf.chainCount; i++)
            std::memcpy(e.root_chain_tokens[i], sf.chainTokens[i], 1024);
        std::snprintf(e.cert_token, sizeof(e.cert_token), "%s", sf.certToken);
        std::snprintf(e.signer_alg, sizeof(e.signer_alg), "%s", sf.signerAlg);
        char *bytes = nullptr;
        size_t bytesLen = 0;
        if (p2pp_endorsement_signing_bytes(&e, &bytes, &bytesLen) != 0)
            return;
        uint8_t sig[64];
        const int rc = sf.deviceSigned
            ? p2pp_daemon_sign(d, reinterpret_cast<const unsigned char *>(bytes),
                               bytesLen, sig)
            : p2pp_daemon_sign_root(d, reinterpret_cast<const unsigned char *>(bytes),
                                    bytesLen, sig);
        std::free(bytes);
        if (rc != 0)
            return;
        char *tok = p2pp_endorsement_token_with_sig(&e, sig);
        if (!tok)
            return;
        const QString token = QString::fromUtf8(tok);
        std::free(tok);
        const QByteArray payload = token.toUtf8();
        broadcastDesktopEnvelope(d, "endorsement", payload, subject);
        QMetaObject::invokeMethod(this, [this, token]() {
            applyEndorsementToken(token, QString());
            toast(QStringLiteral("Endorsement signed and published"));
        }, Qt::QueuedConnection);
        Q_UNUSED(ownBytes);
    });
}

void AppController::withdrawEndorsement(const QString &endorsementId)
{
    const QString id = lowerStr(endorsementId.trimmed());
    const EndorsementRecord rec = m_endorsements.value(id);
    if (rec.token.isEmpty()) {
        toast(QStringLiteral("Endorsement not found"));
        return;
    }
    p2pp_endorsement_t target;
    if (p2pp_endorsement_from_token(rec.token.toUtf8().constData(), &target) != 0)
        return;
    const QString targetSubject = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(target.subject_identity), 32).toHex());
    const QString own = lowerStr(m_identityPkHex);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    QStringList ids;
    ids.append(id);
    /* The People dialog presents one endorsement per contact. Also withdraw
       any legacy duplicate active claims by this identity for the same
       subject so one Withdraw click clears the relationship cleanly. */
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd(); ++it) {
        if (it.key() == id || it.value().token.isEmpty())
            continue;
        p2pp_endorsement_t old;
        if (p2pp_endorsement_from_token(it.value().token.toUtf8().constData(), &old) != 0)
            continue;
        const QString endorser = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(old.endorser_identity), 32).toHex());
        const QString oldSubject = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(old.subject_identity), 32).toHex());
        if (endorser != own || oldSubject != targetSubject)
            continue;
        if (old.expires_at != 0 && now > old.expires_at + P2PP_CLOCK_SKEW_SECONDS)
            continue;
        bool withdrawn = false;
        if (!it.value().withdrawalToken.isEmpty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    it.value().withdrawalToken.toUtf8().constData(), &w) == 0 &&
                QString::fromLatin1(w.endorsement_id) == it.key() &&
                std::memcmp(old.endorser_identity, w.endorser_identity, 32) == 0 &&
                std::memcmp(old.subject_identity, w.subject_identity, 32) == 0)
                withdrawn = true;
        }
        if (!withdrawn)
            ids.append(it.key());
    }
    for (int i = 0; i < ids.size(); ++i)
        withdrawEndorsementWithReason(ids.at(i), QStringLiteral("withdrawn"), i == 0);
}

void AppController::withdrawEndorsementWithReason(const QString &endorsementId,
                                                  const QString &reasonText,
                                                  bool announce)
{
    const QString id = lowerStr(endorsementId.trimmed());
    const EndorsementRecord rec = m_endorsements.value(id);
    if (rec.token.isEmpty()) {
        if (announce)
            toast(QStringLiteral("Endorsement not found"));
        return;
    }
    p2pp_endorsement_t target;
    if (p2pp_endorsement_from_token(rec.token.toUtf8().constData(), &target) != 0)
        return;
    const QByteArray targetBytes(rec.token.toUtf8());
    const QString subject = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(target.subject_identity), 32).toHex());
    m_core->postAction([this, id, targetBytes, subject, reasonText, announce](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        p2pp_endorsement_t e;
        if (!identity ||
            p2pp_endorsement_from_token(targetBytes.constData(), &e) != 0 ||
            std::memcmp(e.endorser_identity, identity, 32) != 0)
            return;
        DesktopSignerFields sf;
        QString err;
        if (!fillDesktopSigner(d, sf, err)) {
            if (announce) {
                QMetaObject::invokeMethod(this, [this, err]() {
                    toast(QStringLiteral("Withdrawal failed: ") + err);
                }, Qt::QueuedConnection);
            }
            return;
        }
        p2pp_endorsement_withdrawal_t w;
        std::memset(&w, 0, sizeof(w));
        std::snprintf(w.endorsement_id, sizeof(w.endorsement_id), "%s",
                      id.toUtf8().constData());
        std::memcpy(w.endorser_identity, identity, 32);
        std::snprintf(w.endorser_root_alg, sizeof(w.endorser_root_alg), "%s", sf.rootAlg);
        std::memcpy(w.endorser_root_pk, sf.rootPk, 32);
        std::memcpy(w.subject_identity, e.subject_identity, 32);
        w.issued_at = static_cast<uint64_t>(std::time(nullptr));
        std::snprintf(w.reason, sizeof(w.reason), "%s",
                      reasonText.toUtf8().constData());
        w.root_chain_count = sf.chainCount;
        for (size_t i = 0; i < sf.chainCount; i++)
            std::memcpy(w.root_chain_tokens[i], sf.chainTokens[i], 1024);
        std::snprintf(w.cert_token, sizeof(w.cert_token), "%s", sf.certToken);
        std::snprintf(w.signer_alg, sizeof(w.signer_alg), "%s", sf.signerAlg);
        char *bytes = nullptr;
        size_t bytesLen = 0;
        if (p2pp_endorsement_withdrawal_signing_bytes(&w, &bytes, &bytesLen) != 0)
            return;
        uint8_t sig[64];
        const int rc = sf.deviceSigned
            ? p2pp_daemon_sign(d, reinterpret_cast<const unsigned char *>(bytes),
                               bytesLen, sig)
            : p2pp_daemon_sign_root(d, reinterpret_cast<const unsigned char *>(bytes),
                                    bytesLen, sig);
        std::free(bytes);
        if (rc != 0)
            return;
        char *tok = p2pp_endorsement_withdrawal_token_with_sig(&w, sig);
        if (!tok)
            return;
        const QString token = QString::fromUtf8(tok);
        std::free(tok);
        broadcastDesktopEnvelope(d, "withdrawal", token.toUtf8(), subject);
        QMetaObject::invokeMethod(this, [this, token, announce]() {
            applyEndorsementToken(QString(), token);
            if (announce)
                toast(QStringLiteral("Endorsement withdrawn"));
        }, Qt::QueuedConnection);
    });
}

void AppController::selectConversation(const QString &pkHex)
{
    const QString key = pkHex.trimmed().toLower();
    m_currentPeerPk = key;
    if (key.isEmpty()) {
        m_currentPeerName.clear();
    } else {
        m_currentPeerName = peerDisplayName(key);
        if (m_unread.value(key, 0) > 0) {
            m_unread.insert(key, 0);
            m_contacts->clearUnread(key);
            m_conversations->clearUnread(key);
            updateUnreadTotal();
        }
        const quint64 now =
            static_cast<quint64>(QDateTime::currentSecsSinceEpoch());
        if (now > m_readState.value(key, 0)) {
            m_readState.insert(key, now);
            saveReadState();
            if (!m_applyingSyncState)
                scheduleOwnStateSync();
        }
    }
    emit currentPeerChanged();
    rebuildConversation();
}

void AppController::sendMessage(const QString &text)
{
    const QString body = text.trimmed();
    if (body.isEmpty() || m_currentPeerPk.isEmpty())
        return;
    if (isPeerBlocked(m_currentPeerPk)) {
        toast(QStringLiteral("Unblock this peer before sending messages"));
        return;
    }
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;

    StoredMessage sm;
    sm.peerPkHex = m_currentPeerPk;
    sm.text = body;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.status = QStringLiteral("sending");
    sm.outgoing = true;
    sm.epoch = static_cast<qint64>(QDateTime::currentSecsSinceEpoch());
    m_messages.append(sm);
    trimStoredMessages(m_messages);
    savePersistedMessages();
    scheduleOwnStateSync();
    const QString peer = m_currentPeerPk;
    m_contacts->setLastMessage(peer, body);
    rebuildConversationList();
    m_conversations->setLastMessage(peer, body);

    const QByteArray utf8 = body.toUtf8();
    m_core->postAction([this, pk, utf8, peer](p2pp_daemon_t *d) {
        QByteArray wire = utf8;
        int rc = -1;
        if (p2pp_daemon_should_sign_v4(d)) {
            wire = makeSignedEnvelopeJson(d, QStringLiteral("message"), utf8);
            if (!wire.isEmpty())
                rc = p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                       wire.constData(), static_cast<size_t>(wire.size()));
        } else {
            rc = p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                   wire.constData(), static_cast<size_t>(wire.size()));
        }
        const QString payload = QString::fromUtf8(utf8);
        QMetaObject::invokeMethod(this, [this, peer, payload, rc]() {
            for (int i = m_messages.size() - 1; i >= 0; --i) {
                StoredMessage &stored = m_messages[i];
                if (stored.outgoing && stored.peerPkHex == peer &&
                    stored.text == payload && stored.status == QLatin1String("sending")) {
                    stored.status = rc == 0 ? QStringLiteral("sent") : QStringLiteral("failed");
                    break;
                }
            }
            if (rc != 0)
                toast(QStringLiteral("Failed to queue message"));
            rebuildConversation();
        }, Qt::QueuedConnection);
    });
    rebuildConversation();
}

void AppController::sendMessageWithMedia(const QString &text, const QString &path,
                                         const QString &name)
{
    QStringList paths;
    QStringList names;
    if (!path.trimmed().isEmpty()) {
        paths.append(path);
        names.append(name);
    }
    sendMessageWithMediaList(text, paths, names);
}

void AppController::sendMessageWithMediaList(const QString &text,
                                             const QStringList &paths,
                                             const QStringList &names)
{
    const QString body = text.trimmed();
    if (m_currentPeerPk.isEmpty())
        return;
    if (isPeerBlocked(m_currentPeerPk)) {
        toast(QStringLiteral("Unblock this peer before sending messages"));
        return;
    }
    if (body.isEmpty() && paths.isEmpty())
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;
    const QString peer = m_currentPeerPk;

    m_core->postCatalogAction(
        [this, peer, pk, body, paths, names](
            p2pp_daemon_t *d, cat::CatalogClient &catalog) {
            QVariantList refs;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            std::vector<cat::FeedMediaRef> localRefs;
            QString localError;
            if (!publishLocalMediaFiles(catalog, paths, names, now, localRefs,
                                        localError)) {
                QMetaObject::invokeMethod(this, [this, localError]() {
                    toast(QStringLiteral("Failed to share media for the message: %1")
                              .arg(localError));
                }, Qt::QueuedConnection);
                return;
            }
            for (const cat::FeedMediaRef &ref : localRefs) {
                QVariantMap m;
                const QString collection = QString::fromStdString(ref.collection);
                const QString mpath = QString::fromStdString(ref.path);
                m.insert(QStringLiteral("collection"), collection);
                m.insert(QStringLiteral("path"), mpath);
                m.insert(QStringLiteral("infohash"),
                         collection + QStringLiteral(":") + mpath);
                m.insert(QStringLiteral("name"), QString::fromStdString(ref.name));
                m.insert(QStringLiteral("size"),
                         QVariant::fromValue<qulonglong>(ref.size));
                m.insert(QStringLiteral("mime"), QString::fromStdString(ref.mime));
                m.insert(QStringLiteral("kind"), QString::fromStdString(ref.kind));
                refs.append(m);
            }
            const QByteArray payload = refs.isEmpty()
                                           ? body.toUtf8()
                                           : buildStructuredMessage(body, refs);
            QByteArray wire = payload;
            if (p2pp_daemon_should_sign_v4(d)) {
                wire = makeSignedEnvelopeJson(d, QStringLiteral("message"), payload);
                if (wire.isEmpty()) {
                    QMetaObject::invokeMethod(this, [this]() {
                        toast(QStringLiteral("Failed to sign message"));
                    }, Qt::QueuedConnection);
                    return;
                }
            }
            const int rc = p2pp_send_message(
                d, reinterpret_cast<const uint8_t *>(pk.constData()),
                wire.constData(), static_cast<size_t>(wire.size()));
            const QString rawPayload = QString::fromUtf8(payload);
            QMetaObject::invokeMethod(this, [this, peer, rawPayload, rc]() {
                if (rc != 0) {
                    toast(QStringLiteral("Failed to queue message"));
                    return;
                }
                StoredMessage sm;
                sm.peerPkHex = peer;
                sm.text = rawPayload;
                sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
                sm.status = rc == 0 ? QStringLiteral("sent") : QStringLiteral("failed");
                sm.outgoing = true;
                sm.epoch = static_cast<qint64>(QDateTime::currentSecsSinceEpoch());
                m_messages.append(sm);
                trimStoredMessages(m_messages);
                savePersistedMessages();
                scheduleOwnStateSync();
                const ParsedMessage parsed = parseMessageRaw(rawPayload);
                const QString preview = parsed.text.isEmpty()
                                            ? QStringLiteral("[media]")
                                            : parsed.text;
                m_contacts->setLastMessage(peer, preview);
                rebuildConversationList();
                m_conversations->setLastMessage(peer, preview);
                rebuildConversation();
                refreshFeed();
            }, Qt::QueuedConnection);
        });
}

void AppController::loadContactDirectories()
{
    m_contactDirectories.clear();
    QFile f(m_dataDir + QStringLiteral("/contact_directories.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return;
    const QJsonObject dirs =
        doc.object().value(QStringLiteral("directories")).toObject();
    for (auto it = dirs.constBegin(); it != dirs.constEnd(); ++it) {
        const QString subject = lowerStr(it.key());
        if (!checkHexBytes(subject, 32, nullptr))
            continue;
        const QByteArray raw = it.value().toString().toUtf8();
        OwnDeviceDirectoryState dir;
        QString error;
        if (!OwnDeviceSyncCodec::verifyDeviceDirectory(raw, subject, dir,
                                                       error))
            continue;
        ContactDirectoryInfo info;
        info.rawJson = raw;
        info.revision = dir.revision;
        int active = 0;
        for (const OwnDeviceDirectoryEntry &d : dir.devices)
            if (!d.revoked)
                ++active;
        info.activeDevices = active;
        m_contactDirectories.insert(subject, info);
    }
}

void AppController::saveContactDirectories() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject dirs;
    for (auto it = m_contactDirectories.constBegin();
         it != m_contactDirectories.constEnd(); ++it) {
        dirs.insert(it.key(), QString::fromUtf8(it.value().rawJson));
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("directories"), dirs);
    QFile f(m_dataDir + QStringLiteral("/contact_directories.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

bool AppController::applyContactDirectorySnapshot(const QString &subject,
                                                  const QByteArray &rawJson)
{
    const QString pk = lowerStr(subject.trimmed());
    if (!checkHexBytes(pk, 32, nullptr) || rawJson.isEmpty())
        return false;
    OwnDeviceDirectoryState dir;
    QString error;
    if (!OwnDeviceSyncCodec::verifyDeviceDirectory(rawJson, pk, dir, error))
        return false;
    auto existing = m_contactDirectories.constFind(pk);
    if (existing != m_contactDirectories.constEnd()) {
        if (dir.revision < existing->revision)
            return false;
        if (dir.revision == existing->revision) {
            if (existing->rawJson == rawJson)
                return true;
            return false;
        }
    }
    ContactDirectoryInfo info;
    info.rawJson = rawJson;
    info.revision = dir.revision;
    int active = 0;
    for (const OwnDeviceDirectoryEntry &d : dir.devices)
        if (!d.revoked)
            ++active;
    info.activeDevices = active;
    m_contactDirectories.insert(pk, info);
    saveContactDirectories();
    return true;
}

void AppController::loadContactShares()
{
    m_directContactShares.clear();
    m_dismissedContactShares.clear();
    QFile f(m_dataDir + QStringLiteral("/contact_shares.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return;
    const QJsonObject root = doc.object();
    for (const QJsonValue &v : root.value(QStringLiteral("shares")).toArray()) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        DirectContactShareRecord rec;
        rec.id = lowerStr(o.value(QStringLiteral("id")).toString());
        rec.sharer = lowerStr(o.value(QStringLiteral("sharer")).toString());
        rec.subject = lowerStr(o.value(QStringLiteral("subject")).toString());
        if (!checkHexBytes(rec.id, 32, nullptr) ||
            !checkHexBytes(rec.sharer, 32, nullptr) ||
            !checkHexBytes(rec.subject, 32, nullptr))
            continue;
        rec.profileEntryId =
            lowerStr(o.value(QStringLiteral("profile_entry_id")).toString());
        rec.profileEntryRaw =
            o.value(QStringLiteral("profile_entry")).toString();
        rec.profileName =
            o.value(QStringLiteral("profile_name")).toString();
        rec.note = o.value(QStringLiteral("note")).toString();
        rec.via = lowerStr(o.value(QStringLiteral("via")).toString());
        rec.timestamp = static_cast<qint64>(
            o.value(QStringLiteral("timestamp")).toDouble(0));
        m_directContactShares.insert(rec.id, rec);
    }
    for (const QJsonValue &v : root.value(QStringLiteral("dismissed")).toArray()) {
        const QString id = lowerStr(v.toString());
        if (checkHexBytes(id, 32, nullptr))
            m_dismissedContactShares.insert(id);
    }
}

void AppController::saveContactShares() const
{
    QDir().mkpath(m_dataDir);
    QJsonArray sharesArr;
    for (auto it = m_directContactShares.constBegin();
         it != m_directContactShares.constEnd(); ++it) {
        const DirectContactShareRecord &rec = it.value();
        QJsonObject o;
        o.insert(QStringLiteral("id"), rec.id);
        o.insert(QStringLiteral("sharer"), rec.sharer);
        o.insert(QStringLiteral("subject"), rec.subject);
        o.insert(QStringLiteral("profile_entry_id"), rec.profileEntryId);
        o.insert(QStringLiteral("profile_entry"), rec.profileEntryRaw);
        o.insert(QStringLiteral("profile_name"), rec.profileName);
        o.insert(QStringLiteral("note"), rec.note);
        o.insert(QStringLiteral("via"), rec.via);
        o.insert(QStringLiteral("timestamp"), rec.timestamp);
        sharesArr.append(o);
    }
    QStringList dismissed = m_dismissedContactShares.values();
    dismissed.sort();
    QJsonArray dismissedArr;
    for (const QString &id : dismissed)
        dismissedArr.append(id);
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("shares"), sharesArr);
    root.insert(QStringLiteral("dismissed"), dismissedArr);
    QFile f(m_dataDir + QStringLiteral("/contact_shares.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::handleContactShareEnvelope(const QString &author,
                                               const QByteArray &payload)
{
    const QString sender = lowerStr(author);
    if (!checkHexBytes(sender, 32, nullptr))
        return;
    cat::ContactShareInfo info;
    uint64_t issuedAt = 0;
    std::string profileRaw;
    std::string err;
    if (!cat::parseContactSharePayload(payload.toStdString(), info, issuedAt,
                                       profileRaw, err))
        return;
    const QString subject = lowerStr(QString::fromStdString(info.subject));
    if (subject == sender || subject == lowerStr(m_identityPkHex))
        return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const uint64_t nowU = static_cast<uint64_t>(now);
    QString profileEntryId =
        lowerStr(QString::fromStdString(info.profile_entry_id));
    QString profileEntryRaw = QString::fromStdString(profileRaw);
    QString profileName;
    bool profileVerified = false;
    if (!profileRaw.empty()) {
        cat::FeedEntry entry;
        std::string perr;
        const bool valid =
            cat::parseFeedEntryJson(profileRaw, entry, perr) &&
            cat::verifyFeedEntry(entry, nowU, 300, perr) &&
            entry.kind == "profile" &&
            lowerStr(QString::fromStdString(entry.author)) == subject &&
            (profileEntryId.isEmpty() ||
             profileEntryId == QString::fromStdString(entry.id));
        if (valid) {
            if (profileEntryId.isEmpty())
                profileEntryId = QString::fromStdString(entry.id);
            std::string pn;
            if (cat::parseProfileEntryName(entry.extra, pn, perr))
                profileName = QString::fromStdString(pn);
            profileVerified = true;
        } else {
            profileEntryRaw.clear();
        }
    }
    if (!info.device_directory.empty()) {
        applyContactDirectorySnapshot(
            subject, QByteArray::fromStdString(info.device_directory));
    }
    const std::string payloadStr = payload.toStdString();
    const QString id = QString::fromStdString(
        cat::sha256Hex(sender.toStdString() + "\n" + payloadStr));
    DirectContactShareRecord rec;
    rec.id = id;
    rec.sharer = sender;
    rec.subject = subject;
    rec.profileEntryId = profileEntryId;
    rec.profileEntryRaw = profileVerified ? profileEntryRaw : QString();
    rec.profileName = profileName;
    rec.note = QString::fromStdString(info.note);
    rec.via = lowerStr(QString::fromStdString(info.via));
    rec.timestamp = (issuedAt > 0 && issuedAt <= nowU + 3600)
        ? static_cast<qint64>(issuedAt) : now;

    bool inserted = false;
    if (!m_directContactShares.contains(id)) {
        m_directContactShares.insert(id, rec);
        saveContactShares();
        inserted = true;
    }
    if (inserted) {
        toast(QStringLiteral("Contact shared privately by %1")
                  .arg(cleanDisplayName(sender, m_contactNames.value(sender))));
        if (m_core)
            m_core->requestCatalogAuthor(sender, subject);
        refreshFeed();
    }
}

void AppController::dismissContactShare(const QString &shareId)
{
    const QString id = lowerStr(shareId.trimmed());
    if (!checkHexBytes(id, 32, nullptr)) {
        toast(QStringLiteral("Invalid share id"));
        return;
    }
    if (!m_dismissedContactShares.contains(id)) {
        m_dismissedContactShares.insert(id);
        saveContactShares();
    }
    refreshFeed();
    toast(QStringLiteral("Contact share removed"));
}

void AppController::shareContact(const QString &pkHex,
                                 const QString &profileEntryId,
                                 const QString &viaId,
                                 const QString &rawNote,
                                 const QStringList &rawRecipients)
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    const QString subject = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(subject, 32, nullptr)) {
        toast(QStringLiteral("Invalid contact key"));
        return;
    }
    const QString requestedProfile = lowerStr(profileEntryId.trimmed());
    if (!requestedProfile.isEmpty() &&
        !checkHexBytes(requestedProfile, 32, nullptr)) {
        toast(QStringLiteral("Invalid profile entry id"));
        return;
    }
    const QString via = lowerStr(viaId.trimmed());
    if (!via.isEmpty() && !checkHexBytes(via, 32, nullptr)) {
        toast(QStringLiteral("Invalid share reference"));
        return;
    }
    const QString note = rawNote.trimmed().left(511);
    QStringList recipients;
    QSet<QString> seenRecipients;
    for (const QString &raw : rawRecipients) {
        const QString pk = lowerStr(raw.trimmed());
        if (!checkHexBytes(pk, 32, nullptr)) {
            toast(QStringLiteral("Invalid recipient key"));
            return;
        }
        if (!m_contactNames.contains(pk)) {
            toast(QStringLiteral("Private share recipients must be your contacts"));
            return;
        }
        if (!seenRecipients.contains(pk)) {
            seenRecipients.insert(pk);
            recipients.append(pk);
        }
    }
    const bool isContact = m_contactNames.contains(subject);
    const bool knownShare = m_sharedContactSubjects.contains(subject);
    const QByteArray subjectDirectory =
        m_contactDirectories.value(subject).rawJson;
    m_core->postCatalogAction(
        [this, subject, requestedProfile, via, note, isContact, knownShare,
         recipients, subjectDirectory](
            p2pp_daemon_t *d, cat::CatalogClient &catalog) {
            std::string err;
            cat::FeedEntry profile_entry;
            bool profile_known = false;
            if (!requestedProfile.isEmpty()) {
                if (catalog.store().getEntryById(requestedProfile.toStdString(),
                                                 profile_entry, err) &&
                    profile_entry.kind == "profile" &&
                    lowerStr(QString::fromStdString(profile_entry.author)) ==
                        subject) {
                    profile_known = true;
                } else if (!isContact && !knownShare) {
                    QMetaObject::invokeMethod(this, [this]() {
                        toast(QStringLiteral("Shared profile entry is not available"));
                    }, Qt::QueuedConnection);
                    return;
                }
            } else {
                std::string latest_error;
                if (catalog.store().latestEntryOfKind(subject.toStdString(),
                                                      "profile",
                                                      profile_entry,
                                                      latest_error) &&
                    profile_entry.kind == "profile" &&
                    lowerStr(QString::fromStdString(profile_entry.author)) ==
                        subject)
                    profile_known = true;
            }
            if (!isContact && !knownShare && !profile_known) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Contact is not available to share"));
                }, Qt::QueuedConnection);
                return;
            }
            cat::ContactShareInfo info;
            info.subject = subject.toStdString();
            info.referenced_author = subject.toStdString();
            info.profile_entry_id = profile_known
                ? profile_entry.id : requestedProfile.toStdString();
            info.note = note.toStdString();
            info.via = via.toStdString();
            info.device_directory = subjectDirectory.toStdString();
            const uint64_t now =
                static_cast<uint64_t>(std::time(nullptr));
            bool ok = false;
            if (!recipients.isEmpty()) {
                const std::string payload =
                    profile_known
                        ? cat::buildContactSharePayload(
                              info, now, cat::buildFeedEntryJson(profile_entry))
                        : cat::buildContactSharePayload(info, now, "");
                const QByteArray wire = makeSignedEnvelopeJson(
                    d, QStringLiteral("contact_share"),
                    QByteArray::fromStdString(payload));
                ok = !wire.isEmpty();
                if (!ok)
                    err = "failed to sign contact share";
                for (const QString &recipient : recipients) {
                    if (!ok)
                        break;
                    const QByteArray pk = QByteArray::fromHex(recipient.toLatin1());
                    if (pk.size() != 32 ||
                        p2pp_send_message(
                            d,
                            reinterpret_cast<const uint8_t *>(pk.constData()),
                            wire.constData(),
                            static_cast<size_t>(wire.size())) != 0) {
                        ok = false;
                        err = "failed to send contact share";
                        break;
                    }
                }
            } else {
                cat::FeedEntry entry;
                ok = catalog.publishEntry(
                    "contact_share", "", {}, "",
                    cat::buildContactShareExtra(info), entry, err);
                if (ok)
                    ok = catalog.flushPending(now, err);
            }
            const QString message = QString::fromStdString(err);
            const int recipientCount = recipients.size();
            QMetaObject::invokeMethod(this, [this, ok, message, recipientCount]() {
                if (ok) {
                    toast(recipientCount > 0
                              ? QStringLiteral("Contact sent privately to %1 contact(s)")
                                    .arg(recipientCount)
                              : QStringLiteral("Contact shared with your contacts"));
                    if (recipientCount == 0)
                        refreshFeed();
                } else {
                    toast(QStringLiteral("Contact share failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::setCollectionPinned(const QString &collection, bool pinned)
{
    const QString id = collection.trimmed().toLower();
    if (id.size() != 64 || !cat::isHex(id.toStdString(), 64))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction([this, id, pinned](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) {
        std::string err;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        const bool ok = catalog.store().setCollectionPinned(
            id.toStdString(), pinned, now, err);
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, id, pinned, ok, message]() {
            if (!ok) {
                toast(QStringLiteral("Pin failed: %1").arg(message));
                return;
            }
            m_torrents->setPinned(id, pinned);
            toast(pinned ? QStringLiteral("Collection pinned")
                         : QStringLiteral("Collection unpinned"));
            refreshFeed();
        }, Qt::QueuedConnection);
    });
}


void AppController::searchAll(const QString &query, const QString &scope)
{
    const QString q = query.trimmed();
    const quint64 serial = ++m_searchSerial;
    if (q.isEmpty()) {
        m_searchResults.clear();
        m_searchBusy = false;
        emit searchResultsChanged();
        emit searchBusyChanged();
        return;
    }
    if (!m_searchBusy) {
        m_searchBusy = true;
        emit searchBusyChanged();
    }
    const QSet<QString> blockedPeers = m_blockedPeers;
    QVector<FeedPost> searchablePosts;
    for (auto it = m_catalogAllPosts.constBegin();
         it != m_catalogAllPosts.constEnd(); ++it)
        searchablePosts.append(it.value());
    if (searchablePosts.isEmpty() && m_feed)
        searchablePosts = m_feed->posts();

    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        QVariantList results;
        const QString needle = q.toLower();
        for (const FeedPost &p : searchablePosts) {
            if (blockedPeers.contains(p.authorPk))
                continue;
            const QString hay = (p.text + QStringLiteral(" ") + p.title + QStringLiteral(" ") +
                                 p.authorName).toLower();
            if (!hay.contains(needle))
                continue;
            QVariantMap m;
            m.insert(QStringLiteral("kind"), QStringLiteral("post"));
            m.insert(QStringLiteral("id"), p.id);
            m.insert(QStringLiteral("postId"), p.id);
            m.insert(QStringLiteral("pk"), p.authorPk);
            m.insert(QStringLiteral("title"), p.text.isEmpty()
                                                 ? QStringLiteral("(media post)")
                                                 : p.text.left(120));
            m.insert(QStringLiteral("subtitle"), p.authorName);
            m.insert(QStringLiteral("page"), 0);
            results.append(m);
        }
        m_searchResults = results;
        m_searchBusy = false;
        emit searchResultsChanged();
        emit searchBusyChanged();
        return;
    }

    m_core->postCatalogAction(
        [this, q, scope, serial, searchablePosts, blockedPeers](
            p2pp_daemon_t *, cat::CatalogClient &catalog) mutable {
            std::vector<cat::SearchResult> postHits;
            std::vector<cat::SearchResult> commentHits;
            std::vector<cat::CollectionMeta> collectionHits;
            std::vector<cat::HashtagCount> hashtagCounts;
            std::vector<cat::FeedEntry> tagEntries;
            QHash<QString, QString> tagEntrySnippets;
            std::string err;
            const std::string qs = q.toStdString();
            if (scope == QStringLiteral("all") ||
                scope == QStringLiteral("posts")) {
                catalog.store().searchEntries(qs, scope == QStringLiteral("all") ? 40 : 100,
                                              postHits, err);
            }
            if (scope == QStringLiteral("all") ||
                scope == QStringLiteral("comments")) {
                catalog.store().searchComments(qs, scope == QStringLiteral("all") ? 20 : 100,
                                               commentHits, err);
            }
            if (scope == QStringLiteral("all") ||
                scope == QStringLiteral("files")) {
                catalog.store().searchCollections(qs,
                                                  scope == QStringLiteral("all") ? 20 : 100,
                                                  collectionHits, err);
            }
            if (scope == QStringLiteral("all") ||
                scope == QStringLiteral("tags")) {
                catalog.store().listHashtags(300, false, hashtagCounts, err,
                                             catalog.identity().identity_pk);
                std::string tag_query = qs;
                if (!tag_query.empty() && tag_query[0] == '#')
                    tag_query.erase(tag_query.begin());
                if (peeria::hashtags::isValidCanonical(
                        peeria::hashtags::canonicalize(tag_query))) {
                    cat::FeedCursor cur;
                    cat::FeedCursor next;
                    bool more = false;
                    catalog.store().entriesByHashtag(
                        tag_query, false, 60, cur, tagEntries, next, more, err,
                        catalog.identity().identity_pk);
                }
            }
            QHash<QString, FeedPost> extraPosts;
            QSet<QString> knownSearchIds;
            for (const FeedPost &p : searchablePosts)
                knownSearchIds.insert(p.id);
            auto addEntryForSearch = [&](const std::string &rawId) {
                const QString id = lowerStr(QString::fromStdString(rawId));
                if (id.isEmpty() || knownSearchIds.contains(id))
                    return;
                cat::FeedEntry entry;
                std::string eerr;
                if (!catalog.store().getEntryById(id.toStdString(), entry, eerr))
                    return;
                FeedPost fp;
                fp.id = id;
                fp.authorPk = QString::fromStdString(entry.author);
                fp.timestamp = static_cast<qint64>(entry.ts);
                fp.text = QString::fromStdString(entry.text);
                fp.repostOf = QString::fromStdString(entry.repost_of);
                extraPosts.insert(id, fp);
                knownSearchIds.insert(id);
            };
            for (const auto &hit : postHits)
                addEntryForSearch(hit.id);
            for (const auto &entry : tagEntries)
                addEntryForSearch(entry.id);
            for (const auto &hit : commentHits)
                addEntryForSearch(hit.post_id);
            QMetaObject::invokeMethod(this,
                [this, serial, q, scope, postHits = std::move(postHits),
                 commentHits = std::move(commentHits),
                 collectionHits = std::move(collectionHits),
                 hashtagCounts = std::move(hashtagCounts),
                 tagEntries = std::move(tagEntries),
                 extraPosts = std::move(extraPosts),
                 searchablePosts, blockedPeers]() mutable {
                    if (serial != m_searchSerial)
                        return;
                    QHash<QString, FeedPost> extraNamed = extraPosts;
                    for (auto it = extraNamed.begin(); it != extraNamed.end(); ++it) {
                        if (it.value().authorName.isEmpty())
                            it.value().authorName = peerDisplayName(it.value().authorPk);
                    }
                    QHash<QString, const FeedPost *> postsById;
                    for (const FeedPost &p : searchablePosts)
                        postsById.insert(p.id, &p);
                    for (auto it = extraNamed.constBegin();
                         it != extraNamed.constEnd(); ++it)
                        postsById.insert(it.key(), &it.value());
                    auto cleanSnippet = [](const QString &s) {
                        QString out = s;
                        out.remove(QStringLiteral("[["));
                        out.remove(QStringLiteral("]]"));
                        return out;
                    };
                    auto dateText = [](qint64 ts) {
                        return QDateTime::fromSecsSinceEpoch(ts)
                            .toString(QStringLiteral("yyyy-MM-dd HH:mm"));
                    };
                    QVariantList results;
                    QSet<QString> seenPostIds;
                    auto addPost = [&](const FeedPost &p, const QString &snippet) {
                        if (results.size() >= 140 || seenPostIds.contains(p.id))
                            return;
                        if (blockedPeers.contains(p.authorPk))
                            return;
                        seenPostIds.insert(p.id);
                        QVariantMap m;
                        m.insert(QStringLiteral("kind"), QStringLiteral("post"));
                        m.insert(QStringLiteral("id"), p.id);
                        m.insert(QStringLiteral("postId"), p.id);
                        m.insert(QStringLiteral("pk"), p.authorPk);
                        QString title = snippet.trimmed();
                        if (title.isEmpty())
                            title = p.text.isEmpty() ? QStringLiteral("(media post)")
                                                     : p.text.left(120);
                        m.insert(QStringLiteral("title"), title);
                        const QString pname = p.authorName.isEmpty()
                            ? peerDisplayName(p.authorPk) : p.authorName;
                        m.insert(QStringLiteral("subtitle"),
                                 pname + QStringLiteral(" · ") +
                                     dateText(p.timestamp));
                        m.insert(QStringLiteral("timestamp"), p.timestamp);
                        m.insert(QStringLiteral("page"), 0);
                        results.append(m);
                    };
                    for (const auto &hit : postHits) {
                        const QString id = QString::fromStdString(hit.id);
                        auto pit = postsById.constFind(id);
                        if (pit == postsById.constEnd())
                            continue;
                        addPost(*pit.value(), cleanSnippet(QString::fromStdString(hit.snippet)));
                    }
                    if (scope == QStringLiteral("all") ||
                        scope == QStringLiteral("tags")) {
                        for (const auto &entry : tagEntries) {
                            const QString id = QString::fromStdString(entry.id);
                            auto pit = postsById.constFind(id);
                            if (pit != postsById.constEnd())
                                addPost(*pit.value(), QString());
                        }
                        if (scope == QStringLiteral("tags")) {
                            const QString needle = q.startsWith(QLatin1Char('#'))
                                ? q.mid(1).toLower() : q.toLower();
                            for (const auto &tag : hashtagCounts) {
                                const QString t = QString::fromStdString(tag.tag);
                                if (!t.toLower().contains(needle))
                                    continue;
                                QVariantMap m;
                                m.insert(QStringLiteral("kind"), QStringLiteral("tag"));
                                m.insert(QStringLiteral("id"), t);
                                m.insert(QStringLiteral("tag"), t);
                                m.insert(QStringLiteral("title"), QStringLiteral("#") + t);
                                m.insert(QStringLiteral("subtitle"),
                                         QString::number(tag.count) +
                                             (tag.count == 1 ? QStringLiteral(" post")
                                                             : QStringLiteral(" posts")));
                                m.insert(QStringLiteral("page"), 6);
                                results.append(m);
                                if (results.size() >= 160)
                                    break;
                            }
                        }
                    }
                    for (const auto &hit : commentHits) {
                        if (results.size() >= 180)
                            break;
                        const QString hitAuthor = lowerStr(QString::fromStdString(hit.author));
                        if (blockedPeers.contains(hitAuthor))
                            continue;
                        const QString postId = QString::fromStdString(hit.post_id);
                        auto pit = postsById.constFind(postId);
                        if (pit == postsById.constEnd())
                            continue;
                        const FeedPost *post = pit.value();
                        QVariantMap m;
                        m.insert(QStringLiteral("kind"), QStringLiteral("comment"));
                        m.insert(QStringLiteral("id"), QString::fromStdString(hit.id));
                        m.insert(QStringLiteral("postId"), postId);
                        m.insert(QStringLiteral("pk"), QString::fromStdString(hit.author));
                        m.insert(QStringLiteral("title"),
                                 cleanSnippet(QString::fromStdString(hit.snippet)));
                        m.insert(QStringLiteral("subtitle"),
                                 peerDisplayName(QString::fromStdString(hit.author)) +
                                     QStringLiteral(" · comment on ") + post->authorName);
                        m.insert(QStringLiteral("timestamp"),
                                 static_cast<qint64>(hit.ts));
                        m.insert(QStringLiteral("page"), 0);
                        results.append(m);
                    }
                    if (scope == QStringLiteral("all") ||
                        scope == QStringLiteral("people")) {
                        const QString needle = q.toLower();
                        QSet<QString> added;
                        auto addPerson = [&](const QString &pk, const QString &name) {
                            if (results.size() >= 200 || added.contains(pk))
                                return;
                            if (pk.isEmpty() || name.isEmpty() ||
                                (!name.toLower().contains(needle) &&
                                 !pk.toLower().contains(needle)))
                                return;
                            added.insert(pk);
                            QVariantMap m;
                            m.insert(QStringLiteral("kind"), QStringLiteral("contact"));
                            m.insert(QStringLiteral("id"), pk);
                            m.insert(QStringLiteral("pk"), pk);
                            m.insert(QStringLiteral("title"), name);
                            m.insert(QStringLiteral("subtitle"), pk);
                            m.insert(QStringLiteral("page"), 1);
                            results.append(m);
                        };
                        for (auto it = m_contactNames.constBegin();
                             it != m_contactNames.constEnd(); ++it)
                            addPerson(it.key(), peerDisplayName(it.key()));
                        for (auto it = m_peerProfileNames.constBegin();
                             it != m_peerProfileNames.constEnd(); ++it)
                            addPerson(it.key(), peerDisplayName(it.key()));
                        for (const FeedPost &p : searchablePosts)
                            addPerson(p.authorPk,
                                      p.authorName.isEmpty()
                                          ? peerDisplayName(p.authorPk)
                                          : p.authorName);
                    }
                    if (m_searchMessagesEnabled &&
                        (scope == QStringLiteral("all") ||
                         scope == QStringLiteral("messages"))) {
                        const QString needle = q.toLower();
                        int added = 0;
                        for (int i = m_messages.size() - 1;
                             i >= 0 && results.size() < 220 && added < 30; --i) {
                            const StoredMessage &sm = m_messages.at(i);
                            if (blockedPeers.contains(sm.peerPkHex))
                                continue;
                            const ParsedMessage pm = parseMessageRaw(sm.text);
                            if (!pm.text.toLower().contains(needle))
                                continue;
                            ++added;
                            QVariantMap m;
                            m.insert(QStringLiteral("kind"), QStringLiteral("message"));
                            m.insert(QStringLiteral("id"), sm.timestamp);
                            m.insert(QStringLiteral("pk"), sm.peerPkHex);
                            m.insert(QStringLiteral("title"), pm.text.left(140));
                            m.insert(QStringLiteral("subtitle"),
                                     (sm.outgoing ? QStringLiteral("You → ")
                                                  : QStringLiteral("From ")) +
                                         peerDisplayName(sm.peerPkHex));
                            m.insert(QStringLiteral("page"), 1);
                            results.append(m);
                        }
                    }
                    if (scope == QStringLiteral("all") ||
                        scope == QStringLiteral("files")) {
                        for (const auto &c : collectionHits) {
                            if (results.size() >= 240)
                                break;
                            QVariantMap m;
                            m.insert(QStringLiteral("kind"), QStringLiteral("collection"));
                            m.insert(QStringLiteral("id"), QString::fromStdString(c.id));
                            m.insert(QStringLiteral("pk"), QString::fromStdString(c.author));
                            m.insert(QStringLiteral("title"),
                                     c.title.empty()
                                         ? QString::fromStdString(c.id).left(12)
                                         : QString::fromStdString(c.title));
                            m.insert(QStringLiteral("subtitle"),
                                     QStringLiteral("Shared file · ") +
                                         peerDisplayName(QString::fromStdString(c.author)));
                            m.insert(QStringLiteral("page"), 3);
                            results.append(m);
                        }
                    }
                    m_searchResults = results;
                    m_searchBusy = false;
                    emit searchResultsChanged();
                    emit searchBusyChanged();
                }, Qt::QueuedConnection);
        });
}

QVariantMap AppController::postDetail(const QString &postId) const
{
    if (!m_feed)
        return QVariantMap();
    QVector<FeedPost> candidates;
    for (auto it = m_catalogAllPosts.constBegin();
         it != m_catalogAllPosts.constEnd(); ++it)
        candidates.append(it.value());
    if (candidates.isEmpty())
        candidates = m_feed->posts();
    for (const FeedPost &p : candidates) {
        if (p.id != postId)
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("id"), p.id);
        m.insert(QStringLiteral("postId"), p.id);
        m.insert(QStringLiteral("authorPk"), p.authorPk);
        m.insert(QStringLiteral("authorName"), p.authorName);
        m.insert(QStringLiteral("authorInContacts"),
                 p.authorPk != lowerStr(m_identityPkHex) &&
                     m_contactNames.contains(p.authorPk));
        m.insert(QStringLiteral("authorProfileKnown"), p.authorProfileKnown);
        m.insert(QStringLiteral("selfPost"), p.self);
        m.insert(QStringLiteral("timestamp"), p.timestamp);
        m.insert(QStringLiteral("text"), p.text);
        m.insert(QStringLiteral("title"), p.title);
        m.insert(QStringLiteral("repostOf"), p.repostOf);
        m.insert(QStringLiteral("media"), p.media);
        m.insert(QStringLiteral("embedded"), p.embedded);
        m.insert(QStringLiteral("links"), p.links);
        m.insert(QStringLiteral("stats"), p.stats);
        m.insert(QStringLiteral("comments"), p.comments);
        QVariantList tags = p.stats.value(QStringLiteral("hashtags")).toList();
        if (tags.isEmpty()) {
            for (const std::string &tag : peeria::hashtags::extractCanonical(
                     p.text.toStdString(), 32))
                tags.append(QString::fromStdString(tag));
        }
        m.insert(QStringLiteral("hashtags"), tags);
        m.insert(QStringLiteral("commentPolicy"),
                 p.stats.value(QStringLiteral("commentPolicy"),
                               QStringLiteral("anyone")));
        m.insert(QStringLiteral("externalShareable"),
                 p.stats.value(
                     QStringLiteral("externalShareable"),
                     peeria::share::isPostExternallyShareable(
                         p.stats.value(QStringLiteral("commentPolicy"),
                                       QStringLiteral("anyone"))
                             .toString().toStdString())));
        m.insert(QStringLiteral("discoverable"),
                 p.stats.value(QStringLiteral("discoverable"), false));
        m.insert(QStringLiteral("moderationActions"),
                 m_moderationActionsByPost.value(postId));
        m.insert(QStringLiteral("moderationGrants"),
                 m_moderationGrantsByPost.value(postId));
        return m;
    }
    for (const QVariant &v : m_channelCachedPosts) {
        QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() != postId)
            continue;
        m.insert(QStringLiteral("authorName"),
                 peerDisplayName(m.value(QStringLiteral("authorPk")).toString()));
        m.insert(QStringLiteral("authorInContacts"),
                 m_contactNames.contains(
                     lowerStr(m.value(QStringLiteral("authorPk")).toString())));
        m.insert(QStringLiteral("commentPolicy"),
                 m.value(QStringLiteral("commentPolicy"), QStringLiteral("anyone")));
        m.insert(QStringLiteral("externalShareable"),
                 peeria::share::isPostExternallyShareable(
                     m.value(QStringLiteral("commentPolicy"),
                             QStringLiteral("anyone")).toString().toStdString()));
        return m;
    }
    return QVariantMap();
}


QVariantList AppController::allowConversationList() const
{
    QVariantList out;
    for (const QString &pk : m_allowConversation) {
        QVariantMap m;
        m.insert(QStringLiteral("pk"), pk);
        m.insert(QStringLiteral("name"), peerDisplayName(pk));
        out.append(m);
    }
    return out;
}

QVariantList AppController::blockedPeerList() const
{
    QVariantList out;
    for (const QString &pk : m_blockedPeers) {
        QVariantMap m;
        m.insert(QStringLiteral("pk"), pk);
        m.insert(QStringLiteral("name"), peerDisplayName(pk));
        out.append(m);
    }
    return out;
}

bool AppController::currentPeerIsRequest() const
{
    return !m_currentPeerPk.isEmpty() && isRequestPeer(m_currentPeerPk);
}

QString AppController::followStateKey(const QString &follower,
                                      const QString &followee) const
{
    return lowerStr(follower.trimmed()) + QStringLiteral("|") +
           lowerStr(followee.trimmed());
}

void AppController::loadPeerPolicy()
{
    m_messagePolicy = QStringLiteral("following");
    m_commentPolicy = QStringLiteral("anyone");
    m_allowConversation.clear();
    m_blockedPeers.clear();
    m_declinedRequests.clear();
    m_peerPolicyUpdatedAt = 0;
    QFile f(m_dataDir + QStringLiteral("/peer_policy.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject o = doc.object();
            const QString mp = canonicalPolicyNameFromJson(o.value(QStringLiteral("message_policy")));
            if (!mp.isEmpty())
                m_messagePolicy = mp;
            const QString cp = canonicalPolicyNameFromJson(o.value(QStringLiteral("comment_policy")));
            if (!cp.isEmpty())
                m_commentPolicy = cp;
            for (const QJsonValue &v : o.value(QStringLiteral("allow_conversation")).toArray()) {
                const QString pk = lowerStr(v.toString());
                if (checkHexBytes(pk, 32, nullptr))
                    m_allowConversation.insert(pk);
            }
            for (const QJsonValue &v : o.value(QStringLiteral("blocked")).toArray()) {
                const QString pk = lowerStr(v.toString());
                if (checkHexBytes(pk, 32, nullptr))
                    m_blockedPeers.insert(pk);
            }
            const QJsonObject declined = o.value(QStringLiteral("declined_requests")).toObject();
            for (auto it = declined.constBegin(); it != declined.constEnd(); ++it) {
                const QString pk = lowerStr(it.key());
                if (checkHexBytes(pk, 32, nullptr) && it.value().isDouble())
                    m_declinedRequests.insert(pk, static_cast<qint64>(it.value().toDouble(0)));
            }
            m_peerPolicyUpdatedAt = static_cast<qint64>(
                o.value(QStringLiteral("updated_at")).toDouble(0));
        }
    }
}

QJsonObject AppController::peerPolicyObject() const
{
    QJsonObject o;
    o.insert(QStringLiteral("message_policy"), m_messagePolicy);
    o.insert(QStringLiteral("comment_policy"), m_commentPolicy);
    QJsonArray allow;
    for (const QString &pk : m_allowConversation)
        allow.append(pk);
    QJsonArray blocked;
    for (const QString &pk : m_blockedPeers)
        blocked.append(pk);
    QJsonObject declined;
    for (auto it = m_declinedRequests.constBegin(); it != m_declinedRequests.constEnd(); ++it)
        declined.insert(it.key(), static_cast<double>(it.value()));
    o.insert(QStringLiteral("allow_conversation"), allow);
    o.insert(QStringLiteral("blocked"), blocked);
    o.insert(QStringLiteral("declined_requests"), declined);
    o.insert(QStringLiteral("updated_at"), static_cast<double>(m_peerPolicyUpdatedAt));
    return o;
}

void AppController::savePeerPolicy() const
{
    QDir().mkpath(m_dataDir);
    QFile f(m_dataDir + QStringLiteral("/peer_policy.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(peerPolicyObject()).toJson(QJsonDocument::Indented));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void AppController::applyPeerPolicySync(const QJsonObject &obj)
{
    const qint64 remoteUpdated = static_cast<qint64>(
        obj.value(QStringLiteral("updated_at")).toDouble(0));
    if (remoteUpdated <= m_peerPolicyUpdatedAt)
        return;
    const QString mp = canonicalPolicyNameFromJson(obj.value(QStringLiteral("message_policy")));
    const QString cp = canonicalPolicyNameFromJson(obj.value(QStringLiteral("comment_policy")));
    if (!mp.isEmpty())
        m_messagePolicy = mp;
    if (!cp.isEmpty())
        m_commentPolicy = cp;
    QSet<QString> allow;
    for (const QJsonValue &v : obj.value(QStringLiteral("allow_conversation")).toArray()) {
        const QString pk = lowerStr(v.toString());
        if (checkHexBytes(pk, 32, nullptr))
            allow.insert(pk);
    }
    QSet<QString> blocked;
    for (const QJsonValue &v : obj.value(QStringLiteral("blocked")).toArray()) {
        const QString pk = lowerStr(v.toString());
        if (checkHexBytes(pk, 32, nullptr))
            blocked.insert(pk);
    }
    QHash<QString, qint64> declined;
    const QJsonObject d = obj.value(QStringLiteral("declined_requests")).toObject();
    for (auto it = d.constBegin(); it != d.constEnd(); ++it) {
        const QString pk = lowerStr(it.key());
        if (checkHexBytes(pk, 32, nullptr) && it.value().isDouble())
            declined.insert(pk, static_cast<qint64>(it.value().toDouble(0)));
    }
    const QSet<QString> previousBlocked = m_blockedPeers;
    m_allowConversation = allow;
    m_blockedPeers = blocked;
    m_declinedRequests = declined;
    m_peerPolicyUpdatedAt = remoteUpdated;
    savePeerPolicy();
    QSet<QString> changedBlocked = blocked;
    changedBlocked.unite(previousBlocked);
    for (const QString &peer : changedBlocked) {
        const bool isBlocked = blocked.contains(peer);
        if (isBlocked != previousBlocked.contains(peer))
            recordSignedUserBan(peer, isBlocked);
    }
    ++m_policyRevision;
    emit peerPolicyChanged();
    updateUnreadTotal();
    rebuildConversationList();
    refreshFeed();
}

void AppController::loadFollowStates()
{
    m_followStates.clear();
    QFile f(m_dataDir + QStringLiteral("/follow_records.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isArray()) {
            for (const QJsonValue &v : doc.array()) {
                if (!v.isObject())
                    continue;
                const QJsonObject o = v.toObject();
                const QString follower = lowerStr(o.value(QStringLiteral("follower")).toString());
                const QString followee = lowerStr(o.value(QStringLiteral("followee")).toString());
                const QString action = o.value(QStringLiteral("action")).toString();
                const qint64 seq = static_cast<qint64>(o.value(QStringLiteral("seq")).toDouble(0));
                const QString raw = o.value(QStringLiteral("raw")).toString();
                if (!checkHexBytes(follower, 32, nullptr) ||
                    !checkHexBytes(followee, 32, nullptr) || raw.isEmpty() ||
                    seq <= 0 || (action != QLatin1String("follow") &&
                                 action != QLatin1String("unfollow")))
                    continue;
                m_followStates.insert(followStateKey(follower, followee),
                                      FollowState{action, seq, raw});
            }
        }
    }
}

void AppController::saveFollowStates() const
{
    QDir().mkpath(m_dataDir);
    QJsonArray arr = followRecordsSyncArray();
    QFile f(m_dataDir + QStringLiteral("/follow_records.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

QJsonArray AppController::followRecordsSyncArray() const
{
    QJsonArray arr;
    for (auto it = m_followStates.constBegin(); it != m_followStates.constEnd(); ++it) {
        const QStringList parts = it.key().split(QLatin1Char('|'));
        if (parts.size() != 2)
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("follower"), parts.at(0));
        o.insert(QStringLiteral("followee"), parts.at(1));
        o.insert(QStringLiteral("action"), it.value().action);
        o.insert(QStringLiteral("seq"), static_cast<double>(it.value().seq));
        o.insert(QStringLiteral("raw"), it.value().raw);
        arr.append(o);
    }
    return arr;
}

void AppController::sendOwnFollowRecord(const QString &followeeRaw,
                                        const QString &action)
{
    const QString followee = lowerStr(followeeRaw.trimmed());
    const QString self = lowerStr(m_identityPkHex);
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady() ||
        !checkHexBytes(self, 32, nullptr) ||
        !checkHexBytes(followee, 32, nullptr) || self == followee)
        return;
    if (action != QLatin1String("follow") && action != QLatin1String("unfollow"))
        return;
    peeria::peer::FollowRecord rec;
    rec.action = action.toStdString();
    rec.follower = self.toStdString();
    rec.followee = followee.toStdString();
    const QString key = followStateKey(self, followee);
    rec.seq = static_cast<uint64_t>(m_followStates.value(key).seq + 1);
    rec.issued_at = static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch());
    std::string perr;
    if (!peeria::peer::validateFollowRecord(rec, perr))
        return;
    const QByteArray payload = QByteArray::fromStdString(
        peeria::peer::followRecordPayloadJson(rec));
    const QString kind = QString::fromStdString(
        peeria::peer::followRecordEnvelopeKind(rec));
    const qint64 seq = static_cast<qint64>(rec.seq);
    const uint64_t nowU = rec.issued_at;
    // Reserve the sequence immediately so rapid follow/unfollow changes get
    // monotonic proof sequences. The signed raw envelope is filled on the
    // daemon thread when signing completes.
    m_followStates.insert(key, FollowState{action, seq, QString()});
    saveFollowStates();
    QPointer<AppController> selfGuard(this);
    m_core->postCatalogAction(
        [selfGuard, key, action, seq, followee, kind, payload, nowU](
            p2pp_daemon_t *d, cat::CatalogClient &catalog) {
            if (!selfGuard)
                return;
            const QString raw = makeSignedEnvelopeJson(d, kind, payload);
            if (raw.isEmpty())
                return;
            const QByteArray pkBytes = QByteArray::fromHex(followee.toLatin1());
            if (pkBytes.size() == 32) {
                const QByteArray wire = raw.toUtf8();
                p2pp_send_message(
                    d, reinterpret_cast<const uint8_t *>(pkBytes.constData()),
                    wire.constData(), static_cast<size_t>(wire.size()));
            }
            bool changed = false;
            std::string err;
            catalog.store().applyFollowRecordEnvelope(
                raw.toStdString(), nowU, changed, nullptr, err);
            if (action == QLatin1String("follow"))
                catalog.requestAuthorFeed(followee.toStdString(),
                                          followee.toStdString());
            AppController *self = selfGuard.data();
            QMetaObject::invokeMethod(self, [self, key, action, seq, raw]() {
                auto it = self->m_followStates.find(key);
                if (it == self->m_followStates.end() || it->seq != seq ||
                    it->action != action)
                    return;
                it->raw = raw;
                self->saveFollowStates();
                ++self->m_policyRevision;
                emit self->peerPolicyChanged();
                self->rebuildConversationList();
                self->scheduleOwnStateSync();
            }, Qt::QueuedConnection);
        });
}

void AppController::handleIncomingFollowEnvelope(const QString &rawEnvelope,
                                                 const QByteArray &payloadBytes)
{
    QJsonParseError perr;
    const QJsonDocument pdoc = QJsonDocument::fromJson(payloadBytes, &perr);
    if (perr.error != QJsonParseError::NoError || !pdoc.isObject())
        return;
    const QJsonObject p = pdoc.object();
    const QString action = p.value(QStringLiteral("action")).toString();
    const QString follower = lowerStr(p.value(QStringLiteral("follower")).toString());
    const QString followee = lowerStr(p.value(QStringLiteral("followee")).toString());
    const qint64 seq = static_cast<qint64>(p.value(QStringLiteral("seq")).toDouble(0));
    const qint64 issued = static_cast<qint64>(p.value(QStringLiteral("issued_at")).toDouble(0));
    if ((action != QLatin1String("follow") && action != QLatin1String("unfollow")) ||
        !checkHexBytes(follower, 32, nullptr) ||
        !checkHexBytes(followee, 32, nullptr) || follower == followee || seq <= 0)
        return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (issued <= 0 || issued > now + 300)
        return;
    QJsonParseError rerr;
    const QJsonDocument rdoc = QJsonDocument::fromJson(rawEnvelope.toUtf8(), &rerr);
    if (rerr.error != QJsonParseError::NoError || !rdoc.isObject())
        return;
    const QJsonObject ro = rdoc.object();
    const QString envAuthor = lowerStr(ro.value(QStringLiteral("author")).toString());
    const QString envKind = ro.value(QStringLiteral("kind")).toString();
    const QString expectedKind = action == QLatin1String("unfollow")
                                     ? QStringLiteral("peeria-unfollow-v1")
                                     : QStringLiteral("peeria-follow-v1");
    if (envAuthor != follower || envKind != expectedKind)
        return;
    const QString key = followStateKey(follower, followee);
    const auto existing = m_followStates.constFind(key);
    if (existing != m_followStates.constEnd()) {
        if (existing.value().seq > seq)
            return;
        if (existing.value().seq == seq && existing.value().action == action &&
            existing.value().raw == rawEnvelope)
            return;
        if (existing.value().seq == seq && existing.value().action != action)
            return;
    }
    m_followStates.insert(key, FollowState{action, seq, rawEnvelope});
    saveFollowStates();
    const std::string rawStd = rawEnvelope.toStdString();
    const uint64_t nowU = static_cast<uint64_t>(now);
    const QString followAction = action;
    const QString followFollower = follower;
    const QString followFollowee = followee;
    const QString selfPk = lowerStr(m_identityPkHex);
    m_core->postCatalogAction(
        [rawStd, nowU, followAction, followFollower, followFollowee, selfPk](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            bool changed = false;
            std::string err;
            catalog.store().applyFollowRecordEnvelope(rawStd, nowU, changed,
                                                      nullptr, err);
            if (followAction == QLatin1String("follow") &&
                followFollowee == selfPk) {
                /* A peer started following us: announce our existing head so
                   they can pull our feed without us following them back. */
                catalog.sendOwnHeadUpdateTo(followFollower.toStdString());
            }
        });
    ++m_policyRevision;
    emit peerPolicyChanged();
    rebuildConversationList();
    refreshFeed();
}

bool AppController::isConversationAllowed(const QString &pkHex) const
{
    return m_allowConversation.contains(lowerStr(pkHex.trimmed()));
}

bool AppController::isPeerBlocked(const QString &pkHex) const
{
    return m_blockedPeers.contains(lowerStr(pkHex.trimmed()));
}

bool AppController::peerIsFollower(const QString &pkHex) const
{
    const QString peer = lowerStr(pkHex.trimmed());
    const QString self = lowerStr(m_identityPkHex);
    if (!checkHexBytes(peer, 32, nullptr) || !checkHexBytes(self, 32, nullptr) ||
        peer == self)
        return false;
    const auto it = m_followStates.constFind(followStateKey(peer, self));
    return it != m_followStates.constEnd() && it.value().action == QLatin1String("follow");
}

bool AppController::peerIsFriend(const QString &pkHex) const
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (peer.isEmpty() || peer == lowerStr(m_identityPkHex))
        return false;
    const bool following = m_contactNames.contains(peer) || [&]() {
        const QString self = lowerStr(m_identityPkHex);
        if (!checkHexBytes(self, 32, nullptr))
            return false;
        const auto it = m_followStates.constFind(followStateKey(self, peer));
        return it != m_followStates.constEnd() &&
               it.value().action == QLatin1String("follow");
    }();
    return following && peerIsFollower(peer);
}

QString AppController::peerRelationLabel(const QString &pkHex) const
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (peer == lowerStr(m_identityPkHex))
        return QStringLiteral("You");
    if (isPeerBlocked(peer))
        return QStringLiteral("Blocked");
    if (peerIsFriend(peer))
        return QStringLiteral("Friend");
    if (peerIsFollower(peer))
        return QStringLiteral("Follower");
    if (m_contactNames.contains(peer))
        return QStringLiteral("Following");
    return QStringLiteral("No relation");
}

QVariantList AppController::relationPeers(const QString &kind) const
{
    const QString self = lowerStr(m_identityPkHex);
    QSet<QString> following;
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd(); ++it) {
        const QString pk = lowerStr(it.key());
        if (checkHexBytes(pk, 32, nullptr) && pk != self)
            following.insert(pk);
    }
    for (auto it = m_followStates.constBegin(); it != m_followStates.constEnd(); ++it) {
        const QStringList parts = it.key().split(QLatin1Char('|'));
        if (parts.size() != 2 || it.value().action != QLatin1String("follow"))
            continue;
        if (parts.at(0) == self && checkHexBytes(parts.at(1), 32, nullptr) &&
            parts.at(1) != self)
            following.insert(parts.at(1));
    }
    QSet<QString> followers;
    for (auto it = m_followStates.constBegin(); it != m_followStates.constEnd(); ++it) {
        const QStringList parts = it.key().split(QLatin1Char('|'));
        if (parts.size() != 2 || it.value().action != QLatin1String("follow"))
            continue;
        if (parts.at(1) == self && checkHexBytes(parts.at(0), 32, nullptr) &&
            parts.at(0) != self)
            followers.insert(parts.at(0));
    }
    QSet<QString> result;
    const QString k = lowerStr(kind.trimmed());
    if (k == QLatin1String("followers")) {
        result = followers;
    } else if (k == QLatin1String("following")) {
        result = following;
    } else if (k == QLatin1String("friends")) {
        for (const QString &pk : followers)
            if (following.contains(pk))
                result.insert(pk);
    } else {
        return QVariantList();
    }
    QStringList ordered = result.values();
    ordered.sort();
    QVariantList out;
    for (const QString &pk : ordered) {
        QVariantMap m;
        m.insert(QStringLiteral("pk"), pk);
        m.insert(QStringLiteral("name"), peerDisplayName(pk));
        out.append(m);
    }
    return out;
}

int AppController::relationCount(const QString &kind) const
{
    return relationPeers(kind).size();
}

QString AppController::peerName(const QString &pkHex) const
{
    return peerDisplayName(lowerStr(pkHex.trimmed()));
}

bool AppController::isDirectMessageAllowed(const QString &pkHex) const
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (peer.isEmpty() || peer == lowerStr(m_identityPkHex))
        return false;
    if (m_blockedPeers.contains(peer))
        return false;
    peeria::peer::AudiencePolicy policy;
    std::string err;
    if (!peeria::peer::parseAudiencePolicyName(
            m_messagePolicy.toStdString(), policy, err))
        policy = peeria::peer::defaultMessagePolicy();
    peeria::peer::RelationState state;
    const QString self = lowerStr(m_identityPkHex);
    const auto selfFollows = m_followStates.constFind(followStateKey(self, peer));
    state.following = m_contactNames.contains(peer) ||
        (selfFollows != m_followStates.constEnd() &&
         selfFollows.value().action == QLatin1String("follow"));
    state.follower = peerIsFollower(peer);
    state.friend_ = state.following && state.follower;
    return peeria::peer::directMessageAllowed(
        policy, state, m_allowConversation.contains(peer), false);
}

bool AppController::isRequestPeer(const QString &pkHex) const
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(peer, 32, nullptr) || peer == lowerStr(m_identityPkHex))
        return false;
    if (m_blockedPeers.contains(peer))
        return false;
    if (isDirectMessageAllowed(peer))
        return false;
    qint64 latestInbound = 0;
    for (const StoredMessage &sm : m_messages) {
        if (sm.peerPkHex != peer || sm.outgoing)
            continue;
        if (sm.epoch > latestInbound)
            latestInbound = sm.epoch;
    }
    if (latestInbound <= 0)
        return false;
    const qint64 declined = m_declinedRequests.value(peer, 0);
    return declined < latestInbound;
}

bool AppController::isMessageRequest(const QString &pkHex) const
{
    return isRequestPeer(pkHex);
}

void AppController::setMessagePolicy(const QString &policy)
{
    peeria::peer::AudiencePolicy parsed;
    std::string err;
    if (!peeria::peer::parseAudiencePolicyName(policy.toStdString(), parsed, err)) {
        toast(QStringLiteral("Unknown message policy"));
        return;
    }
    const QString canonical = QString::fromStdString(
        peeria::peer::audiencePolicyName(parsed));
    if (canonical == m_messagePolicy)
        return;
    m_messagePolicy = canonical;
    m_peerPolicyUpdatedAt = qMax<qint64>(
        QDateTime::currentSecsSinceEpoch(), m_peerPolicyUpdatedAt + 1);
    savePeerPolicy();
    ++m_policyRevision;
    emit peerPolicyChanged();
    rebuildConversationList();
    scheduleOwnStateSync();
    toast(QStringLiteral("Message policy updated"));
}

void AppController::setCommentPolicy(const QString &policy)
{
    peeria::peer::AudiencePolicy parsed;
    std::string err;
    if (!peeria::peer::parseAudiencePolicyName(policy.toStdString(), parsed, err)) {
        toast(QStringLiteral("Unknown comment policy"));
        return;
    }
    const QString canonical = QString::fromStdString(
        peeria::peer::audiencePolicyName(parsed));
    if (canonical == m_commentPolicy)
        return;
    m_commentPolicy = canonical;
    m_peerPolicyUpdatedAt = qMax<qint64>(
        QDateTime::currentSecsSinceEpoch(), m_peerPolicyUpdatedAt + 1);
    savePeerPolicy();
    ++m_policyRevision;
    emit peerPolicyChanged();
    refreshFeed();
    scheduleOwnStateSync();
    toast(QStringLiteral("Default comment policy updated"));
}

void AppController::moderateComment(const QString &postId,
                                     const QString &activityId, bool hide)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString aid = lowerStr(activityId.trimmed());
    if (!checkHexBytes(pid, 32, nullptr) || !checkHexBytes(aid, 32, nullptr)) {
        toast(QStringLiteral("Invalid comment reference"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, aid, hide, self](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::moderation::ModerationAction action;
        action.action = hide ? "hide_comment" : "unhide_comment";
        action.author = self.toStdString();
        action.actor = self.toStdString();
        action.post_id = pid.toStdString();
        action.activity_id = aid.toStdString();
        action.issued_at = now;
        action.seq = static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
        action.id = peeria::moderation::computeModerationActionId(action);
        const QByteArray payload = QByteArray::fromStdString(
            peeria::moderation::moderationActionPayloadJson(action));
        const QString raw = makeSignedEnvelopeJson(
            d, QString::fromLatin1(peeria::moderation::kActionEnvelopeKind),
            payload);
        std::string err;
        bool ok = !raw.isEmpty();
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyModerationRecordEnvelope(
                raw.toStdString(), now, changed, err);
        } else {
            err = "failed to sign moderation action";
        }
        if (ok)
            catalog.broadcastModerationRecord(pid.toStdString(), raw.toStdString());
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, hide]() {
            if (ok) {
                toast(hide ? QStringLiteral("Comment hidden")
                           : QStringLiteral("Comment restored"));
                refreshFeed();
                emit moderationChanged();
            } else {
                toast(QStringLiteral("Moderation failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::banPostCommentAuthor(const QString &postId,
                                         const QString &authorPk, bool ban)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString target = lowerStr(authorPk.trimmed());
    if (!checkHexBytes(pid, 32, nullptr) || !checkHexBytes(target, 32, nullptr)) {
        toast(QStringLiteral("Invalid moderation target"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, target, ban, self](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::moderation::ModerationAction action;
        action.action = ban ? "ban_author" : "unban_author";
        action.author = self.toStdString();
        action.actor = self.toStdString();
        action.post_id = pid.toStdString();
        action.target_author = target.toStdString();
        action.issued_at = now;
        action.seq = static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
        action.id = peeria::moderation::computeModerationActionId(action);
        const QByteArray payload = QByteArray::fromStdString(
            peeria::moderation::moderationActionPayloadJson(action));
        const QString raw = makeSignedEnvelopeJson(
            d, QString::fromLatin1(peeria::moderation::kActionEnvelopeKind),
            payload);
        std::string err;
        bool ok = !raw.isEmpty();
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyModerationRecordEnvelope(
                raw.toStdString(), now, changed, err);
        } else {
            err = "failed to sign moderation action";
        }
        if (ok)
            catalog.broadcastModerationRecord(pid.toStdString(), raw.toStdString());
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, ban]() {
            if (ok) {
                toast(ban ? QStringLiteral("Author banned from this post")
                          : QStringLiteral("Author unbanned"));
                refreshFeed();
                emit moderationChanged();
            } else {
                toast(QStringLiteral("Moderation failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::delegatePostModerator(const QString &postId,
                                          const QString &moderatorPk)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString moderator = lowerStr(moderatorPk.trimmed());
    if (!checkHexBytes(pid, 32, nullptr) || !checkHexBytes(moderator, 32, nullptr))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, moderator, self](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::moderation::ModerationGrant grant;
        grant.delegator = self.toStdString();
        grant.moderator = moderator.toStdString();
        grant.scope = "post";
        grant.post_id = pid.toStdString();
        grant.issued_at = now;
        grant.expires_at = now + 7 * 86400ULL;
        grant.seq = static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
        grant.id = peeria::moderation::computeModerationGrantId(grant);
        const QByteArray payload = QByteArray::fromStdString(
            peeria::moderation::moderationGrantPayloadJson(grant));
        const QString raw = makeSignedEnvelopeJson(
            d, QString::fromLatin1(peeria::moderation::kGrantEnvelopeKind),
            payload);
        std::string err;
        bool ok = !raw.isEmpty();
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyModerationRecordEnvelope(
                raw.toStdString(), now, changed, err);
            if (ok)
                catalog.broadcastModerationRecord(pid.toStdString(),
                                                   raw.toStdString());
        } else {
            err = "failed to sign moderation grant";
        }
        const QString message = QString::fromStdString(err);
        const QString grantId = QString::fromStdString(grant.id);
        QMetaObject::invokeMethod(this, [this, ok, message, grantId]() {
            if (ok) {
                toast(QStringLiteral("Delegated moderator (%1)").arg(grantId.left(12)));
                emit moderationChanged();
            } else
                toast(QStringLiteral("Delegation failed: %1").arg(message));
        }, Qt::QueuedConnection);
    });
}

void AppController::revokePostModerator(const QString &postId,
                                        const QString &grantId)
{
    const QString pid = lowerStr(postId.trimmed());
    const QString gid = lowerStr(grantId.trimmed());
    if (!checkHexBytes(pid, 32, nullptr) || !checkHexBytes(gid, 32, nullptr))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, gid, self](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::moderation::ModerationRevoke revoke;
        revoke.grant_id = gid.toStdString();
        revoke.delegator = self.toStdString();
        revoke.issued_at = now;
        revoke.seq = static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
        const QByteArray payload = QByteArray::fromStdString(
            peeria::moderation::moderationRevokePayloadJson(revoke));
        const QString raw = makeSignedEnvelopeJson(
            d, QString::fromLatin1(peeria::moderation::kRevokeEnvelopeKind),
            payload);
        std::string err;
        bool ok = !raw.isEmpty();
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyModerationRecordEnvelope(
                raw.toStdString(), now, changed, err);
            if (ok)
                catalog.broadcastModerationRecord(pid.toStdString(),
                                                   raw.toStdString());
        } else {
            err = "failed to sign moderation revoke";
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message]() {
            if (ok) {
                toast(QStringLiteral("Moderator revoked"));
                emit moderationChanged();
            } else {
                toast(QStringLiteral("Revoke failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::setPostDiscoverable(const QString &postId, bool discoverable)
{
    const QString pid = lowerStr(postId.trimmed());
    if (!checkHexBytes(pid, 32, nullptr))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, discoverable, self](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        cat::FeedEntry entry;
        std::string err;
        peeria::post::PostOverlayRecord existing;
        bool has_existing = false;
        bool ok = catalog.store().getEntryById(pid.toStdString(), entry, err);
        if (ok && entry.author != self.toStdString()) {
            err = "only the post author can change discoverability";
            ok = false;
        }
        cat::PostMetadata effective;
        bool retracted = false;
        if (ok &&
            !catalog.store().effectivePostMetadata(pid.toStdString(), effective,
                                                   retracted, err))
            ok = false;
        if (ok && retracted) {
            err = "post has been retracted";
            ok = false;
        }
        if (ok &&
            !catalog.store().getPostOverlay(pid.toStdString(), existing,
                                            has_existing, err))
            ok = false;
        peeria::post::PostOverlayRecord record;
        QString raw;
        if (ok) {
            record.action = "update";
            record.post_id = pid.toStdString();
            record.author = self.toStdString();
            record.seq = std::max<uint64_t>(
                static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL,
                has_existing ? existing.seq + 1 : 1);
            record.issued_at = now;
            record.hashtags = effective.hashtags;
            if (record.hashtags.empty()) {
                for (const std::string &tag : peeria::hashtags::extractCanonical(
                         entry.text, 32))
                    record.hashtags.push_back(tag);
            }
            record.discoverable = discoverable;
            if (discoverable && record.hashtags.empty()) {
                err = "at least one hashtag is required for discoverable posts";
                ok = false;
            }
            if (ok && effective.has_comment_policy) {
                record.has_comment_policy = true;
                record.comment_policy = effective.comment_policy;
            }
        }
        if (ok) {
            const QByteArray payload = QByteArray::fromStdString(
                peeria::post::postOverlayPayloadJson(record));
            raw = makeSignedEnvelopeJson(
                d, QString::fromLatin1(peeria::post::kUpdateEnvelopeKind),
                payload);
            if (raw.isEmpty()) {
                err = "failed to sign post update";
                ok = false;
            }
        }
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyPostOverlayEnvelope(
                raw.toStdString(), now, changed, nullptr, err);
            if (ok)
                catalog.broadcastPostOverlayRecord(pid.toStdString(),
                                                   raw.toStdString());
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message, discoverable]() {
            if (ok) {
                toast(discoverable
                          ? QStringLiteral("Post is now discoverable in channels")
                          : QStringLiteral("Post is no longer discoverable"));
                emit postOverlaysChanged();
                refreshFeed();
            } else {
                toast(QStringLiteral("Post update failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::retractPost(const QString &postId)
{
    const QString pid = lowerStr(postId.trimmed());
    if (!checkHexBytes(pid, 32, nullptr))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, pid, self](p2pp_daemon_t *d,
                                                cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        cat::FeedEntry entry;
        std::string err;
        bool ok = catalog.store().getEntryById(pid.toStdString(), entry, err);
        if (ok && entry.author != self.toStdString()) {
            err = "only the post author can retract a post";
            ok = false;
        }
        peeria::post::PostOverlayRecord existing;
        bool has_existing = false;
        if (ok &&
            !catalog.store().getPostOverlay(pid.toStdString(), existing,
                                            has_existing, err))
            ok = false;
        peeria::post::PostOverlayRecord record;
        QString raw;
        if (ok) {
            record.action = "retract";
            record.post_id = pid.toStdString();
            record.author = self.toStdString();
            record.seq = std::max<uint64_t>(
                static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL,
                has_existing ? existing.seq + 1 : 1);
            record.issued_at = now;
            const QByteArray payload = QByteArray::fromStdString(
                peeria::post::postOverlayPayloadJson(record));
            raw = makeSignedEnvelopeJson(
                d, QString::fromLatin1(peeria::post::kRetractEnvelopeKind),
                payload);
            if (raw.isEmpty()) {
                err = "failed to sign post retraction";
                ok = false;
            }
        }
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyPostOverlayEnvelope(
                raw.toStdString(), now, changed, nullptr, err);
            if (ok)
                catalog.broadcastPostOverlayRecord(pid.toStdString(),
                                                   raw.toStdString());
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, message]() {
            if (ok) {
                toast(QStringLiteral("Post retracted"));
                emit postOverlaysChanged();
                refreshFeed();
            } else {
                toast(QStringLiteral("Retract failed: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::allowConversation(const QString &pkHex, bool allowed)
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(peer, 32, nullptr))
        return;
    bool changed = false;
    if (allowed) {
        if (!m_allowConversation.contains(peer)) {
            m_allowConversation.insert(peer);
            changed = true;
        }
        if (m_declinedRequests.remove(peer) > 0)
            changed = true;
    } else {
        if (m_allowConversation.remove(peer))
            changed = true;
    }
    if (!changed)
        return;
    m_peerPolicyUpdatedAt = qMax<qint64>(
        QDateTime::currentSecsSinceEpoch(), m_peerPolicyUpdatedAt + 1);
    savePeerPolicy();
    ++m_policyRevision;
    emit peerPolicyChanged();
    rebuildConversationList();
    scheduleOwnStateSync();
}

void AppController::acceptConversationRequest(const QString &pkHex)
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(peer, 32, nullptr))
        return;
    allowConversation(peer, true);
    toast(QStringLiteral("Conversation allowed"));
}

void AppController::declineConversationRequest(const QString &pkHex)
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(peer, 32, nullptr))
        return;
    m_declinedRequests.insert(peer, QDateTime::currentSecsSinceEpoch());
    m_peerPolicyUpdatedAt = qMax<qint64>(
        QDateTime::currentSecsSinceEpoch(), m_peerPolicyUpdatedAt + 1);
    savePeerPolicy();
    ++m_policyRevision;
    emit peerPolicyChanged();
    if (m_currentPeerPk == peer && isRequestPeer(peer))
        selectConversation(QString());
    rebuildConversationList();
    scheduleOwnStateSync();
    toast(QStringLiteral("Request hidden (not blocked)"));
}

void AppController::setPeerBlocked(const QString &pkHex, bool blocked)
{
    const QString peer = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(peer, 32, nullptr))
        return;
    bool changed = false;
    if (blocked) {
        if (!m_blockedPeers.contains(peer)) {
            m_blockedPeers.insert(peer);
            changed = true;
        }
        if (m_allowConversation.remove(peer))
            changed = true;
        if (m_declinedRequests.remove(peer) > 0)
            changed = true;
    } else {
        if (m_blockedPeers.remove(peer))
            changed = true;
    }
    if (!changed)
        return;
    m_peerPolicyUpdatedAt = qMax<qint64>(
        QDateTime::currentSecsSinceEpoch(), m_peerPolicyUpdatedAt + 1);
    savePeerPolicy();
    ++m_policyRevision;
    emit peerPolicyChanged();
    rebuildConversationList();
    if (blocked && m_currentPeerPk == peer)
        selectConversation(QString());
    scheduleOwnStateSync();
    recordSignedUserBan(peer, blocked);
    toast(blocked ? QStringLiteral("Peer blocked") : QStringLiteral("Peer unblocked"));
}

void AppController::recordSignedUserBan(const QString &peer, bool banned)
{
    if (!m_core || !m_core->isCatalogReady())
        return;
    const QString self = lowerStr(m_identityPkHex);
    const QString target = lowerStr(peer.trimmed());
    if (!checkHexBytes(self, 32, nullptr) ||
        !checkHexBytes(target, 32, nullptr) || self == target)
        return;
    m_core->postCatalogAction([self, target, banned](
                                  p2pp_daemon_t *d,
                                  cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::moderation::UserBanRecord ban;
        ban.owner = self.toStdString();
        ban.target = target.toStdString();
        ban.action = banned ? "ban" : "unban";
        ban.scope = "all";
        ban.issued_at = now;
        ban.seq = static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL;
        ban.id = peeria::moderation::computeUserBanId(ban);
        const QByteArray payload = QByteArray::fromStdString(
            peeria::moderation::userBanPayloadJson(ban));
        const QString raw = makeSignedEnvelopeJson(
            d, QString::fromLatin1(peeria::moderation::kUserBanEnvelopeKind),
            payload);
        if (raw.isEmpty())
            return;
        bool changed = false;
        std::string err;
        if (catalog.store().applyModerationRecordEnvelope(raw.toStdString(),
                                                            now, changed, err))
            catalog.broadcastUserBanRecord(raw.toStdString());
    });
}

void AppController::loadChannelSubscriptions()
{
    m_channelSubscriptions.clear();
    m_channelRelays.clear();
    QFile f(m_dataDir + QStringLiteral("/channels.json"));
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject()) {
            const QJsonObject root = doc.object();
            for (const QJsonValue &v : root.value(QStringLiteral("subscriptions")).toArray()) {
                if (!v.isObject())
                    continue;
                const QString raw = v.toObject().value(QStringLiteral("tag")).toString();
                const std::string canon = peeria::hashtags::canonicalize(raw.toStdString());
                if (!peeria::hashtags::isValidCanonical(canon))
                    continue;
                const QJsonObject o = v.toObject();
                QVariantMap m;
                m.insert(QStringLiteral("tag"), QString::fromStdString(canon));
                m.insert(QStringLiteral("includeInMainFeed"),
                         o.value(QStringLiteral("include_in_main_feed")).toBool(false));
                m.insert(QStringLiteral("muted"),
                         o.value(QStringLiteral("muted")).toBool(false));
                m.insert(QStringLiteral("push"),
                         o.value(QStringLiteral("push")).toBool(false));
                m.insert(QStringLiteral("addedAt"),
                         static_cast<qint64>(o.value(QStringLiteral("added_at")).toDouble(0)));
                m.insert(QStringLiteral("lastSeen"),
                         static_cast<qint64>(o.value(QStringLiteral("last_seen")).toDouble(0)));
                const int lim = o.value(QStringLiteral("cache_limit"))
                                    .toInt(m_channelCacheLimit);
                m.insert(QStringLiteral("cacheLimit"), qBound(10, lim, 2000));
                m.insert(QStringLiteral("lastSyncAt"),
                         static_cast<qint64>(o.value(QStringLiteral("last_sync_at")).toDouble(0)));
                m.insert(QStringLiteral("sources"),
                         o.value(QStringLiteral("sources")).toObject().toVariantMap());
                m_channelSubscriptions.append(m);
            }
            for (const QJsonValue &v : root.value(QStringLiteral("relays")).toArray()) {
                const QString relay = v.toString().trimmed();
                if (!relay.isEmpty() && !m_channelRelays.contains(relay))
                    m_channelRelays.append(relay);
            }
        }
    }
    emit channelSubscriptionsChanged();
    emit channelRelaysChanged();
}

void AppController::saveChannelSubscriptions() const
{
    QDir().mkpath(m_dataDir);
    QJsonArray arr;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        QJsonObject o;
        o.insert(QStringLiteral("tag"), m.value(QStringLiteral("tag")).toString());
        o.insert(QStringLiteral("include_in_main_feed"),
                 m.value(QStringLiteral("includeInMainFeed")).toBool());
        o.insert(QStringLiteral("muted"), m.value(QStringLiteral("muted")).toBool());
        o.insert(QStringLiteral("push"), m.value(QStringLiteral("push")).toBool());
        o.insert(QStringLiteral("added_at"),
                 static_cast<double>(m.value(QStringLiteral("addedAt")).toLongLong()));
        o.insert(QStringLiteral("last_seen"),
                 static_cast<double>(m.value(QStringLiteral("lastSeen")).toLongLong()));
        o.insert(QStringLiteral("cache_limit"),
                 m.value(QStringLiteral("cacheLimit"), m_channelCacheLimit).toInt());
        o.insert(QStringLiteral("last_sync_at"),
                 static_cast<double>(m.value(QStringLiteral("lastSyncAt")).toLongLong()));
        o.insert(QStringLiteral("sources"),
                 QJsonObject::fromVariantMap(m.value(QStringLiteral("sources")).toMap()));
        arr.append(o);
    }
    QJsonArray relays;
    for (const QString &r : m_channelRelays)
        relays.append(r);
    QJsonObject root;
    root.insert(QStringLiteral("subscriptions"), arr);
    root.insert(QStringLiteral("relays"), relays);
    QFile f(m_dataDir + QStringLiteral("/channels.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

QJsonArray AppController::channelSubscriptionsSyncArray() const
{
    QJsonArray arr;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        QJsonObject o;
        o.insert(QStringLiteral("tag"), m.value(QStringLiteral("tag")).toString());
        o.insert(QStringLiteral("include_in_main_feed"),
                 m.value(QStringLiteral("includeInMainFeed")).toBool());
        o.insert(QStringLiteral("muted"), m.value(QStringLiteral("muted")).toBool());
        o.insert(QStringLiteral("push"), m.value(QStringLiteral("push")).toBool());
        o.insert(QStringLiteral("added_at"),
                 static_cast<double>(m.value(QStringLiteral("addedAt")).toLongLong()));
        o.insert(QStringLiteral("last_seen"),
                 static_cast<double>(m.value(QStringLiteral("lastSeen")).toLongLong()));
        o.insert(QStringLiteral("cache_limit"),
                 m.value(QStringLiteral("cacheLimit"), m_channelCacheLimit).toInt());
        o.insert(QStringLiteral("last_sync_at"),
                 static_cast<double>(m.value(QStringLiteral("lastSyncAt")).toLongLong()));
        o.insert(QStringLiteral("sources"),
                 QJsonObject::fromVariantMap(m.value(QStringLiteral("sources")).toMap()));
        arr.append(o);
    }
    return arr;
}

void AppController::loadChannelCache()
{
    m_channelCachedPosts.clear();
    QFile f(m_dataDir + QStringLiteral("/channel_cache.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonArray arr = doc.object().value(QStringLiteral("entries")).toArray();
            for (const QJsonValue &v : arr) {
                if (v.isObject())
                    m_channelCachedPosts.append(v.toObject().toVariantMap());
            }
        }
    }
}

void AppController::saveChannelCache() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject root;
    root.insert(QStringLiteral("entries"), QJsonArray::fromVariantList(m_channelCachedPosts));
    QFile f(m_dataDir + QStringLiteral("/channel_cache.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

bool AppController::pruneChannelCacheForTag(const QString &tag, int limit)
{
    if (limit < 1)
        return false;
    const QString canon =
        QString::fromStdString(peeria::hashtags::canonicalize(tag.toStdString()));
    QVector<int> indices;
    for (int i = 0; i < m_channelCachedPosts.size(); ++i) {
        const QVariantMap m = m_channelCachedPosts.at(i).toMap();
        if (m.value(QStringLiteral("hashtags")).toList().contains(canon))
            indices.append(i);
    }
    if (indices.size() <= limit)
        return false;
    std::sort(indices.begin(), indices.end(), [&](int a, int b) {
        const qint64 ta = m_channelCachedPosts.at(a).toMap()
                              .value(QStringLiteral("timestamp")).toLongLong();
        const qint64 tb = m_channelCachedPosts.at(b).toMap()
                              .value(QStringLiteral("timestamp")).toLongLong();
        if (ta != tb)
            return ta < tb;
        return a < b;
    });
    QSet<int> remove;
    const int removeCount = indices.size() - limit;
    for (int i = 0; i < removeCount; ++i)
        remove.insert(indices.at(i));
    QVariantList kept;
    kept.reserve(m_channelCachedPosts.size() - remove.size());
    for (int i = 0; i < m_channelCachedPosts.size(); ++i) {
        if (!remove.contains(i))
            kept.append(m_channelCachedPosts.at(i));
    }
    m_channelCachedPosts = kept;
    return true;
}

void AppController::touchChannelRevision()
{
    ++m_channelRevision;
    emit channelRevisionChanged();
}

int AppController::channelUnreadCount(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return 0;
    const QString canonQ = QString::fromStdString(canon);
    qint64 lastSeen = 0;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("tag")).toString() == canonQ) {
            lastSeen = m.value(QStringLiteral("lastSeen")).toLongLong();
            break;
        }
    }
    int count = 0;
    for (const QVariant &v : m_channelCachedPosts) {
        const QVariantMap m = v.toMap();
        if (!m.value(QStringLiteral("hashtags")).toList().contains(canonQ))
            continue;
        if (m.value(QStringLiteral("timestamp")).toLongLong() > lastSeen)
            ++count;
    }
    return count;
}

void AppController::markChannelSeen(const QString &tag)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    const QString canonQ = QString::fromStdString(canon);
    qint64 newest = 0;
    for (const QVariant &v : m_channelCachedPosts) {
        const QVariantMap m = v.toMap();
        if (!m.value(QStringLiteral("hashtags")).toList().contains(canonQ))
            continue;
        newest = qMax(newest, m.value(QStringLiteral("timestamp")).toLongLong());
    }
    if (newest <= 0)
        newest = QDateTime::currentSecsSinceEpoch();
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != canonQ)
            continue;
        if (newest <= m.value(QStringLiteral("lastSeen")).toLongLong())
            return;
        m.insert(QStringLiteral("lastSeen"), newest);
        m_channelSubscriptions[i] = m;
        saveChannelSubscriptions();
        touchChannelRevision();
        return;
    }
}

void AppController::setChannelCacheLimit(const QString &tag, int limit)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    const QString canonQ = QString::fromStdString(canon);
    const int lim = qBound(10, limit, 2000);
    bool changed = false;
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != canonQ)
            continue;
        if (m.value(QStringLiteral("cacheLimit"), m_channelCacheLimit).toInt() != lim) {
            m.insert(QStringLiteral("cacheLimit"), lim);
            m_channelSubscriptions[i] = m;
            changed = true;
        }
        break;
    }
    if (!changed)
        return;
    saveChannelSubscriptions();
    const bool pruned = pruneChannelCacheForTag(canonQ, lim);
    if (pruned) {
        saveChannelCache();
        emit channelPostsChanged();
    }
    touchChannelRevision();
    emit channelSubscriptionsChanged();
    if (m_daemonReady && m_core && m_core->isCatalogReady()) {
        const uint64_t nowU = static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch());
        m_core->postCatalogAction([canon, lim, nowU](p2pp_daemon_t *,
                                                      cat::CatalogClient &catalog) {
            size_t removed = 0;
            std::string perr;
            catalog.store().purgeChannelEntries(canon, static_cast<size_t>(lim),
                                                nowU, removed, perr);
        });
    }
    toast(QStringLiteral("Channel cache limited to %1 posts").arg(lim));
}

void AppController::setChannelCacheLimitDefault(int limit)
{
    const int lim = qBound(10, limit, 2000);
    if (lim == m_channelCacheLimit)
        return;
    m_channelCacheLimit = lim;
    saveAppPreferences();
    emit channelCacheLimitChanged();
    toast(QStringLiteral("Default channel cache set to %1 posts").arg(lim));
}

void AppController::setChannelPush(const QString &tag, bool enabled)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon)) {
        toast(QStringLiteral("Invalid hashtag"));
        return;
    }
    const QString key = QString::fromStdString(canon);
    bool changed = false;
    bool found = false;
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != key)
            continue;
        found = true;
        if (m.value(QStringLiteral("push")).toBool() == enabled)
            break;
        m.insert(QStringLiteral("push"), enabled);
        m_channelSubscriptions[i] = m;
        changed = true;
        break;
    }
    if (!found || !changed)
        return;
    saveChannelSubscriptions();
    scheduleOwnStateSync();
    emit channelSubscriptionsChanged();
    if (m_daemonReady && m_core && m_core->isCatalogReady()) {
        const std::string canonStd = canon;
        m_core->postCatalogAction([canonStd, enabled](p2pp_daemon_t *,
                                                       cat::CatalogClient &catalog) {
            catalog.setChannelPushSubscription(canonStd, enabled);
        });
    }
    toast(enabled ? QStringLiteral("Push updates enabled for #%1").arg(key)
                  : QStringLiteral("Push updates disabled for #%1").arg(key));
}

void AppController::setChannelRelayProxy(const QString &proxyText)
{
    const QString proxy = proxyText.trimmed();
    if (proxy == m_channelRelayProxy)
        return;
    m_channelRelayProxy = proxy;
    saveAppPreferences();
    emit channelRelayProxyChanged();
    if (m_channelNam) {
        QNetworkProxy netProxy;
        if (proxy.isEmpty()) {
            netProxy.setType(QNetworkProxy::NoProxy);
        } else {
            const QString withScheme = proxy.contains(QStringLiteral("://"))
                ? proxy : QStringLiteral("socks5://") + proxy;
            const QUrl u(withScheme);
            const QString scheme = u.scheme().toLower();
            const bool http = scheme == QLatin1String("http") ||
                              scheme == QLatin1String("https");
            const bool socks = scheme == QLatin1String("socks5") ||
                               scheme == QLatin1String("socks5h") ||
                               scheme == QLatin1String("socks");
            if (!u.host().isEmpty() && (http || socks)) {
                int port = u.port();
                if (port <= 0)
                    port = http ? 8080 : 1080;
                netProxy = QNetworkProxy(
                    http ? QNetworkProxy::HttpProxy
                         : QNetworkProxy::Socks5Proxy,
                    u.host(), static_cast<quint16>(port), u.userName(),
                    u.password());
            } else {
                netProxy.setType(QNetworkProxy::NoProxy);
            }
        }
        m_channelNam->setProxy(netProxy);
    }
    toast(proxy.isEmpty()
              ? QStringLiteral("Channel relay proxy disabled")
              : QStringLiteral("Channel relay proxy saved"));
}

QString AppController::channelSourceStatus(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return QString();
    const QString canonQ = QString::fromStdString(canon);
    int cached = 0;
    qint64 lastSync = 0;
    QVariantMap sources;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("tag")).toString() == canonQ) {
            lastSync = m.value(QStringLiteral("lastSyncAt")).toLongLong();
            sources = m.value(QStringLiteral("sources")).toMap();
            break;
        }
    }
    for (const QVariant &v : m_channelCachedPosts) {
        if (v.toMap().value(QStringLiteral("hashtags")).toList().contains(canonQ))
            ++cached;
    }
    int totalSources = 0;
    int okSources = 0;
    for (auto it = sources.constBegin(); it != sources.constEnd(); ++it) {
        ++totalSources;
        if (it.value().toMap().value(QStringLiteral("ok")).toBool())
            ++okSources;
    }
    if (totalSources == 0) {
        totalSources = m_channelRelays.size();
        okSources = 0;
    }
    const QString updated = lastSync > 0
        ? QDateTime::fromSecsSinceEpoch(lastSync).toString(QStringLiteral("yyyy-MM-dd HH:mm"))
        : QStringLiteral("not refreshed yet");
    if (totalSources == 0) {
        return QStringLiteral("%1 cached · no sources configured · %2")
            .arg(cached)
            .arg(updated);
    }
    return QStringLiteral("%1 cached · %2/%3 sources ok · %4")
        .arg(cached)
        .arg(okSources)
        .arg(totalSources)
        .arg(updated);
}

void AppController::updateChannelSource(const QString &tag,
                                        const QString &sourceKey,
                                        const QVariantMap &fields)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon) || sourceKey.isEmpty())
        return;
    const QString canonQ = QString::fromStdString(canon);
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != canonQ)
            continue;
        QVariantMap sources = m.value(QStringLiteral("sources")).toMap();
        QVariantMap entry = sources.value(sourceKey).toMap();
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
            entry.insert(it.key(), it.value());
        sources.insert(sourceKey, entry);
        m.insert(QStringLiteral("sources"), sources);
        m_channelSubscriptions[i] = m;
        saveChannelSubscriptions();
        touchChannelRevision();
        emit channelSourcesChanged();
        return;
    }
}

QVariantList AppController::channelSourceDetails(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return QVariantList();
    const QString canonQ = QString::fromStdString(canon);
    QVariantMap sources;
    bool subscribed = false;
    for (const QVariant &v : m_channelSubscriptions) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("tag")).toString() == canonQ) {
            sources = m.value(QStringLiteral("sources")).toMap();
            subscribed = true;
            break;
        }
    }
    for (const QString &relayRaw : m_channelRelays) {
        QString base = relayRaw.trimmed();
        const int bar = base.indexOf(QLatin1Char('|'));
        if (bar >= 0)
            base = base.left(bar).trimmed();
        while (base.endsWith(QLatin1Char('/')))
            base.chop(1);
        if (base.isEmpty())
            continue;
        const QString key = QStringLiteral("relay:") + base;
        if (!sources.contains(key)) {
            QVariantMap placeholder;
            placeholder.insert(QStringLiteral("kind"), QStringLiteral("relay"));
            placeholder.insert(QStringLiteral("label"), base);
            placeholder.insert(QStringLiteral("ok"), false);
            placeholder.insert(QStringLiteral("status"), 0);
            placeholder.insert(QStringLiteral("error"), QString());
            sources.insert(key, placeholder);
        }
    }
    if (subscribed && !sources.contains(QStringLiteral("peer"))) {
        QVariantMap placeholder;
        placeholder.insert(QStringLiteral("kind"), QStringLiteral("peer"));
        placeholder.insert(QStringLiteral("label"), QStringLiteral("Followed/friend peers"));
        placeholder.insert(QStringLiteral("ok"), false);
        placeholder.insert(QStringLiteral("status"), 0);
        placeholder.insert(QStringLiteral("error"), QString());
        sources.insert(QStringLiteral("peer"), placeholder);
    }
    QStringList keys = sources.keys();
    keys.sort();
    QVariantList out;
    for (const QString &key : keys) {
        const QVariantMap src = sources.value(key).toMap();
        const bool ok = src.value(QStringLiteral("ok")).toBool();
        const int status = src.value(QStringLiteral("status")).toInt();
        const QString error = src.value(QStringLiteral("error")).toString();
        const int fetched = src.value(QStringLiteral("fetched")).toInt();
        const int added = src.value(QStringLiteral("added")).toInt();
        const bool more = src.value(QStringLiteral("more")).toBool();
        const qint64 lastSync = src.value(QStringLiteral("lastSyncAt")).toLongLong();
        const qint64 lastOk = src.value(QStringLiteral("lastOkAt")).toLongLong();
        const qint64 cursorTs = src.value(QStringLiteral("cursorTs")).toLongLong();
        const QString cursorId = src.value(QStringLiteral("cursorId")).toString();

        QString statusText;
        if (ok) {
            statusText = QStringLiteral("OK");
            if (fetched > 0) {
                statusText += QStringLiteral(" · fetched %1, +%2 new")
                                  .arg(fetched)
                                  .arg(added);
            }
            if (more)
                statusText += QStringLiteral(" · more available");
        } else if (status > 0) {
            statusText = QStringLiteral("HTTP %1").arg(status);
            if (!error.isEmpty())
                statusText += QStringLiteral(" · ") + error;
        } else if (!error.isEmpty()) {
            statusText = QStringLiteral("Error · ") + error;
        } else {
            statusText = QStringLiteral("Not refreshed yet");
        }
        QString cursorText;
        if (cursorTs > 0) {
            const QString when = QDateTime::fromSecsSinceEpoch(cursorTs)
                                     .toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            cursorText = QStringLiteral("cursor %1").arg(when);
            if (!cursorId.isEmpty())
                cursorText += QStringLiteral(" · #") + cursorId.left(8);
        } else {
            cursorText = QStringLiteral("no cursor yet");
        }
        QVariantMap row;
        row.insert(QStringLiteral("id"), key);
        row.insert(QStringLiteral("kind"), src.value(QStringLiteral("kind"),
                                                      QStringLiteral("source")));
        row.insert(QStringLiteral("label"), src.value(QStringLiteral("label"), key));
        row.insert(QStringLiteral("ok"), ok);
        row.insert(QStringLiteral("statusText"), statusText);
        row.insert(QStringLiteral("cursorText"), cursorText);
        row.insert(QStringLiteral("lastSyncText"),
                   lastSync > 0
                       ? QDateTime::fromSecsSinceEpoch(lastSync)
                             .toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                       : QStringLiteral("never"));
        row.insert(QStringLiteral("lastOkText"),
                   lastOk > 0
                       ? QDateTime::fromSecsSinceEpoch(lastOk)
                             .toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                       : QString());
        out.append(row);
    }
    return out;
}

QVariantList AppController::channelManifests(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return QVariantList();
    return m_channelManifestsByTag.value(QString::fromStdString(canon));
}

void AppController::publishChannelManifest(const QString &tag,
                                           const QString &title,
                                           const QString &description,
                                           const QString &rules,
                                           const QStringList &moderators)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon)) {
        toast(QStringLiteral("Invalid hashtag"));
        return;
    }
    if (title.trimmed().isEmpty()) {
        toast(QStringLiteral("Manifest title is required"));
        return;
    }
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString tagQ = QString::fromStdString(canon);
    const QString self = lowerStr(m_identityPkHex);
    m_core->postCatalogAction([this, tagQ, self, title, description, rules,
                               moderators](p2pp_daemon_t *d,
                                           cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::channel::ChannelManifest manifest;
        manifest.owner = self.toStdString();
        manifest.tag = tagQ.toStdString();
        manifest.title = title.toStdString();
        manifest.description = description.toStdString();
        manifest.rules = rules.toStdString();
        for (const QString &rawPk : moderators) {
            const QString pk = lowerStr(rawPk.trimmed());
            if (checkHexBytes(pk, 32, nullptr) && pk != self)
                manifest.moderators.push_back(pk.toStdString());
        }
        peeria::channel::ChannelManifest existing;
        bool exists = false;
        std::string err;
        bool ok = catalog.store().getChannelManifest(
            manifest.tag, manifest.owner, existing, exists, err);
        manifest.seq = std::max<uint64_t>(
            static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL,
            exists ? existing.seq + 1 : 1);
        manifest.issued_at = now;
        std::string raw;
        if (ok) {
            const QByteArray payload = QByteArray::fromStdString(
                peeria::channel::manifestPayloadJson(manifest));
            const QString signedRaw = makeSignedEnvelopeJson(
                d, QString::fromLatin1(peeria::channel::kManifestEnvelopeKind),
                payload);
            if (signedRaw.isEmpty()) {
                err = "failed to sign channel manifest";
                ok = false;
            } else {
                raw = signedRaw.toStdString();
            }
        }
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyChannelManifestEnvelope(
                raw, now, changed, nullptr, err);
            if (ok)
                catalog.broadcastChannelManifest(raw);
        }
        QVariantList manifests;
        std::vector<cat::StoredChannelManifest> listed;
        std::string lerr;
        if (catalog.store().listChannelManifests(manifest.tag, "", 64, listed,
                                                 lerr)) {
            for (const cat::StoredChannelManifest &sm : listed) {
                QVariantMap m;
                m.insert(QStringLiteral("tag"),
                         QString::fromStdString(sm.manifest.tag));
                m.insert(QStringLiteral("owner"),
                         QString::fromStdString(sm.manifest.owner));
                m.insert(QStringLiteral("title"),
                         QString::fromStdString(sm.manifest.title));
                m.insert(QStringLiteral("description"),
                         QString::fromStdString(sm.manifest.description));
                m.insert(QStringLiteral("rules"),
                         QString::fromStdString(sm.manifest.rules));
                QVariantList mods;
                for (const std::string &pk : sm.manifest.moderators)
                    mods.append(QString::fromStdString(pk));
                m.insert(QStringLiteral("moderators"), mods);
                m.insert(QStringLiteral("seq"),
                         static_cast<qint64>(sm.manifest.seq));
                m.insert(QStringLiteral("issuedAt"),
                         static_cast<qint64>(sm.manifest.issued_at));
                m.insert(QStringLiteral("raw"),
                         QString::fromStdString(sm.raw));
                manifests.append(m);
            }
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this,
            [this, ok, message, tagQ, manifests]() {
                if (ok) {
                    m_channelManifestsByTag.insert(tagQ, manifests);
                    emit channelManifestsChanged();
                    toast(QStringLiteral("Channel manifest published"));
                } else {
                    toast(QStringLiteral("Manifest failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
    });
}

QVariantList AppController::channelActions(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return QVariantList();
    return m_channelActionsByTag.value(QString::fromStdString(canon));
}

QVariantList AppController::moderationAudit() const
{
    return m_moderationAudit;
}

QVariantList AppController::channelBlocks() const
{
    return m_channelBlocks;
}

bool AppController::isChannelBlocked(const QString &targetType,
                                     const QString &target) const
{
    const QString type = targetType.trimmed().toLower();
    QString targetNorm;
    if (type == QLatin1String("tag"))
        targetNorm = QString::fromStdString(
            peeria::hashtags::canonicalize(target.trimmed().toStdString()));
    else
        targetNorm = lowerStr(target.trimmed());
    if (targetNorm.isEmpty())
        return false;
    for (const QVariant &v : m_channelBlocks) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("targetType")).toString() != type ||
            m.value(QStringLiteral("target")).toString() != targetNorm)
            continue;
        return m.value(QStringLiteral("action")).toString() ==
               QLatin1String("block");
    }
    return false;
}

void AppController::setChannelBlock(const QString &targetType,
                                    const QString &target, bool blocked)
{
    const QString type = targetType.trimmed().toLower();
    if (type != QLatin1String("tag") && type != QLatin1String("author")) {
        toast(QStringLiteral("Invalid channel block target"));
        return;
    }
    QString targetNorm;
    if (type == QLatin1String("tag")) {
        targetNorm = QString::fromStdString(
            peeria::hashtags::canonicalize(target.trimmed().toStdString()));
        if (!peeria::hashtags::isValidCanonical(targetNorm.toStdString())) {
            toast(QStringLiteral("Invalid hashtag"));
            return;
        }
    } else {
        targetNorm = lowerStr(target.trimmed());
        if (!checkHexBytes(targetNorm, 32, nullptr))
            return;
    }
    const QString self = lowerStr(m_identityPkHex);
    if (type == QLatin1String("author") && targetNorm == self)
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady() || self.isEmpty())
        return;
    m_core->postCatalogAction([this, self, type, targetNorm, blocked](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        peeria::channel::ChannelBlockRecord record;
        record.owner = self.toStdString();
        record.action = blocked ? "block" : "unblock";
        record.target_type = type.toStdString();
        record.target = targetNorm.toStdString();
        record.issued_at = now;
        peeria::channel::ChannelBlockRecord existing;
        bool exists = false;
        std::string err;
        bool ok = catalog.store().getChannelBlock(
            record.owner, record.target_type, record.target, existing, exists,
            err);
        record.seq = std::max<uint64_t>(
            static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL,
            exists ? existing.seq + 1 : 1);
        QString raw;
        if (ok) {
            const QByteArray payload = QByteArray::fromStdString(
                peeria::channel::blockPayloadJson(record));
            raw = makeSignedEnvelopeJson(
                d, QString::fromLatin1(peeria::channel::kBlockEnvelopeKind),
                payload);
            if (raw.isEmpty()) {
                err = "failed to sign channel block";
                ok = false;
            }
        }
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyChannelBlockEnvelope(
                raw.toStdString(), now, changed, nullptr, err);
        }
        QVariantList blockList;
        QStringList rawList;
        std::vector<cat::StoredChannelBlock> blocks;
        std::string lerr;
        if (catalog.store().listChannelBlocks(self.toStdString(), 256, blocks,
                                              lerr)) {
            for (const cat::StoredChannelBlock &sb : blocks) {
                QVariantMap bm;
                bm.insert(QStringLiteral("owner"),
                          QString::fromStdString(sb.record.owner));
                bm.insert(QStringLiteral("action"),
                          QString::fromStdString(sb.record.action));
                bm.insert(QStringLiteral("targetType"),
                          QString::fromStdString(sb.record.target_type));
                bm.insert(QStringLiteral("target"),
                          QString::fromStdString(sb.record.target));
                bm.insert(QStringLiteral("seq"),
                          static_cast<qint64>(sb.record.seq));
                bm.insert(QStringLiteral("issuedAt"),
                          static_cast<qint64>(sb.record.issued_at));
                blockList.append(bm);
                rawList.append(QString::fromStdString(sb.raw));
            }
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this,
            [this, ok, message, blockList, rawList, type, targetNorm, blocked]() {
                if (ok) {
                    m_channelBlocks = blockList;
                    m_channelBlockRecords = rawList;
                    emit channelBlocksChanged();
                    scheduleOwnStateSync();
                    refreshChannels();
                    refreshFeed();
                    toast((blocked ? QStringLiteral("Blocked ") : QStringLiteral("Unblocked ")) +
                          (type == QLatin1String("tag")
                               ? QStringLiteral("#") + targetNorm
                               : targetNorm.left(10) + QStringLiteral("…")));
                } else {
                    toast(QStringLiteral("Channel block failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
    });
}

void AppController::moderateChannelPost(const QString &tag,
                                        const QString &ownerPk,
                                        const QString &actionName,
                                        const QString &postId,
                                        const QString &targetAuthor)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon)) {
        toast(QStringLiteral("Invalid hashtag"));
        return;
    }
    const QString self = lowerStr(m_identityPkHex);
    const QString owner = ownerPk.trimmed().isEmpty()
        ? self : lowerStr(ownerPk.trimmed());
    const QString action = lowerStr(actionName.trimmed());
    if (!peeria::channel::validActionName(action.toStdString())) {
        toast(QStringLiteral("Invalid channel action"));
        return;
    }
    if (!checkHexBytes(owner, 32, nullptr))
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    const QString tagQ = QString::fromStdString(canon);
    const QString post = lowerStr(postId.trimmed());
    const QString target = lowerStr(targetAuthor.trimmed());
    m_core->postCatalogAction([this, tagQ, self, owner, action, post, target](
                                  p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        std::string err;
        bool ok = true;
        peeria::channel::ChannelManifest manifest;
        std::string manifest_raw;
        bool exists = false;
        if (!catalog.store().getChannelManifest(tagQ.toStdString(),
                                                owner.toStdString(), manifest,
                                                exists, err) ||
            !exists) {
            err = "channel manifest not found for owner";
            ok = false;
        }
        if (ok &&
            !catalog.store().getChannelManifestRaw(tagQ.toStdString(),
                                                   owner.toStdString(),
                                                   manifest_raw, exists, err))
            ok = false;
        if (ok && self != owner &&
            !peeria::channel::manifestModeratorAuthorized(manifest,
                                                           self.toStdString())) {
            err = "not authorized to moderate this channel";
            ok = false;
        }
        if (ok && (action == QLatin1String("hide_post") ||
                   action == QLatin1String("unhide_post"))) {
            cat::FeedEntry entry;
            if (!catalog.store().getEntryById(post.toStdString(), entry, err)) {
                if (err.empty())
                    err = "post not found";
                ok = false;
            }
        }
        peeria::channel::ChannelAction record;
        QString raw;
        if (ok) {
            record.action = action.toStdString();
            record.channel_tag = tagQ.toStdString();
            record.owner = owner.toStdString();
            record.actor = self.toStdString();
            record.post_id = post.toStdString();
            record.target_author = target.toStdString();
            record.manifest = manifest_raw;
            record.issued_at = now;
            record.seq = std::max<uint64_t>(
                static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()) * 1000ULL,
                1);
            const QByteArray payload = QByteArray::fromStdString(
                peeria::channel::actionPayloadJson(record));
            raw = makeSignedEnvelopeJson(
                d, QString::fromLatin1(peeria::channel::kActionEnvelopeKind),
                payload);
            if (raw.isEmpty()) {
                err = "failed to sign channel action";
                ok = false;
            }
        }
        if (ok) {
            bool changed = false;
            ok = catalog.store().applyChannelActionEnvelope(
                raw.toStdString(), now, changed, nullptr, err);
            if (ok)
                catalog.broadcastChannelAction(raw.toStdString());
        }
        QVariantList actions;
        std::vector<cat::StoredChannelAction> listed;
        std::string lerr;
        if (catalog.store().listChannelActions(tagQ.toStdString(), "",
                                               100, listed, lerr)) {
            for (const cat::StoredChannelAction &sa : listed) {
                QVariantMap am;
                am.insert(QStringLiteral("action"),
                          QString::fromStdString(sa.action.action));
                am.insert(QStringLiteral("channelTag"),
                          QString::fromStdString(sa.action.channel_tag));
                am.insert(QStringLiteral("owner"),
                          QString::fromStdString(sa.action.owner));
                am.insert(QStringLiteral("actor"),
                          QString::fromStdString(sa.action.actor));
                am.insert(QStringLiteral("postId"),
                          QString::fromStdString(sa.action.post_id));
                am.insert(QStringLiteral("targetAuthor"),
                          QString::fromStdString(sa.action.target_author));
                am.insert(QStringLiteral("issuedAt"),
                          static_cast<qint64>(sa.action.issued_at));
                am.insert(QStringLiteral("seq"),
                          static_cast<qint64>(sa.action.seq));
                am.insert(QStringLiteral("raw"), QString::fromStdString(sa.raw));
                actions.append(am);
            }
        }
        const QString message = QString::fromStdString(err);
        QMetaObject::invokeMethod(this,
            [this, ok, message, tagQ, actions, action]() {
                if (ok) {
                    m_channelActionsByTag.insert(tagQ, actions);
                    emit channelActionsChanged();
                    toast(QStringLiteral("Channel action applied: ") + action);
                } else {
                    toast(QStringLiteral("Channel action failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
    });
}

void AppController::setChannelRelays(const QStringList &relays)
{
    QStringList clean;
    for (const QString &raw : relays) {
        const QString r = raw.trimmed();
        if (r.isEmpty() || clean.contains(r))
            continue;
        clean.append(r);
    }
    if (clean == m_channelRelays)
        return;
    m_channelRelays = clean;
    saveChannelSubscriptions();
    emit channelRelaysChanged();
    refreshChannels();
}

void AppController::setChannelMuted(const QString &tag, bool muted)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    const QString key = QString::fromStdString(canon);
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != key)
            continue;
        if (m.value(QStringLiteral("muted")).toBool() == muted)
            return;
        m.insert(QStringLiteral("muted"), muted);
        m_channelSubscriptions[i] = m;
        saveChannelSubscriptions();
        emit channelSubscriptionsChanged();
        refreshFeed();
        return;
    }
}

void AppController::subscribeChannel(const QString &tag)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon)) {
        toast(QStringLiteral("Invalid hashtag"));
        return;
    }
    const QString key = QString::fromStdString(canon);
    for (const QVariant &v : m_channelSubscriptions) {
        if (v.toMap().value(QStringLiteral("tag")).toString() == key)
            return;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QVariantMap m;
    m.insert(QStringLiteral("tag"), key);
    m.insert(QStringLiteral("includeInMainFeed"), false);
    m.insert(QStringLiteral("muted"), false);
    m.insert(QStringLiteral("push"), false);
    m.insert(QStringLiteral("addedAt"), now);
    m.insert(QStringLiteral("lastSeen"), 0);
    m.insert(QStringLiteral("cacheLimit"), m_channelCacheLimit);
    m.insert(QStringLiteral("lastSyncAt"), 0);
    m.insert(QStringLiteral("sources"), QVariantMap());
    m_channelSubscriptions.append(m);
    saveChannelSubscriptions();
    emit channelSubscriptionsChanged();
    touchChannelRevision();
    refreshChannels();
    if (m_daemonReady && m_core && m_core->isCatalogReady()) {
        const std::string canonStd = canon;
        m_core->postCatalogAction([canonStd](p2pp_daemon_t *,
                                             cat::CatalogClient &catalog) {
            catalog.requestChannel(canonStd, 0, "", 40);
            catalog.requestChannelManifest(canonStd);
        });
    }
    toast(QStringLiteral("Subscribed to #%1").arg(key));
}

void AppController::unsubscribeChannel(const QString &tag)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    const QString key = QString::fromStdString(canon);
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        if (m_channelSubscriptions.at(i).toMap()
                .value(QStringLiteral("tag")).toString() != key)
            continue;
        m_channelSubscriptions.removeAt(i);
        saveChannelSubscriptions();
        emit channelSubscriptionsChanged();
        QVariantList kept;
        for (const QVariant &v : m_channelCachedPosts) {
            const QVariantMap m = v.toMap();
            bool onlyThis = false;
            const QVariantList tags = m.value(QStringLiteral("hashtags")).toList();
            if (tags.size() == 1 && tags.at(0).toString() == key)
                onlyThis = true;
            if (!onlyThis)
                kept.append(v);
        }
        if (kept.size() != m_channelCachedPosts.size()) {
            m_channelCachedPosts = kept;
            saveChannelCache();
        }
        touchChannelRevision();
        emit channelPostsChanged();
        if (m_daemonReady && m_core && m_core->isCatalogReady() && !canon.empty()) {
            const uint64_t nowU = static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch());
            const std::string canonStd = canon;
            m_core->postCatalogAction([canonStd, nowU](p2pp_daemon_t *,
                                                        cat::CatalogClient &catalog) {
                size_t removed = 0;
                std::string perr;
                catalog.store().purgeChannelEntries(canonStd, 0, nowU, removed,
                                                    perr);
            });
        }
        refreshFeed();
        return;
    }
}

void AppController::setChannelInMainFeed(const QString &tag, bool enabled)
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    const QString key = QString::fromStdString(canon);
    bool changed = false;
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("tag")).toString() != key)
            continue;
        if (m.value(QStringLiteral("includeInMainFeed")).toBool() != enabled) {
            m.insert(QStringLiteral("includeInMainFeed"), enabled);
            m_channelSubscriptions[i] = m;
            changed = true;
        }
        break;
    }
    if (!changed)
        return;
    saveChannelSubscriptions();
    emit channelSubscriptionsChanged();
    refreshFeed();
}

bool AppController::isChannelSubscribed(const QString &tag) const
{
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    const QString key = QString::fromStdString(canon);
    for (const QVariant &v : m_channelSubscriptions) {
        if (v.toMap().value(QStringLiteral("tag")).toString() == key)
            return true;
    }
    return false;
}

void AppController::fetchChannelFromRelays(const QString &tag)
{
    if (m_channelRelays.isEmpty())
        return;
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    if (!m_channelNam)
        m_channelNam = new QNetworkAccessManager(this);
    if (!m_channelRelayProxy.isEmpty()) {
        const QString withScheme = m_channelRelayProxy.contains(
            QStringLiteral("://"))
            ? m_channelRelayProxy
            : QStringLiteral("socks5://") + m_channelRelayProxy;
        const QUrl pu(withScheme);
        const QString scheme = pu.scheme().toLower();
        const bool http = scheme == QLatin1String("http") ||
                          scheme == QLatin1String("https");
        if (!pu.host().isEmpty()) {
            const int port = pu.port() > 0 ? pu.port() : (http ? 8080 : 1080);
            m_channelNam->setProxy(QNetworkProxy(
                http ? QNetworkProxy::HttpProxy : QNetworkProxy::Socks5Proxy,
                pu.host(), static_cast<quint16>(port), pu.userName(),
                pu.password()));
        }
    } else {
        m_channelNam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }
    const QString tagQ = QString::fromStdString(canon);
    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();
    for (const QString &relayRaw : m_channelRelays) {
        QString base = relayRaw.trimmed();
        QString token;
        const int bar = base.indexOf(QLatin1Char('|'));
        if (bar >= 0) {
            token = base.mid(bar + 1).trimmed();
            base = base.left(bar).trimmed();
        }
        const QUrl parsed(base);
        if (!parsed.isValid() ||
            (parsed.scheme() != QLatin1String("http") &&
             parsed.scheme() != QLatin1String("https")))
            continue;
        while (base.endsWith(QLatin1Char('/')))
            base.chop(1);
        const QString sourceKey = QStringLiteral("relay:") + base;
        QVariantMap initial;
        initial.insert(QStringLiteral("kind"), QStringLiteral("relay"));
        initial.insert(QStringLiteral("label"), base);
        initial.insert(QStringLiteral("lastSyncAt"), nowSecs);
        updateChannelSource(tagQ, sourceKey, initial);
        const QString encodedTag = QString::fromLatin1(QUrl::toPercentEncoding(tagQ));
        const QUrl url(base + QStringLiteral("/api/channels/") + encodedTag +
                       QStringLiteral("/posts?limit=40"));
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("Peeria-Desktop/" PEERIA_VERSION));
        req.setTransferTimeout(7000);
        if (!token.isEmpty())
            req.setRawHeader("X-Peeria-Token", token.toUtf8());
        QNetworkReply *reply = m_channelNam->get(req);
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, tagQ, sourceKey, base]() {
            reply->deleteLater();
            const qint64 replyNow = QDateTime::currentSecsSinceEpoch();
            const int status = reply->attribute(
                QNetworkRequest::HttpStatusCodeAttribute).toInt();
            QVariantMap update;
            update.insert(QStringLiteral("kind"), QStringLiteral("relay"));
            update.insert(QStringLiteral("label"), base);
            update.insert(QStringLiteral("lastSyncAt"), replyNow);
            update.insert(QStringLiteral("status"), status);
            if (reply->error() != QNetworkReply::NoError || status < 200 ||
                status >= 300) {
                QString err = status > 0
                    ? QStringLiteral("HTTP %1").arg(status)
                    : reply->errorString();
                if (err.isEmpty())
                    err = QStringLiteral("request failed");
                update.insert(QStringLiteral("ok"), false);
                update.insert(QStringLiteral("error"), err);
                update.insert(QStringLiteral("fetched"), 0);
                update.insert(QStringLiteral("added"), 0);
                updateChannelSource(tagQ, sourceKey, update);
                return;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (!doc.isObject()) {
                update.insert(QStringLiteral("ok"), false);
                update.insert(QStringLiteral("error"),
                              QStringLiteral("invalid relay response"));
                updateChannelSource(tagQ, sourceKey, update);
                return;
            }
            const QJsonArray entries = doc.object()
                                           .value(QStringLiteral("entries"))
                                           .toArray();
            int fetched = 0;
            int added = 0;
            qint64 newestTs = 0;
            QString newestId;
            for (const QJsonValue &ev : entries) {
                if (!ev.isObject())
                    continue;
                const QJsonObject eo = ev.toObject();
                const QByteArray raw = QJsonDocument(eo)
                                           .toJson(QJsonDocument::Compact);
                const qint64 ts = static_cast<qint64>(
                    eo.value(QStringLiteral("ts")).toDouble(0));
                const QString id = eo.value(QStringLiteral("id")).toString();
                if (ingestRelayChannelEntry(raw, tagQ))
                    ++added;
                ++fetched;
                if (ts > newestTs ||
                    (ts == newestTs && !id.isEmpty() && id > newestId)) {
                    newestTs = ts;
                    newestId = id;
                }
            }
            update.insert(QStringLiteral("ok"), true);
            update.insert(QStringLiteral("error"), QString());
            update.insert(QStringLiteral("fetched"), fetched);
            update.insert(QStringLiteral("added"), added);
            update.insert(QStringLiteral("lastOkAt"), replyNow);
            if (newestTs > 0) {
                update.insert(QStringLiteral("cursorTs"), newestTs);
                update.insert(QStringLiteral("cursorId"), newestId);
            }
            const QJsonValue nv = doc.object().value(QStringLiteral("next"));
            if (nv.isObject()) {
                const QJsonObject no = nv.toObject();
                update.insert(QStringLiteral("nextCursorTs"),
                              static_cast<qint64>(
                                  no.value(QStringLiteral("ts")).toDouble(0)));
                update.insert(QStringLiteral("nextCursorId"),
                              no.value(QStringLiteral("id")).toString());
            } else {
                update.insert(QStringLiteral("nextCursorTs"), 0);
                update.insert(QStringLiteral("nextCursorId"), QString());
            }
            update.insert(QStringLiteral("more"),
                          doc.object().value(QStringLiteral("more")).toBool(false));
            updateChannelSource(tagQ, sourceKey, update);
        });
    }
}

bool AppController::ingestRelayChannelEntry(const QByteArray &rawEntryJson,
                                            const QString &sourceTag)
{
    cat::FeedEntry entry;
    std::string err;
    if (!cat::parseFeedEntryJson(rawEntryJson.toStdString(), entry, err))
        return false;
    const uint64_t now = static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch());
    if (!cat::verifyFeedEntry(entry, now, 300, err))
        return false;
    if (!(entry.kind == "post" || entry.kind == "repost" || entry.kind.empty()))
        return false;
    cat::PostMetadata meta;
    if (!entry.extra.empty() && !cat::parsePostMetadataExtra(entry.extra, meta, err))
        return false;
    if (!meta.has_discoverable || !meta.discoverable || meta.hashtags.empty())
        return false;
    const std::string sourceCanon =
        peeria::hashtags::canonicalize(sourceTag.toStdString());
    if (!sourceCanon.empty()) {
        if (!peeria::hashtags::isValidCanonical(sourceCanon) ||
            std::find(meta.hashtags.begin(), meta.hashtags.end(), sourceCanon) ==
                meta.hashtags.end())
            return false;
    }
    const QString id = QString::fromStdString(entry.id);
    const QString author = lowerStr(QString::fromStdString(entry.author));
    if (isPeerBlocked(author))
        return false;
    for (const QVariant &v : m_channelCachedPosts) {
        if (v.toMap().value(QStringLiteral("id")).toString() == id)
            return false;
    }
    QVariantMap m;
    m.insert(QStringLiteral("id"), id);
    m.insert(QStringLiteral("postId"), id);
    m.insert(QStringLiteral("authorPk"), author);
    m.insert(QStringLiteral("authorName"), peerDisplayName(author));
    m.insert(QStringLiteral("authorInContacts"),
             author != lowerStr(m_identityPkHex) && m_contactNames.contains(author));
    m.insert(QStringLiteral("authorProfileKnown"), m_peerProfileNames.contains(author));
    m.insert(QStringLiteral("selfPost"), author == lowerStr(m_identityPkHex));
    m.insert(QStringLiteral("timestamp"), static_cast<qint64>(entry.ts));
    m.insert(QStringLiteral("text"), QString::fromStdString(entry.text));
    m.insert(QStringLiteral("title"), QString());
    m.insert(QStringLiteral("media"), QVariantList());
    m.insert(QStringLiteral("embedded"), QVariantList());
    m.insert(QStringLiteral("links"), QVariantList());
    m.insert(QStringLiteral("stats"), QVariantMap());
    m.insert(QStringLiteral("comments"), QVariantList());
    QVariantList tags;
    for (const std::string &tag : meta.hashtags)
        tags.append(QString::fromStdString(tag));
    m.insert(QStringLiteral("hashtags"), tags);
    m_channelCachedPosts.append(m);
    QHash<QString, int> purgeLimits;
    bool pruned = false;
    for (const QVariant &sv : m_channelSubscriptions) {
        const QVariantMap sm = sv.toMap();
        const QString subTag = sm.value(QStringLiteral("tag")).toString();
        if (!m.value(QStringLiteral("hashtags")).toList().contains(subTag))
            continue;
        const int lim = sm.value(QStringLiteral("cacheLimit"), m_channelCacheLimit).toInt();
        purgeLimits.insert(subTag, lim);
        if (pruneChannelCacheForTag(subTag, lim))
            pruned = true;
    }
    while (m_channelCachedPosts.size() > 500)
        m_channelCachedPosts.removeFirst();
    saveChannelCache();
    touchChannelRevision();
    emit channelPostsChanged();
    bool includeInMain = false;
    for (const QVariant &sv : m_channelSubscriptions) {
        const QVariantMap sm = sv.toMap();
        if (sm.value(QStringLiteral("tag")).toString() ==
                QString::fromStdString(sourceCanon) &&
            sm.value(QStringLiteral("includeInMainFeed")).toBool() &&
            !sm.value(QStringLiteral("muted")).toBool())
            includeInMain = true;
    }
    if (m_core && m_core->isCatalogReady()) {
        const std::string rawStd = rawEntryJson.toStdString();
        const uint64_t nowU = now;
        m_core->postCatalogAction([this, entry, rawStd, nowU, includeInMain,
                                   purgeLimits](
                                      p2pp_daemon_t *, cat::CatalogClient &catalog) {
            bool inserted = false;
            std::string aerr;
            if (catalog.store().addChannelEntry(entry, rawStd, "relay", true,
                                                nowU, inserted, aerr)) {
                for (auto it = purgeLimits.constBegin();
                     it != purgeLimits.constEnd(); ++it) {
                    size_t removed = 0;
                    std::string perr;
                    catalog.store().purgeChannelEntries(
                        it.key().toStdString(), static_cast<size_t>(it.value()),
                        nowU, removed, perr);
                }
                if (inserted && includeInMain) {
                    QMetaObject::invokeMethod(this, [this]() { refreshFeed(); },
                                              Qt::QueuedConnection);
                }
            }
        });
    }
    Q_UNUSED(pruned);
    return true;
}

void AppController::refreshChannels()
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
        return;
    QStringList tags;
    const qint64 nowSecs = QDateTime::currentSecsSinceEpoch();
    bool syncUpdated = false;
    for (int i = 0; i < m_channelSubscriptions.size(); ++i) {
        QVariantMap m = m_channelSubscriptions.at(i).toMap();
        if (m.value(QStringLiteral("muted")).toBool())
            continue;
        const QString tag = m.value(QStringLiteral("tag")).toString();
        tags.append(tag);
        m.insert(QStringLiteral("lastSyncAt"), nowSecs);
        m_channelSubscriptions[i] = m;
        syncUpdated = true;
    }
    if (syncUpdated) {
        saveChannelSubscriptions();
        touchChannelRevision();
    }
    for (const QString &tag : tags) {
        QVariantMap peerInit;
        peerInit.insert(QStringLiteral("kind"), QStringLiteral("peer"));
        peerInit.insert(QStringLiteral("label"),
                        QStringLiteral("Followed/friend peers"));
        peerInit.insert(QStringLiteral("lastSyncAt"), nowSecs);
        updateChannelSource(tag, QStringLiteral("peer"), peerInit);
        fetchChannelFromRelays(tag);
    }
    if (tags.isEmpty())
        return;
    m_core->postCatalogAction([this, tags, nowSecs](p2pp_daemon_t *,
                                                     cat::CatalogClient &catalog) {
        QStringList raws;
        QStringList rawTags;
        QHash<QString, QVariantMap> peerUpdates;
        QHash<QString, QVariantList> manifestUpdates;
        QHash<QString, QVariantList> actionUpdates;
        QHash<QString, bool> pushEnabledByTag;
        for (const QVariant &sv : m_channelSubscriptions) {
            const QVariantMap sm = sv.toMap();
            if (sm.value(QStringLiteral("push")).toBool())
                pushEnabledByTag.insert(
                    sm.value(QStringLiteral("tag")).toString(), true);
        }
        for (const QString &tag : tags) {
            const std::string tagStd = tag.toStdString();
            if (pushEnabledByTag.value(tag))
                catalog.setChannelPushSubscription(tagStd, true);
            catalog.requestChannel(tagStd, 0, "", 40);
            catalog.requestChannelManifest(tagStd);
            catalog.requestChannelActions(tagStd);
            std::vector<cat::StoredChannelAction> actions;
            std::string aerr;
            QVariantList alist;
            if (catalog.store().listChannelActions(tagStd, "", 100, actions,
                                                   aerr)) {
                for (const cat::StoredChannelAction &sa : actions) {
                    QVariantMap am;
                    am.insert(QStringLiteral("action"),
                              QString::fromStdString(sa.action.action));
                    am.insert(QStringLiteral("channelTag"),
                              QString::fromStdString(sa.action.channel_tag));
                    am.insert(QStringLiteral("owner"),
                              QString::fromStdString(sa.action.owner));
                    am.insert(QStringLiteral("actor"),
                              QString::fromStdString(sa.action.actor));
                    am.insert(QStringLiteral("postId"),
                              QString::fromStdString(sa.action.post_id));
                    am.insert(QStringLiteral("targetAuthor"),
                              QString::fromStdString(sa.action.target_author));
                    am.insert(QStringLiteral("issuedAt"),
                              static_cast<qint64>(sa.action.issued_at));
                    am.insert(QStringLiteral("seq"),
                              static_cast<qint64>(sa.action.seq));
                    am.insert(QStringLiteral("raw"),
                              QString::fromStdString(sa.raw));
                    alist.append(am);
                }
            }
            actionUpdates.insert(tag, alist);
            std::vector<cat::StoredChannelManifest> manifests;
            std::string merr;
            QVariantList mlist;
            if (catalog.store().listChannelManifests(tagStd, "", 64, manifests,
                                                     merr)) {
                for (const cat::StoredChannelManifest &sm : manifests) {
                    QVariantMap mm;
                    mm.insert(QStringLiteral("tag"),
                              QString::fromStdString(sm.manifest.tag));
                    mm.insert(QStringLiteral("owner"),
                              QString::fromStdString(sm.manifest.owner));
                    mm.insert(QStringLiteral("title"),
                              QString::fromStdString(sm.manifest.title));
                    mm.insert(QStringLiteral("description"),
                              QString::fromStdString(sm.manifest.description));
                    mm.insert(QStringLiteral("rules"),
                              QString::fromStdString(sm.manifest.rules));
                    QVariantList mods;
                    for (const std::string &pk : sm.manifest.moderators)
                        mods.append(QString::fromStdString(pk));
                    mm.insert(QStringLiteral("moderators"), mods);
                    mm.insert(QStringLiteral("seq"),
                              static_cast<qint64>(sm.manifest.seq));
                    mm.insert(QStringLiteral("issuedAt"),
                              static_cast<qint64>(sm.manifest.issued_at));
                    mm.insert(QStringLiteral("raw"),
                              QString::fromStdString(sm.raw));
                    mlist.append(mm);
                }
            }
            manifestUpdates.insert(tag, mlist);
            std::vector<cat::FeedEntry> entries;
            cat::FeedCursor next;
            bool more = false;
            std::string err;
            if (!catalog.store().entriesByHashtag(tagStd, true, 60,
                                                  cat::FeedCursor(), entries,
                                                  next, more, err,
                                                  catalog.identity().identity_pk))
                continue;
            QVariantMap up;
            up.insert(QStringLiteral("ok"), true);
            up.insert(QStringLiteral("status"), 0);
            up.insert(QStringLiteral("error"), QString());
            up.insert(QStringLiteral("lastSyncAt"), nowSecs);
            up.insert(QStringLiteral("lastOkAt"), nowSecs);
            up.insert(QStringLiteral("fetched"), static_cast<int>(entries.size()));
            up.insert(QStringLiteral("more"), more);
            if (next.valid) {
                up.insert(QStringLiteral("nextCursorTs"),
                          static_cast<qint64>(next.ts));
                up.insert(QStringLiteral("nextCursorId"),
                          QString::fromStdString(next.id));
            }
            qint64 newestTs = 0;
            QString newestId;
            for (const cat::FeedEntry &entry : entries) {
                std::string raw;
                std::string rerr;
                if (catalog.store().getEntryRawById(entry.id, raw, rerr)) {
                    raws.append(QString::fromStdString(raw).trimmed());
                    rawTags.append(tag);
                }
                if (static_cast<qint64>(entry.ts) > newestTs ||
                    (static_cast<qint64>(entry.ts) == newestTs &&
                     !newestId.isEmpty() &&
                     QString::fromStdString(entry.id) > newestId)) {
                    newestTs = static_cast<qint64>(entry.ts);
                    newestId = QString::fromStdString(entry.id);
                }
            }
            if (newestTs > 0) {
                up.insert(QStringLiteral("cursorTs"), newestTs);
                up.insert(QStringLiteral("cursorId"), newestId);
            }
            peerUpdates.insert(tag, up);
        }
        if (raws.isEmpty() && peerUpdates.isEmpty() &&
            manifestUpdates.isEmpty() && actionUpdates.isEmpty())
            return;
        QMetaObject::invokeMethod(this, [this, raws, rawTags, peerUpdates,
                                          manifestUpdates, actionUpdates]() {
            for (int i = 0; i < raws.size() && i < rawTags.size(); ++i)
                ingestRelayChannelEntry(raws.at(i).toUtf8(), rawTags.at(i));
            for (auto it = peerUpdates.constBegin();
                 it != peerUpdates.constEnd(); ++it)
                updateChannelSource(it.key(), QStringLiteral("peer"),
                                    it.value());
            bool manifestsChanged = false;
            for (auto it = manifestUpdates.constBegin();
                 it != manifestUpdates.constEnd(); ++it) {
                if (m_channelManifestsByTag.value(it.key()) != it.value()) {
                    m_channelManifestsByTag.insert(it.key(), it.value());
                    manifestsChanged = true;
                }
            }
            if (manifestsChanged)
                emit channelManifestsChanged();
            bool actionsChanged = false;
            for (auto it = actionUpdates.constBegin();
                 it != actionUpdates.constEnd(); ++it) {
                if (m_channelActionsByTag.value(it.key()) != it.value()) {
                    m_channelActionsByTag.insert(it.key(), it.value());
                    actionsChanged = true;
                }
            }
            if (actionsChanged)
                emit channelActionsChanged();
        }, Qt::QueuedConnection);
    });
}

QVariantList AppController::channelPosts(const QString &tag, int limit) const
{
    QVariantList out;
    if (limit <= 0)
        return out;
    const std::string canon = peeria::hashtags::canonicalize(tag.trimmed().toStdString());
    if (!peeria::hashtags::isValidCanonical(canon))
        return out;
    const QString canonQ = QString::fromStdString(canon);
    if (isChannelBlocked(QStringLiteral("tag"), canonQ))
        return out;
    QHash<QString, QString> latestPostAction;
    QHash<QString, QString> latestAuthorAction;
    for (const QVariant &av : m_channelActionsByTag.value(canonQ)) {
        const QVariantMap am = av.toMap();
        const QString action = am.value(QStringLiteral("action")).toString();
        const QString postId = am.value(QStringLiteral("postId")).toString();
        const QString target = am.value(QStringLiteral("targetAuthor")).toString();
        if (!postId.isEmpty() &&
            (action == QLatin1String("hide_post") ||
             action == QLatin1String("unhide_post")) &&
            !latestPostAction.contains(postId))
            latestPostAction.insert(postId, action);
        if (!target.isEmpty() &&
            (action == QLatin1String("ban_author") ||
             action == QLatin1String("unban_author")) &&
            !latestAuthorAction.contains(target))
            latestAuthorAction.insert(target, action);
    }
    QSet<QString> seen;
    auto addMap = [&](const QVariantMap &m) {
        if (out.size() >= limit)
            return;
        const QString id = m.value(QStringLiteral("id")).toString();
        if (id.isEmpty() || seen.contains(id))
            return;
        const QString author = lowerStr(m.value(QStringLiteral("authorPk")).toString());
        if (isPeerBlocked(author) ||
            isChannelBlocked(QStringLiteral("author"), author))
            return;
        if (latestPostAction.value(id) == QLatin1String("hide_post"))
            return;
        if (latestAuthorAction.value(author) == QLatin1String("ban_author"))
            return;
        seen.insert(id);
        out.append(m);
    };
    if (m_feed) {
        for (const FeedPost &p : m_feed->posts()) {
            if (out.size() >= limit)
                break;
            const std::vector<std::string> tags =
                peeria::hashtags::extractCanonical(p.text.toStdString(), 32);
            if (std::find(tags.begin(), tags.end(), canon) == tags.end())
                continue;
            QVariantMap m;
            m.insert(QStringLiteral("id"), p.id);
            m.insert(QStringLiteral("postId"), p.id);
            m.insert(QStringLiteral("authorPk"), p.authorPk);
            m.insert(QStringLiteral("authorName"), p.authorName);
            m.insert(QStringLiteral("authorInContacts"),
                     p.authorPk != lowerStr(m_identityPkHex) &&
                         m_contactNames.contains(p.authorPk));
            m.insert(QStringLiteral("authorProfileKnown"), p.authorProfileKnown);
            m.insert(QStringLiteral("selfPost"), p.self);
            m.insert(QStringLiteral("timestamp"), p.timestamp);
            m.insert(QStringLiteral("text"), p.text);
            m.insert(QStringLiteral("title"), p.title);
            m.insert(QStringLiteral("media"), p.media);
            m.insert(QStringLiteral("embedded"), p.embedded);
            m.insert(QStringLiteral("links"), p.links);
            m.insert(QStringLiteral("stats"), p.stats);
            m.insert(QStringLiteral("comments"), p.comments);
            QVariantList tagList;
            for (const std::string &t : tags)
                tagList.append(QString::fromStdString(t));
            m.insert(QStringLiteral("hashtags"), tagList);
            addMap(m);
        }
    }
    for (const QVariant &v : m_channelCachedPosts) {
        if (out.size() >= limit)
            break;
        const QVariantMap m = v.toMap();
        const QVariantList tags = m.value(QStringLiteral("hashtags")).toList();
        if (!tags.contains(canonQ))
            continue;
        addMap(m);
    }
    return out;
}

QVariantList AppController::localHashtags(int limit) const
{
    QVariantList out;
    if (limit <= 0)
        return out;
    QHash<QString, int> counts;
    auto countText = [&](const QString &text) {
        for (const std::string &tag : peeria::hashtags::extractCanonical(
                 text.toStdString(), 32))
            counts[QString::fromStdString(tag)] += 1;
    };
    if (m_feed) {
        for (const FeedPost &p : m_feed->posts())
            countText(p.text);
    }
    for (const QVariant &v : m_channelCachedPosts) {
        const QVariantMap m = v.toMap();
        for (const QVariant &t : m.value(QStringLiteral("hashtags")).toList())
            counts[t.toString()] += 1;
    }
    QStringList tags = counts.keys();
    std::sort(tags.begin(), tags.end(), [&](const QString &a, const QString &b) {
        if (counts.value(a) != counts.value(b))
            return counts.value(a) > counts.value(b);
        return a.localeAwareCompare(b) < 0;
    });
    for (const QString &tag : tags) {
        if (out.size() >= limit)
            break;
        if (isChannelBlocked(QStringLiteral("tag"), tag))
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("tag"), tag);
        m.insert(QStringLiteral("count"), counts.value(tag));
        out.append(m);
    }
    return out;
}

void AppController::updateProfileName(const QString &name)
{
    const QString nm = name.trimmed();
    if (nm == m_profileName)
        return;
    m_profileName = nm;
    emit profileNameChanged();
    m_core->postAction([nm](p2pp_daemon_t *d) {
        p2pp_daemon_set_profile_name(d, nm.toUtf8().constData());
    });
    toast(QStringLiteral("Display name saved"));
}

void AppController::publishProfile()
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    m_core->postCatalogAction([this](p2pp_daemon_t *d, cat::CatalogClient &catalog) {
        const char *pn = p2pp_daemon_get_profile_name(d);
        const QString name = pn ? QString::fromUtf8(pn).trimmed() : QString();
        if (name.isEmpty()) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Set a display name first"));
            }, Qt::QueuedConnection);
            return;
        }
        if (!catalog.identityReady()) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Identity is not ready"));
            }, Qt::QueuedConnection);
            return;
        }
        QJsonObject extra;
        extra.insert(QStringLiteral("name"), name);
        cat::FeedEntry entry;
        std::string err;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        bool ok = catalog.publishEntry(
            "profile", "", {}, "",
            QJsonDocument(extra).toJson(QJsonDocument::Compact).toStdString(),
            entry, err);
        if (ok)
            ok = catalog.flushPending(now, err);
        const QString entryId = ok ? QString::fromStdString(entry.id) : QString();
        const QString message = ok ? QString() : QString::fromStdString(err);
        QMetaObject::invokeMethod(this, [this, ok, entryId, message]() {
            if (ok) {
                m_profileEntryId = entryId;
                m_profilePublished = true;
                emit profilePublishedChanged();
                toast(QStringLiteral("Profile published"));
                refreshFeed();
            } else {
                toast(QStringLiteral("Failed to publish profile: %1").arg(message));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::regenerateIdentity()
{
    m_core->postAction([this](p2pp_daemon_t *d) {
        const int rc = p2pp_daemon_regenerate_identity(d);
        const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
        const QString hex = pk ? QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(pk), 32).toHex()) : QString();
        QMetaObject::invokeMethod(this, [this, rc, hex]() {
            if (rc == 0 && !hex.isEmpty()) {
                m_identityPkHex = hex;
                emit identityPkHexChanged();
                toast(QStringLiteral("New identity generated"));
            } else {
                toast(QStringLiteral("Could not regenerate identity"));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::setAutoShare(bool enabled, const QString &folder, bool recursive)
{
    m_autoShareEnabled = enabled;
    m_autoShareFolder = folder.trimmed();
    m_autoShareRecursive = recursive;
    m_autoShareConfigLoaded = true;
    m_lastAutoShareScanMs = 0;
    saveAutoShare();
    emit autoShareChanged();
    scanAutoShareFolder();
    toast(QStringLiteral("Folder settings saved"));
}

void AppController::copyText(const QString &text)
{
    if (text.isEmpty())
        return;
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(text);
        toast(QStringLiteral("Copied to clipboard"));
    }
}

void AppController::copyMediaImage(const QString &path, const QString &name)
{
    const QString clean = mediaLocalPath(path);
    const QFileInfo fi(clean);
    if (clean.isEmpty() || !fi.isFile()) {
        toast(QStringLiteral("Image is not available locally yet"));
        return;
    }
    const QString title = name.trimmed().isEmpty() ? fi.fileName() : name.trimmed();
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Copying requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject pathStr = QJniObject::fromString(clean);
    QJniObject titleStr = QJniObject::fromString(title);
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity", "copyImageToClipboard",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;)V",
        context, pathStr.object<jstring>(), titleStr.object<jstring>());
#else
    const QImage image(clean);
    if (image.isNull()) {
        toast(QStringLiteral("Could not read image"));
        return;
    }
    QClipboard *cb = QGuiApplication::clipboard();
    if (!cb) {
        toast(QStringLiteral("Clipboard unavailable"));
        return;
    }
    QMimeData *mime = new QMimeData();
    mime->setImageData(image);
    mime->setUrls(QList<QUrl>() << QUrl::fromLocalFile(clean));
    cb->setMimeData(mime);
    toast(QStringLiteral("Image copied to clipboard"));
#endif
}

void AppController::shareMediaFile(const QString &path, const QString &name)
{
    const QString clean = mediaLocalPath(path);
    const QFileInfo fi(clean);
    if (clean.isEmpty() || !fi.isFile()) {
        toast(QStringLiteral("Image is not available locally yet"));
        return;
    }
    QString display = name.trimmed();
    if (display.isEmpty())
        display = fi.fileName();
    else if (peeriaExtension(display).isEmpty() &&
             !peeriaExtension(fi.fileName()).isEmpty())
        display += QStringLiteral(".") + peeriaExtension(fi.fileName());
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Sharing requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject pathStr = QJniObject::fromString(clean);
    QJniObject mimeStr = QJniObject::fromString(mimeForName(display));
    QJniObject titleStr = QJniObject::fromString(display);
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity", "shareMediaFile",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        context, pathStr.object<jstring>(), mimeStr.object<jstring>(),
        titleStr.object<jstring>());
#else
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(clean)))
        toast(QStringLiteral("Could not open image in another app"));
    else
        toast(QStringLiteral("Opened image in default app"));
#endif
}

void AppController::saveMediaFile(const QString &path, const QString &name)
{
    const QString clean = mediaLocalPath(path);
    const QFileInfo fi(clean);
    if (clean.isEmpty() || !fi.isFile()) {
        toast(QStringLiteral("Image is not available locally yet"));
        return;
    }
    QString display = name.trimmed();
    if (display.isEmpty())
        display = fi.fileName();
    else if (peeriaExtension(display).isEmpty() &&
             !peeriaExtension(fi.fileName()).isEmpty())
        display += QStringLiteral(".") + peeriaExtension(fi.fileName());
    display = sanitizeMediaName(display);
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Saving requires the Android activity"));
        return;
    }
    auto context = QNativeInterface::QAndroidApplication::context();
    QJniObject pathStr = QJniObject::fromString(clean);
    QJniObject nameStr = QJniObject::fromString(display);
    QJniObject mimeStr = QJniObject::fromString(mimeForName(display));
    QJniObject::callStaticMethod<void>(
        "org/peeria/app/PeeriaActivity", "saveImageToDevice",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
        context, pathStr.object<jstring>(), nameStr.object<jstring>(),
        mimeStr.object<jstring>());
#else
    QString pictures = QStandardPaths::writableLocation(
        QStandardPaths::PicturesLocation);
    if (pictures.isEmpty())
        pictures = QDir::homePath();
    const QString suggested = QDir(pictures).filePath(display);
    QString target = QFileDialog::getSaveFileName(
        nullptr, QStringLiteral("Save image"), suggested,
        QStringLiteral("Images (*.png *.jpg *.jpeg *.gif *.webp *.bmp *.avif);;All files (*)"));
    if (target.isEmpty())
        return;
    if (QFileInfo(target).suffix().isEmpty() && !fi.suffix().isEmpty())
        target += QStringLiteral(".") + fi.suffix();
    if (QFileInfo(target).absoluteFilePath() == fi.absoluteFilePath()) {
        toast(QStringLiteral("Image already saved"));
        return;
    }
    if (QFileInfo::exists(target) && !QFile::remove(target)) {
        toast(QStringLiteral("Could not overwrite image"));
        return;
    }
    if (!QFile::copy(clean, target)) {
        toast(QStringLiteral("Could not save image"));
        return;
    }
    toast(QStringLiteral("Image saved to %1").arg(target));
#endif
}

void AppController::loadLiveSeedSettings()
{
    QFile f(m_dataDir + QStringLiteral("/live_seed.json"));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject o = doc.object();
            m_liveBackgroundSeeding = o.value(QStringLiteral("enabled")).toBool(true) &&
                o.value(QStringLiteral("background_seeding")).toBool(true);
            m_liveSeedMaxStorageMb = qBound(
                0, o.value(QStringLiteral("max_storage_mb")).toInt(512), 102400);
            m_liveSeedMaxEvents = qBound(
                0, o.value(QStringLiteral("max_events")).toInt(16), 1024);
        }
    }
}

void AppController::saveLiveSeedSettings() const
{
    QJsonObject o;
    o.insert(QStringLiteral("enabled"), m_liveBackgroundSeeding);
    o.insert(QStringLiteral("background_seeding"), m_liveBackgroundSeeding);
    o.insert(QStringLiteral("max_storage_mb"), m_liveSeedMaxStorageMb);
    o.insert(QStringLiteral("max_events"), m_liveSeedMaxEvents);
    o.insert(QStringLiteral("max_chunks_per_relay"), 4);
    QDir().mkpath(m_dataDir);
    QFile f(m_dataDir + QStringLiteral("/live_seed.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        f.write("\n");
    }
}

void AppController::setLiveBackgroundSeeding(bool enabled, int maxStorageMb,
                                             int maxEvents)
{
    m_liveBackgroundSeeding = enabled;
    m_liveSeedMaxStorageMb = qBound(0, maxStorageMb, 102400);
    m_liveSeedMaxEvents = qBound(0, maxEvents, 1024);
    saveLiveSeedSettings();
    emit liveSettingsChanged();
    if (m_core && m_core->isCatalogReady()) {
        cat::LiveSeedSettings settings;
        settings.enabled = enabled;
        settings.background_seeding = enabled;
        settings.max_storage_bytes =
            static_cast<uint64_t>(m_liveSeedMaxStorageMb) * 1024ULL * 1024ULL;
        settings.max_events = static_cast<uint64_t>(m_liveSeedMaxEvents);
        settings.max_chunks_per_relay = 4;
        m_core->postCatalogAction([settings](p2pp_daemon_t *,
                                             cat::CatalogClient &catalog) {
            catalog.setLiveSeedSettings(settings);
        });
    }
    toast(enabled ? QStringLiteral("Live background seeding enabled")
                  : QStringLiteral("Live background seeding disabled"));
}

QVariantMap AppController::liveEffectiveMap(
    const QString &eventId, const QString &media, const QString &state,
    qint64 scheduledAt, qint64 startedAt, qint64 endedAt, bool replayRemoved,
    const QVariantMap &replay, bool self) const
{
    QVariantMap m;
    m.insert(QStringLiteral("eventId"), eventId);
    m.insert(QStringLiteral("media"), media);
    m.insert(QStringLiteral("state"), state);
    m.insert(QStringLiteral("scheduledAt"), scheduledAt);
    m.insert(QStringLiteral("startedAt"), startedAt);
    m.insert(QStringLiteral("endedAt"), endedAt);
    m.insert(QStringLiteral("replayRemoved"), replayRemoved);
    m.insert(QStringLiteral("replay"), replay);
    m.insert(QStringLiteral("self"), self);
    m.insert(QStringLiteral("canManage"), self);
    m.insert(QStringLiteral("isLive"), state == QLatin1String("live"));
    m.insert(QStringLiteral("isScheduled"), state == QLatin1String("scheduled"));
    m.insert(QStringLiteral("isEnded"), state == QLatin1String("ended") ||
                                       state == QLatin1String("replay_removed"));
    return m;
}

QString AppController::liveStreamUrl(const QString &eventId,
                                     const QString &media) const
{
    if (!m_mediaStreamServer)
        return QString();
    return m_mediaStreamServer->liveUrl(lowerStr(eventId), media);
}

QVariantMap AppController::liveEventInfo(const QString &eventId) const
{
    return m_liveEvents.value(lowerStr(eventId));
}

void AppController::startLiveBroadcast(const QString &text,
                                       const QString &mediaKind,
                                       const QString &audience,
                                       qint64 scheduledAt)
{
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    if (!m_liveBroadcastEventId.isEmpty() || m_liveBroadcastActive) {
        toast(QStringLiteral("End or cancel the current live broadcast first"));
        return;
    }
    QString body = text.trimmed();
    if (body.isEmpty())
        body = QStringLiteral("Live broadcast");
    const QString media = lowerStr(mediaKind);
    if (media != QLatin1String("video") && media != QLatin1String("audio")) {
        toast(QStringLiteral("Live media must be video or audio"));
        return;
    }
    peeria::live::LiveAudience parsed_audience;
    std::string aerr;
    if (!peeria::live::parseLiveAudienceName(
            audience.trimmed().toLower().toStdString(), parsed_audience,
            aerr)) {
        toast(QStringLiteral("Invalid live audience"));
        return;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    qint64 scheduled = scheduledAt > now + 2 ? scheduledAt : 0;
    const QString audienceName =
        QString::fromStdString(parsed_audience.name);
    m_core->postCatalogAction(
        [this, body, media, audienceName, scheduled, now](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            peeria::live::LiveConfig cfg;
            cfg.media = media.toStdString();
            cfg.audience.name = audienceName.toStdString();
            cfg.scheduled_at = scheduled > 0
                                   ? static_cast<uint64_t>(scheduled) : 0;
            cfg.chunk_ms = peeria::live::kDefaultLiveChunkMs;
            cfg.codec = media == QLatin1String("audio")
                            ? "webm-opus" : "webm-vp8-opus";
            cfg.encryption = "none";
            std::string err;
            cat::FeedEntry announce;
            bool ok = catalog.publishLiveAnnouncement(
                body.toStdString(), cfg, announce, err);
            std::string eventId;
            const std::string state = scheduled > 0 ? "scheduled" : "live";
            if (ok) {
                eventId = announce.id;
                peeria::live::LiveStateRecord state_rec;
                state_rec.event_id = eventId;
                state_rec.author = catalog.identity().identity_pk;
                state_rec.state = state;
                state_rec.seq = 1;
                state_rec.issued_at = static_cast<uint64_t>(now);
                state_rec.scheduled_at = cfg.scheduled_at;
                state_rec.started_at = state == "live"
                                           ? static_cast<uint64_t>(now) : 0;
                state_rec.media = cfg.media;
                state_rec.audience = cfg.audience;
                state_rec.has_audience = true;
                cat::FeedEntry state_entry;
                ok = catalog.publishLiveState(eventId, state_rec, state_entry,
                                              err);
            }
            if (ok)
                ok = catalog.flushPending(static_cast<uint64_t>(now), err);
            if (ok) {
                peeria::live::LiveEffectiveState eff;
                if (catalog.getLiveEffectiveState(eventId, eff, err))
                    catalog.announceLiveEvent(eventId, eff);
            }
            const QString message = QString::fromStdString(err);
            const QString id = QString::fromStdString(eventId);
            QMetaObject::invokeMethod(
                this,
                [this, ok, message, id, media, audienceName, scheduled,
                 state, now]() {
                    if (!ok) {
                        toast(QStringLiteral("Could not start live broadcast: %1")
                                  .arg(message));
                        m_liveBroadcastEventId.clear();
                        m_liveBroadcastActive = false;
                        emit liveChanged();
                        return;
                    }
                    m_liveBroadcastEventId = id;
                    m_liveBroadcastMedia = media;
                    m_liveBroadcastAudience = audienceName;
                    m_liveBroadcastScheduledAt = scheduled;
                    m_liveBroadcastStartedAt = state == "live" ? now : 0;
                    if (state == "live") {
                        startLiveCaptureFor(id, media);
                    } else {
                        m_liveBroadcastActive = false;
                        if (m_liveScheduleTimer) {
                            const qint64 delay =
                                qMax<qint64>(0, (scheduled - now) * 1000);
                            m_liveScheduleTimer->start(
                                static_cast<int>(qMin<qint64>(delay, 2147480000LL)));
                        }
                        toast(QStringLiteral("Live event scheduled"));
                    }
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

void AppController::beginScheduledLive(const QString &eventId)
{
    const QString id = lowerStr(eventId.trimmed());
    if (id.size() != 64 || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("Live event is not ready"));
        return;
    }
    if (m_liveBroadcastActive) {
        toast(QStringLiteral("A live broadcast is already active"));
        return;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    m_core->postCatalogAction(
        [this, id, now](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::string err;
            peeria::live::LiveEffectiveState eff;
            bool ok = catalog.getLiveEffectiveState(id.toStdString(), eff, err);
            if (ok && !eff.configured) {
                err = "event is not a live announcement";
                ok = false;
            }
            if (ok && (eff.state == "ended" || eff.state == "cancelled" ||
                       eff.state == "replay_removed")) {
                err = "live event has already ended";
                ok = false;
            }
            if (ok) {
                cat::FeedEntry announcement;
                ok = catalog.store().getEntryById(id.toStdString(),
                                                  announcement, err);
                if (ok && lowerStr(QString::fromStdString(
                                       announcement.author)) !=
                                lowerStr(m_identityPkHex)) {
                    err = "only the event author can start this live event";
                    ok = false;
                }
            }
            if (ok) {
                peeria::live::LiveStateRecord rec;
                rec.event_id = id.toStdString();
                rec.author = catalog.identity().identity_pk;
                rec.state = "live";
                rec.issued_at = static_cast<uint64_t>(now);
                rec.started_at = static_cast<uint64_t>(now);
                rec.media = eff.config.media;
                rec.audience = eff.config.audience;
                rec.has_audience = true;
                cat::FeedEntry state_entry;
                ok = catalog.publishLiveState(id.toStdString(), rec,
                                              state_entry, err);
            }
            if (ok)
                ok = catalog.flushPending(static_cast<uint64_t>(now), err);
            if (ok) {
                peeria::live::LiveEffectiveState updated;
                if (catalog.getLiveEffectiveState(id.toStdString(), updated,
                                                   err))
                    catalog.announceLiveEvent(id.toStdString(), updated);
            }
            const QString media = QString::fromStdString(eff.config.media);
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(
                this, [this, ok, message, id, media, now]() {
                    if (!ok) {
                        toast(QStringLiteral("Could not start scheduled live: %1")
                                  .arg(message));
                        return;
                    }
                    m_liveBroadcastEventId = id;
                    m_liveBroadcastMedia = media;
                    m_liveBroadcastStartedAt = now;
                    if (m_liveScheduleTimer)
                        m_liveScheduleTimer->stop();
                    startLiveCaptureFor(id, media);
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

void AppController::startLiveCaptureFor(const QString &eventId,
                                        const QString &mediaKind)
{
    stopLiveCapture();
    m_liveCaptureStopping = false;
    m_liveBroadcastEventId = eventId;
    m_liveBroadcastMedia = mediaKind;
#ifdef Q_OS_ANDROID
    if (!QNativeInterface::QAndroidApplication::isActivityContext()) {
        toast(QStringLiteral("Live capture requires the Android activity"));
        cancelLiveBroadcast(eventId);
        return;
    }
    auto androidContext = QNativeInterface::QAndroidApplication::context();
    const bool livePermissions = QJniObject::callStaticMethod<jboolean>(
        "org/peeria/app/PeeriaActivity",
        "ensureLivePermissions",
        "(Landroid/app/Activity;)Z",
        androidContext);
    if (!livePermissions) {
        toast(QStringLiteral("Allow camera and microphone permissions, then start the live broadcast again"));
        cancelLiveBroadcast(eventId);
        return;
    }
#endif
    QString error;
    LiveEncoder *encoder = createLiveEncoder(m_dataDir, this, error);
    if (!encoder) {
        toast(QStringLiteral("Live capture failed: %1").arg(error));
        cancelLiveBroadcast(eventId);
        return;
    }
    if (!encoder->start(mediaKind, error)) {
        delete encoder;
        toast(QStringLiteral("Live capture failed: %1").arg(error));
        cancelLiveBroadcast(eventId);
        return;
    }
    m_liveEncoder = encoder;
    connect(m_liveEncoder, &LiveEncoder::chunkReady, this,
            &AppController::onLiveEncoderChunk);
    connect(m_liveEncoder, &LiveEncoder::errorOccurred, this,
            &AppController::onLiveEncoderError);
    m_liveBroadcastActive = true;
    toast(mediaKind == QLatin1String("audio")
              ? QStringLiteral("Live audio broadcast started")
              : QStringLiteral("Live video broadcast started"));
    emit liveChanged();
}

void AppController::stopLiveCapture()
{
    if (!m_liveEncoder)
        return;
    m_liveEncoder->disconnect(this);
    m_liveEncoder->stop();
    m_liveEncoder->deleteLater();
    m_liveEncoder = nullptr;
}

void AppController::onLiveEncoderChunk(const QByteArray &data)
{
    if (m_liveCaptureStopping || m_liveBroadcastEventId.isEmpty() ||
        data.isEmpty() || !m_core || !m_core->isCatalogReady())
        return;
    const QString eventId = m_liveBroadcastEventId;
    const size_t maxChunk = peeria::live::kMaxLiveChunkBytes;
    size_t offset = 0;
    while (offset < static_cast<size_t>(data.size())) {
        const size_t n = qMin<size_t>(
            maxChunk, static_cast<size_t>(data.size()) - offset);
        const std::string piece(data.constData() + offset, n);
        offset += n;
        m_core->postCatalogAction(
            [this, eventId, piece](p2pp_daemon_t *,
                                   cat::CatalogClient &catalog) {
                peeria::live::LiveChunk chunk;
                std::string err;
                if (!catalog.publishLiveChunk(eventId.toStdString(), piece,
                                              "", false, chunk, err)) {
                    const QString message = QString::fromStdString(err);
                    QMetaObject::invokeMethod(this, [this, message]() {
                        toast(QStringLiteral("Live chunk failed: %1").arg(message));
                    }, Qt::QueuedConnection);
                }
            });
    }
}

void AppController::onLiveEncoderError(const QString &message)
{
    toast(QStringLiteral("Live capture error: %1").arg(message));
    if (m_liveBroadcastActive)
        endLiveBroadcast();
}

void AppController::endLiveBroadcast()
{
    if (m_liveBroadcastEventId.isEmpty())
        return;
    const QString eventId = m_liveBroadcastEventId;
    const QString media = m_liveBroadcastMedia;
    const qint64 startedAt = m_liveBroadcastStartedAt;
    const QString dataDir = m_dataDir;
    m_liveCaptureStopping = true;
    stopLiveCapture();
    m_liveBroadcastActive = false;
    if (m_liveScheduleTimer)
        m_liveScheduleTimer->stop();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    m_core->postCatalogAction(
        [this, eventId, media, startedAt, now, dataDir](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            const std::string eid = eventId.toStdString();
            std::string err;
            peeria::live::LiveChunkStore chunks(dataDir.toStdString());
            uint64_t chunk_count = chunks.chunkCount(eid);
            peeria::live::LiveStateRecord rec;
            rec.event_id = eid;
            rec.author = catalog.identity().identity_pk;
            rec.state = "ended";
            rec.issued_at = static_cast<uint64_t>(now);
            rec.started_at = static_cast<uint64_t>(startedAt > 0 ? startedAt : now);
            rec.ended_at = static_cast<uint64_t>(now);
            rec.media = media.toStdString();
            rec.chunk_count = chunk_count;
            if (chunk_count > 0) {
                peeria::live::LiveChunk last;
                if (chunks.readChunk(eid, chunk_count, last, err))
                    rec.final_chunk_hash = last.hash;
                const QString replay_name = QStringLiteral("replay.webm");
                const QString replay_path = QDir(dataDir).filePath(
                    QStringLiteral("live/%1/%2").arg(eventId, replay_name));
                uint64_t total = 0;
                if (chunks.assembleFile(eid, replay_path.toStdString(), total,
                                        err) && total > 0) {
                    cat::ContentFileSource src;
                    src.path = replay_name.toStdString();
                    src.source_path = replay_path.toStdString();
                    src.mime = media == QLatin1String("audio")
                                   ? "audio/webm" : "video/webm";
                    src.kind = media.toStdString();
                    cat::CollectionManifest manifest;
                    std::string perr;
                    if (catalog.publishLocalCollection(
                            "Live replay " + eventId.left(12).toStdString(),
                            {src}, static_cast<uint64_t>(now), manifest, perr)) {
                        rec.replay.present = true;
                        rec.replay.collection = manifest.id;
                        rec.replay.path = replay_name.toStdString();
                        rec.replay.name = replay_name.toStdString();
                        rec.replay.size = total;
                        rec.replay.mime = src.mime;
                        rec.replay.kind = src.kind;
                        rec.replay.duration_ms =
                            (rec.ended_at >= rec.started_at)
                                ? (rec.ended_at - rec.started_at) * 1000ULL : 0;
                        rec.replay.chunk_count = chunk_count;
                        rec.replay.final_chunk_hash = rec.final_chunk_hash;
                    }
                }
            }
            cat::FeedEntry state_entry;
            bool ok = catalog.publishLiveState(eid, rec, state_entry, err);
            if (ok)
                ok = catalog.flushPending(static_cast<uint64_t>(now), err);
            if (ok) {
                peeria::live::LiveEffectiveState eff;
                if (catalog.getLiveEffectiveState(eid, eff, err))
                    catalog.announceLiveEvent(eid, eff);
            }
            const bool has_replay = rec.replay.present;
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(
                this, [this, ok, message, eventId, has_replay]() {
                    if (ok) {
                        toast(has_replay
                                  ? QStringLiteral("Live broadcast ended; replay published")
                                  : QStringLiteral("Live broadcast ended"));
                    } else {
                        toast(QStringLiteral("Could not finalize live broadcast: %1")
                                  .arg(message));
                    }
                    if (m_liveBroadcastEventId == eventId) {
                        m_liveBroadcastEventId.clear();
                        m_liveBroadcastStartedAt = 0;
                        m_liveBroadcastScheduledAt = 0;
                    }
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

void AppController::cancelLiveBroadcast(const QString &eventId)
{
    const QString id = lowerStr(eventId.trimmed());
    if (id.size() != 64)
        return;
    const bool is_current = m_liveBroadcastEventId == id;
    if (is_current) {
        m_liveCaptureStopping = true;
        stopLiveCapture();
        m_liveBroadcastActive = false;
        if (m_liveScheduleTimer)
            m_liveScheduleTimer->stop();
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString dataDir = m_dataDir;
    m_core->postCatalogAction(
        [this, id, now, dataDir, is_current](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::string err;
            bool ok = true;
            peeria::live::LiveEffectiveState eff;
            if (catalog.getLiveEffectiveState(id.toStdString(), eff, err) &&
                eff.configured && eff.state != "ended" &&
                eff.state != "cancelled" && eff.state != "replay_removed") {
                peeria::live::LiveStateRecord rec;
                rec.event_id = id.toStdString();
                rec.author = catalog.identity().identity_pk;
                rec.state = "cancelled";
                rec.issued_at = static_cast<uint64_t>(now);
                rec.started_at = eff.started_at;
                rec.ended_at = static_cast<uint64_t>(now);
                rec.media = eff.config.media;
                rec.audience = eff.config.audience;
                rec.has_audience = true;
                rec.reason = "cancelled";
                cat::FeedEntry state_entry;
                ok = catalog.publishLiveState(id.toStdString(), rec,
                                              state_entry, err);
                if (ok)
                    ok = catalog.flushPending(static_cast<uint64_t>(now), err);
                if (ok) {
                    peeria::live::LiveEffectiveState updated;
                    if (catalog.getLiveEffectiveState(id.toStdString(), updated,
                                                       err))
                        catalog.announceLiveEvent(id.toStdString(), updated);
                }
            }
            std::string purge_err;
            peeria::live::LiveChunkStore chunks(dataDir.toStdString());
            chunks.purgeEvent(id.toStdString(), purge_err);
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(
                this, [this, id, ok, message, is_current]() {
                    if (!ok)
                        toast(QStringLiteral("Could not cancel live event: %1")
                                  .arg(message));
                    else
                        toast(QStringLiteral("Live event cancelled"));
                    if (is_current && m_liveBroadcastEventId == id) {
                        m_liveBroadcastEventId.clear();
                        m_liveBroadcastStartedAt = 0;
                        m_liveBroadcastScheduledAt = 0;
                    }
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

void AppController::joinLiveEvent(const QString &eventId)
{
    const QString id = lowerStr(eventId.trimmed());
    if (id.size() != 64 || !m_core || !m_core->isCatalogReady())
        return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    m_core->postCatalogAction(
        [this, id, now](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::string err;
            peeria::live::LiveEffectiveState eff;
            bool ok = catalog.getLiveEffectiveState(id.toStdString(), eff, err);
            if (ok && !eff.configured) {
                err = "event is not a live announcement";
                ok = false;
            }
            if (ok && !catalog.liveEventAllowedForLocalViewer(
                           id.toStdString(), static_cast<uint64_t>(now), err))
                ok = false;
            if (ok) {
                cat::FeedEntry entry;
                ok = catalog.store().getEntryById(id.toStdString(), entry, err);
                if (ok)
                    catalog.requestLiveJoin(id.toStdString(),
                                            lowerStr(QString::fromStdString(
                                                entry.author)).toStdString());
            }
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(
                this, [this, ok, message]() {
                    if (ok)
                        toast(QStringLiteral("Joining live event"));
                    else
                        toast(QStringLiteral("Cannot join live event: %1")
                                  .arg(message));
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

void AppController::leaveLiveEvent(const QString &eventId)
{
    const QString id = lowerStr(eventId.trimmed());
    if (id.size() != 64 || !m_core || !m_core->isCatalogReady())
        return;
    m_core->postCatalogAction(
        [this, id](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            catalog.stopLiveWatching(id.toStdString());
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Left live event"));
                emit liveChanged();
                refreshFeed();
            }, Qt::QueuedConnection);
        });
}

void AppController::removeLiveReplay(const QString &eventId)
{
    const QString id = lowerStr(eventId.trimmed());
    if (id.size() != 64 || !m_core || !m_core->isCatalogReady())
        return;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString dataDir = m_dataDir;
    m_core->postCatalogAction(
        [this, id, now, dataDir](p2pp_daemon_t *,
                                 cat::CatalogClient &catalog) {
            std::string err;
            peeria::live::LiveEffectiveState eff;
            bool ok = catalog.getLiveEffectiveState(id.toStdString(), eff, err);
            if (ok && !eff.configured) {
                err = "event is not a live announcement";
                ok = false;
            }
            if (ok) {
                cat::FeedEntry entry;
                ok = catalog.store().getEntryById(id.toStdString(), entry, err);
                if (ok && lowerStr(QString::fromStdString(entry.author)) !=
                              lowerStr(m_identityPkHex)) {
                    err = "only the event author can remove the replay";
                    ok = false;
                }
            }
            if (ok && (eff.replay_removed || !eff.replay.present)) {
                err = "live event has no replay to remove";
                ok = false;
            }
            peeria::live::LiveReplayRef removed_replay = eff.replay;
            if (ok) {
                peeria::live::LiveStateRecord rec;
                rec.event_id = id.toStdString();
                rec.author = catalog.identity().identity_pk;
                rec.state = "replay_removed";
                rec.issued_at = static_cast<uint64_t>(now);
                rec.started_at = eff.started_at;
                rec.ended_at = eff.ended_at;
                rec.media = eff.config.media;
                rec.audience = eff.config.audience;
                rec.has_audience = true;
                rec.replay_removed = true;
                rec.replay = removed_replay;
                rec.chunk_count = eff.chunk_count;
                rec.final_chunk_hash = eff.final_chunk_hash;
                rec.reason = "replay_removed";
                cat::FeedEntry state_entry;
                ok = catalog.publishLiveState(id.toStdString(), rec,
                                              state_entry, err);
                if (ok)
                    ok = catalog.flushPending(static_cast<uint64_t>(now), err);
                if (ok) {
                    peeria::live::LiveEffectiveState updated;
                    if (catalog.getLiveEffectiveState(id.toStdString(), updated,
                                                       err))
                        catalog.announceLiveEvent(id.toStdString(), updated);
                    std::string purge_err;
                    catalog.purgeLocalCollection(rec.replay.collection,
                                                 purge_err);
                    peeria::live::LiveChunkStore chunks(dataDir.toStdString());
                    chunks.purgeEvent(id.toStdString(), purge_err);
                }
            }
            const QString message = QString::fromStdString(err);
            QMetaObject::invokeMethod(
                this, [this, ok, message]() {
                    if (ok) {
                        toast(QStringLiteral(
                            "Replay removed from this device, your linked devices and servers. Peers who already downloaded a copy cannot be forced to delete it."));
                    } else {
                        toast(QStringLiteral("Could not remove replay: %1")
                                  .arg(message));
                    }
                    emit liveChanged();
                    refreshFeed();
                }, Qt::QueuedConnection);
        });
}

bool AppController::aiEnabled() const
{
    return m_aiService && m_aiService->enabled();
}

bool AppController::aiAllowRemote() const
{
    return m_aiService && m_aiService->allowRemote();
}

bool AppController::aiSyncEnabled() const
{
    return m_aiService && m_aiService->syncEnabled();
}

bool AppController::aiUseRelay() const
{
    return m_aiService && m_aiService->useRelay();
}

bool AppController::aiRelayAvailable() const
{
    return m_aiService && m_aiService->relayAvailable();
}

QString AppController::aiEndpoint() const
{
    return m_aiService ? m_aiService->endpoint() : QString();
}

QString AppController::aiModel() const
{
    return m_aiService ? m_aiService->model() : QString();
}

bool AppController::aiHasApiKey() const
{
    return m_aiService && m_aiService->hasApiKey();
}

bool AppController::aiReady() const
{
    return m_aiService && m_aiService->ready();
}

double AppController::aiTemperature() const
{
    return m_aiService ? m_aiService->temperature() : 0.2;
}

double AppController::aiTopP() const
{
    return m_aiService ? m_aiService->topP() : 1.0;
}

QString AppController::aiSystemPrompt() const
{
    return m_aiService ? m_aiService->systemPrompt() : QString();
}

int AppController::aiMaxHistoryMessages() const
{
    return m_aiService ? m_aiService->maxHistoryMessages() : 20;
}

int AppController::aiTimeoutMs() const
{
    return m_aiService ? m_aiService->timeoutMs() : 30000;
}

int AppController::aiMaxOutputTokens() const
{
    return m_aiService ? m_aiService->maxOutputTokens() : 512;
}

int AppController::aiMaxContextChars() const
{
    return m_aiService ? m_aiService->maxContextChars() : 12000;
}

int AppController::aiMaxRequestsPerMinute() const
{
    return m_aiService ? m_aiService->maxRequestsPerMinute() : 20;
}

bool AppController::aiRequestActive() const
{
    return m_aiService && m_aiService->active();
}

QVariantMap AppController::aiConfig() const
{
    if (!m_aiService)
        return QVariantMap();
    return m_aiService->status();
}

bool AppController::saveAiConfig(bool enabled, bool allowRemote,
                                 const QString &endpoint, const QString &model,
                                 const QString &apiKey, bool clearApiKey,
                                 int timeoutMs, int maxOutputTokens,
                                 int maxContextChars, int maxRate,
                                 double temperature, double topP,
                                 const QString &systemPrompt,
                                 int maxHistoryMessages)
{
    if (!m_aiService) {
        toast(QStringLiteral("AI service unavailable"));
        return false;
    }
    QString error;
    if (!m_aiService->saveConfig(enabled, allowRemote, endpoint, model,
                                 apiKey, clearApiKey, timeoutMs,
                                 maxOutputTokens, maxContextChars, maxRate,
                                 temperature, topP, systemPrompt,
                                 maxHistoryMessages, error)) {
        toast(error.isEmpty() ? QStringLiteral("AI settings save failed")
                              : error);
        return false;
    }
    toast(QStringLiteral("AI settings saved"));
    return true;
}

bool AppController::clearAiApiKey()
{
    if (!m_aiService) {
        toast(QStringLiteral("AI service unavailable"));
        return false;
    }
    QString error;
    if (!m_aiService->clearApiKey(error)) {
        toast(error.isEmpty() ? QStringLiteral("Could not clear AI key")
                              : error);
        return false;
    }
    toast(QStringLiteral("AI API key cleared"));
    return true;
}

bool AppController::setAiSyncEnabled(bool enabled)
{
    if (!m_aiService) {
        toast(QStringLiteral("AI service unavailable"));
        return false;
    }
    QString error;
    if (!m_aiService->setSyncEnabled(enabled, error)) {
        toast(error.isEmpty() ? QStringLiteral("AI sync setting failed")
                              : error);
        return false;
    }
    toast(enabled
              ? QStringLiteral("AI cross-device sync enabled (encrypted own-device channel; API key stays local)")
              : QStringLiteral("AI cross-device sync disabled"));
    if (enabled)
        scheduleOwnStateSync();
    return true;
}

bool AppController::setAiUseRelay(bool enabled)
{
    if (!m_aiService) {
        toast(QStringLiteral("AI service unavailable"));
        return false;
    }
    QString error;
    if (!m_aiService->setUseRelay(enabled, error)) {
        toast(error.isEmpty() ? QStringLiteral("AI relay setting failed")
                              : error);
        return false;
    }
    toast(enabled
              ? QStringLiteral("AI will use the linked primary server provider (API key stays on the server)")
              : QStringLiteral("AI uses this device's provider settings"));
    return true;
}

void AppController::updateAiRelayConnection()
{
    if (!m_aiService)
        return;
    const QString url = m_workerController ? m_workerController->url() : QString();
    const QString token = m_workerController ? m_workerController->token() : QString();
    m_aiService->setRelayConnection(url, token);
}

bool AppController::loadAiPostContext(const QString &postId,
                                      QString &postText,
                                      QStringList &comments,
                                      bool includeCommentAttachments,
                                      QString &error) const
{
    postText.clear();
    comments.clear();
    error.clear();
    const QString key = lowerStr(postId.trimmed());
    if (key.size() != 64 || !cat::isHex(key.toStdString(), 64)) {
        error = QStringLiteral("post_id must be 64 hexadecimal characters");
        return false;
    }
    if (!m_core || !m_core->isCatalogReady()) {
        error = QStringLiteral("catalog store unavailable");
        return false;
    }
    bool found = false;
    const bool ran = m_core->callCatalogSync(
        [&](p2pp_daemon_t *, cat::CatalogClient &catalog) {
            cat::FeedEntry entry;
            std::string err;
            if (!catalog.store().getEntryById(key.toStdString(), entry,
                                              err)) {
                error = QString::fromStdString(
                    err.empty() ? "post not found" : err);
                return;
            }
            if (!(entry.kind == "post" || entry.kind == "repost" ||
                  entry.kind.empty())) {
                error = QStringLiteral("post_id is not a post");
                return;
            }
            postText = QString::fromStdString(entry.text);
            found = true;
            std::vector<cat::StoredPostActivity> records;
            std::string lerr;
            if (!catalog.listPostActivity(key.toStdString(), 500, records,
                                          lerr))
                return;
            for (const cat::StoredPostActivity &rec : records) {
                if (rec.activity.kind != "comment")
                    continue;
                QString text =
                    QString::fromStdString(rec.activity.text).trimmed();
                const bool media_context =
                    includeCommentAttachments && !rec.activity.media.empty();
                if (text.isEmpty() && !media_context)
                    continue;
                if (text.size() > 4000)
                    text = text.left(4000) + QStringLiteral("…");
                if (text.isEmpty())
                    text = QStringLiteral("(no text)");
                if (media_context)
                    text += QString::fromStdString(
                        cat::commentAttachmentContext(rec.activity.media,
                                                      rec.activity.extra));
                const QString author = lowerStr(
                    QString::fromStdString(rec.activity.author));
                comments.append(author.left(12) + QStringLiteral(": ") + text);
                if (comments.size() >= 200)
                    break;
            }
        });
    if (!ran) {
        error = QStringLiteral("catalog store unavailable");
        return false;
    }
    if (!found) {
        if (error.isEmpty())
            error = QStringLiteral("post not found");
        return false;
    }
    return true;
}

QVariantMap AppController::aiStartTask(const QString &taskArg,
                                       const QString &postId,
                                       const QString &question,
                                       bool includeCommentAttachments)
{
    QVariantMap out;
    auto fail = [&](const QString &message) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), message);
        return out;
    };
    if (!m_aiService)
        return fail(QStringLiteral("AI service unavailable"));
    if (!aiReady())
        return fail(QStringLiteral(
            "AI assistance is disabled or not configured. Enable it in Settings first."));
    ai::AiTask task = ai::AiTask::Chat;
    if (!ai::parseAiTaskName(taskArg.toStdString(), task) ||
        task == ai::AiTask::Chat)
        return fail(QStringLiteral("unknown AI task"));
    ai::AiPromptInput input;
    input.task = task;
    QString postText;
    QStringList comments;
    QString contextError;
    if (!loadAiPostContext(postId, postText, comments,
                           includeCommentAttachments, contextError))
        return fail(contextError);
    input.post_text = postText.toStdString();
    for (const QString &comment : comments)
        input.comments.push_back(comment.toStdString());
    input.question = question.trimmed().toStdString();
    ai::AiPrompt prompt;
    std::string promptError;
    if (!ai::buildAiPrompt(input, m_aiService->config(), prompt,
                           promptError))
        return fail(QString::fromStdString(promptError));
    int requestId = 0;
    QString startError;
    if (!m_aiService->startPrompt(
            QString::fromStdString(ai::aiTaskName(task)), prompt, requestId,
            startError))
        return fail(startError);
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("request_id"), requestId);
    out.insert(QStringLiteral("task"),
               QString::fromStdString(ai::aiTaskName(task)));
    return out;
}

QVariantMap AppController::aiStartChat(const QString &messagesJson,
                                       const QString &contextText)
{
    QVariantMap out;
    auto fail = [&](const QString &message) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), message);
        return out;
    };
    if (!m_aiService)
        return fail(QStringLiteral("AI service unavailable"));
    if (!aiReady())
        return fail(QStringLiteral(
            "AI assistance is disabled or not configured. Enable it in Settings first."));
    if (contextText.size() > 32000)
        return fail(QStringLiteral("AI context_text is too long"));
    ai::AiPromptInput input;
    input.task = ai::AiTask::Chat;
    input.context_text = contextText.toStdString();
    QString messageError;
    if (!parseAiChatMessagesJson(messagesJson, input.history, messageError))
        return fail(messageError);
    ai::AiPrompt prompt;
    std::string promptError;
    if (!ai::buildAiPrompt(input, m_aiService->config(), prompt,
                           promptError))
        return fail(QString::fromStdString(promptError));
    int requestId = 0;
    QString startError;
    if (!m_aiService->startPrompt(QStringLiteral("chat"), prompt, requestId,
                                  startError))
        return fail(startError);
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("request_id"), requestId);
    out.insert(QStringLiteral("task"), QStringLiteral("chat"));
    return out;
}

QVariantMap AppController::aiStartCommentChat(
    const QString &postId, const QString &messagesJson,
    bool includeCommentAttachments)
{
    QVariantMap out;
    auto fail = [&](const QString &message) {
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), message);
        return out;
    };
    if (!m_aiService)
        return fail(QStringLiteral("AI service unavailable"));
    if (!aiReady())
        return fail(QStringLiteral(
            "AI assistance is disabled or not configured. Enable it in Settings first."));
    ai::AiPromptInput input;
    input.task = ai::AiTask::CommentChat;
    QString postText;
    QStringList comments;
    QString contextError;
    if (!loadAiPostContext(postId, postText, comments,
                           includeCommentAttachments, contextError))
        return fail(contextError);
    input.post_text = postText.toStdString();
    for (const QString &comment : comments)
        input.comments.push_back(comment.toStdString());
    QString messageError;
    if (!parseAiChatMessagesJson(messagesJson, input.history, messageError))
        return fail(messageError);
    ai::AiPrompt prompt;
    std::string promptError;
    if (!ai::buildAiPrompt(input, m_aiService->config(), prompt, promptError))
        return fail(QString::fromStdString(promptError));
    int requestId = 0;
    QString startError;
    const QString taskName =
        QString::fromStdString(ai::aiTaskName(input.task));
    if (!m_aiService->startPrompt(taskName, prompt, requestId, startError))
        return fail(startError);
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("request_id"), requestId);
    out.insert(QStringLiteral("task"), taskName);
    return out;
}

bool AppController::aiCancel(int requestId)
{
    return m_aiService && m_aiService->cancelRequest(requestId);
}

QString AppController::aiConversationExcerpt(const QString &pkHex,
                                             int maxMessages) const
{
    const QString key = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(key, 32, nullptr))
        return QString();
    const int limit = qBound(1, maxMessages, 80);
    QVector<const StoredMessage *> selected;
    for (int i = m_messages.size() - 1; i >= 0 && selected.size() < limit;
         --i) {
        const StoredMessage &sm = m_messages.at(i);
        if (sm.peerPkHex == key)
            selected.prepend(&sm);
    }
    if (selected.isEmpty())
        return QString();
    const QString peer = peerDisplayName(key);
    QStringList lines;
    int budget = m_aiService ? m_aiService->maxContextChars() : 12000;
    if (budget < 500)
        budget = 500;
    const QString header = QStringLiteral("Conversation with ") + peer +
                           QStringLiteral(":\n");
    int used = header.size();
    for (int i = selected.size() - 1; i >= 0; --i) {
        const StoredMessage *sm = selected.at(i);
        const ParsedMessage parsed = parseMessageRaw(sm->text);
        QString text = parsed.text.trimmed();
        if (text.isEmpty() && !parsed.media.isEmpty())
            text = QStringLiteral("[media]");
        if (text.isEmpty())
            continue;
        if (text.size() > 2000)
            text = text.left(2000) + QStringLiteral("…");
        const QString line =
            (sm->outgoing ? QStringLiteral("You: ")
                          : peer + QStringLiteral(": ")) + text;
        if (used + line.size() + 1 > budget)
            break;
        lines.prepend(line);
        used += line.size() + 1;
    }
    if (lines.isEmpty())
        return QString();
    return header + lines.join(QLatin1Char('\n'));
}

QVariantList AppController::aiConversationMessages(const QString &pkHex,
                                                   int maxMessages) const
{
    QVariantList out;
    const QString key = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(key, 32, nullptr))
        return out;
    const int limit = qBound(1, maxMessages, 200);
    QVector<const StoredMessage *> selected;
    for (int i = m_messages.size() - 1; i >= 0 && selected.size() < limit;
         --i) {
        const StoredMessage &sm = m_messages.at(i);
        if (sm.peerPkHex == key)
            selected.prepend(&sm);
    }
    if (selected.isEmpty())
        return out;
    const QString peer = peerDisplayName(key);
    int index = 0;
    for (const StoredMessage *sm : selected) {
        const ParsedMessage parsed = parseMessageRaw(sm->text);
        QString text = parsed.text.trimmed();
        if (text.isEmpty() && !parsed.media.isEmpty())
            text = QStringLiteral("[media]");
        if (text.isEmpty())
            text = QStringLiteral("(empty)");
        QVariantMap item;
        item.insert(QStringLiteral("index"), index++);
        item.insert(QStringLiteral("outgoing"), sm->outgoing);
        item.insert(QStringLiteral("sender"),
                    sm->outgoing ? QStringLiteral("You") : peer);
        item.insert(QStringLiteral("text"), text);
        item.insert(QStringLiteral("timestamp"), sm->timestamp);
        out.append(item);
    }
    return out;
}

QString AppController::aiSelectedMessagesExcerpt(
    const QString &pkHex, const QVariantList &indices) const
{
    const QString key = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(key, 32, nullptr) || indices.isEmpty())
        return QString();
    QSet<int> wanted;
    for (const QVariant &v : indices) {
        bool ok = false;
        const int idx = v.toInt(&ok);
        if (ok && idx >= 0)
            wanted.insert(idx);
    }
    if (wanted.isEmpty())
        return QString();
    QVector<const StoredMessage *> selected;
    for (int i = m_messages.size() - 1; i >= 0 && selected.size() < 80;
         --i) {
        const StoredMessage &sm = m_messages.at(i);
        if (sm.peerPkHex == key)
            selected.prepend(&sm);
    }
    if (selected.isEmpty())
        return QString();
    const QString peer = peerDisplayName(key);
    const QString header =
        QStringLiteral("Conversation with ") + peer +
        QStringLiteral(" (selected messages):\n");
    QStringList lines;
    int budget = m_aiService ? m_aiService->maxContextChars() : 12000;
    if (budget < 500)
        budget = 500;
    int used = header.size();
    for (int i = 0; i < selected.size(); ++i) {
        if (!wanted.contains(i))
            continue;
        const StoredMessage *sm = selected.at(i);
        const ParsedMessage parsed = parseMessageRaw(sm->text);
        QString text = parsed.text.trimmed();
        if (text.isEmpty() && !parsed.media.isEmpty())
            text = QStringLiteral("[media]");
        if (text.isEmpty())
            continue;
        if (text.size() > 2000)
            text = text.left(2000) + QStringLiteral("…");
        const QString line =
            (sm->timestamp.isEmpty() ? QString()
                                     : QStringLiteral("[") + sm->timestamp +
                                           QStringLiteral("] ")) +
            (sm->outgoing ? QStringLiteral("You: ") : peer + QStringLiteral(": ")) +
            text;
        if (used + line.size() + 1 > budget)
            break;
        lines.append(line);
        used += line.size() + 1;
    }
    if (lines.isEmpty())
        return QString();
    return header + lines.join(QLatin1Char('\n'));
}

QString AppController::aiContactContext(const QString &pkHex) const
{
    const QString key = lowerStr(pkHex.trimmed());
    if (!checkHexBytes(key, 32, nullptr))
        return QString();
    const QString name = peerDisplayName(key);
    const QString relation = peerRelationLabel(key);
    QString out = QStringLiteral("Contact: ") + name +
                  QStringLiteral("\nPublic key: ") + key;
    if (!relation.isEmpty())
        out += QStringLiteral("\nRelation: ") + relation;
    return out;
}

QVariantList AppController::aiInsertTargets() const
{
    QVariantList out;
    const QString self = lowerStr(m_identityPkHex);
    QSet<QString> added;
    auto add = [&](const QString &rawPk) {
        const QString pk = lowerStr(rawPk);
        if (pk.isEmpty() || pk == self || added.contains(pk) ||
            !checkHexBytes(pk, 32, nullptr) || isPeerBlocked(pk))
            return;
        added.insert(pk);
        QVariantMap entry;
        entry.insert(QStringLiteral("pk"), pk);
        entry.insert(QStringLiteral("name"), peerDisplayName(pk));
        out.append(entry);
    };
    for (const QString &pk : m_contactOrder)
        add(pk);
    for (auto it = m_contactNames.constBegin();
         it != m_contactNames.constEnd(); ++it)
        add(it.key());
    for (int i = m_messages.size() - 1; i >= 0; --i)
        add(m_messages.at(i).peerPkHex);
    return out;
}

QString AppController::aiChatHistoryJson() const
{
    return m_aiService ? m_aiService->chatHistoryJson()
                       : QStringLiteral("[]");
}

bool AppController::saveAiChatHistoryJson(const QString &jsonText)
{
    if (!m_aiService)
        return false;
    QString error;
    if (!m_aiService->saveChatHistoryJson(jsonText, error)) {
        if (!error.isEmpty())
            toast(error);
        return false;
    }
    return true;
}

void AppController::clearAiChatHistory()
{
    if (m_aiService)
        m_aiService->clearChatHistory();
}

QString AppController::aiThreadHistoryJson(const QString &postId) const
{
    return m_aiService ? m_aiService->threadHistoryJson(postId)
                       : QStringLiteral("[]");
}

bool AppController::saveAiThreadHistoryJson(const QString &postId,
                                            const QString &jsonText)
{
    if (!m_aiService)
        return false;
    QString error;
    if (!m_aiService->saveThreadHistoryJson(postId, jsonText, error)) {
        if (!error.isEmpty())
            toast(error);
        return false;
    }
    return true;
}

void AppController::clearAiThreadHistory(const QString &postId)
{
    if (m_aiService)
        m_aiService->clearThreadHistory(postId);
}
