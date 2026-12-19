#ifndef PEERIA_APP_CONTROLLER_H
#define PEERIA_APP_CONTROLLER_H

#include <QObject>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVariantList>
#include <QVariantMap>
#include "core_thread.h"
#include "p2pp_compat.h"
#include "torrent_model.h"
#include "contact_model.h"
#include "feed_model.h"
#include "conversation_model.h"

class QTimer;
class QJsonObject;

/* Bridges the C core daemon (through CoreThread) to the QML user interface. */
class AppController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString identityPkHex READ identityPkHex NOTIFY identityPkHexChanged)
    Q_PROPERTY(QString devicePkHex READ devicePkHex NOTIFY identityPkHexChanged)
    Q_PROPERTY(bool delegatedDevice READ delegatedDevice NOTIFY identityPkHexChanged)
    Q_PROPERTY(int deviceCertDaysLeft READ deviceCertDaysLeft NOTIFY identityPkHexChanged)
    Q_PROPERTY(bool deviceCertExpiringSoon READ deviceCertExpiringSoon NOTIFY identityPkHexChanged)
    Q_PROPERTY(QString deviceCertSerial READ deviceCertSerial NOTIFY identityPkHexChanged)
    Q_PROPERTY(QString profileName READ profileName NOTIFY profileNameChanged)
    Q_PROPERTY(QString profileMagnet READ profileMagnet NOTIFY profileMagnetChanged)
    Q_PROPERTY(bool profilePublished READ profilePublished NOTIFY profilePublishedChanged)
    Q_PROPERTY(QString profileEntryId READ profileEntryId NOTIFY profilePublishedChanged)
    Q_PROPERTY(bool autoShareEnabled READ autoShareEnabled NOTIFY autoShareChanged)
    Q_PROPERTY(QString autoShareFolder READ autoShareFolder NOTIFY autoShareChanged)
    Q_PROPERTY(bool autoShareRecursive READ autoShareRecursive NOTIFY autoShareChanged)
    Q_PROPERTY(int dhtGood READ dhtGood NOTIFY networkStatsChanged)
    Q_PROPERTY(int peerCount READ peerCount NOTIFY networkStatsChanged)
    Q_PROPERTY(QString currentPeerPk READ currentPeerPk NOTIFY currentPeerChanged)
    Q_PROPERTY(QString currentPeerName READ currentPeerName NOTIFY currentPeerChanged)
    Q_PROPERTY(int unreadTotal READ unreadTotal NOTIFY unreadTotalChanged)
    Q_PROPERTY(int ownEndorsementCount READ ownEndorsementCount NOTIFY endorsementsChanged)
    Q_PROPERTY(bool daemonReady READ daemonReady NOTIFY daemonReadyChanged)
    Q_PROPERTY(QVariantList sharedMedia READ sharedMedia NOTIFY sharedMediaChanged)

public:
    explicit AppController(QObject *parent = nullptr);
    ~AppController() override;

    TorrentModel *torrents() const { return m_torrents; }
    ContactModel *contacts() const { return m_contacts; }
    FeedModel *feed() const { return m_feed; }
    ConversationModel *conversation() const { return m_conversation; }

    QString identityPkHex() const { return m_identityPkHex; }
    QString devicePkHex() const { return m_devicePkHex; }
    bool delegatedDevice() const { return m_delegatedDevice; }
    int deviceCertDaysLeft() const { return m_deviceCertDaysLeft; }
    bool deviceCertExpiringSoon() const {
        return m_deviceCertDaysLeft > 0 && m_deviceCertDaysLeft <= 90;
    }
    QString deviceCertSerial() const { return m_deviceCertSerial; }
    QString profileName() const { return m_profileName; }
    QString profileMagnet() const { return m_profileMagnet; }
    bool profilePublished() const { return m_profilePublished; }
    QString profileEntryId() const { return m_profileEntryId; }
    bool autoShareEnabled() const { return m_autoShareEnabled; }
    QString autoShareFolder() const { return m_autoShareFolder; }
    bool autoShareRecursive() const { return m_autoShareRecursive; }
    int dhtGood() const { return m_dhtGood; }
    int peerCount() const { return m_peerCount; }
    QString currentPeerPk() const { return m_currentPeerPk; }
    QString currentPeerName() const { return m_currentPeerName; }
    int unreadTotal() const { return m_unreadTotal; }
    int ownEndorsementCount() const { return m_ownEndorsementCount; }
    bool daemonReady() const { return m_daemonReady; }
    QVariantList sharedMedia() const { return m_sharedMedia; }

    Q_INVOKABLE void shareFile(const QString &path, const QString &name);
    Q_INVOKABLE void createPost(const QString &text, const QString &path, const QString &name);
    Q_INVOKABLE void createPostAdvanced(const QString &text, const QString &path,
                                        const QString &name,
                                        const QStringList &attachMediaInfohashes,
                                        const QStringList &attachPostIds,
                                        const QString &repostOfId);
    Q_INVOKABLE void reactToPost(const QString &postId, const QString &infohash,
                                 const QString &authorPk, const QString &reaction,
                                 bool remove);
    Q_INVOKABLE void addDownloadMagnet(const QString &magnet);
    Q_INVOKABLE void downloadMedia(const QString &infohash, const QString &name,
                                   const QString &senderPkHex);
    Q_INVOKABLE void fetchCatalogMedia(const QString &collection, const QString &path);
    Q_INVOKABLE void removeTorrent(const QString &infohash);
    Q_INVOKABLE void openLocalPath(const QString &path);
    Q_INVOKABLE QVariantMap localMediaPreview(const QString &path, const QString &name) const;

    Q_INVOKABLE void addContact(const QString &pkHex, const QString &name, bool autoDownload);
    Q_INVOKABLE void editContact(const QString &pkHex, const QString &name, bool autoDownload);
    Q_INVOKABLE void removeContact(const QString &pkHex);
    Q_INVOKABLE void setTorrentPinned(const QString &infohash, bool pinned);
    Q_INVOKABLE bool isTorrentPinned(const QString &infohash) const;
    Q_INVOKABLE QVariantList search(const QString &query, int limit = 40) const;
    Q_INVOKABLE void createEndorsement(const QString &pkHex,
                                       const QString &nameClaim,
                                       const QString &roleClaim,
                                       const QString &note);
    Q_INVOKABLE void withdrawEndorsement(const QString &endorsementId);

    Q_INVOKABLE void selectConversation(const QString &pkHex);
    Q_INVOKABLE void sendMessage(const QString &text);
    Q_INVOKABLE void sendMessageWithMedia(const QString &text, const QString &path,
                                          const QString &name);

    Q_INVOKABLE void updateProfileName(const QString &name);
    Q_INVOKABLE void publishProfile();
    Q_INVOKABLE void regenerateIdentity();
    Q_INVOKABLE void setAutoShare(bool enabled, const QString &folder, bool recursive);
    Q_INVOKABLE void copyText(const QString &text);
    Q_INVOKABLE void showToast(const QString &message) { toast(message); }

signals:
    void identityPkHexChanged();
    void profileNameChanged();
    void profileMagnetChanged();
    void profilePublishedChanged();
    void autoShareChanged();
    void networkStatsChanged();
    void currentPeerChanged();
    void unreadTotalChanged();
    void endorsementsChanged();
    void daemonReadyChanged();
    void sharedMediaChanged();
    void notificationRequested(const QString &title, const QString &body);
    void toastRequested(const QString &message);
    void shareResult(const QString &magnet, const QString &error);
    void postShared();
    void conversationReset();

private slots:
    void onDaemonReady();
    void onContactsLoaded(const QVector<ContactEntry> &contacts);
    void onTorrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                            const QString &name, quint64 size);
    void onMessageReceived(const QByteArray &senderPk, const QString &msg);
    void onPeerConnected(const QString &peerId);
    void onPeerDisconnected(const QString &peerId);
    void onDhtStatsUpdated(int good, int dubious, int cached, int incoming);
    void onErrorOccurred(const QString &error);
    void refreshFeed();
    void catalogTick();

private:
    struct StoredMessage {
        QString peerPkHex;
        QString text; /* raw wire payload (plain text or structured JSON) */
        QString timestamp;
        QString status; /* sending | sent | failed (outgoing) */
        bool outgoing = false;
    };

    struct PostStatsRecord {
        QString authorPk;
        QString infohash;
        QSet<QString> seen;
        QHash<QString, QString> reactions; /* pk -> emoji */
        QSet<QString> reshares;
        int remoteSeen = 0;
        int remoteReacted = 0;
        int remoteReshares = 0;
        QHash<QString, int> remoteReactions;
        bool hasRemote = false;
        QString myReaction;
        bool seenSent = false;
        bool resharedByMe = false;
    };

    void rebuildConversation();
    void updateUnreadTotal();
    void requestMediaFetch(const QString &senderPkHex, const QString &infohash,
                           const QString &name);
    void loadPostStats();
    void savePostStats() const;
    void loadEndorsements();
    void loadPins();
    void savePins() const;
    void saveEndorsements() const;
    void applyEndorsementToken(const QString &token, const QString &withdrawalToken);
    void refreshEndorsementSummary();
    QVariantMap statsMapForPost(const FeedPost &post);
    void fillPostStats(FeedPost &post);
    void sendSeenEventsForPosts(const QVector<FeedPost> &posts);
    bool handlePostProtocolEvent(const QString &senderPkHex, const QString &raw);
    void sendProtocolEvent(const QString &peerPkHex, const QJsonObject &event);
    void broadcastPostStats(const QString &postId);
    void refreshPostStatsInModel(const QString &postId);
    void toast(const QString &message) { emit toastRequested(message); }
    static QString cleanDisplayName(const QString &pkHex, const QString &name);

    TorrentModel *m_torrents = nullptr;
    ContactModel *m_contacts = nullptr;
    FeedModel *m_feed = nullptr;
    ConversationModel *m_conversation = nullptr;
    CoreThread *m_core = nullptr;
    QTimer *m_feedTimer = nullptr;
    QTimer *m_catalogTimer = nullptr;
    QVariantList m_sharedMedia;
    QHash<QString, QVariantMap> m_catalogMediaRefs;

    QHash<QString, QString> m_contactNames;
    QSet<QString> m_pins;
    QVector<StoredMessage> m_messages;
    QHash<QString, int> m_unread;
    QHash<QString, QVariantMap> m_torrentMedia;
    QHash<QString, QVariantMap> m_messageMediaInfo;
    QSet<QString> m_requestedMedia;
    QHash<QString, PostStatsRecord> m_postStats;

    struct EndorsementRecord {
        QString token;
        QString withdrawalToken;
    };
    QHash<QString, EndorsementRecord> m_endorsements;
    int m_ownEndorsementCount = 0;

    QString m_dataDir;
    QString m_identityPkHex;
    QString m_devicePkHex;
    bool m_delegatedDevice = false;
    int m_deviceCertDaysLeft = 0;
    QString m_deviceCertSerial;
    QString m_profileName;
    QString m_profileMagnet;
    bool m_profilePublished = false;
    QString m_profileEntryId;
    bool m_autoShareEnabled = false;
    QString m_autoShareFolder;
    bool m_autoShareRecursive = false;
    int m_dhtGood = 0;
    int m_peerCount = 0;
    QString m_currentPeerPk;
    QString m_currentPeerName;
    int m_unreadTotal = 0;
    bool m_daemonReady = false;
    bool m_feedPending = false;
    uint64_t m_profileSeq = 0;
};

#endif
