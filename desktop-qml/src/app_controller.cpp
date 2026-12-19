#include "app_controller.h"
#include "peeria_util.h"
#include "catalog_client.h"
#include "catalog_protocol.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>
#include <sodium.h>

extern "C" {
#include "p2pp/bt_metadata.h"
#include "p2pp/identity.h"
}

namespace {

namespace cat = peeria::catalog;

struct ParsedMessage {
    QString text;
    QVariantList media;
};

QString lowerStr(const QString &s)
{
    return s.toLower();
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

QString readTextLimited(const QString &path, int maxBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray data = f.read(maxBytes);
    return QString::fromUtf8(data);
}

QByteArray readBytesLimited(const QString &path, int maxBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.read(maxBytes);
}

QString magnetFor(const QString &ihHex, const QString &name)
{
    QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + ihHex;
    if (!name.isEmpty())
        magnet += QStringLiteral("&dn=") + QString::fromLatin1(QUrl::toPercentEncoding(name));
    return magnet;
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

void appendPostSignField(QByteArray &out, const QByteArray &value)
{
    out += QByteArray::number(value.size());
    out += ':';
    out += value;
    out += '\n';
}

void appendPostSignField(QByteArray &out, const QString &value)
{
    appendPostSignField(out, value.toUtf8());
}

void appendPostSignMedia(QByteArray &out, const QJsonArray &arr)
{
    appendPostSignField(out, QByteArray::number(arr.size()));
    for (const QJsonValue &v : arr) {
        const QJsonObject mo = v.toObject();
        appendPostSignField(out, mo.value(QStringLiteral("infohash")).toString());
        appendPostSignField(out, mo.value(QStringLiteral("name")).toString());
        appendPostSignField(out, QString::number(
            static_cast<qulonglong>(mo.value(QStringLiteral("size")).toDouble(0))));
        appendPostSignField(out, mo.value(QStringLiteral("mime")).toString());
        appendPostSignField(out, mo.value(QStringLiteral("kind")).toString());
    }
}

/* Must stay byte-for-byte compatible with server/src/media.cpp
   postSigningBytes(). */
QByteArray buildPostSigningBytes(const QString &id, const QString &author,
                                 qint64 timestamp, const QString &text,
                                 const QJsonArray &media,
                                 const QString &repostOf,
                                 const QString &repostInfohash,
                                 const QJsonArray &embedded)
{
    QByteArray out("peeria-post-sign-v3\n");
    appendPostSignField(out, id);
    appendPostSignField(out, author.toLower());
    appendPostSignField(out, QString::number(timestamp));
    appendPostSignField(out, text);
    appendPostSignMedia(out, media);
    appendPostSignField(out, repostOf);
    appendPostSignField(out, repostInfohash);
    appendPostSignField(out, QByteArray::number(embedded.size()));
    for (const QJsonValue &v : embedded) {
        const QJsonObject eo = v.toObject();
        appendPostSignField(out, eo.value(QStringLiteral("id")).toString());
        appendPostSignField(out, eo.value(QStringLiteral("infohash")).toString());
        appendPostSignField(out, eo.value(QStringLiteral("author")).toString().toLower());
        appendPostSignField(out, eo.value(QStringLiteral("author_name")).toString());
        appendPostSignField(out, QString::number(
            static_cast<qint64>(eo.value(QStringLiteral("ts")).toDouble(0))));
        appendPostSignField(out, eo.value(QStringLiteral("text")).toString());
        appendPostSignMedia(out, eo.value(QStringLiteral("media")).toArray());
    }
    return out;
}

/* Must stay byte-for-byte compatible with server/src/media.cpp
   postSigningBytesV4(). */
QByteArray buildPostSigningBytesV4(const QString &certHash, const QString &rootPk,
                                   const QString &devicePk, const QString &id,
                                   const QString &author, qint64 timestamp,
                                   const QString &text, const QJsonArray &media,
                                   const QString &repostOf,
                                   const QString &repostInfohash,
                                   const QJsonArray &embedded)
{
    QByteArray out("peeria-post-sign-v4\n");
    appendPostSignField(out, certHash);
    appendPostSignField(out, rootPk.toLower());
    appendPostSignField(out, devicePk.toLower());
    appendPostSignField(out, id);
    appendPostSignField(out, author.toLower());
    appendPostSignField(out, QString::number(timestamp));
    appendPostSignField(out, text);
    appendPostSignMedia(out, media);
    appendPostSignField(out, repostOf);
    appendPostSignField(out, repostInfohash);
    appendPostSignField(out, QByteArray::number(embedded.size()));
    for (const QJsonValue &v : embedded) {
        const QJsonObject eo = v.toObject();
        appendPostSignField(out, eo.value(QStringLiteral("id")).toString());
        appendPostSignField(out, eo.value(QStringLiteral("infohash")).toString());
        appendPostSignField(out, eo.value(QStringLiteral("author")).toString().toLower());
        appendPostSignField(out, eo.value(QStringLiteral("author_name")).toString());
        appendPostSignField(out, QString::number(
            static_cast<qint64>(eo.value(QStringLiteral("ts")).toDouble(0))));
        appendPostSignField(out, eo.value(QStringLiteral("text")).toString());
        appendPostSignMedia(out, eo.value(QStringLiteral("media")).toArray());
    }
    return out;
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

bool verifyPostDescriptorJson(const QJsonObject &obj)
{
    if (sodium_init() < 0)
        return false;
    const QString sigHex = lowerStr(obj.value(QStringLiteral("sig")).toString());
    const int version = obj.value(QStringLiteral("v")).toInt(2);
    const bool v4 = version >= 4 ||
                    obj.contains(QStringLiteral("device_cert")) ||
                    obj.contains(QStringLiteral("device_pk"));
    const QString author = lowerStr(obj.value(QStringLiteral("author")).toString());
    const QString id = obj.value(QStringLiteral("id")).toString();
    if (sigHex.isEmpty())
        return !v4; /* legacy unsigned descriptors remain readable */
    QByteArray sig;
    if (!checkHexBytes(sigHex, 64, &sig) || author.size() != 64)
        return false;
    const QJsonArray media = obj.value(QStringLiteral("media")).toArray();
    const QJsonArray embedded = obj.value(QStringLiteral("embedded_posts")).toArray();
    const QString repostOf = obj.value(QStringLiteral("repost_of")).toString();
    const QString repostInfohash = lowerStr(obj.value(QStringLiteral("repost_infohash")).toString());
    const qint64 timestamp = static_cast<qint64>(obj.value(QStringLiteral("ts")).toDouble(0));
    const QString text = obj.value(QStringLiteral("text")).toString();

    if (!v4) {
        QByteArray pk;
        if (!checkHexBytes(author, 32, &pk))
            return false;
        const QByteArray bytes = buildPostSigningBytes(
            id, author, timestamp, text, media, repostOf, repostInfohash, embedded);
        return crypto_sign_verify_detached(
                   reinterpret_cast<const unsigned char *>(sig.constData()),
                   reinterpret_cast<const unsigned char *>(bytes.constData()),
                   static_cast<unsigned long long>(bytes.size()),
                   reinterpret_cast<const unsigned char *>(pk.constData())) == 0;
    }

    const QString rootHex = lowerStr(obj.value(QStringLiteral("root_pk")).toString(
        obj.value(QStringLiteral("author")).toString()));
    const QString deviceHex = lowerStr(obj.value(QStringLiteral("device_pk")).toString());
    const QString certToken = obj.value(QStringLiteral("device_cert")).toString();
    if (certToken.isEmpty() || rootHex.size() != 64 || deviceHex.size() != 64)
        return false;
    QByteArray authorPk, rootPk, devicePk;
    if (!checkHexBytes(author, 32, &authorPk) ||
        !checkHexBytes(rootHex, 32, &rootPk) ||
        !checkHexBytes(deviceHex, 32, &devicePk))
        return false;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(certToken.toUtf8().constData(), &cert) != 0 ||
        !p2pp_device_cert_verify(&cert, now, P2PP_CLOCK_SKEW_SECONDS, nullptr))
        return false;
    if (memcmp(cert.root_pk, rootPk.constData(), 32) != 0 ||
        memcmp(cert.device_pk, devicePk.constData(), 32) != 0 ||
        !p2pp_device_cert_has_capability(&cert, "post"))
        return false;
    QVector<QByteArray> chainBytes;
    const QJsonArray chainArr = obj.value(QStringLiteral("root_chain")).toArray();
    for (const QJsonValue &tv : chainArr)
        if (tv.isString() && !tv.toString().isEmpty())
            chainBytes.append(tv.toString().toUtf8());
    if (chainBytes.isEmpty()) {
        if (memcmp(cert.root_pk, authorPk.constData(), 32) != 0)
            return false;
    } else {
        std::vector<const char *> ptrs;
        for (const QByteArray &tb : chainBytes)
            ptrs.push_back(tb.constData());
        p2pp_root_chain_t chain;
        const char *reason = nullptr;
        if (p2pp_root_chain_from_tokens(
                reinterpret_cast<const uint8_t *>(authorPk.constData()), 0,
                ptrs.data(), ptrs.size(), now, P2PP_CLOCK_SKEW_SECONDS,
                &chain, &reason) != 0)
            return false;
        uint8_t curPk[32];
        char curAlg[16];
        if (p2pp_root_chain_current(&chain, now, P2PP_CLOCK_SKEW_SECONDS,
                                    curPk, curAlg, nullptr, &reason) != 0)
            return false;
        if (memcmp(curPk, rootPk.constData(), 32) != 0 ||
            strcmp(curAlg, cert.root_alg) != 0)
            return false;
    }
    char certHash[65] = {0};
    if (p2pp_device_cert_token_hash_hex(certToken.toUtf8().constData(), certHash) != 0)
        return false;
    const QByteArray bytes = buildPostSigningBytesV4(
        QString::fromLatin1(certHash), rootHex, deviceHex, id, author,
        timestamp, text, media, repostOf, repostInfohash, embedded);
    return crypto_sign_verify_detached(
               reinterpret_cast<const unsigned char *>(sig.constData()),
               reinterpret_cast<const unsigned char *>(bytes.constData()),
               static_cast<unsigned long long>(bytes.size()),
               cert.device_pk) == 0;
}

QByteArray makeSignedEnvelopeJson(p2pp_daemon_t *d, const QString &kind,
                                  const QByteArray &payload)
{
    if (!d || !p2pp_daemon_should_sign_v4(d))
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

/* 0 = not an envelope, 1 = valid envelope, -1 = malformed/invalid envelope. */
int unwrapSignedEnvelope(const QString &raw, QString &kind, QString &author,
                         QString &payload)
{
    if (!raw.startsWith(QLatin1Char('{')) ||
        !raw.contains(QStringLiteral("\"peeria_envelope\"")))
        return 0;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return -1;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("peeria_envelope")).toInt(0) != 1)
        return 0;
    kind = obj.value(QStringLiteral("kind")).toString();
    author = lowerStr(obj.value(QStringLiteral("author")).toString());
    const QString rootHex = lowerStr(obj.value(QStringLiteral("root_pk")).toString());
    const QString certToken = obj.value(QStringLiteral("device_cert")).toString();
    const QString payloadB64 = obj.value(QStringLiteral("payload")).toString();
    const QString sigAlg = obj.value(QStringLiteral("sig_alg")).toString();
    const QString sigHex = lowerStr(obj.value(QStringLiteral("sig")).toString());
    if (kind.isEmpty() || author.size() != 64 || certToken.isEmpty() ||
        payloadB64.isEmpty() || sigAlg.isEmpty() || sigHex.isEmpty())
        return -1;
    uint8_t *decoded = nullptr;
    size_t decodedLen = 0;
    if (p2pp_base64url_decode(payloadB64.toLatin1().constData(),
                              &decoded, &decodedLen) != 0)
        return -1;
    QVector<QByteArray> chainBytes;
    const QJsonArray chainArr = obj.value(QStringLiteral("root_chain")).toArray();
    for (const QJsonValue &tv : chainArr)
        if (tv.isString() && !tv.toString().isEmpty())
            chainBytes.append(tv.toString().toUtf8());
    std::vector<const char *> chainPtrs;
    for (const QByteArray &tb : chainBytes)
        chainPtrs.push_back(tb.constData());
    const char *cap = "message";
    if (kind == QLatin1String("event"))
        cap = "react";
    else if (kind == QLatin1String("profile"))
        cap = "profile";
    else if (kind == QLatin1String("directory") || kind == QLatin1String("sync"))
        cap = "sync";
    else if (kind == QLatin1String("witness"))
        cap = "control";
    else if (kind == QLatin1String("endorsement") ||
             kind == QLatin1String("withdrawal"))
        cap = "endorse";
    const char *reason = nullptr;
    const bool ok = p2pp_envelope_verify_chain(
        kind.toUtf8().constData(), author.toLatin1().constData(),
        rootHex.toLatin1().constData(), certToken.toUtf8().constData(),
        chainPtrs.empty() ? nullptr : chainPtrs.data(), chainPtrs.size(),
        decoded, decodedLen, sigAlg.toUtf8().constData(),
        sigHex.toLatin1().constData(), cap,
        static_cast<uint64_t>(std::time(nullptr)), P2PP_CLOCK_SKEW_SECONDS,
        &reason);
    if (!ok) {
        free(decoded);
        return -1;
    }
    payload = QString::fromUtf8(reinterpret_cast<const char *>(decoded),
                                static_cast<int>(decodedLen));
    free(decoded);
    return 1;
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

AppController::AppController(QObject *parent)
    : QObject(parent),
      m_torrents(new TorrentModel(this)),
      m_contacts(new ContactModel(this)),
      m_feed(new FeedModel(this)),
      m_conversation(new ConversationModel(this))
{
    p2pp_config_t *def = p2pp_config_default();
    p2pp_config_t cfg = *def;
    std::free(def);

    const QString home = QDir::homePath();
    m_dataDir = home + QStringLiteral("/.peeria");
    const QByteArray dataDir = m_dataDir.toUtf8();
    const QByteArray dbPath = (m_dataDir + QStringLiteral("/state.db")).toUtf8();
    const QByteArray logPath = (m_dataDir + QStringLiteral("/peeria.log")).toUtf8();
    std::snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dataDir.constData());
    std::snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", dbPath.constData());
    std::snprintf(cfg.log_file, sizeof(cfg.log_file), "%s", logPath.constData());

    m_core = new CoreThread(&cfg, this);

    connect(m_core, &CoreThread::daemonReady, this, &AppController::onDaemonReady);
    connect(m_core, &CoreThread::contactsLoaded, this, &AppController::onContactsLoaded);
    connect(m_core, &CoreThread::downloadStarted, this,
            [this](const QString &ih, const QString &name, quint64 total) {
                m_torrents->addTorrent(ih, name, total);
                m_torrents->setPinned(ih, m_pins.contains(ih.trimmed().toLower()));
                refreshFeed();
            });
    connect(m_core, &CoreThread::downloadProgress, this,
            [this](const QString &ih, size_t downloaded, size_t total) {
                m_torrents->updateProgress(ih, downloaded, total);
            });
    connect(m_core, &CoreThread::downloadComplete, this,
            [this](const QString &ih) {
                m_torrents->markComplete(ih);
                refreshFeed();
            });
    connect(m_core, &CoreThread::seedingStatsUpdated, this,
            [this](const QString &ih, const QString &name, uint64_t totalSize,
                   uint32_t, uint64_t bytesServed, int connectedPeers, int) {
                m_torrents->updateSeeding(ih, name, totalSize, bytesServed, connectedPeers);
                m_torrents->setPinned(ih, m_pins.contains(ih.trimmed().toLower()));
            });
    connect(m_core, &CoreThread::torrentRemoved, this,
            [this](const QString &ih) {
                m_torrents->removeTorrent(ih);
                refreshFeed();
            });
    connect(m_core, &CoreThread::torrentAnnounced, this, &AppController::onTorrentAnnounced);
    connect(m_core, &CoreThread::messageReceived, this, &AppController::onMessageReceived);
    connect(m_core, &CoreThread::peerConnected, this, &AppController::onPeerConnected);
    connect(m_core, &CoreThread::peerDisconnected, this, &AppController::onPeerDisconnected);
    connect(m_core, &CoreThread::dhtStatsUpdated, this, &AppController::onDhtStatsUpdated);
    connect(m_core, &CoreThread::errorOccurred, this, &AppController::onErrorOccurred);
    connect(m_core, &CoreThread::catalogChanged, this, &AppController::refreshFeed,
            Qt::QueuedConnection);

    m_feedTimer = new QTimer(this);
    m_feedTimer->setInterval(2000);
    connect(m_feedTimer, &QTimer::timeout, this, &AppController::refreshFeed);

    m_catalogTimer = new QTimer(this);
    m_catalogTimer->setInterval(1000);
    connect(m_catalogTimer, &QTimer::timeout, this, &AppController::catalogTick);

    loadPostStats();
    loadEndorsements();
    loadPins();
    m_core->start();
}

AppController::~AppController()
{
    if (m_feedTimer)
        m_feedTimer->stop();
    if (m_catalogTimer)
        m_catalogTimer->stop();
    if (m_core)
        m_core->stopAndWait();
}

QString AppController::cleanDisplayName(const QString &pkHex, const QString &name)
{
    const QString trimmed = name.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    return pkHex.left(8);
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
    emit identityPkHexChanged();
    emit profileNameChanged();
    emit daemonReadyChanged();
    refreshEndorsementSummary();

    m_core->postAction([this](p2pp_daemon_t *d) {
        int en = 0, rec = 0;
        char folder[1024] = {0};
        if (p2pp_daemon_get_auto_share(d, &en, folder, sizeof(folder), &rec) == 0) {
            const QString f = QString::fromUtf8(folder);
            QMetaObject::invokeMethod(this, [this, en, f, rec]() {
                m_autoShareEnabled = en != 0;
                m_autoShareFolder = f;
                m_autoShareRecursive = rec != 0;
                emit autoShareChanged();
            }, Qt::QueuedConnection);
        }
    });

    if (m_feedTimer)
        m_feedTimer->start();
    if (m_catalogTimer)
        m_catalogTimer->start();
    refreshFeed();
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
}

void AppController::onContactsLoaded(const QVector<ContactEntry> &list)
{
    m_contactNames.clear();
    for (const ContactEntry &c : list)
        m_contactNames.insert(QString::fromLatin1(c.pk.toHex()), c.name);

    m_contacts->setContacts(list);
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it)
        m_contacts->setUnread(it.key(), it.value());
    refreshEndorsementSummary();

    if (!m_currentPeerPk.isEmpty()) {
        const QString newName = cleanDisplayName(m_currentPeerPk, m_contactNames.value(m_currentPeerPk));
        if (newName != m_currentPeerName) {
            m_currentPeerName = newName;
            emit currentPeerChanged();
        }
    }
    refreshFeed();
}

void AppController::onTorrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                                       const QString &name, quint64 size)
{
    Q_UNUSED(infohash);
    Q_UNUSED(name);
    Q_UNUSED(size);
    Q_UNUSED(senderPk);
    refreshFeed();
}

void AppController::requestMediaFetch(const QString &senderPkHex, const QString &infohash,
                                      const QString &name)
{
    const QString ih = lowerStr(infohash.trimmed());
    if (ih.size() != 40 || senderPkHex.size() != 64 || senderPkHex == m_identityPkHex)
        return;
    if (!m_daemonReady || !m_core)
        return;
    const QString sender = lowerStr(senderPkHex);
    m_core->postAction([this, sender, ih, name](p2pp_daemon_t *d) {
        if (m_requestedMedia.contains(ih))
            return;
        p2pp_torrent_info_t tors[128];
        int n = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &n) == 0) {
            for (int i = 0; i < n; ++i) {
                const QByteArray raw(reinterpret_cast<const char *>(tors[i].infohash), 20);
                if (QString::fromLatin1(raw.toHex()) == ih)
                    return;
            }
        }
        const QByteArray pk = QByteArray::fromHex(sender.toLatin1());
        if (pk.size() != 32)
            return;
        m_requestedMedia.insert(ih);
        const QString magnet = magnetFor(ih, name);
        p2pp_download_from(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                           magnet.toUtf8().constData(), nullptr, nullptr);
    });
}

void AppController::onMessageReceived(const QByteArray &senderPk, const QString &msg)
{
    Q_UNUSED(senderPk);
    if (msg.startsWith(QStringLiteral("peeria-endorsement-v1."))) {
        applyEndorsementToken(msg, QString());
        return;
    }
    if (msg.startsWith(QStringLiteral("peeria-endorsement-withdrawal-v1."))) {
        applyEndorsementToken(QString(), msg);
        return;
    }
    const QString transportPeer = QString::fromLatin1(senderPk.toHex());
    QString peer = transportPeer;
    QString body = msg;
    QString kind, author, payload;
    const int env = unwrapSignedEnvelope(msg, kind, author, payload);
    if (env < 0)
        return;
    if (env == 1) {
        if (author.size() != 64)
            return;
        if (!transportPeer.isEmpty() && author != transportPeer)
            return;
        peer = author;
        if (kind == QLatin1String("event")) {
            handlePostProtocolEvent(peer, payload);
            return;
        }
        if (kind == QLatin1String("endorsement")) {
            applyEndorsementToken(payload, QString());
            return;
        }
        if (kind == QLatin1String("withdrawal")) {
            applyEndorsementToken(QString(), payload);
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
    if (handlePostProtocolEvent(peer, body))
        return;
    StoredMessage sm;
    sm.peerPkHex = peer;
    sm.text = body;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.outgoing = false;
    m_messages.append(sm);

    const ParsedMessage parsed = parseMessageRaw(body);
    const QString preview = parsed.text.isEmpty() ? QStringLiteral("[media]") : parsed.text;
    m_contacts->setLastMessage(peer, preview);
    const QString notifyName = cleanDisplayName(peer, m_contactNames.value(peer));
    emit notificationRequested(notifyName, preview.left(180));
    for (const QVariant &v : parsed.media) {
        const QVariantMap m = v.toMap();
        if (!m.value(QStringLiteral("collection")).toString().isEmpty())
            continue;
        requestMediaFetch(peer, m.value(QStringLiteral("infohash")).toString(),
                          m.value(QStringLiteral("name")).toString());
    }

    if (m_currentPeerPk == peer) {
        rebuildConversation();
    } else if (m_contactNames.contains(peer)) {
        const int unread = m_unread.value(peer, 0) + 1;
        m_unread.insert(peer, unread);
        m_contacts->setUnread(peer, unread);
        updateUnreadTotal();
    }
    refreshFeed();
}

void AppController::onPeerConnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    ++m_peerCount;
    emit networkStatsChanged();
}

void AppController::onPeerDisconnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    if (m_peerCount > 0)
        --m_peerCount;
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

void AppController::rebuildConversation()
{
    QHash<QString, QVariantMap> mediaInfo = m_torrentMedia;
    for (auto it = m_messageMediaInfo.constBegin();
         it != m_messageMediaInfo.constEnd(); ++it)
        mediaInfo.insert(it.key(), it.value());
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
        m.media = enrichMediaList(parsed.media, mediaInfo);
        list.append(m);
    }
    if (m_conversation->setMessages(list))
        emit conversationReset();
}

void AppController::refreshFeed()
{
    if (!m_daemonReady || !m_core || m_feedPending)
        return;
    if (!m_core->isCatalogReady())
        return;
    m_feedPending = true;
    const QString selfPk = m_identityPkHex;
    const QHash<QString, QString> contactNames = m_contactNames;
    const QString ownProfile = m_profileName;
    QVector<QVariantMap> chatRefs;
    QSet<QString> chatKeys;
    for (const StoredMessage &sm : m_messages) {
        const ParsedMessage pm = parseMessageRaw(sm.text);
        for (const QVariant &v : pm.media) {
            const QVariantMap m = v.toMap();
            const QString collection =
                lowerStr(m.value(QStringLiteral("collection")).toString());
            const QString path = m.value(QStringLiteral("path")).toString();
            if (!cat::isHex(collection.toStdString(), 64) || path.isEmpty())
                continue;
            const QString key = collection + QStringLiteral(":") + path;
            if (chatKeys.contains(key))
                continue;
            chatKeys.insert(key);
            chatRefs.append(m);
        }
    }

    m_core->postCatalogAction([this, selfPk, contactNames, ownProfile, chatRefs](
                                  p2pp_daemon_t *, cat::CatalogClient &catalog) {
        std::vector<cat::FeedEntry> entries;
        cat::FeedCursor next;
        std::vector<cat::FeedHead> heads;
        std::string error;
        if (!catalog.feedPage(200, cat::FeedCursor(), {}, entries, next, heads,
                              error)) {
            QMetaObject::invokeMethod(this, [this]() {
                m_feedPending = false;
            }, Qt::QueuedConnection);
            return;
        }
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));

        QHash<QString, QString> profileNames;
        QHash<QString, QHash<QString, int>> reactionCounts;
        QHash<QString, QString> myReaction;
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

        auto resolveMedia = [&](const QString &collection, const QString &path,
                                const QString &name, uint64_t size,
                                const QString &mime, const QString &kind,
                                bool addRef, bool addGallery) -> QVariantMap {
            const QString key = collection + QStringLiteral(":") + path;
            QVariantMap out;
            auto cached = mediaCache.constFind(key);
            if (cached != mediaCache.constEnd()) {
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
                    if (st.blocks_present < st.block_count) {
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
            const QVariantMap info = resolveMedia(
                collection, path, m.value(QStringLiteral("name")).toString(),
                m.value(QStringLiteral("size")).toULongLong(),
                m.value(QStringLiteral("mime")).toString(),
                m.value(QStringLiteral("kind")).toString(), false, false);
            chatMediaInfo.insert(collection + QStringLiteral(":") + path, info);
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
                    QString::fromStdString(m.kind), true, true));
            }
            QVariantMap st;
            st.insert(QStringLiteral("seen"), 0);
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
            st.insert(QStringLiteral("resharedByMe"), myReshares.contains(post.id));
            post.stats = st;
            built.append({post.id, post});

            QVariantMap pm;
            pm.insert(QStringLiteral("id"), post.id);
            pm.insert(QStringLiteral("infohash"), QString());
            pm.insert(QStringLiteral("authorPk"), post.authorPk);
            pm.insert(QStringLiteral("authorName"), post.authorName);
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

        QMetaObject::invokeMethod(this,
            [this, posts, refs, sharedMedia, chatMediaInfo, selfProfileEntryId,
             catalogCollections]() mutable {
                m_feedPending = false;
                m_catalogMediaRefs = refs;
                m_sharedMedia = sharedMedia;
                emit sharedMediaChanged();
                m_messageMediaInfo = chatMediaInfo;
                const bool published = !selfProfileEntryId.isEmpty();
                if (m_profileEntryId != selfProfileEntryId ||
                    m_profilePublished != published) {
                    m_profileEntryId = selfProfileEntryId;
                    m_profilePublished = published;
                    emit profilePublishedChanged();
                }
                for (const QVariant &v : catalogCollections) {
                    const QVariantMap cm = v.toMap();
                    const QString id = cm.value(QStringLiteral("id")).toString();
                    if (cm.value(QStringLiteral("pinned")).toBool())
                        m_pins.insert(id);
                    else
                        m_pins.remove(id);
                }
                m_torrents->replaceCatalogCollections(catalogCollections);
                m_feed->setPosts(posts);
                rebuildConversation();
            }, Qt::QueuedConnection);
    });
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

void AppController::createPostAdvanced(const QString &text, const QString &path,
                                       const QString &name,
                                       const QStringList &attachMediaInfohashes,
                                       const QStringList &attachPostIds,
                                       const QString &repostOfId)
{
    QString body = text.trimmed();
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    QString mediaName = sanitizeMediaName(name.trimmed());
    if (!cleanPath.isEmpty() &&
        (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(QFileInfo(cleanPath).fileName());
    if (body.isEmpty() && cleanPath.isEmpty() && attachMediaInfohashes.isEmpty() &&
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

    m_core->postCatalogAction(
        [this, body, cleanPath, mediaName, attached, embeddedIds, repostOfId](
            p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::vector<cat::FeedMediaRef> refs;
            std::string err;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            if (!cleanPath.isEmpty()) {
                const QFileInfo fi(cleanPath);
                if (!fi.isFile()) {
                    QMetaObject::invokeMethod(this, [this]() {
                        toast(QStringLiteral("The selected media file does not exist"));
                    }, Qt::QueuedConnection);
                    return;
                }
                const QString safe = sanitizeMediaName(mediaName);
                cat::ContentFileSource src;
                src.path = std::string("media/") + safe.toStdString();
                src.source_path = cleanPath.toStdString();
                src.mime = mimeForName(safe).toStdString();
                src.kind = kindForName(safe).toStdString();
                cat::CollectionManifest manifest;
                if (!catalog.publishLocalCollection(
                        mediaName.toStdString(), {src}, now, manifest, err)) {
                    const QString message = QString::fromStdString(err);
                    QMetaObject::invokeMethod(this, [this, message]() {
                        toast(QStringLiteral("Failed to share media: %1").arg(message));
                    }, Qt::QueuedConnection);
                    return;
                }
                if (!manifest.files.empty()) {
                    const cat::CollectionFile &f = manifest.files.front();
                    cat::FeedMediaRef ref;
                    ref.collection = manifest.id;
                    ref.path = f.path;
                    ref.name = f.name.empty() ? safe.toStdString() : f.name;
                    ref.size = f.size;
                    ref.mime = f.mime.empty() ? src.mime : f.mime;
                    ref.kind = f.kind.empty() ? src.kind : f.kind;
                    refs.push_back(std::move(ref));
                }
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
            if (!embeddedIds.isEmpty()) {
                QJsonObject o;
                o.insert(QStringLiteral("embedded_ids"), embeddedIds);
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

void AppController::loadPostStats()
{
    QFile f(m_dataDir + QStringLiteral("/post_stats.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return;
    const QJsonObject posts = doc.object().value(QStringLiteral("posts")).toObject();
    for (auto it = posts.constBegin(); it != posts.constEnd(); ++it) {
        if (!it.value().isObject())
            continue;
        const QJsonObject o = it.value().toObject();
        PostStatsRecord rec;
        rec.authorPk = o.value(QStringLiteral("author")).toString();
        rec.infohash = o.value(QStringLiteral("infohash")).toString();
        for (const QJsonValue &v : o.value(QStringLiteral("seen")).toArray())
            if (v.isString()) rec.seen.insert(v.toString());
        const QJsonObject r = o.value(QStringLiteral("reactions")).toObject();
        for (auto rit = r.constBegin(); rit != r.constEnd(); ++rit)
            rec.reactions.insert(rit.key(), rit.value().toString());
        for (const QJsonValue &v : o.value(QStringLiteral("reshares")).toArray())
            if (v.isString()) rec.reshares.insert(v.toString());
        rec.hasRemote = o.value(QStringLiteral("has_remote")).toBool(false);
        const QJsonObject rem = o.value(QStringLiteral("remote")).toObject();
        rec.remoteSeen = rem.value(QStringLiteral("seen")).toInt(0);
        rec.remoteReacted = rem.value(QStringLiteral("reacted")).toInt(0);
        rec.remoteReshares = rem.value(QStringLiteral("reshares")).toInt(0);
        const QJsonObject rr = rem.value(QStringLiteral("reactions")).toObject();
        for (auto rit = rr.constBegin(); rit != rr.constEnd(); ++rit)
            rec.remoteReactions.insert(rit.key(), rit.value().toInt(0));
        rec.myReaction = o.value(QStringLiteral("my_reaction")).toString();
        rec.seenSent = o.value(QStringLiteral("seen_sent")).toBool(false);
        rec.resharedByMe = o.value(QStringLiteral("reshared_by_me")).toBool(false);
        m_postStats.insert(it.key(), rec);
    }
}

void AppController::savePostStats() const
{
    QJsonObject posts;
    for (auto it = m_postStats.constBegin(); it != m_postStats.constEnd(); ++it) {
        const PostStatsRecord &rec = it.value();
        QJsonObject o;
        o.insert(QStringLiteral("author"), rec.authorPk);
        o.insert(QStringLiteral("infohash"), rec.infohash);
        QJsonArray seen, reshares;
        for (const QString &pk : rec.seen)
            seen.append(pk);
        for (const QString &pk : rec.reshares)
            reshares.append(pk);
        o.insert(QStringLiteral("seen"), seen);
        o.insert(QStringLiteral("reshares"), reshares);
        QJsonObject reactions;
        for (auto rit = rec.reactions.constBegin(); rit != rec.reactions.constEnd(); ++rit)
            reactions.insert(rit.key(), rit.value());
        o.insert(QStringLiteral("reactions"), reactions);
        o.insert(QStringLiteral("has_remote"), rec.hasRemote);
        QJsonObject remote;
        remote.insert(QStringLiteral("seen"), rec.remoteSeen);
        remote.insert(QStringLiteral("reacted"), rec.remoteReacted);
        remote.insert(QStringLiteral("reshares"), rec.remoteReshares);
        QJsonObject rr;
        for (auto rit = rec.remoteReactions.constBegin(); rit != rec.remoteReactions.constEnd(); ++rit)
            rr.insert(rit.key(), rit.value());
        remote.insert(QStringLiteral("reactions"), rr);
        o.insert(QStringLiteral("remote"), remote);
        o.insert(QStringLiteral("my_reaction"), rec.myReaction);
        o.insert(QStringLiteral("seen_sent"), rec.seenSent);
        o.insert(QStringLiteral("reshared_by_me"), rec.resharedByMe);
        posts.insert(it.key(), o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("posts"), posts);
    QFile f(m_dataDir + QStringLiteral("/post_stats.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

QVariantMap AppController::statsMapForPost(const FeedPost &post)
{
    const QString key = post.id.isEmpty() ? post.descriptorInfohash : post.id;
    int seen = 0, reacted = 0, reshares = 0;
    QVariantMap reactionCounts;
    QString myReaction;
    bool resharedByMe = false;
    const auto it = m_postStats.constFind(key);
    if (it != m_postStats.constEnd()) {
        const PostStatsRecord &rec = it.value();
        if (post.self) {
            seen = rec.seen.size();
            reacted = rec.reactions.size();
            reshares = rec.reshares.size();
            for (auto rit = rec.reactions.constBegin(); rit != rec.reactions.constEnd(); ++rit) {
                const QString emoji = rit.value();
                reactionCounts[emoji] = reactionCounts.value(emoji, 0).toInt() + 1;
            }
        } else if (rec.hasRemote) {
            seen = rec.remoteSeen;
            reacted = rec.remoteReacted;
            reshares = rec.remoteReshares;
            for (auto rit = rec.remoteReactions.constBegin(); rit != rec.remoteReactions.constEnd(); ++rit)
                reactionCounts.insert(rit.key(), rit.value());
        }
        myReaction = rec.myReaction;
        resharedByMe = rec.resharedByMe;
    }
    QVariantMap st;
    st.insert(QStringLiteral("seen"), seen);
    st.insert(QStringLiteral("reacted"), reacted);
    st.insert(QStringLiteral("reshares"), reshares);
    st.insert(QStringLiteral("reactions"), reactionCounts);
    st.insert(QStringLiteral("myReaction"), myReaction);
    st.insert(QStringLiteral("resharedByMe"), resharedByMe);
    return st;
}

void AppController::fillPostStats(FeedPost &post)
{
    const QString key = post.id.isEmpty() ? post.descriptorInfohash : post.id;
    if (key.isEmpty())
        return;
    PostStatsRecord &rec = m_postStats[key];
    if (!post.authorPk.isEmpty())
        rec.authorPk = post.authorPk;
    if (!post.descriptorInfohash.isEmpty())
        rec.infohash = post.descriptorInfohash;
    post.stats = statsMapForPost(post);
}

void AppController::sendSeenEventsForPosts(const QVector<FeedPost> &posts)
{
    bool changed = false;
    for (const FeedPost &post : posts) {
        const QString key = post.id.isEmpty() ? post.descriptorInfohash : post.id;
        if (key.isEmpty() || post.self || post.authorPk.size() != 64 ||
            post.authorPk == m_identityPkHex)
            continue;
        PostStatsRecord &rec = m_postStats[key];
        if (rec.authorPk.isEmpty())
            rec.authorPk = post.authorPk;
        if (rec.infohash.isEmpty())
            rec.infohash = post.descriptorInfohash;
        if (rec.seenSent)
            continue;
        rec.seenSent = true;
        changed = true;
        QJsonObject ev;
        ev.insert(QStringLiteral("peeria_event"), 1);
        ev.insert(QStringLiteral("event"), QStringLiteral("post_seen"));
        ev.insert(QStringLiteral("post_id"), key);
        ev.insert(QStringLiteral("post_infohash"), post.descriptorInfohash);
        ev.insert(QStringLiteral("author"), post.authorPk);
        sendProtocolEvent(post.authorPk, ev);
    }
    if (changed)
        savePostStats();
}

bool AppController::handlePostProtocolEvent(const QString &senderPkHex, const QString &raw)
{
    if (!raw.startsWith(QLatin1Char('{')))
        return false;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("peeria_event")).toInt(0) != 1)
        return false;
    const QString event = obj.value(QStringLiteral("event")).toString();
    const QString postId = obj.value(QStringLiteral("post_id")).toString();
    const QString author = obj.value(QStringLiteral("author")).toString();
    if (postId.isEmpty())
        return true;

    if (event == QLatin1String("post_seen") ||
        event == QLatin1String("post_reaction") ||
        event == QLatin1String("post_reshare")) {
        if (author != m_identityPkHex)
            return true;
        PostStatsRecord &rec = m_postStats[postId];
        rec.authorPk = author;
        if (rec.infohash.isEmpty())
            rec.infohash = obj.value(QStringLiteral("post_infohash")).toString();
        if (event == QLatin1String("post_seen")) {
            rec.seen.insert(senderPkHex);
        } else if (event == QLatin1String("post_reaction")) {
            const QString reaction = obj.value(QStringLiteral("reaction")).toString();
            if (obj.value(QStringLiteral("remove")).toBool(false) || reaction.isEmpty())
                rec.reactions.remove(senderPkHex);
            else
                rec.reactions.insert(senderPkHex, reaction);
        } else {
            rec.reshares.insert(senderPkHex);
        }
        savePostStats();
        broadcastPostStats(postId);
        refreshPostStatsInModel(postId);
        return true;
    }

    if (event == QLatin1String("post_stats")) {
        if (senderPkHex != author || author == m_identityPkHex)
            return true;
        auto existing = m_postStats.find(postId);
        if (existing != m_postStats.end() && !existing.value().authorPk.isEmpty() &&
            existing.value().authorPk != author)
            return true;
        PostStatsRecord &rec = m_postStats[postId];
        rec.authorPk = author;
        if (rec.infohash.isEmpty())
            rec.infohash = obj.value(QStringLiteral("post_infohash")).toString();
        rec.hasRemote = true;
        rec.remoteSeen = obj.value(QStringLiteral("seen")).toInt(0);
        rec.remoteReacted = obj.value(QStringLiteral("reacted")).toInt(0);
        rec.remoteReshares = obj.value(QStringLiteral("reshares")).toInt(0);
        rec.remoteReactions.clear();
        const QJsonObject rr = obj.value(QStringLiteral("reactions")).toObject();
        for (auto it = rr.constBegin(); it != rr.constEnd(); ++it)
            rec.remoteReactions.insert(it.key(), it.value().toInt(0));
        savePostStats();
        refreshPostStatsInModel(postId);
        return true;
    }
    return true;
}

void AppController::sendProtocolEvent(const QString &peerPkHex, const QJsonObject &event)
{
    if (peerPkHex.size() != 64 || !m_core)
        return;
    const QByteArray pk = QByteArray::fromHex(lowerStr(peerPkHex).toLatin1());
    if (pk.size() != 32)
        return;
    const QByteArray payload = payloadFromJson(event);
    m_core->postAction([pk, payload](p2pp_daemon_t *d) {
        if (payload.isEmpty())
            return;
        QByteArray wire = payload;
        if (p2pp_daemon_should_sign_v4(d)) {
            wire = makeSignedEnvelopeJson(d, QStringLiteral("event"), payload);
            if (wire.isEmpty())
                return;
        }
        p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                          wire.constData(), static_cast<size_t>(wire.size()));
    });
}

void AppController::broadcastPostStats(const QString &postId)
{
    const auto it = m_postStats.constFind(postId);
    if (it == m_postStats.constEnd() || !m_core)
        return;
    const PostStatsRecord &rec = it.value();
    QJsonObject ev;
    ev.insert(QStringLiteral("peeria_event"), 1);
    ev.insert(QStringLiteral("event"), QStringLiteral("post_stats"));
    ev.insert(QStringLiteral("post_id"), postId);
    ev.insert(QStringLiteral("post_infohash"), rec.infohash);
    ev.insert(QStringLiteral("author"), rec.authorPk);
    ev.insert(QStringLiteral("seen"), rec.seen.size());
    ev.insert(QStringLiteral("reacted"), rec.reactions.size());
    ev.insert(QStringLiteral("reshares"), rec.reshares.size());
    QJsonObject counts;
    for (auto rit = rec.reactions.constBegin(); rit != rec.reactions.constEnd(); ++rit)
        counts.insert(rit.value(), counts.value(rit.value()).toInt(0) + 1);
    ev.insert(QStringLiteral("reactions"), counts);
    const QByteArray payload = payloadFromJson(ev);
    const QString selfPk = m_identityPkHex;
    m_core->postAction([payload, selfPk](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        QByteArray wire = payload;
        if (p2pp_daemon_should_sign_v4(d)) {
            wire = makeSignedEnvelopeJson(d, QStringLiteral("event"), payload);
            if (wire.isEmpty())
                return;
        }
        for (int i = 0; i < count; ++i) {
            const QString pkHex = QString::fromLatin1(QByteArray(
                reinterpret_cast<const char *>(contacts[i].pk), 32).toHex());
            if (pkHex == selfPk)
                continue;
            p2pp_send_message(d, contacts[i].pk, wire.constData(),
                              static_cast<size_t>(wire.size()));
        }
    });
}

void AppController::refreshPostStatsInModel(const QString &postId)
{
    const QVector<FeedPost> &posts = m_feed->posts();
    for (const FeedPost &p : posts) {
        if (p.id == postId) {
            m_feed->updatePostStats(postId, statsMapForPost(p));
            return;
        }
    }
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
            QJsonObject o;
            o.insert(QStringLiteral("post_id"), postId);
            o.insert(QStringLiteral("reaction"), emoji);
            o.insert(QStringLiteral("remove"), remove);
            const std::string extra =
                QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
            cat::FeedEntry entry;
            std::string err;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            bool ok = catalog.publishEntry("reaction", "", {}, "", extra, entry, err);
            if (ok)
                ok = catalog.flushPending(now, err);
            const QString message = ok ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, ok, remove, message]() {
                if (ok) {
                    toast(remove ? QStringLiteral("Reaction removed")
                                 : QStringLiteral("Reaction queued"));
                    refreshFeed();
                } else {
                    toast(QStringLiteral("Reaction failed: %1").arg(message));
                }
            }, Qt::QueuedConnection);
        });
}

void AppController::addDownloadMagnet(const QString &magnet)
{
    QString text = magnet.trimmed();
    if (text.isEmpty())
        return;
    if (text.size() == 40) {
        const QByteArray raw = QByteArray::fromHex(text.toLatin1());
        if (raw.size() != 20) {
            toast(QStringLiteral("Invalid magnet link"));
            return;
        }
        text = QStringLiteral("magnet:?xt=urn:btih:") + raw.toHex();
    }

    const QByteArray utf8 = text.toUtf8();
    uint8_t ih[20] = {0};
    char nm[256] = {0};
    if (p2pp_parse_magnet(utf8.constData(), ih, nm, sizeof(nm)) != 0) {
        toast(QStringLiteral("Invalid magnet link"));
        return;
    }
    const QString ihHex = QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex());
    const QString display = nm[0] ? QString::fromUtf8(nm) : ihHex.left(16);
    m_torrents->addTorrent(ihHex, display, 0);
    m_core->postAction([text](p2pp_daemon_t *d) {
        p2pp_download(d, text.toUtf8().constData(), nullptr, nullptr);
    });
    toast(QStringLiteral("Downloading %1").arg(display));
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

void AppController::downloadMedia(const QString &infohash, const QString &name,
                                  const QString &senderPkHex)
{
    const QString ih = lowerStr(infohash.trimmed());
    const QByteArray raw = QByteArray::fromHex(ih.toLatin1());
    if (raw.size() != 20)
        return;
    const QString display = name.isEmpty() ? ih.left(16) : name;
    const QString magnet = magnetFor(ih, name);
    const QByteArray sender = QByteArray::fromHex(lowerStr(senderPkHex.trimmed()).toLatin1());
    if (sender.size() == 32 && senderPkHex.toLower() != m_identityPkHex) {
        m_core->postAction([magnet, sender](p2pp_daemon_t *d) {
            p2pp_download_from(d, reinterpret_cast<const uint8_t *>(sender.constData()),
                               magnet.toUtf8().constData(), nullptr, nullptr);
        });
    } else {
        m_core->postAction([magnet](p2pp_daemon_t *d) {
            p2pp_download(d, magnet.toUtf8().constData(), nullptr, nullptr);
        });
    }
    m_torrents->addTorrent(ih, display, 0);
    toast(QStringLiteral("Downloading %1").arg(display));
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

void AppController::removeTorrent(const QString &infohash)
{
    const QString ih = infohash.trimmed().toLower();
    if (ih.size() == 64 && cat::isHex(ih.toStdString(), 64)) {
        toast(QStringLiteral("Catalog collections stay cached; unpin to allow pruning"));
        return;
    }
    const QByteArray raw = QByteArray::fromHex(ih.toLatin1());
    if (raw.size() != 20)
        return;
    m_torrents->removeTorrent(ih);
    m_core->postAction([raw](p2pp_daemon_t *d) {
        p2pp_daemon_remove_torrent(d, reinterpret_cast<const uint8_t *>(raw.constData()), 0);
    });
    toast(QStringLiteral("Transfer removed"));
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
    m_core->refreshContacts();
    toast(QStringLiteral("Contact added"));
}

void AppController::editContact(const QString &pkHex, const QString &name, bool autoDownload)
{
    const QByteArray pk = QByteArray::fromHex(pkHex.trimmed().toLower().toLatin1());
    if (pk.size() != 32)
        return;
    const QString nm = name.trimmed();
    m_core->postAction([pk, nm, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                nm.toUtf8().constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()), autoDownload ? 1 : 0);
    });
    m_core->refreshContacts();
    toast(QStringLiteral("Contact updated"));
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
    m_core->refreshContacts();
    m_contactNames.remove(key);
    if (m_currentPeerPk == key)
        selectConversation(QString());
    toast(QStringLiteral("Contact removed"));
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
        p2pp_endorsement_t e;
        const char *reason = nullptr;
        if (!token.isEmpty()) {
            if (!p2pp_endorsement_verify(token.toUtf8().constData(), now,
                                         P2PP_CLOCK_SKEW_SECONDS, &e, &reason))
                continue;
            EndorsementRecord &rec = m_endorsements[QString::fromLatin1(e.id)];
            rec.token = token;
            if (!withdrawal.isEmpty()) {
                p2pp_endorsement_withdrawal_t w;
                if (p2pp_endorsement_withdrawal_verify(
                        withdrawal.toUtf8().constData(), now,
                        P2PP_CLOCK_SKEW_SECONDS, &w, &reason) &&
                    QString::fromLatin1(w.endorsement_id) ==
                        QString::fromLatin1(e.id) &&
                    std::memcmp(e.endorser_identity, w.endorser_identity, 32) == 0 &&
                    std::memcmp(e.subject_identity, w.subject_identity, 32) == 0)
                    rec.withdrawalToken = withdrawal;
            }
        }
    }
    refreshEndorsementSummary();
}

void AppController::saveEndorsements() const
{
    QJsonArray arr;
    for (auto it = m_endorsements.constBegin(); it != m_endorsements.constEnd(); ++it) {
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
        m_endorsements[id].token = token;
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
}

void AppController::refreshEndorsementSummary()
{
    const QString own = lowerStr(m_identityPkHex);
    QHash<QString, int> contactCounts;
    QHash<QString, bool> selfEndorsed;
    QHash<QString, QString> ownIds;
    int ownReceived = 0;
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
            ownIds[subject] = it.key();
        } else if (m_contactNames.contains(endorser)) {
            contactCounts[subject] = contactCounts.value(subject) + 1;
            if (subject == own)
                ownReceived++;
        }
    }
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd(); ++it) {
        const QString pk = lowerStr(it.key());
        m_contacts->setEndorsement(pk, contactCounts.value(pk, 0),
                                   selfEndorsed.value(pk, false),
                                   ownIds.value(pk, QString()));
    }
    if (m_ownEndorsementCount != ownReceived) {
        m_ownEndorsementCount = ownReceived;
    }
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
    const QByteArray targetBytes(rec.token.toUtf8());
    const QString subject = QString::fromLatin1(
        QByteArray(reinterpret_cast<const char *>(target.subject_identity), 32).toHex());
    m_core->postAction([this, id, targetBytes, subject](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        p2pp_endorsement_t e;
        if (!identity ||
            p2pp_endorsement_from_token(targetBytes.constData(), &e) != 0 ||
            std::memcmp(e.endorser_identity, identity, 32) != 0)
            return;
        DesktopSignerFields sf;
        QString err;
        if (!fillDesktopSigner(d, sf, err)) {
            QMetaObject::invokeMethod(this, [this, err]() {
                toast(QStringLiteral("Withdrawal failed: ") + err);
            }, Qt::QueuedConnection);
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
        std::snprintf(w.reason, sizeof(w.reason), "%s", "withdrawn");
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
        QMetaObject::invokeMethod(this, [this, token]() {
            applyEndorsementToken(QString(), token);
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
        m_currentPeerName = cleanDisplayName(key, m_contactNames.value(key));
        if (m_unread.value(key, 0) > 0) {
            m_unread.insert(key, 0);
            m_contacts->clearUnread(key);
            updateUnreadTotal();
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
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;

    StoredMessage sm;
    sm.peerPkHex = m_currentPeerPk;
    sm.text = body;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.status = QStringLiteral("sending");
    sm.outgoing = true;
    m_messages.append(sm);
    const QString peer = m_currentPeerPk;
    m_contacts->setLastMessage(peer, body);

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
    const QString body = text.trimmed();
    if (m_currentPeerPk.isEmpty())
        return;
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    if (body.isEmpty() && cleanPath.isEmpty())
        return;
    if (!m_daemonReady || !m_core || !m_core->isCatalogReady()) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QFileInfo fi(cleanPath);
    if (!cleanPath.isEmpty() && !fi.isFile()) {
        toast(QStringLiteral("The selected media file does not exist"));
        return;
    }
    QString mediaName = sanitizeMediaName(name.trimmed());
    if (!cleanPath.isEmpty() &&
        (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(fi.fileName());
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;
    const QString peer = m_currentPeerPk;

    m_core->postCatalogAction(
        [this, peer, pk, body, cleanPath, mediaName](
            p2pp_daemon_t *d, cat::CatalogClient &catalog) {
            QVariantList refs;
            std::string err;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            if (!cleanPath.isEmpty()) {
                const QFileInfo fi(cleanPath);
                if (!fi.isFile()) {
                    QMetaObject::invokeMethod(this, [this]() {
                        toast(QStringLiteral("The selected media file does not exist"));
                    }, Qt::QueuedConnection);
                    return;
                }
                const QString safe = sanitizeMediaName(mediaName);
                cat::ContentFileSource src;
                src.path = std::string("media/") + safe.toStdString();
                src.source_path = cleanPath.toStdString();
                src.mime = mimeForName(safe).toStdString();
                src.kind = kindForName(safe).toStdString();
                cat::CollectionManifest manifest;
                if (!catalog.publishLocalCollection(
                        mediaName.toStdString(), {src}, now, manifest, err)) {
                    const QString message = QString::fromStdString(err);
                    QMetaObject::invokeMethod(this, [this, message]() {
                        toast(QStringLiteral("Failed to share media for the message: %1")
                                  .arg(message));
                    }, Qt::QueuedConnection);
                    return;
                }
                if (!manifest.files.empty()) {
                    const cat::CollectionFile &f = manifest.files.front();
                    QVariantMap m;
                    const QString collection = QString::fromStdString(manifest.id);
                    const QString mpath = QString::fromStdString(f.path);
                    const QString mname = QString::fromStdString(
                        f.name.empty() ? safe.toStdString() : f.name);
                    m.insert(QStringLiteral("collection"), collection);
                    m.insert(QStringLiteral("path"), mpath);
                    m.insert(QStringLiteral("infohash"),
                             collection + QStringLiteral(":") + mpath);
                    m.insert(QStringLiteral("name"), mname);
                    m.insert(QStringLiteral("size"),
                             QVariant::fromValue<qulonglong>(f.size));
                    m.insert(QStringLiteral("mime"), QString::fromStdString(
                        f.mime.empty() ? src.mime : f.mime));
                    m.insert(QStringLiteral("kind"), QString::fromStdString(
                        f.kind.empty() ? src.kind : f.kind));
                    refs.append(m);
                }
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
                m_messages.append(sm);
                const ParsedMessage parsed = parseMessageRaw(rawPayload);
                m_contacts->setLastMessage(peer, parsed.text.isEmpty()
                                                     ? QStringLiteral("[media]")
                                                     : parsed.text);
                rebuildConversation();
                refreshFeed();
            }, Qt::QueuedConnection);
        });
}

void AppController::loadPins()
{
    QFile f(m_dataDir + QStringLiteral("/pins.json"));
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isArray())
        return;
    for (const QJsonValue &v : doc.array()) {
        if (!v.isString())
            continue;
        const QString ih = v.toString().trimmed().toLower();
        if (ih.size() == 40)
            m_pins.insert(ih);
    }
}

void AppController::savePins() const
{
    QJsonArray arr;
    for (const QString &ih : m_pins)
        arr.append(ih);
    QFile f(m_dataDir + QStringLiteral("/pins.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    f.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void AppController::setTorrentPinned(const QString &infohash, bool pinned)
{
    const QString ih = infohash.trimmed().toLower();
    if (ih.size() == 64 && cat::isHex(ih.toStdString(), 64)) {
        if (!m_daemonReady || !m_core || !m_core->isCatalogReady())
            return;
        m_core->postCatalogAction([this, ih, pinned](
                                      p2pp_daemon_t *, cat::CatalogClient &catalog) {
            std::string err;
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            const bool ok = catalog.store().setCollectionPinned(
                ih.toStdString(), pinned, now, err);
            const QString message = ok ? QString() : QString::fromStdString(err);
            QMetaObject::invokeMethod(this, [this, ih, pinned, ok, message]() {
                if (!ok) {
                    toast(QStringLiteral("Pin failed: %1").arg(message));
                    return;
                }
                if (pinned)
                    m_pins.insert(ih);
                else
                    m_pins.remove(ih);
                m_torrents->setPinned(ih, pinned);
                toast(pinned ? QStringLiteral("Collection pinned")
                             : QStringLiteral("Collection unpinned"));
                refreshFeed();
            }, Qt::QueuedConnection);
        });
        return;
    }
    if (ih.size() != 40)
        return;
    if (pinned) m_pins.insert(ih);
    else m_pins.remove(ih);
    savePins();
    m_torrents->setPinned(ih, pinned);
    toast(pinned ? QStringLiteral("Transfer pinned") : QStringLiteral("Transfer unpinned"));
}

bool AppController::isTorrentPinned(const QString &infohash) const
{
    return m_pins.contains(infohash.trimmed().toLower());
}

QVariantList AppController::search(const QString &query, int limit) const
{
    QVariantList out;
    const QString needle = query.trimmed().toLower();
    if (needle.isEmpty() || limit <= 0)
        return out;
    auto matches = [&](const QString &s) {
        return s.toLower().contains(needle);
    };
    auto add = [&](const QString &kind, const QString &title, const QString &subtitle,
                   const QString &id, const QString &pk, int page) {
        if (out.size() >= limit) return;
        QVariantMap m;
        m.insert(QStringLiteral("kind"), kind);
        m.insert(QStringLiteral("title"), title);
        m.insert(QStringLiteral("subtitle"), subtitle);
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("pk"), pk);
        m.insert(QStringLiteral("page"), page);
        out.append(m);
    };
    for (auto it = m_contactNames.constBegin(); it != m_contactNames.constEnd(); ++it) {
        const QString name = cleanDisplayName(it.key(), it.value());
        if (matches(name) || matches(it.key()))
            add(QStringLiteral("contact"), name, it.key(), it.key(), it.key(), 1);
    }
    for (const FeedPost &p : m_feed->posts()) {
        const QString body = p.text.isEmpty() ? p.title : p.text;
        if (matches(body) || matches(p.authorName) || matches(p.title)) {
            add(QStringLiteral("post"), body.left(90), p.authorName, p.id, p.authorPk, 0);
        }
    }
    for (int i = m_messages.size() - 1; i >= 0 && out.size() < limit; --i) {
        const StoredMessage &sm = m_messages[i];
        const ParsedMessage pm = parseMessageRaw(sm.text);
        if (!matches(pm.text))
            continue;
        const QString peerName = cleanDisplayName(sm.peerPkHex, m_contactNames.value(sm.peerPkHex));
        add(QStringLiteral("message"), pm.text.left(90),
            (sm.outgoing ? QStringLiteral("You → ") : QStringLiteral("From ")) + peerName,
            sm.timestamp, sm.peerPkHex, 1);
    }
    const QVariantList transfers = m_torrents->search(query, limit);
    for (const QVariant &v : transfers) {
        if (out.size() >= limit)
            break;
        out.append(v);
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
    emit autoShareChanged();

    const QByteArray f = m_autoShareFolder.toUtf8();
    m_core->postAction([enabled, f, recursive](p2pp_daemon_t *d) {
        p2pp_daemon_set_auto_share(d, enabled ? 1 : 0, f.constData(), recursive ? 1 : 0);
    });
    toast(QStringLiteral("Settings saved"));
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
