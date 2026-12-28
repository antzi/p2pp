#include "own_device_sync.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSet>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <vector>

#include <sodium.h>

extern "C" {
#include "p2pp/identity.h"
}

namespace {

bool isHexString(const QString &s, int len)
{
    if (s.size() != len)
        return false;
    for (QChar c : s) {
        const ushort u = c.unicode();
        if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') ||
              (u >= 'A' && u <= 'F')))
            return false;
    }
    return true;
}

QString lowerHex(const QString &s)
{
    return s.trimmed().toLower();
}

quint64 jsonUInt(const QJsonValue &v)
{
    if (!v.isDouble())
        return 0;
    const double d = v.toDouble();
    if (d <= 0)
        return 0;
    return static_cast<quint64>(d);
}

bool hexToBytes(const QString &hex, unsigned char *out, size_t bytes)
{
    if (hex.size() != static_cast<int>(bytes * 2))
        return false;
    for (size_t i = 0; i < bytes; i++) {
        const int hi = hex.mid(static_cast<int>(i * 2), 1).toInt(nullptr, 16);
        const int lo = hex.mid(static_cast<int>(i * 2 + 1), 1).toInt(nullptr, 16);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    return true;
}

void appendSignField(QByteArray &out, const QByteArray &value)
{
    out += QByteArray::number(value.size());
    out += ':';
    out += value;
    out += '\n';
}

void appendSignField(QByteArray &out, quint64 value)
{
    appendSignField(out, QByteArray::number(value));
}

bool verifyRootChain(const QByteArray &identityPkBytes,
                     const QByteArray &rootPkBytes,
                     const QStringList &chain,
                     QString &error)
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (identityPkBytes.size() != 32 || rootPkBytes.size() != 32) {
        error = QStringLiteral("device directory has invalid keys");
        return false;
    }
    if (!chain.isEmpty()) {
        QVector<QByteArray> tokenBytes;
        tokenBytes.reserve(chain.size());
        std::vector<const char *> ptrs;
        ptrs.reserve(static_cast<size_t>(chain.size()));
        for (const QString &tok : chain) {
            tokenBytes.append(tok.toUtf8());
        }
        for (const QByteArray &tb : tokenBytes)
            ptrs.push_back(tb.constData());
        p2pp_root_chain_t parsed;
        const char *reason = nullptr;
        if (p2pp_root_chain_from_tokens(
                reinterpret_cast<const uint8_t *>(identityPkBytes.constData()),
                0, ptrs.data(), ptrs.size(), now, P2PP_CLOCK_SKEW_SECONDS,
                &parsed, &reason) != 0) {
            error = QStringLiteral("invalid directory root chain: %1")
                        .arg(QString::fromUtf8(reason ? reason : "verification failed"));
            return false;
        }
        uint8_t currentPk[32];
        char currentAlg[16] = {0};
        if (p2pp_root_chain_current(&parsed, now, P2PP_CLOCK_SKEW_SECONDS,
                                    currentPk, currentAlg, nullptr,
                                    &reason) != 0) {
            error = QStringLiteral("directory root chain expired: %1")
                        .arg(QString::fromUtf8(reason ? reason : "expired"));
            return false;
        }
        if (std::memcmp(currentPk, rootPkBytes.constData(), 32) != 0 ||
            std::strcmp(currentAlg, P2PP_ALG_ED25519) != 0) {
            error = QStringLiteral("device directory root key does not match rotation chain");
            return false;
        }
    } else if (identityPkBytes != rootPkBytes) {
        error = QStringLiteral("device directory is missing root rotation chain");
        return false;
    }
    return true;
}

} // namespace

bool OwnDeviceSyncCodec::looksLikeEnvelope(const QByteArray &raw)
{
    const QByteArray trimmed = raw.trimmed();
    return trimmed.startsWith('{') &&
           trimmed.contains("\"peeria_envelope\"");
}

bool OwnDeviceSyncCodec::verifySignedEnvelope(const QByteArray &rawEnvelope,
                                              QString &kind, QString &author,
                                              QString &rootPk, QByteArray &payload,
                                              QString &error)
{
    error.clear();
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(rawEnvelope, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("invalid signed envelope JSON");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("peeria_envelope")).toInt(0) != 1) {
        error = QStringLiteral("invalid signed envelope version");
        return false;
    }
    kind = obj.value(QStringLiteral("kind")).toString();
    author = lowerHex(obj.value(QStringLiteral("author")).toString());
    rootPk = lowerHex(obj.value(QStringLiteral("root_pk")).toString());
    const QString certToken = obj.value(QStringLiteral("device_cert")).toString();
    const QString payloadB64 = obj.value(QStringLiteral("payload")).toString();
    const QString sigAlg = obj.value(QStringLiteral("sig_alg")).toString();
    const QString sigHex = lowerHex(obj.value(QStringLiteral("sig")).toString());
    if (kind.isEmpty() || !isHexString(author, 64) ||
        !isHexString(rootPk, 64) || certToken.isEmpty() ||
        payloadB64.isEmpty() || sigAlg.isEmpty() ||
        !isHexString(sigHex, 128)) {
        error = QStringLiteral("signed envelope is incomplete");
        return false;
    }
    uint8_t *decoded = nullptr;
    size_t decodedLen = 0;
    if (p2pp_base64url_decode(payloadB64.toLatin1().constData(),
                              &decoded, &decodedLen) != 0) {
        error = QStringLiteral("signed envelope payload encoding invalid");
        return false;
    }
    payload = QByteArray(reinterpret_cast<const char *>(decoded),
                         static_cast<int>(decodedLen));
    free(decoded);

    QVector<QByteArray> chainBytes;
    const QJsonArray chainArr = obj.value(QStringLiteral("root_chain")).toArray();
    for (const QJsonValue &tv : chainArr) {
        if (tv.isString() && !tv.toString().isEmpty())
            chainBytes.append(tv.toString().toUtf8());
    }
    std::vector<const char *> chainPtrs;
    chainPtrs.reserve(static_cast<size_t>(chainBytes.size()));
    for (const QByteArray &tb : chainBytes)
        chainPtrs.push_back(tb.constData());
    QByteArray cap = "message";
    if (kind == QLatin1String("profile"))
        cap = "profile";
    else if (kind == QLatin1String("directory") || kind == QLatin1String("sync"))
        cap = "sync";
    else if (kind == QLatin1String("witness") ||
             kind == QLatin1String("own_share") ||
             kind == QLatin1String("backup_share") ||
             kind == QLatin1String("backup_compromise"))
        cap = "control";
    else if (kind == QLatin1String("endorsement") ||
             kind == QLatin1String("withdrawal"))
        cap = "endorse";
    const char *reason = nullptr;
    const QByteArray authorBytes = author.toLatin1();
    const QByteArray rootBytes = rootPk.toLatin1();
    const QByteArray certBytes = certToken.toUtf8();
    const QByteArray sigBytes = sigHex.toLatin1();
    if (!p2pp_envelope_verify_chain(
            kind.toUtf8().constData(), authorBytes.constData(),
            rootBytes.constData(), certBytes.constData(),
            chainPtrs.empty() ? nullptr : chainPtrs.data(),
            chainPtrs.size(),
            reinterpret_cast<const uint8_t *>(payload.constData()),
            static_cast<size_t>(payload.size()), sigAlg.toUtf8().constData(),
            sigBytes.constData(), cap.constData(),
            static_cast<uint64_t>(std::time(nullptr)), P2PP_CLOCK_SKEW_SECONDS,
            &reason)) {
        error = QStringLiteral("signed envelope verification failed: %1")
                    .arg(QString::fromUtf8(reason ? reason : "signature"));
        return false;
    }
    return true;
}

QByteArray OwnDeviceSyncCodec::deviceDirectorySigningBytes(
    const OwnDeviceDirectoryState &dir)
{
    QByteArray out("peeria-device-directory-v1\n");
    appendSignField(out, dir.identityPk.toLower().toUtf8());
    appendSignField(out, dir.rootPk.toLower().toUtf8());
    appendSignField(out, dir.revision);
    appendSignField(out, dir.issuedAt);
    appendSignField(out, static_cast<quint64>(dir.rootChain.size()));
    for (const QString &tok : dir.rootChain)
        appendSignField(out, tok.toUtf8());
    QStringList certs;
    for (const OwnDeviceDirectoryEntry &e : dir.devices)
        certs.append(e.certToken);
    std::sort(certs.begin(), certs.end());
    appendSignField(out, static_cast<quint64>(certs.size()));
    for (const QString &cert : certs)
        appendSignField(out, cert.toUtf8());
    QStringList revoked = dir.revokedSerials;
    for (QString &s : revoked)
        s = s.toLower();
    std::sort(revoked.begin(), revoked.end());
    appendSignField(out, static_cast<quint64>(revoked.size()));
    for (const QString &s : revoked)
        appendSignField(out, s.toUtf8());
    return out;
}

bool OwnDeviceSyncCodec::verifyDeviceDirectory(
    const QByteArray &rawJson, const QString &expectedIdentityPk,
    OwnDeviceDirectoryState &out, QString &error)
{
    error.clear();
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("invalid device directory JSON");
        return false;
    }
    const QJsonObject root = doc.object();
    OwnDeviceDirectoryState dir;
    dir.identityPk = lowerHex(root.value(QStringLiteral("identity_pk")).toString());
    dir.rootPk = lowerHex(root.value(QStringLiteral("root_pk")).toString());
    dir.revision = jsonUInt(root.value(QStringLiteral("revision")));
    dir.issuedAt = jsonUInt(root.value(QStringLiteral("issued_at")));
    if (!isHexString(dir.identityPk, 64) || !isHexString(dir.rootPk, 64) ||
        dir.issuedAt == 0) {
        error = QStringLiteral("device directory missing identity/root/timestamp");
        return false;
    }
    const QString expected = lowerHex(expectedIdentityPk);
    if (!expected.isEmpty() && dir.identityPk != expected) {
        error = QStringLiteral("device directory is for a different identity");
        return false;
    }
    for (const QJsonValue &v : root.value(QStringLiteral("root_chain")).toArray()) {
        if (v.isString() && !v.toString().isEmpty())
            dir.rootChain.append(v.toString());
    }
    for (const QJsonValue &dv : root.value(QStringLiteral("devices")).toArray()) {
        if (!dv.isObject())
            continue;
        const QJsonObject dobj = dv.toObject();
        OwnDeviceDirectoryEntry e;
        e.certToken = dobj.value(QStringLiteral("cert")).toString();
        e.name = dobj.value(QStringLiteral("name")).toString();
        e.kind = dobj.value(QStringLiteral("kind")).toString();
        e.devicePk = lowerHex(dobj.value(QStringLiteral("device_pk")).toString());
        e.serial = lowerHex(dobj.value(QStringLiteral("serial")).toString());
        e.issuedAt = jsonUInt(dobj.value(QStringLiteral("issued_at")));
        e.expiresAt = jsonUInt(dobj.value(QStringLiteral("expires_at")));
        e.revoked = dobj.value(QStringLiteral("revoked")).toBool(false);
        if (e.certToken.isEmpty()) {
            error = QStringLiteral("device directory entry missing certificate");
            return false;
        }
        dir.devices.append(e);
    }
    for (const QJsonValue &v : root.value(QStringLiteral("revoked_serials")).toArray()) {
        if (v.isString() && !v.toString().isEmpty())
            dir.revokedSerials.append(lowerHex(v.toString()));
    }
    const QString sigAlg = root.value(QStringLiteral("sig_alg")).toString().toLower();
    const QString sigHex = lowerHex(root.value(QStringLiteral("sig")).toString());
    if (sigAlg != QLatin1String("ed25519") || !isHexString(sigHex, 128)) {
        error = QStringLiteral("device directory signature metadata invalid");
        return false;
    }
    if (sodium_init() < 0) {
        error = QStringLiteral("libsodium init failed");
        return false;
    }
    QByteArray identityBytes =
        QByteArray::fromHex(dir.identityPk.toLatin1());
    QByteArray rootBytes = QByteArray::fromHex(dir.rootPk.toLatin1());
    unsigned char sig[64];
    if (identityBytes.size() != 32 || rootBytes.size() != 32 ||
        !hexToBytes(sigHex, sig, sizeof(sig))) {
        error = QStringLiteral("device directory key/signature invalid");
        return false;
    }
    if (!verifyRootChain(identityBytes, rootBytes, dir.rootChain, error))
        return false;
    const QByteArray bytes = deviceDirectorySigningBytes(dir);
    if (crypto_sign_verify_detached(
            sig, reinterpret_cast<const unsigned char *>(bytes.constData()),
            static_cast<unsigned long long>(bytes.size()),
            reinterpret_cast<const unsigned char *>(rootBytes.constData())) != 0) {
        error = QStringLiteral("invalid device directory signature");
        return false;
    }
    for (OwnDeviceDirectoryEntry &e : dir.devices) {
        p2pp_device_cert_t cert;
        const char *reason = nullptr;
        if (p2pp_device_cert_from_token(e.certToken.toUtf8().constData(),
                                        &cert) != 0 ||
            !p2pp_device_cert_verify(&cert, cert.issued_at, 0, &reason) ||
            std::memcmp(cert.root_pk, rootBytes.constData(), 32) != 0) {
            error = QStringLiteral("invalid certificate in device directory: %1")
                        .arg(QString::fromUtf8(reason ? reason : "verification failed"));
            return false;
        }
        char devHex[65] = {0};
        p2pp_bytes_to_hex(cert.device_pk, 32, devHex);
        const QString certDev = lowerHex(QString::fromLatin1(devHex));
        const QString certSerial = lowerHex(QString::fromLatin1(cert.serial));
        if (!e.devicePk.isEmpty() && e.devicePk != certDev) {
            error = QStringLiteral("device directory entry device key mismatch");
            return false;
        }
        if (!e.serial.isEmpty() && e.serial != certSerial) {
            error = QStringLiteral("device directory entry serial mismatch");
            return false;
        }
        e.devicePk = certDev;
        e.serial = certSerial;
        if (e.name.isEmpty())
            e.name = QString::fromUtf8(cert.name);
        if (e.kind.isEmpty())
            e.kind = QString::fromUtf8(cert.kind);
        if (e.issuedAt == 0)
            e.issuedAt = cert.issued_at;
        if (e.expiresAt == 0)
            e.expiresAt = cert.expires_at;
        e.encPk = QByteArray(reinterpret_cast<const char *>(cert.enc_pk), 32);
    }
    dir.rawJson = rawJson;
    dir.valid = true;
    out = dir;
    return true;
}

QVector<QByteArray> OwnDeviceSyncCodec::encodeSyncChunks(
    const QByteArray &stateJson)
{
    QVector<QByteArray> out;
    if (stateJson.size() <= 1400) {
        out.append(stateJson);
        return out;
    }
    char *encoded = p2pp_base64url_encode(
        reinterpret_cast<const uint8_t *>(stateJson.constData()),
        static_cast<size_t>(stateJson.size()));
    if (!encoded) {
        out.append(stateJson);
        return out;
    }
    const QByteArray b64(encoded);
    free(encoded);
    unsigned char idbuf[8];
    randombytes_buf(idbuf, sizeof(idbuf));
    const QString syncId = QString::fromLatin1(QByteArray(
        reinterpret_cast<const char *>(idbuf), sizeof(idbuf)).toHex());
    const int chunkSize = 1500;
    const int parts = (b64.size() + chunkSize - 1) / chunkSize;
    for (int i = 0; i < parts; i++) {
        QJsonObject part;
        part.insert(QStringLiteral("sync_chunk"), 1);
        part.insert(QStringLiteral("id"), syncId);
        part.insert(QStringLiteral("part"), i);
        part.insert(QStringLiteral("parts"), parts);
        part.insert(QStringLiteral("data"),
                    QString::fromLatin1(b64.mid(i * chunkSize, chunkSize)));
        out.append(QJsonDocument(part).toJson(QJsonDocument::Compact));
    }
    return out;
}

bool OwnDeviceSyncCodec::acceptSealedChunk(
    const QByteArray &plainChunk, OwnDeviceSyncChunkMap &assembly,
    QByteArray &completeState, bool &complete, QString &error)
{
    error.clear();
    complete = false;
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(plainChunk, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("invalid sync payload JSON");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("sync_chunk")).toInt(0) != 1) {
        completeState = plainChunk;
        complete = true;
        return true;
    }
    const QString id = obj.value(QStringLiteral("id")).toString();
    const int partIndex = static_cast<int>(jsonUInt(obj.value(QStringLiteral("part"))));
    const int parts = static_cast<int>(jsonUInt(obj.value(QStringLiteral("parts"))));
    const QString data = obj.value(QStringLiteral("data")).toString();
    if (id.isEmpty() || id.size() > 64 || parts < 1 || parts > 64 ||
        obj.value(QStringLiteral("part")).toInt(-1) < 0 ||
        partIndex < 0 || partIndex >= parts || data.isEmpty()) {
        error = QStringLiteral("invalid sync chunk wrapper");
        return false;
    }
    if (assembly.size() > 16)
        assembly.clear();
    OwnDeviceSyncChunkAssembly &entry = assembly[id];
    if (entry.parts != parts || entry.chunks.size() != parts) {
        entry.parts = parts;
        entry.chunks = QVector<QByteArray>(parts);
        entry.present = QVector<bool>(parts, false);
    }
    entry.chunks[partIndex] = data.toLatin1();
    entry.present[partIndex] = true;
    entry.updatedAt = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < parts; i++) {
        if (!entry.present[i]) {
            return true;
        }
    }
    QByteArray encoded;
    for (const QByteArray &chunk : entry.chunks)
        encoded += chunk;
    assembly.remove(id);
    uint8_t *decoded = nullptr;
    size_t decodedLen = 0;
    if (p2pp_base64url_decode(encoded.constData(), &decoded, &decodedLen) != 0) {
        error = QStringLiteral("invalid reassembled sync payload");
        return false;
    }
    completeState = QByteArray(reinterpret_cast<const char *>(decoded),
                               static_cast<int>(decodedLen));
    free(decoded);
    complete = true;
    return true;
}

QByteArray OwnDeviceSyncCodec::serializeState(const OwnDeviceSyncState &state)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("v"), 1);
    if (!state.fromDevice.isEmpty())
        obj.insert(QStringLiteral("from_device"), state.fromDevice);
    if (!state.profileName.isEmpty())
        obj.insert(QStringLiteral("profile_name"), state.profileName);
    obj.insert(QStringLiteral("contacts"), state.contacts);
    QJsonObject rs;
    for (auto it = state.readState.constBegin(); it != state.readState.constEnd(); ++it)
        rs.insert(it.key(), static_cast<qint64>(it.value()));
    obj.insert(QStringLiteral("read_state"), rs);
    obj.insert(QStringLiteral("messages"), state.messages);
    obj.insert(QStringLiteral("endorsements"), state.endorsements);
    if (!state.retention.isEmpty())
        obj.insert(QStringLiteral("retention"), state.retention);
    if (state.hasRetentionInventory || !state.retentionInventory.isEmpty())
        obj.insert(QStringLiteral("retention_inventory"), state.retentionInventory);
    if (state.hasAiSync || !state.aiSync.isEmpty())
        obj.insert(QStringLiteral("ai_sync"), state.aiSync);
    if (!state.removedContacts.isEmpty()) {
        QJsonArray removed;
        for (const QString &pk : state.removedContacts)
            removed.append(pk);
        obj.insert(QStringLiteral("removed_contacts"), removed);
    }
    if (state.hasPeerPolicy || !state.peerPolicy.isEmpty())
        obj.insert(QStringLiteral("peer_policy"), state.peerPolicy);
    if (state.hasChannels)
        obj.insert(QStringLiteral("channels"), state.channels);
    if (state.hasFollowRecords)
        obj.insert(QStringLiteral("follow_records"), state.followRecords);
    if (state.hasChannelBlocks)
        obj.insert(QStringLiteral("channel_blocks"), state.channelBlocks);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

bool OwnDeviceSyncCodec::parseState(const QByteArray &json, OwnDeviceSyncState &out,
                                    QString &error)
{
    error.clear();
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("invalid sync state JSON");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("v")).toInt(0) != 1) {
        error = QStringLiteral("unsupported sync state version");
        return false;
    }
    OwnDeviceSyncState state;
    state.fromDevice = lowerHex(obj.value(QStringLiteral("from_device")).toString());
    state.profileName = obj.value(QStringLiteral("profile_name")).toString();
    for (const QJsonValue &cv : obj.value(QStringLiteral("contacts")).toArray()) {
        if (!cv.isObject())
            continue;
        const QJsonObject c = cv.toObject();
        const QString pk = lowerHex(c.value(QStringLiteral("pk")).toString());
        if (!isHexString(pk, 64))
            continue;
        QJsonObject clean;
        clean.insert(QStringLiteral("pk"), pk);
        clean.insert(QStringLiteral("name"), c.value(QStringLiteral("name")).toString());
        clean.insert(QStringLiteral("auto_download"),
                     c.value(QStringLiteral("auto_download")).toBool(false));
        state.contacts.append(clean);
    }
    const QJsonObject rs = obj.value(QStringLiteral("read_state")).toObject();
    for (auto it = rs.constBegin(); it != rs.constEnd(); ++it) {
        const QString pk = lowerHex(it.key());
        if (!isHexString(pk, 64))
            continue;
        const quint64 ts = jsonUInt(it.value());
        if (ts > 0)
            state.readState.insert(pk, ts);
    }
    for (const QJsonValue &mv : obj.value(QStringLiteral("messages")).toArray()) {
        if (!mv.isObject())
            continue;
        const QJsonObject m = mv.toObject();
        const QString peer = lowerHex(m.value(QStringLiteral("peer")).toString());
        if (!isHexString(peer, 64))
            continue;
        QJsonObject clean;
        clean.insert(QStringLiteral("ts"),
                     static_cast<qint64>(jsonUInt(m.value(QStringLiteral("ts")))));
        clean.insert(QStringLiteral("peer"), peer);
        clean.insert(QStringLiteral("text"), m.value(QStringLiteral("text")).toString());
        clean.insert(QStringLiteral("outgoing"),
                     m.value(QStringLiteral("outgoing")).toBool(false));
        state.messages.append(clean);
    }
    for (const QJsonValue &ev : obj.value(QStringLiteral("endorsements")).toArray()) {
        if (ev.isObject())
            state.endorsements.append(ev);
    }
    if (obj.value(QStringLiteral("retention")).isObject())
        state.retention = obj.value(QStringLiteral("retention")).toObject();
    if (obj.value(QStringLiteral("retention_inventory")).isObject()) {
        state.retentionInventory =
            obj.value(QStringLiteral("retention_inventory")).toObject();
        state.hasRetentionInventory = true;
    }
    if (obj.value(QStringLiteral("ai_sync")).isObject()) {
        state.aiSync = obj.value(QStringLiteral("ai_sync")).toObject();
        state.hasAiSync = true;
    }
    for (const QJsonValue &rv : obj.value(QStringLiteral("removed_contacts")).toArray()) {
        if (!rv.isString())
            continue;
        const QString pk = lowerHex(rv.toString());
        if (isHexString(pk, 64))
            state.removedContacts.append(pk);
    }
    if (obj.value(QStringLiteral("peer_policy")).isObject()) {
        state.peerPolicy = obj.value(QStringLiteral("peer_policy")).toObject();
        state.hasPeerPolicy = true;
    }
    if (obj.contains(QStringLiteral("channels"))) {
        state.channels = obj.value(QStringLiteral("channels")).toArray();
        state.hasChannels = true;
    }
    if (obj.contains(QStringLiteral("follow_records"))) {
        state.followRecords = obj.value(QStringLiteral("follow_records")).toArray();
        state.hasFollowRecords = true;
    }
    if (obj.contains(QStringLiteral("channel_blocks"))) {
        state.channelBlocks = obj.value(QStringLiteral("channel_blocks")).toArray();
        state.hasChannelBlocks = true;
    }
    out = state;
    return true;
}

bool OwnDeviceSyncCodec::sealToEncPk(const QByteArray &encPk,
                                     const QByteArray &plain,
                                     QByteArray &ciphertext)
{
    if (encPk.size() != 32 || sodium_init() < 0)
        return false;
    ciphertext.resize(plain.size() + crypto_box_SEALBYTES);
    if (crypto_box_seal(
            reinterpret_cast<unsigned char *>(ciphertext.data()),
            reinterpret_cast<const unsigned char *>(plain.constData()),
            static_cast<unsigned long long>(plain.size()),
            reinterpret_cast<const unsigned char *>(encPk.constData())) != 0) {
        ciphertext.clear();
        return false;
    }
    return true;
}
