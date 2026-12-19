#include "app_controller.h"
#include "peeria_util.h"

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
        if (ih.size() != 40)
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("infohash"), ih);
        QString name = mo.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            name = ih.left(12);
        m.insert(QStringLiteral("name"), name);
        m.insert(QStringLiteral("mime"), mo.value(QStringLiteral("mime")).toString(mimeForName(name)));
        m.insert(QStringLiteral("kind"), mo.value(QStringLiteral("kind")).toString(kindForName(name)));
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
        mo.insert(QStringLiteral("infohash"), m.value(QStringLiteral("infohash")).toString());
        mo.insert(QStringLiteral("name"), m.value(QStringLiteral("name")).toString());
        mo.insert(QStringLiteral("size"), static_cast<double>(m.value(QStringLiteral("size")).toULongLong()));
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
        const QString ih = lowerStr(m.value(QStringLiteral("infohash")).toString());
        if (ih.size() != 40)
            continue;
        QString name = m.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            name = ih.left(12);
        m.insert(QStringLiteral("infohash"), ih);
        m.insert(QStringLiteral("name"), name);
        if (m.value(QStringLiteral("mime")).toString().isEmpty())
            m.insert(QStringLiteral("mime"), mimeForName(name));
        if (m.value(QStringLiteral("kind")).toString().isEmpty())
            m.insert(QStringLiteral("kind"), kindForName(name));

        bool available = false;
        double progress = 0.0;
        QString fileUrl, filePath, textPreview;
        quint64 size = m.value(QStringLiteral("size")).toULongLong();
        const auto it = info.constFind(ih);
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

    m_feedTimer = new QTimer(this);
    m_feedTimer->setInterval(2000);
    connect(m_feedTimer, &QTimer::timeout, this, &AppController::refreshFeed);

    loadPostStats();
    loadEndorsements();
    loadPins();
    m_core->start();
}

AppController::~AppController()
{
    if (m_feedTimer)
        m_feedTimer->stop();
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
        char magnet[512] = {0};
        if (p2pp_daemon_get_profile_magnet(d, magnet, sizeof(magnet)) == 0) {
            const QString m = QString::fromUtf8(magnet);
            if (!m.isEmpty()) {
                QMetaObject::invokeMethod(this, [this, m]() {
                    if (m_profileMagnet != m) {
                        m_profileMagnet = m;
                        emit profileMagnetChanged();
                    }
                }, Qt::QueuedConnection);
            }
        }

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
    refreshFeed();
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
        m.media = enrichMediaList(parsed.media, m_torrentMedia);
        list.append(m);
    }
    if (m_conversation->setMessages(list))
        emit conversationReset();
}

void AppController::refreshFeed()
{
    if (!m_daemonReady || m_feedPending || !m_core)
        return;
    m_feedPending = true;
    const QString selfPk = m_identityPkHex;
    const QString dataDir = m_dataDir;

    struct MsgRef {
        QString peer;
        QString infohash;
        QString name;
    };
    QVector<MsgRef> msgRefs;
    for (const StoredMessage &sm : m_messages) {
        const ParsedMessage pm = parseMessageRaw(sm.text);
        for (const QVariant &v : pm.media) {
            const QVariantMap m = v.toMap();
            const QString ih = m.value(QStringLiteral("infohash")).toString();
            if (ih.size() == 40)
                msgRefs.append({sm.peerPkHex, ih, m.value(QStringLiteral("name")).toString()});
        }
    }

    m_core->postAction([this, selfPk, dataDir, msgRefs](p2pp_daemon_t *d) {
        struct TT {
            QString ih;
            QString name;
            QString filepath;
            quint64 total = 0;
            quint64 downloaded = 0;
            quint64 addedAt = 0;
            bool seed = false;
            int availability = 0;
        };
        QVector<TT> tlist;
        QHash<QString, TT> tmap;
        QHash<QString, QVariantMap> mediaInfo;

        p2pp_torrent_info_t tors[128];
        int nt = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &nt) == 0) {
            for (int i = 0; i < nt; ++i) {
                TT t;
                t.ih = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(tors[i].infohash), 20).toHex());
                t.name = QString::fromUtf8(tors[i].name);
                t.filepath = QString::fromUtf8(tors[i].filepath);
                t.total = tors[i].total_size;
                t.downloaded = tors[i].downloaded;
                t.addedAt = tors[i].added_at;
                t.seed = tors[i].is_seed != 0;
                t.availability = tors[i].availability;
                tlist.append(t);
                tmap.insert(t.ih, t);

                QVariantMap mi;
                mi.insert(QStringLiteral("available"), t.seed);
                mi.insert(QStringLiteral("availability"), t.availability);
                mi.insert(QStringLiteral("progress"),
                          t.seed ? 1.0
                                 : (t.total > 0 ? double(t.downloaded) / double(t.total) : 0.0));
                mi.insert(QStringLiteral("downloaded"), QVariant::fromValue<qulonglong>(t.downloaded));
                mi.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(t.total));
                mi.insert(QStringLiteral("filePath"), t.filepath);
                mi.insert(QStringLiteral("fileUrl"),
                          t.filepath.isEmpty() ? QString()
                                               : QUrl::fromLocalFile(t.filepath).toString());
                mi.insert(QStringLiteral("kind"), kindForName(t.name));
                mi.insert(QStringLiteral("mime"), mimeForName(t.name));
                mi.insert(QStringLiteral("textPreview"),
                          (t.seed && kindForName(t.name) == QLatin1String("text") &&
                           !t.filepath.isEmpty())
                              ? readTextLimited(t.filepath, 8192)
                              : QString());
                mediaInfo.insert(t.ih, mi);
            }
        }

        QHash<QString, QString> contactNames;
        p2pp_contact_t contacts[128];
        int nc = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &nc) == 0) {
            for (int i = 0; i < nc; ++i) {
                const QString pk = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(contacts[i].pk), 32).toHex());
                contactNames.insert(pk, QString::fromUtf8(contacts[i].name));
            }
        }

        struct Ann {
            QString ih;
            QString name;
            QString sender;
            quint64 size = 0;
            quint64 last = 0;
        };
        QVector<Ann> anns;
        QHash<QString, Ann> annByIh;
        p2pp_announced_t announced[256];
        int na = 0;
        if (p2pp_daemon_list_announced(d, announced, 256, &na) == 0) {
            for (int i = 0; i < na; ++i) {
                Ann a;
                a.ih = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(announced[i].infohash), 20).toHex());
                a.name = QString::fromUtf8(announced[i].name);
                a.sender = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(announced[i].contact_pk), 32).toHex());
                a.size = announced[i].size;
                a.last = announced[i].last_seen;
                anns.append(a);
                annByIh.insert(a.ih, a);
            }
        }

        auto ensureFetch = [&](const QString &senderHex, const QString &ih,
                               const QString &name) {
            if (ih.size() != 40 || senderHex.size() != 64)
                return;
            if (senderHex == selfPk)
                return;
            if (tmap.contains(ih))
                return;
            if (m_requestedMedia.contains(ih))
                return;
            const QByteArray pk = QByteArray::fromHex(senderHex.toLatin1());
            if (pk.size() != 32)
                return;
            m_requestedMedia.insert(ih);
            const QString magnet = magnetFor(ih, name);
            p2pp_download_from(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                               magnet.toUtf8().constData(), nullptr, nullptr);
        };

        auto nameForPk = [&](const QString &pk) -> QString {
            if (pk == selfPk)
                return QStringLiteral("You");
            const QString n = contactNames.value(pk);
            return n.trimmed().isEmpty() ? pk.left(8) : n.trimmed();
        };

        QVector<FeedPost> posts;
        QSet<QString> attached;
        QSet<QString> descriptorIhs;

        auto parseMediaRefs = [](const QJsonArray &marr) {
            QVariantList refs;
            for (const QJsonValue &mv : marr) {
                if (!mv.isObject())
                    continue;
                const QJsonObject mo = mv.toObject();
                const QString ih = lowerStr(mo.value(QStringLiteral("infohash")).toString());
                if (ih.size() != 40)
                    continue;
                QVariantMap m;
                m.insert(QStringLiteral("infohash"), ih);
                m.insert(QStringLiteral("name"), mo.value(QStringLiteral("name")).toString());
                m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(
                    static_cast<qulonglong>(mo.value(QStringLiteral("size")).toDouble(0))));
                m.insert(QStringLiteral("mime"), mo.value(QStringLiteral("mime")).toString());
                m.insert(QStringLiteral("kind"), mo.value(QStringLiteral("kind")).toString());
                refs.append(m);
            }
            return refs;
        };

        /* Post descriptors from torrents (own and received from contacts). */
        for (const TT &t : tlist) {
            if (!t.name.startsWith(QStringLiteral("peeria-post-")))
                continue;
            descriptorIhs.insert(t.ih);
            if (t.filepath.isEmpty())
                continue;
            const QByteArray raw = readBytesLimited(t.filepath, 262144);
            if (raw.isEmpty())
                continue;
            QJsonParseError perr;
            const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
            if (perr.error != QJsonParseError::NoError || !doc.isObject())
                continue;
            const QJsonObject obj = doc.object();
            if (!verifyPostDescriptorJson(obj)) {
                qWarning("Ignoring post descriptor with invalid signature: %s",
                         qPrintable(t.name));
                continue;
            }
            /* Descriptor author is authoritative; announcement sender may be
               a reposter/cache re-announcing this post. */
            QString author = lowerStr(obj.value(QStringLiteral("author")).toString());
            if (author.size() != 64) {
                const auto annIt = annByIh.constFind(t.ih);
                author = annIt != annByIh.constEnd() ? annIt->sender : selfPk;
            }
            if (author.size() != 64)
                author = selfPk;
            FeedPost post;
            post.descriptorInfohash = t.ih;
            post.authorPk = author;
            post.self = author == selfPk;
            post.authorName = nameForPk(author);
            post.id = obj.value(QStringLiteral("id")).toString();
            if (post.id.isEmpty())
                post.id = t.ih;
            post.timestamp = static_cast<qint64>(obj.value(QStringLiteral("ts")).toDouble(0));
            if (post.timestamp == 0)
                post.timestamp = static_cast<qint64>(t.addedAt);
            post.text = obj.value(QStringLiteral("text")).toString();
            post.repostOf = obj.value(QStringLiteral("repost_of")).toString();
            post.repostInfohash = lowerStr(obj.value(QStringLiteral("repost_infohash")).toString());

            QVariantList refs = parseMediaRefs(obj.value(QStringLiteral("media")).toArray());
            post.media = enrichMediaList(refs, mediaInfo);
            for (const QVariant &v : post.media) {
                const QVariantMap m = v.toMap();
                const QString ih = m.value(QStringLiteral("infohash")).toString();
                attached.insert(ih);
                ensureFetch(author, ih, m.value(QStringLiteral("name")).toString());
            }

            const QJsonArray embeddedArr = obj.value(QStringLiteral("embedded_posts")).toArray();
            for (const QJsonValue &ev : embeddedArr) {
                if (!ev.isObject())
                    continue;
                const QJsonObject eo = ev.toObject();
                QString eauthor = lowerStr(eo.value(QStringLiteral("author")).toString());
                if (eauthor.size() != 64)
                    eauthor = author;
                QVariantMap em;
                em.insert(QStringLiteral("id"), eo.value(QStringLiteral("id")).toString());
                em.insert(QStringLiteral("infohash"), lowerStr(eo.value(QStringLiteral("infohash")).toString()));
                em.insert(QStringLiteral("authorPk"), eauthor);
                QString ename = eo.value(QStringLiteral("author_name")).toString();
                if (eauthor == selfPk)
                    ename = QStringLiteral("You");
                else if (ename.isEmpty() || ename == QLatin1String("You"))
                    ename = nameForPk(eauthor);
                em.insert(QStringLiteral("authorName"), ename);
                em.insert(QStringLiteral("timestamp"),
                          static_cast<qint64>(eo.value(QStringLiteral("ts")).toDouble(0)));
                em.insert(QStringLiteral("text"), eo.value(QStringLiteral("text")).toString());
                QVariantList emedia = enrichMediaList(
                    parseMediaRefs(eo.value(QStringLiteral("media")).toArray()), mediaInfo);
                for (const QVariant &mv : emedia) {
                    const QVariantMap mm = mv.toMap();
                    const QString mih = mm.value(QStringLiteral("infohash")).toString();
                    attached.insert(mih);
                    ensureFetch(eauthor, mih, mm.value(QStringLiteral("name")).toString());
                }
                em.insert(QStringLiteral("media"), emedia);
                post.embedded.append(em);
            }
            posts.append(post);
        }

        /* Raw contact shares that are not embedded in a post. */
        for (const Ann &a : anns) {
            if (descriptorIhs.contains(a.ih))
                continue;
            if (a.name.startsWith(QStringLiteral("peeria-post-")))
                continue;
            if (attached.contains(a.ih))
                continue;
            if (a.name == QLatin1String("profile") || a.name == QLatin1String("contact"))
                continue;

            FeedPost post;
            post.id = a.ih;
            post.authorPk = a.sender;
            post.self = false;
            post.authorName = nameForPk(a.sender);
            post.timestamp = static_cast<qint64>(a.last);
            post.title = a.name;
            const QString kind = kindForName(a.name);
            QVariantMap ref;
            ref.insert(QStringLiteral("infohash"), a.ih);
            ref.insert(QStringLiteral("name"), a.name);
            ref.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(a.size));
            ref.insert(QStringLiteral("mime"), mimeForName(a.name));
            ref.insert(QStringLiteral("kind"), kind);
            QVariantList enriched = enrichMediaList({ref}, mediaInfo);
            if (kind == QLatin1String("text")) {
                const QVariantMap mi = mediaInfo.value(a.ih);
                if (mi.value(QStringLiteral("available")).toBool()) {
                    const QString path = mi.value(QStringLiteral("filePath")).toString();
                    post.text = readTextLimited(path, 16384);
                } else {
                    post.media = enriched;
                }
            } else {
                post.media = enriched;
            }
            const bool autoFetch = kind == QLatin1String("image") ||
                                   kind == QLatin1String("video") ||
                                   kind == QLatin1String("audio") ||
                                   (kind == QLatin1String("text") && a.size <= 512 * 1024);
            if (autoFetch)
                ensureFetch(a.sender, a.ih, a.name);
            posts.append(post);
        }

        /* Auto-fetch media embedded in chat messages. */
        for (const MsgRef &mr : msgRefs)
            ensureFetch(mr.peer, mr.infohash, mr.name);

        std::sort(posts.begin(), posts.end(), [](const FeedPost &a, const FeedPost &b) {
            if (a.timestamp != b.timestamp)
                return a.timestamp > b.timestamp;
            return a.id > b.id;
        });

        QMetaObject::invokeMethod(this, [this, posts, mediaInfo]() mutable {
            m_feedPending = false;
            m_torrentMedia = mediaInfo;
            for (auto it = mediaInfo.constBegin(); it != mediaInfo.constEnd(); ++it) {
                const QVariantMap mi = it.value();
                m_torrents->updateMediaInfo(
                    it.key(),
                    mi.value(QStringLiteral("kind")).toString(),
                    mi.value(QStringLiteral("fileUrl")).toString(),
                    mi.value(QStringLiteral("filePath")).toString(),
                    mi.value(QStringLiteral("textPreview")).toString());
                m_torrents->updateAvailability(
                    it.key(), mi.value(QStringLiteral("availability")).toInt());
                m_torrents->setPinned(it.key(), m_pins.contains(it.key().toLower()));
            }
            QVector<FeedPost> enriched = posts;
            for (int i = 0; i < enriched.size(); ++i)
                fillPostStats(enriched[i]);
            sendSeenEventsForPosts(enriched);
            m_feed->setPosts(enriched);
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
    if (!m_daemonReady) {
        emit shareResult(QString(), QStringLiteral("The core is still starting up"));
        return;
    }

    QString display = sanitizeMediaName(name.trimmed());
    if (display == QLatin1String("file") && name.trimmed().isEmpty())
        display = sanitizeMediaName(QFileInfo(cleanPath).fileName());
    if (display.isEmpty())
        display = QStringLiteral("shared file");

    m_core->postAction([this, cleanPath, display](p2pp_daemon_t *d) {
        char magnet[512] = {0};
        const int rc = p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                           display.toUtf8().constData(),
                                           magnet, sizeof(magnet));
        const QString m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
        const QString err = (rc == 0 && !m.isEmpty())
                                ? QString()
                                : QStringLiteral("Failed to share the file");
        QMetaObject::invokeMethod(this, [this, m, err, display]() {
            emit shareResult(m, err);
            if (!m.isEmpty())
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
    if (!cleanPath.isEmpty() && (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(QFileInfo(cleanPath).fileName());
    if (body.isEmpty() && cleanPath.isEmpty() && attachMediaInfohashes.isEmpty() &&
        attachPostIds.isEmpty() && repostOfId.isEmpty()) {
        toast(QStringLiteral("Write something, attach media or share an item first"));
        return;
    }
    if (!m_daemonReady) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }

    const QString selfPk = m_identityPkHex;
    const QString dataDir = m_dataDir;

    auto findPost = [this](const QString &ref) -> const FeedPost * {
        if (ref.isEmpty())
            return nullptr;
        const QVector<FeedPost> &posts = m_feed->posts();
        for (const FeedPost &p : posts) {
            if (p.id == ref || p.descriptorInfohash == ref.toLower())
                return &p;
        }
        return nullptr;
    };
    auto embeddedJson = [selfPk](const FeedPost &p) {
        QJsonObject eo;
        eo.insert(QStringLiteral("id"), p.id);
        eo.insert(QStringLiteral("infohash"), p.descriptorInfohash);
        eo.insert(QStringLiteral("author"), p.authorPk);
        eo.insert(QStringLiteral("author_name"),
                  p.authorPk == selfPk ? QString() : p.authorName);
        eo.insert(QStringLiteral("ts"), static_cast<double>(p.timestamp));
        eo.insert(QStringLiteral("text"), p.text);
        QJsonArray em;
        for (const QVariant &mv : p.media) {
            const QVariantMap m = mv.toMap();
            QJsonObject mo;
            mo.insert(QStringLiteral("infohash"), m.value(QStringLiteral("infohash")).toString());
            mo.insert(QStringLiteral("name"), m.value(QStringLiteral("name")).toString());
            mo.insert(QStringLiteral("size"),
                      static_cast<double>(m.value(QStringLiteral("size")).toULongLong()));
            mo.insert(QStringLiteral("mime"), m.value(QStringLiteral("mime")).toString());
            mo.insert(QStringLiteral("kind"), m.value(QStringLiteral("kind")).toString());
            em.append(mo);
        }
        eo.insert(QStringLiteral("media"), em);
        return eo;
    };

    QJsonArray embeddedArr;
    QSet<QString> embeddedIds;
    QString repostTargetId;
    QString repostOriginInfohash;
    QString repostAuthorPk;
    if (!repostOfId.isEmpty()) {
        const FeedPost *target = findPost(repostOfId);
        if (!target) {
            toast(QStringLiteral("The post to share is no longer in the feed"));
            return;
        }
        repostTargetId = target->id;
        repostOriginInfohash = target->descriptorInfohash;
        repostAuthorPk = target->authorPk;
        embeddedArr.append(embeddedJson(*target));
        embeddedIds.insert(target->id);
    }
    for (const QString &pid : attachPostIds) {
        const FeedPost *p = findPost(pid);
        if (!p)
            continue;
        if (embeddedIds.contains(p->id))
            continue;
        embeddedIds.insert(p->id);
        embeddedArr.append(embeddedJson(*p));
    }
    QStringList attachMedia;
    for (const QString &ih : attachMediaInfohashes) {
        const QString clean = lowerStr(ih.trimmed());
        if (clean.size() == 40 && !attachMedia.contains(clean))
            attachMedia.append(clean);
    }

    m_core->postAction([this, body, cleanPath, mediaName, selfPk, dataDir, attachMedia,
                        embeddedArr, repostTargetId, repostOriginInfohash,
                        repostAuthorPk](p2pp_daemon_t *d) {
        QJsonArray mediaArr;
        if (!cleanPath.isEmpty()) {
            QFileInfo fi(cleanPath);
            if (!fi.isFile()) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("The selected media file does not exist"));
                }, Qt::QueuedConnection);
                return;
            }
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                    mediaName.toUtf8().constData(),
                                    magnet, sizeof(magnet)) != 0 || !magnet[0]) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to share the attached media"));
                }, Qt::QueuedConnection);
                return;
            }
            uint8_t ih[20] = {0};
            char parsedName[256] = {0};
            if (p2pp_parse_magnet(magnet, ih, parsedName, sizeof(parsedName)) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to create media torrent"));
                }, Qt::QueuedConnection);
                return;
            }
            QJsonObject mo;
            mo.insert(QStringLiteral("infohash"),
                      QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex()));
            mo.insert(QStringLiteral("name"), mediaName);
            mo.insert(QStringLiteral("size"), static_cast<double>(fi.size()));
            mo.insert(QStringLiteral("mime"), mimeForName(mediaName));
            mo.insert(QStringLiteral("kind"), kindForName(mediaName));
            mediaArr.append(mo);
        }
        if (!attachMedia.isEmpty()) {
            p2pp_torrent_info_t tors[128];
            int nt = 0;
            if (p2pp_daemon_list_torrents(d, tors, 128, &nt) != 0)
                nt = 0;
            for (const QString &ih : attachMedia) {
                bool dup = false;
                for (const QJsonValue &v : mediaArr)
                    if (v.toObject().value(QStringLiteral("infohash")).toString() == ih)
                        dup = true;
                if (dup)
                    continue;
                const p2pp_torrent_info_t *found = nullptr;
                for (int i = 0; i < nt; ++i) {
                    const QString tih = QString::fromLatin1(QByteArray(
                        reinterpret_cast<const char *>(tors[i].infohash), 20).toHex());
                    if (tih == ih) {
                        found = &tors[i];
                        break;
                    }
                }
                if (!found || !found->is_seed || found->is_profile) {
                    QMetaObject::invokeMethod(this, [this]() {
                        toast(QStringLiteral("Attached media is not available/seeding"));
                    }, Qt::QueuedConnection);
                    return;
                }
                const QString tname = QString::fromUtf8(found->name);
                QJsonObject mo;
                mo.insert(QStringLiteral("infohash"), ih);
                mo.insert(QStringLiteral("name"), tname);
                mo.insert(QStringLiteral("size"), static_cast<double>(found->total_size));
                mo.insert(QStringLiteral("mime"), mimeForName(tname));
                mo.insert(QStringLiteral("kind"), kindForName(tname));
                mediaArr.append(mo);
            }
        }

        const QString id = QString::number(QDateTime::currentMSecsSinceEpoch()) + "-" +
                           QString::number(QRandomGenerator::global()->generate(), 16);
        const qint64 timestamp = QDateTime::currentSecsSinceEpoch();
        const bool delegated = p2pp_daemon_should_sign_v4(d) != 0;
        QJsonObject post;
        post.insert(QStringLiteral("type"), QStringLiteral("post"));
        post.insert(QStringLiteral("id"), id);
        post.insert(QStringLiteral("author"), selfPk);
        post.insert(QStringLiteral("ts"), static_cast<double>(timestamp));
        post.insert(QStringLiteral("text"), body);
        post.insert(QStringLiteral("media"), mediaArr);
        if (!repostTargetId.isEmpty()) {
            post.insert(QStringLiteral("repost_of"), repostTargetId);
            post.insert(QStringLiteral("repost_infohash"), repostOriginInfohash);
        }
        post.insert(QStringLiteral("embedded_posts"), embeddedArr);
        QByteArray signing_bytes;
        if (delegated) {
            const uint8_t *devPk = p2pp_daemon_get_device_pk(d);
            char certToken[1024] = {0};
            if (!devPk ||
                p2pp_daemon_get_device_cert_token(d, certToken,
                                                  sizeof(certToken)) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Device certificate unavailable"));
                }, Qt::QueuedConnection);
                return;
            }
            const uint8_t *rootPk = p2pp_daemon_get_root_pk(d);
            if (!rootPk) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Root identity unavailable"));
                }, Qt::QueuedConnection);
                return;
            }
            const QString devHex = QString::fromLatin1(
                QByteArray(reinterpret_cast<const char *>(devPk), 32).toHex());
            const QString rootHex = QString::fromLatin1(
                QByteArray(reinterpret_cast<const char *>(rootPk), 32).toHex());
            const QString certStr = QString::fromUtf8(certToken);
            char certHash[65] = {0};
            if (p2pp_device_cert_token_hash_hex(certToken, certHash) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to hash device certificate"));
                }, Qt::QueuedConnection);
                return;
            }
            QJsonArray chainArr;
            const size_t chainCount = p2pp_daemon_root_chain_count(d);
            for (size_t i = 0; i < chainCount; i++) {
                char tok[1024] = {0};
                if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
                    chainArr.append(QString::fromUtf8(tok));
            }
            post.insert(QStringLiteral("v"), 4);
            post.insert(QStringLiteral("root_pk"), rootHex);
            post.insert(QStringLiteral("device_pk"), devHex);
            post.insert(QStringLiteral("device_cert"), certStr);
            post.insert(QStringLiteral("root_chain"), chainArr);
            signing_bytes = buildPostSigningBytesV4(
                QString::fromLatin1(certHash), rootHex, devHex, id, selfPk,
                timestamp, body, mediaArr, repostTargetId,
                repostOriginInfohash, embeddedArr);
        } else {
            post.insert(QStringLiteral("v"), 3);
            signing_bytes = buildPostSigningBytes(
                id, selfPk, timestamp, body, mediaArr, repostTargetId,
                repostOriginInfohash, embeddedArr);
        }
        uint8_t signature[64] = {0};
        if (p2pp_daemon_sign(d, reinterpret_cast<const unsigned char *>(signing_bytes.constData()),
                             static_cast<size_t>(signing_bytes.size()), signature) == 0) {
            post.insert(QStringLiteral("sig"),
                        QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(signature), 64).toHex()));
        }

        QDir().mkpath(dataDir + QStringLiteral("/posts"));
        const QString filename = QStringLiteral("peeria-post-") + id + QStringLiteral(".json");
        const QString filepath = dataDir + QStringLiteral("/posts/") + filename;
        QFile f(filepath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            f.write(payloadFromJson(post)) < 0) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Failed to write post descriptor"));
            }, Qt::QueuedConnection);
            return;
        }
        f.close();

        char magnet[512] = {0};
        const int rc = p2pp_torrent_create(d, filepath.toUtf8().constData(),
                                           filename.toUtf8().constData(),
                                           magnet, sizeof(magnet));
        const bool ok = rc == 0 && magnet[0];
        const QString magnetStr = ok ? QString::fromUtf8(magnet) : QString();
        QMetaObject::invokeMethod(this, [this, ok, magnetStr, repostTargetId,
                                         repostOriginInfohash, repostAuthorPk]() {
            if (ok) {
                if (!repostTargetId.isEmpty()) {
                    PostStatsRecord &rec = m_postStats[repostTargetId];
                    if (!repostAuthorPk.isEmpty())
                        rec.authorPk = repostAuthorPk;
                    if (!repostOriginInfohash.isEmpty())
                        rec.infohash = repostOriginInfohash;
                    if (!rec.resharedByMe) {
                        rec.resharedByMe = true;
                        if (repostAuthorPk == m_identityPkHex) {
                            rec.reshares.insert(m_identityPkHex);
                            savePostStats();
                            broadcastPostStats(repostTargetId);
                        } else {
                            if (rec.hasRemote)
                                rec.remoteReshares++;
                            savePostStats();
                            QJsonObject ev;
                            ev.insert(QStringLiteral("peeria_event"), 1);
                            ev.insert(QStringLiteral("event"), QStringLiteral("post_reshare"));
                            ev.insert(QStringLiteral("post_id"), repostTargetId);
                            ev.insert(QStringLiteral("post_infohash"), rec.infohash);
                            ev.insert(QStringLiteral("author"), repostAuthorPk);
                            ev.insert(QStringLiteral("new_post_infohash"), magnetStr);
                            sendProtocolEvent(repostAuthorPk, ev);
                        }
                    }
                    refreshPostStatsInModel(repostTargetId);
                }
                emit shareResult(magnetStr, QString());
                emit postShared();
                toast(QStringLiteral("Post shared"));
                refreshFeed();
            } else {
                emit shareResult(QString(), QStringLiteral("Failed to share post"));
                toast(QStringLiteral("Failed to share post"));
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
    if (postId.isEmpty())
        return;
    PostStatsRecord &rec = m_postStats[postId];
    if (!infohash.isEmpty() && rec.infohash.isEmpty())
        rec.infohash = infohash;
    if (!authorPk.isEmpty() && rec.authorPk.isEmpty())
        rec.authorPk = authorPk;
    const QString emoji = reaction.isEmpty() ? QStringLiteral("❤️") : reaction;
    const bool isOwn = authorPk == m_identityPkHex;

    if (isOwn) {
        if (remove) {
            rec.reactions.remove(m_identityPkHex);
            rec.myReaction.clear();
        } else {
            rec.reactions.insert(m_identityPkHex, emoji);
            rec.myReaction = emoji;
        }
        savePostStats();
        broadcastPostStats(postId);
    } else {
        const bool had = !rec.myReaction.isEmpty();
        const QString old = rec.myReaction;
        if (remove) {
            if (had) {
                rec.myReaction.clear();
                if (rec.hasRemote) {
                    if (rec.remoteReacted > 0)
                        rec.remoteReacted--;
                    const int c = rec.remoteReactions.value(old, 0) - 1;
                    if (c <= 0) rec.remoteReactions.remove(old);
                    else rec.remoteReactions.insert(old, c);
                }
            }
        } else {
            if (had && old != emoji && rec.hasRemote) {
                const int c = rec.remoteReactions.value(old, 0) - 1;
                if (c <= 0) rec.remoteReactions.remove(old);
                else rec.remoteReactions.insert(old, c);
            } else if (!had && rec.hasRemote) {
                rec.remoteReacted++;
            }
            if (rec.hasRemote)
                rec.remoteReactions.insert(emoji, rec.remoteReactions.value(emoji, 0) + 1);
            rec.myReaction = emoji;
        }
        savePostStats();
        QJsonObject ev;
        ev.insert(QStringLiteral("peeria_event"), 1);
        ev.insert(QStringLiteral("event"), QStringLiteral("post_reaction"));
        ev.insert(QStringLiteral("post_id"), postId);
        ev.insert(QStringLiteral("post_infohash"), rec.infohash);
        ev.insert(QStringLiteral("author"), authorPk.isEmpty() ? rec.authorPk : authorPk);
        ev.insert(QStringLiteral("reaction"), emoji);
        ev.insert(QStringLiteral("remove"), remove);
        sendProtocolEvent(authorPk.isEmpty() ? rec.authorPk : authorPk, ev);
    }
    refreshPostStatsInModel(postId);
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
    if (!m_daemonReady) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QFileInfo fi(cleanPath);
    if (!cleanPath.isEmpty() && !fi.isFile()) {
        toast(QStringLiteral("The selected media file does not exist"));
        return;
    }
    QString mediaName = sanitizeMediaName(name.trimmed());
    if (!cleanPath.isEmpty() && (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(fi.fileName());
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;
    const QString peer = m_currentPeerPk;

    m_core->postAction([this, peer, pk, body, cleanPath, mediaName, size = fi.size()](p2pp_daemon_t *d) {
        QVariantList refs;
        if (!cleanPath.isEmpty()) {
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                    mediaName.toUtf8().constData(),
                                    magnet, sizeof(magnet)) != 0 || !magnet[0]) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to share media for the message"));
                }, Qt::QueuedConnection);
                return;
            }
            uint8_t ih[20] = {0};
            char parsedName[256] = {0};
            if (p2pp_parse_magnet(magnet, ih, parsedName, sizeof(parsedName)) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to create media torrent"));
                }, Qt::QueuedConnection);
                return;
            }
            QVariantMap m;
            m.insert(QStringLiteral("infohash"),
                     QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex()));
            m.insert(QStringLiteral("name"), mediaName);
            m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(static_cast<qulonglong>(size)));
            m.insert(QStringLiteral("mime"), mimeForName(mediaName));
            m.insert(QStringLiteral("kind"), kindForName(mediaName));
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
        const int rc = p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                         wire.constData(),
                                         static_cast<size_t>(wire.size()));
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
    const uint64_t seq = m_profileSeq++;
    const QString selfPk = m_identityPkHex;
    m_core->postAction([this, seq, selfPk](p2pp_daemon_t *d) {
        const bool delegated = p2pp_daemon_is_delegated_device(d) != 0;
        char magnet[512] = {0};
        bool ok = false;
        QString m;
        if (!delegated) {
            const int rc = p2pp_daemon_publish_profile(d, seq, magnet, sizeof(magnet));
            m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
            ok = rc == 0 && !m.isEmpty();
        } else {
            const char *pn = p2pp_daemon_get_profile_name(d);
            ok = pn && pn[0];
        }
        QString name = p2pp_daemon_get_profile_name(d)
                           ? QString::fromUtf8(p2pp_daemon_get_profile_name(d))
                           : QString();
        if (ok) {
            QJsonObject pobj;
            pobj.insert(QStringLiteral("peeria_profile"), 1);
            pobj.insert(QStringLiteral("name"), name);
            pobj.insert(QStringLiteral("updated_at"),
                        static_cast<qint64>(std::time(nullptr)));
            const QByteArray payload = payloadFromJson(pobj);
            const QByteArray env = makeSignedEnvelopeJson(d, QStringLiteral("profile"), payload);
            if (!env.isEmpty()) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i) {
                        const QString pkHex = QString::fromLatin1(QByteArray(
                            reinterpret_cast<const char *>(contacts[i].pk), 32).toHex());
                        if (pkHex == selfPk)
                            continue;
                        p2pp_send_message(d, contacts[i].pk, env.constData(),
                                          static_cast<size_t>(env.size()));
                    }
                }
                const uint8_t *idpk = p2pp_daemon_get_identity_pk(d);
                if (idpk)
                    p2pp_send_message(d, idpk, env.constData(),
                                      static_cast<size_t>(env.size()));
            } else if (delegated) {
                ok = false;
            }
        }
        QMetaObject::invokeMethod(this, [this, ok, m, delegated]() {
            if (ok) {
                if (!m.isEmpty()) {
                    m_profileMagnet = m;
                    emit profileMagnetChanged();
                }
                toast(delegated ? QStringLiteral("Signed profile update published")
                                : QStringLiteral("Profile published"));
            } else {
                toast(QStringLiteral("Failed to publish profile"));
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
