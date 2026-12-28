#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVector>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cstdlib>
#include <vector>

#include <sodium.h>

#include "own_device_sync.h"
extern "C" {
#include "p2pp/identity.h"
}

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {

QString hexOf(const unsigned char *data, size_t len)
{
    return QString::fromLatin1(QByteArray(
        reinterpret_cast<const char *>(data), static_cast<int>(len)).toHex());
}

void makeKeypair(unsigned char pk[32], unsigned char sk[64], unsigned char fill)
{
    unsigned char seed[32];
    std::memset(seed, fill, sizeof(seed));
    crypto_sign_seed_keypair(pk, sk, seed);
    sodium_memzero(seed, sizeof(seed));
}

QByteArray signEnvelope(const QString &kind, const QString &authorHex,
                        const QString &rootHex, const QByteArray &certToken,
                        const QByteArray &payload, const unsigned char sk[64])
{
    char *bytes = nullptr;
    size_t bytesLen = 0;
    if (p2pp_envelope_signing_bytes(
            kind.toUtf8().constData(), authorHex.toLatin1().constData(),
            rootHex.toLatin1().constData(), certToken.constData(),
            reinterpret_cast<const uint8_t *>(payload.constData()),
            static_cast<size_t>(payload.size()), &bytes, &bytesLen) != 0)
        return QByteArray();
    unsigned char sig[64];
    crypto_sign_detached(sig, nullptr,
                         reinterpret_cast<const unsigned char *>(bytes),
                         bytesLen, sk);
    free(bytes);
    char *b64 = p2pp_base64url_encode(
        reinterpret_cast<const uint8_t *>(payload.constData()),
        static_cast<size_t>(payload.size()));
    QJsonObject env;
    env.insert(QStringLiteral("peeria_envelope"), 1);
    env.insert(QStringLiteral("kind"), kind);
    env.insert(QStringLiteral("author"), authorHex);
    env.insert(QStringLiteral("root_pk"), rootHex);
    env.insert(QStringLiteral("device_cert"), QString::fromUtf8(certToken));
    env.insert(QStringLiteral("root_chain"), QJsonArray());
    env.insert(QStringLiteral("payload"), QString::fromUtf8(b64));
    env.insert(QStringLiteral("sig_alg"), QStringLiteral("ed25519"));
    env.insert(QStringLiteral("sig"),
               hexOf(sig, sizeof(sig)));
    free(b64);
    return QJsonDocument(env).toJson(QJsonDocument::Compact);
}

QByteArray directoryJson(const OwnDeviceDirectoryState &dir,
                         const unsigned char rootSk[64])
{
    QJsonArray chain;
    for (const QString &tok : dir.rootChain)
        chain.append(tok);
    QJsonArray devices;
    for (const OwnDeviceDirectoryEntry &e : dir.devices) {
        QJsonObject d;
        d.insert(QStringLiteral("cert"), e.certToken);
        d.insert(QStringLiteral("name"), e.name);
        d.insert(QStringLiteral("kind"), e.kind);
        d.insert(QStringLiteral("device_pk"), e.devicePk);
        d.insert(QStringLiteral("serial"), e.serial);
        d.insert(QStringLiteral("issued_at"), static_cast<double>(e.issuedAt));
        d.insert(QStringLiteral("expires_at"), static_cast<double>(e.expiresAt));
        d.insert(QStringLiteral("revoked"), e.revoked);
        d.insert(QStringLiteral("revoked_at"), 0);
        devices.append(d);
    }
    QJsonArray revoked;
    for (const QString &s : dir.revokedSerials)
        revoked.append(s);
    const QByteArray bytes = OwnDeviceSyncCodec::deviceDirectorySigningBytes(dir);
    unsigned char sig[64];
    crypto_sign_detached(sig, nullptr,
                         reinterpret_cast<const unsigned char *>(bytes.constData()),
                         static_cast<unsigned long long>(bytes.size()), rootSk);
    QJsonObject root;
    root.insert(QStringLiteral("v"), 1);
    root.insert(QStringLiteral("identity_pk"), dir.identityPk);
    root.insert(QStringLiteral("root_pk"), dir.rootPk);
    root.insert(QStringLiteral("revision"), static_cast<double>(dir.revision));
    root.insert(QStringLiteral("issued_at"), static_cast<double>(dir.issuedAt));
    root.insert(QStringLiteral("root_chain"), chain);
    root.insert(QStringLiteral("devices"), devices);
    root.insert(QStringLiteral("revoked_serials"), revoked);
    root.insert(QStringLiteral("sig_alg"), QStringLiteral("ed25519"));
    root.insert(QStringLiteral("sig"), hexOf(sig, sizeof(sig)));
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

} // namespace

int main()
{
    if (sodium_init() < 0) {
        std::fprintf(stderr, "FAIL: sodium_init\n");
        return 1;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char rootPk[32], rootSk[64];
    unsigned char devPk[32], devSk[64];
    makeKeypair(rootPk, rootSk, 0x11);
    makeKeypair(devPk, devSk, 0x22);
    const QString identityHex = hexOf(rootPk, 32);
    const QString rootHex = identityHex;
    const QString devHex = hexOf(devPk, 32);

    p2pp_device_cert_t primaryCert;
    CHECK(p2pp_device_cert_make_primary(&primaryCert, rootSk, "Primary", now - 5) == 0,
          "primary device certificate created");
    char *primaryTokPtr = p2pp_device_cert_to_token(&primaryCert);
    CHECK(primaryTokPtr != nullptr, "primary certificate token encoded");
    const QByteArray primaryTok(primaryTokPtr ? primaryTokPtr : "");
    free(primaryTokPtr);

    p2pp_device_cert_t devCert;
    std::memset(&devCert, 0, sizeof(devCert));
    std::snprintf(devCert.root_alg, sizeof(devCert.root_alg), "%s", P2PP_ALG_ED25519);
    std::memcpy(devCert.root_pk, rootPk, 32);
    std::snprintf(devCert.device_alg, sizeof(devCert.device_alg), "%s", P2PP_ALG_ED25519);
    std::memcpy(devCert.device_pk, devPk, 32);
    std::snprintf(devCert.enc_alg, sizeof(devCert.enc_alg), "%s", P2PP_ALG_X25519);
    CHECK(crypto_sign_ed25519_pk_to_curve25519(devCert.enc_pk, devPk) == 0,
          "delegated encryption key derived");
    std::snprintf(devCert.name, sizeof(devCert.name), "%s", "Desktop");
    std::snprintf(devCert.kind, sizeof(devCert.kind), "%s", "desktop");
    std::snprintf(devCert.capabilities, sizeof(devCert.capabilities), "%s",
                  "control,endorse,message,post,profile,react,sync");
    devCert.issued_at = now - 5;
    devCert.expires_at = now + 3600;
    std::snprintf(devCert.serial, sizeof(devCert.serial), "%s",
                  "0123456789abcdef0123456789abcdef");
    CHECK(p2pp_device_cert_sign(&devCert, rootSk) == 0, "delegated cert signed");
    char *devTokPtr = p2pp_device_cert_to_token(&devCert);
    CHECK(devTokPtr != nullptr, "delegated certificate token encoded");
    const QByteArray devTok(devTokPtr ? devTokPtr : "");
    free(devTokPtr);

    OwnDeviceDirectoryState dir;
    dir.identityPk = identityHex;
    dir.rootPk = rootHex;
    dir.revision = 7;
    dir.issuedAt = now;
    dir.devices.append(OwnDeviceDirectoryEntry{primaryTok, "Primary", "primary",
                                               identityHex, "", QByteArray(), now - 5,
                                               now + 86400, false});
    dir.devices.append(OwnDeviceDirectoryEntry{devTok, "Desktop", "desktop",
                                               devHex, "0123456789abcdef0123456789abcdef",
                                               QByteArray(), now - 5, now + 3600, false});
    const QByteArray rawDir = directoryJson(dir, rootSk);
    OwnDeviceDirectoryState parsedDir;
    QString err;
    CHECK(OwnDeviceSyncCodec::verifyDeviceDirectory(rawDir, identityHex, parsedDir, err),
          "root-signed device directory verifies");
    CHECK(parsedDir.devices.size() == 2 &&
          parsedDir.devices[1].devicePk == devHex &&
          parsedDir.devices[1].encPk.size() == 32,
          "verified directory exposes device keys and encryption keys");
    QByteArray tamperedDir = rawDir;
    tamperedDir.replace("\"revision\":7", "\"revision\":8");
    CHECK(!OwnDeviceSyncCodec::verifyDeviceDirectory(tamperedDir, identityHex, parsedDir, err),
          "tampered device directory is rejected");
    CHECK(!OwnDeviceSyncCodec::verifyDeviceDirectory(rawDir,
                                                     QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
                                                     parsedDir, err),
          "device directory for another identity is rejected");

    QByteArray binaryPayload = QByteArray::fromHex("00010200fffe7f8081");
    const QByteArray envRaw = signEnvelope(QStringLiteral("sync"), identityHex,
                                           rootHex, devTok, binaryPayload, devSk);
    QString kind, author, rootOut, error;
    QByteArray decodedPayload;
    CHECK(OwnDeviceSyncCodec::verifySignedEnvelope(envRaw, kind, author, rootOut,
                                                   decodedPayload, error),
          "binary signed sync envelope verifies");
    CHECK(kind == QLatin1String("sync") && author == identityHex &&
          rootOut == rootHex && decodedPayload == binaryPayload,
          "binary envelope preserves NUL bytes and payload exactly");
    QByteArray tamperedEnv = envRaw;
    const int payloadPos = tamperedEnv.indexOf("\"payload\":\"");
    if (payloadPos >= 0)
        tamperedEnv[payloadPos + 11] = tamperedEnv[payloadPos + 11] == 'A' ? 'B' : 'A';
    CHECK(!OwnDeviceSyncCodec::verifySignedEnvelope(tamperedEnv, kind, author, rootOut,
                                                    decodedPayload, error),
          "tampered signed envelope is rejected");

    OwnDeviceSyncState state;
    state.fromDevice = devHex;
    state.profileName = QStringLiteral("Synced Profile");
    state.readState.insert(devHex, now);
    state.removedContacts.append(devHex);
    for (int i = 0; i < 120; ++i) {
        QJsonObject c;
        c.insert(QStringLiteral("pk"), devHex);
        c.insert(QStringLiteral("name"), QString::number(i));
        c.insert(QStringLiteral("auto_download"), (i % 2) == 0);
        state.contacts.append(c);
        QJsonObject m;
        m.insert(QStringLiteral("ts"), static_cast<qint64>(now + i));
        m.insert(QStringLiteral("peer"), devHex);
        m.insert(QStringLiteral("text"), QStringLiteral("message %1 with padding").arg(i));
        m.insert(QStringLiteral("outgoing"), (i % 3) == 0);
        state.messages.append(m);
    }
    QJsonObject endorsement;
    endorsement.insert(QStringLiteral("token"), QStringLiteral("peeria-endorsement-v1.x"));
    endorsement.insert(QStringLiteral("withdrawal_token"), QString());
    state.endorsements.append(endorsement);
    QJsonObject retention;
    retention.insert(QStringLiteral("v"), 1);
    retention.insert(QStringLiteral("updated_at"), static_cast<qint64>(now));
    QJsonObject policy;
    policy.insert(QStringLiteral("auto_fetch_on_comment"), false);
    retention.insert(QStringLiteral("policy"), policy);
    state.retention = retention;
    QJsonObject inventory;
    inventory.insert(QStringLiteral("role"), QStringLiteral("opportunistic"));
    inventory.insert(QStringLiteral("used_bytes"), 123);
    state.retentionInventory = inventory;
    state.hasRetentionInventory = true;
    QJsonObject aiSync;
    aiSync.insert(QStringLiteral("v"), 1);
    aiSync.insert(QStringLiteral("chat"), QJsonObject{
        {QStringLiteral("updated_at"), 42},
        {QStringLiteral("messages"), QJsonArray{QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("synced AI chat")}}}}});
    state.aiSync = aiSync;
    state.hasAiSync = true;
    const QByteArray stateJson = OwnDeviceSyncCodec::serializeState(state);
    CHECK(stateJson.contains("ai_sync") &&
              !stateJson.contains("api_key") &&
              !stateJson.contains("sk-"),
          "own-device sync serializes AI sync state without provider keys");
    const QVector<QByteArray> chunks = OwnDeviceSyncCodec::encodeSyncChunks(stateJson);
    CHECK(chunks.size() > 1, "large sync state is chunked");
    OwnDeviceSyncChunkMap assembly;
    QByteArray complete;
    bool isComplete = false;
    for (int i = chunks.size() - 1; i >= 0; --i) {
        CHECK(OwnDeviceSyncCodec::acceptSealedChunk(chunks.at(i), assembly,
                                                    complete, isComplete, error),
              "sync chunk accepted");
        if (i > 0)
            CHECK(!isComplete, "chunked sync state waits for all parts");
    }
    CHECK(isComplete && complete == stateJson,
          "out-of-order sync chunks reassemble to original state");
    OwnDeviceSyncState parsedState;
    CHECK(OwnDeviceSyncCodec::parseState(complete, parsedState, error),
          "reassembled sync state parses");
    CHECK(parsedState.profileName == state.profileName &&
          parsedState.messages.size() == 120 &&
          parsedState.contacts.size() == 120 &&
          parsedState.readState.value(devHex) == now &&
          parsedState.endorsements.size() == 1 &&
          parsedState.removedContacts.size() == 1 &&
          parsedState.retention.value(QStringLiteral("policy")).toObject()
                  .value(QStringLiteral("auto_fetch_on_comment")).toBool(true) == false &&
          static_cast<qint64>(parsedState.retention.value(QStringLiteral("updated_at")).toDouble()) == now &&
          parsedState.fromDevice == devHex &&
          parsedState.hasRetentionInventory &&
          parsedState.retentionInventory.value(QStringLiteral("role")).toString() ==
              QStringLiteral("opportunistic") &&
          parsedState.retentionInventory.value(QStringLiteral("used_bytes")).toInt() == 123 &&
          parsedState.hasAiSync &&
          parsedState.aiSync.value(QStringLiteral("chat")).toObject()
                  .value(QStringLiteral("messages")).toArray().at(0).toObject()
                  .value(QStringLiteral("content")).toString() ==
              QStringLiteral("synced AI chat"),
          "parsed sync state preserves contacts/messages/read-state/endorsements/retention/inventory/AI");

    const QByteArray smallJson = OwnDeviceSyncCodec::serializeState(OwnDeviceSyncState{});
    const QVector<QByteArray> oneChunk = OwnDeviceSyncCodec::encodeSyncChunks(smallJson);
    CHECK(oneChunk.size() == 1 && oneChunk.first() == smallJson,
          "small sync state is sent as a single unchunked payload");
    OwnDeviceSyncChunkMap smallAssembly;
    isComplete = false;
    CHECK(OwnDeviceSyncCodec::acceptSealedChunk(oneChunk.first(), smallAssembly,
                                                complete, isComplete, error) &&
          isComplete && complete == smallJson,
          "single-part sync state completes directly");
    CHECK(!OwnDeviceSyncCodec::acceptSealedChunk(QByteArray("not-json"), assembly,
                                                 complete, isComplete, error),
          "malformed sync chunk is rejected");

    {
        OwnDeviceSyncState privateState;
        privateState.peerPolicy = QJsonObject{
            {QStringLiteral("message_policy"), QStringLiteral("friends")},
            {QStringLiteral("comment_policy"), QStringLiteral("followers")},
            {QStringLiteral("allow_conversation"), QJsonArray{devHex}},
            {QStringLiteral("blocked"), QJsonArray{}},
            {QStringLiteral("updated_at"), 1234}};
        privateState.hasPeerPolicy = true;
        privateState.channels = QJsonArray{QJsonObject{
            {QStringLiteral("tag"), QStringLiteral("peeria")},
            {QStringLiteral("include_in_main_feed"), true},
            {QStringLiteral("muted"), false}}};
        privateState.hasChannels = true;
        privateState.followRecords = QJsonArray{QJsonObject{
            {QStringLiteral("follower"), devHex},
            {QStringLiteral("followee"), QString(64, QLatin1Char('b'))},
            {QStringLiteral("action"), QStringLiteral("follow")},
            {QStringLiteral("seq"), 1},
            {QStringLiteral("raw"), QStringLiteral("{}")}}};
        privateState.hasFollowRecords = true;
        const QByteArray encoded =
            OwnDeviceSyncCodec::serializeState(privateState);
        OwnDeviceSyncState parsedPrivate;
        CHECK(OwnDeviceSyncCodec::parseState(encoded, parsedPrivate, error) &&
              parsedPrivate.hasPeerPolicy && parsedPrivate.hasChannels &&
              parsedPrivate.hasFollowRecords &&
              parsedPrivate.peerPolicy.value(QStringLiteral("message_policy"))
                      .toString() == QStringLiteral("friends") &&
              parsedPrivate.channels.size() == 1 &&
              parsedPrivate.channels.at(0).toObject()
                      .value(QStringLiteral("include_in_main_feed")).toBool() &&
              parsedPrivate.followRecords.size() == 1,
              "sync state preserves private peer policies, channel subscriptions and follow records");
    }

    unsigned char encPk[crypto_box_PUBLICKEYBYTES];
    unsigned char encSk[crypto_box_SECRETKEYBYTES];
    crypto_box_keypair(encPk, encSk);
    const QByteArray encPkBytes(reinterpret_cast<const char *>(encPk), sizeof(encPk));
    QByteArray sealed;
    CHECK(OwnDeviceSyncCodec::sealToEncPk(encPkBytes, stateJson, sealed),
          "sync state seals to device encryption key");
    QByteArray opened(stateJson.size(), Qt::Uninitialized);
    CHECK(crypto_box_seal_open(
              reinterpret_cast<unsigned char *>(opened.data()),
              reinterpret_cast<const unsigned char *>(sealed.constData()),
              static_cast<unsigned long long>(sealed.size()), encPk, encSk) == 0 &&
          opened == stateJson,
          "sealed sync state opens with device encryption secret");
    CHECK(!OwnDeviceSyncCodec::sealToEncPk(QByteArray(), stateJson, sealed),
          "sealing rejects invalid recipient key");

    if (g_failures > 0)
        return 1;
    std::printf("test_own_device_sync: all checks passed\n");
    return 0;
}
