#ifndef PEERIA_OWN_DEVICE_SYNC_H
#define PEERIA_OWN_DEVICE_SYNC_H

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

/* Shared codec for desktop app-side encrypted own-device sync:
   - binary-safe verification of signed envelopes (directory/sync payloads)
   - root-signed device directory verification
   - chunked encrypted sync state assembly / serialization
   - sealing state chunks to linked device certificates */
struct OwnDeviceDirectoryEntry {
    QString certToken;
    QString name;
    QString kind;
    QString devicePk;
    QString serial;
    QByteArray encPk;
    quint64 issuedAt = 0;
    quint64 expiresAt = 0;
    bool revoked = false;
};

struct OwnDeviceDirectoryState {
    QString identityPk;
    QString rootPk;
    quint64 revision = 0;
    quint64 issuedAt = 0;
    QStringList rootChain;
    QVector<OwnDeviceDirectoryEntry> devices;
    QStringList revokedSerials;
    QByteArray rawJson;
    bool valid = false;
};

struct OwnDeviceSyncState {
    QString profileName;
    QJsonArray contacts;
    QHash<QString, quint64> readState;
    QJsonArray messages;
    QJsonArray endorsements;
    QJsonObject retention;
    QJsonObject retentionInventory;
    QJsonObject aiSync;
    QString fromDevice;
    QStringList removedContacts;
    QJsonObject peerPolicy;
    QJsonArray channels;
    QJsonArray followRecords;
    QJsonArray channelBlocks;
    bool hasPeerPolicy = false;
    bool hasChannels = false;
    bool hasFollowRecords = false;
    bool hasChannelBlocks = false;
    bool hasRetentionInventory = false;
    bool hasAiSync = false;
};

struct OwnDeviceSyncChunkAssembly {
    int parts = 0;
    QVector<QByteArray> chunks;
    QVector<bool> present;
    qint64 updatedAt = 0;
};

using OwnDeviceSyncChunkMap = QHash<QString, OwnDeviceSyncChunkAssembly>;

class OwnDeviceSyncCodec {
public:
    static bool looksLikeEnvelope(const QByteArray &raw);

    static bool verifySignedEnvelope(const QByteArray &rawEnvelope,
                                     QString &kind, QString &author,
                                     QString &rootPk, QByteArray &payload,
                                     QString &error);

    static QByteArray deviceDirectorySigningBytes(
        const OwnDeviceDirectoryState &dir);
    static bool verifyDeviceDirectory(const QByteArray &rawJson,
                                      const QString &expectedIdentityPk,
                                      OwnDeviceDirectoryState &out,
                                      QString &error);

    static QVector<QByteArray> encodeSyncChunks(const QByteArray &stateJson);
    static bool acceptSealedChunk(const QByteArray &plainChunk,
                                  OwnDeviceSyncChunkMap &assembly,
                                  QByteArray &completeState,
                                  bool &complete, QString &error);

    static QByteArray serializeState(const OwnDeviceSyncState &state);
    static bool parseState(const QByteArray &json, OwnDeviceSyncState &out,
                           QString &error);

    static bool sealToEncPk(const QByteArray &encPk, const QByteArray &plain,
                            QByteArray &ciphertext);
};

#endif
