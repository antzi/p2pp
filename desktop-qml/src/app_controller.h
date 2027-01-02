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
#include "contact_share_model.h"
#include "feed_model.h"
#include "conversation_model.h"
#include "own_device_sync.h"

class QTimer;
class QJsonObject;
class QNetworkAccessManager;
class VideoPosterCache;
class LinkPreviewService;
class VideoLinkResolver;
class LocalMediaStreamServer;
class WorkerControllerClient;
class ByoVmClient;
class LiveEncoder;
class AiService;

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
    Q_PROPERTY(bool profilePublished READ profilePublished NOTIFY profilePublishedChanged)
    Q_PROPERTY(QString profileEntryId READ profileEntryId NOTIFY profilePublishedChanged)
    Q_PROPERTY(QString contactQrUri READ contactQrUri NOTIFY identityPkHexChanged)
    Q_PROPERTY(QString contactQrDataUrl READ contactQrDataUrl NOTIFY identityPkHexChanged)
    Q_PROPERTY(bool autoShareEnabled READ autoShareEnabled NOTIFY autoShareChanged)
    Q_PROPERTY(QString autoShareFolder READ autoShareFolder NOTIFY autoShareChanged)
    Q_PROPERTY(bool autoShareRecursive READ autoShareRecursive NOTIFY autoShareChanged)
    Q_PROPERTY(int dhtGood READ dhtGood NOTIFY networkStatsChanged)
    Q_PROPERTY(int peerCount READ peerCount NOTIFY networkStatsChanged)
    Q_PROPERTY(QString currentPeerPk READ currentPeerPk NOTIFY currentPeerChanged)
    Q_PROPERTY(QString currentPeerName READ currentPeerName NOTIFY currentPeerChanged)
    Q_PROPERTY(bool currentPeerIsContact READ currentPeerIsContact NOTIFY currentPeerChanged)
    Q_PROPERTY(int unreadTotal READ unreadTotal NOTIFY unreadTotalChanged)
    Q_PROPERTY(int ownEndorsementCount READ ownEndorsementCount NOTIFY endorsementsChanged)
    Q_PROPERTY(QVariantList ownEndorsers READ ownEndorsers NOTIFY endorsementsChanged)
    Q_PROPERTY(bool daemonReady READ daemonReady NOTIFY daemonReadyChanged)
    Q_PROPERTY(QVariantList sharedMedia READ sharedMedia NOTIFY sharedMediaChanged)
    Q_PROPERTY(bool linkPreviewsEnabled READ linkPreviewsEnabled NOTIFY linkPreviewsChanged)
    Q_PROPERTY(bool dhtReadOnly READ dhtReadOnly NOTIFY dhtReadOnlyChanged)
    Q_PROPERTY(bool expertMode READ expertMode NOTIFY expertModeChanged)
    Q_PROPERTY(bool iconOnlyButtons READ iconOnlyButtons NOTIFY iconOnlyButtonsChanged)
    Q_PROPERTY(bool discoverableHashtagPosts READ discoverableHashtagPosts NOTIFY discoverabilityChanged)
    Q_PROPERTY(bool searchMessagesEnabled READ searchMessagesEnabled NOTIFY searchMessagesChanged)
    Q_PROPERTY(QVariantList searchResults READ searchResults NOTIFY searchResultsChanged)
    Q_PROPERTY(bool searchBusy READ searchBusy NOTIFY searchBusyChanged)
    Q_PROPERTY(QVariantList channelSubscriptions READ channelSubscriptions NOTIFY channelSubscriptionsChanged)
    Q_PROPERTY(QStringList channelRelays READ channelRelays NOTIFY channelRelaysChanged)
    Q_PROPERTY(QString messagePolicy READ messagePolicy NOTIFY peerPolicyChanged)
    Q_PROPERTY(QString commentPolicy READ commentPolicy NOTIFY peerPolicyChanged)
    Q_PROPERTY(QVariantList allowConversationList READ allowConversationList NOTIFY peerPolicyChanged)
    Q_PROPERTY(QVariantList blockedPeerList READ blockedPeerList NOTIFY peerPolicyChanged)
    Q_PROPERTY(bool currentPeerIsRequest READ currentPeerIsRequest NOTIFY currentPeerChanged)
    Q_PROPERTY(int policyRevision READ policyRevision NOTIFY peerPolicyChanged)
    Q_PROPERTY(int channelCacheLimit READ channelCacheLimit NOTIFY channelCacheLimitChanged)
    Q_PROPERTY(QString channelRelayProxy READ channelRelayProxy NOTIFY channelRelayProxyChanged)
    Q_PROPERTY(int channelRevision READ channelRevision NOTIFY channelRevisionChanged)
    Q_PROPERTY(QString identityAnchor READ identityAnchor NOTIFY identityAnchorChanged)
    Q_PROPERTY(bool anchorMigrationBusy READ anchorMigrationBusy NOTIFY anchorMigrationChanged)
    Q_PROPERTY(QString anchorMigrationStatus READ anchorMigrationStatus NOTIFY anchorMigrationChanged)
    Q_PROPERTY(QString anchorMigrationError READ anchorMigrationError NOTIFY anchorMigrationChanged)
    Q_PROPERTY(bool migrationRestartRequired READ migrationRestartRequired NOTIFY anchorMigrationChanged)
    Q_PROPERTY(bool onboardingRequired READ onboardingRequired NOTIFY onboardingChanged)
    Q_PROPERTY(bool onboardingBusy READ onboardingBusy NOTIFY onboardingChanged)
    Q_PROPERTY(QString onboardingStatus READ onboardingStatus NOTIFY onboardingChanged)
    Q_PROPERTY(QString onboardingError READ onboardingError NOTIFY onboardingChanged)
    Q_PROPERTY(QString primaryLinkStatus READ primaryLinkStatus NOTIFY primaryLinkStatusChanged)
    Q_PROPERTY(bool primaryLinkConnected READ primaryLinkConnected NOTIFY primaryLinkStatusChanged)
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    Q_PROPERTY(bool fDroidBuild READ fDroidBuild CONSTANT)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY versionCheckChanged)
    Q_PROPERTY(QString versionCheckStatus READ versionCheckStatus NOTIFY versionCheckChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY versionCheckChanged)
    Q_PROPERTY(bool versionCheckBusy READ versionCheckBusy NOTIFY versionCheckChanged)
    Q_PROPERTY(QString updateUrl READ updateUrl NOTIFY versionCheckChanged)
    Q_PROPERTY(QString retentionSettingsJson READ retentionSettingsJson NOTIFY retentionSettingsChanged)
    Q_PROPERTY(QString retentionStatus READ retentionStatus NOTIFY retentionSettingsChanged)
    Q_PROPERTY(QString retentionRole READ retentionRole NOTIFY retentionSettingsChanged)
    Q_PROPERTY(QString retentionInventoryJson READ retentionInventoryJson NOTIFY retentionSettingsChanged)
    Q_PROPERTY(QString dataDirectory READ dataDirectory CONSTANT)
    Q_PROPERTY(QString logFile READ logFile CONSTANT)
    Q_PROPERTY(bool liveBroadcastActive READ liveBroadcastActive NOTIFY liveChanged)
    Q_PROPERTY(QString liveBroadcastEventId READ liveBroadcastEventId NOTIFY liveChanged)
    Q_PROPERTY(bool liveBackgroundSeeding READ liveBackgroundSeeding NOTIFY liveSettingsChanged)
    Q_PROPERTY(int liveSeedMaxStorageMb READ liveSeedMaxStorageMb NOTIFY liveSettingsChanged)
    Q_PROPERTY(int liveSeedMaxEvents READ liveSeedMaxEvents NOTIFY liveSettingsChanged)
    Q_PROPERTY(bool aiEnabled READ aiEnabled NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiAllowRemote READ aiAllowRemote NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiSyncEnabled READ aiSyncEnabled NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiUseRelay READ aiUseRelay NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiRelayAvailable READ aiRelayAvailable NOTIFY aiConfigChanged)
    Q_PROPERTY(QString aiEndpoint READ aiEndpoint NOTIFY aiConfigChanged)
    Q_PROPERTY(QString aiModel READ aiModel NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiHasApiKey READ aiHasApiKey NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiReady READ aiReady NOTIFY aiConfigChanged)
    Q_PROPERTY(double aiTemperature READ aiTemperature NOTIFY aiConfigChanged)
    Q_PROPERTY(double aiTopP READ aiTopP NOTIFY aiConfigChanged)
    Q_PROPERTY(QString aiSystemPrompt READ aiSystemPrompt NOTIFY aiConfigChanged)
    Q_PROPERTY(int aiMaxHistoryMessages READ aiMaxHistoryMessages NOTIFY aiConfigChanged)
    Q_PROPERTY(int aiTimeoutMs READ aiTimeoutMs NOTIFY aiConfigChanged)
    Q_PROPERTY(int aiMaxOutputTokens READ aiMaxOutputTokens NOTIFY aiConfigChanged)
    Q_PROPERTY(int aiMaxContextChars READ aiMaxContextChars NOTIFY aiConfigChanged)
    Q_PROPERTY(int aiMaxRequestsPerMinute READ aiMaxRequestsPerMinute NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiRequestActive READ aiRequestActive NOTIFY aiRequestActiveChanged)

public:
    explicit AppController(QObject *parent = nullptr);
    ~AppController() override;

    TorrentModel *torrents() const { return m_torrents; }
    ContactModel *contacts() const { return m_contacts; }
    ContactModel *conversations() const { return m_conversations; }
    ContactShareModel *contactShares() const { return m_contactShares; }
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
    bool profilePublished() const { return m_profilePublished; }
    QString profileEntryId() const { return m_profileEntryId; }
    QString contactQrUri() const;
    QString contactQrDataUrl() const;
    bool autoShareEnabled() const { return m_autoShareEnabled; }
    QString autoShareFolder() const { return m_autoShareFolder; }
    bool autoShareRecursive() const { return m_autoShareRecursive; }
    int dhtGood() const { return m_dhtGood; }
    int peerCount() const { return m_peerCount; }
    QString currentPeerPk() const { return m_currentPeerPk; }
    QString currentPeerName() const { return m_currentPeerName; }
    bool currentPeerIsContact() const;
    int unreadTotal() const { return m_unreadTotal; }
    int ownEndorsementCount() const { return m_ownEndorsementCount; }
    QVariantList ownEndorsers() const { return m_ownEndorsers; }
    bool daemonReady() const { return m_daemonReady; }
    QVariantList sharedMedia() const { return m_sharedMedia; }
    bool linkPreviewsEnabled() const { return m_linkPreviewsEnabled; }
    bool dhtReadOnly() const { return m_dhtReadOnly; }
    bool expertMode() const { return m_expertMode; }
    bool iconOnlyButtons() const { return m_iconOnlyButtons; }
    bool discoverableHashtagPosts() const { return m_discoverableHashtagPosts; }
    bool searchMessagesEnabled() const { return m_searchMessagesEnabled; }
    QVariantList searchResults() const { return m_searchResults; }
    bool searchBusy() const { return m_searchBusy; }
    QVariantList channelSubscriptions() const { return m_channelSubscriptions; }
    QStringList channelRelays() const { return m_channelRelays; }
    QString messagePolicy() const { return m_messagePolicy; }
    QString commentPolicy() const { return m_commentPolicy; }
    QVariantList allowConversationList() const;
    QVariantList blockedPeerList() const;
    bool currentPeerIsRequest() const;
    int policyRevision() const { return m_policyRevision; }
    int channelCacheLimit() const { return m_channelCacheLimit; }
    QString channelRelayProxy() const { return m_channelRelayProxy; }
    int channelRevision() const { return m_channelRevision; }
    QString identityAnchor() const { return m_identityAnchor; }
    bool anchorMigrationBusy() const { return m_anchorMigrationBusy; }
    QString anchorMigrationStatus() const { return m_anchorMigrationStatus; }
    QString anchorMigrationError() const { return m_anchorMigrationError; }
    bool migrationRestartRequired() const { return m_migrationRestartRequired; }
    bool onboardingRequired() const { return m_onboardingRequired; }
    bool onboardingBusy() const { return m_onboardingBusy; }
    QString onboardingStatus() const { return m_onboardingStatus; }
    QString onboardingError() const { return m_onboardingError; }
    QString primaryLinkStatus() const { return m_primaryLinkStatus; }
    bool primaryLinkConnected() const { return m_primaryLinkConnected; }
    QString appVersion() const { return QStringLiteral(PEERIA_VERSION); }
    bool fDroidBuild() const
    {
#ifdef PEERIA_FDROID
        return true;
#else
        return false;
#endif
    }
    QString latestVersion() const { return m_latestVersion; }
    QString versionCheckStatus() const { return m_versionCheckStatus; }
    bool updateAvailable() const { return m_updateAvailable; }
    bool versionCheckBusy() const { return m_versionCheckBusy; }
    QString updateUrl() const { return m_updateUrl; }
    QString retentionSettingsJson() const { return m_retentionSettingsJson; }
    QString retentionStatus() const { return m_retentionStatus; }
    QString retentionRole() const { return m_retentionRole; }
    QString retentionInventoryJson() const { return m_retentionInventoryJson; }
    QString dataDirectory() const { return m_dataDir; }
    QString logFile() const { return m_dataDir + QStringLiteral("/peeria.log"); }
    bool liveBroadcastActive() const { return m_liveBroadcastActive; }
    QString liveBroadcastEventId() const { return m_liveBroadcastEventId; }
    bool liveBackgroundSeeding() const { return m_liveBackgroundSeeding; }
    int liveSeedMaxStorageMb() const { return m_liveSeedMaxStorageMb; }
    int liveSeedMaxEvents() const { return m_liveSeedMaxEvents; }
    bool aiEnabled() const;
    bool aiAllowRemote() const;
    bool aiSyncEnabled() const;
    bool aiUseRelay() const;
    bool aiRelayAvailable() const;
    QString aiEndpoint() const;
    QString aiModel() const;
    bool aiHasApiKey() const;
    bool aiReady() const;
    double aiTemperature() const;
    double aiTopP() const;
    QString aiSystemPrompt() const;
    int aiMaxHistoryMessages() const;
    int aiTimeoutMs() const;
    int aiMaxOutputTokens() const;
    int aiMaxContextChars() const;
    int aiMaxRequestsPerMinute() const;
    bool aiRequestActive() const;

    Q_INVOKABLE void shareFile(const QString &path, const QString &name);
    Q_INVOKABLE void createPost(const QString &text, const QString &path, const QString &name);
    Q_INVOKABLE void createPostAdvanced(const QString &text, const QString &path,
                                        const QString &name,
                                        const QStringList &attachMediaInfohashes,
                                        const QStringList &attachPostIds,
                                        const QString &repostOfId);
    Q_INVOKABLE void createPostAdvancedMulti(const QString &text,
                                             const QStringList &paths,
                                             const QStringList &names,
                                             const QStringList &attachMediaInfohashes,
                                             const QStringList &attachPostIds,
                                             const QString &repostOfId,
                                             int discoverableOverride = -1,
                                             const QString &commentPolicyOverride = QString());
    Q_INVOKABLE void sendMessageWithMediaList(const QString &text,
                                              const QStringList &paths,
                                              const QStringList &names);
    Q_INVOKABLE void pickMediaFile(const QString &purpose);
    Q_INVOKABLE void captureMediaPhoto(const QString &purpose);
    Q_INVOKABLE void openAndroidAppSettings();
    Q_INVOKABLE void openAndroidNotificationSettings();
    Q_INVOKABLE void pickAutoShareFolder();
    Q_INVOKABLE void reactToPost(const QString &postId, const QString &infohash,
                                 const QString &authorPk, const QString &reaction,
                                 bool remove);
    Q_INVOKABLE void createComment(const QString &postId,
                                   const QString &parentId,
                                   const QString &text);
    Q_INVOKABLE void retractComment(const QString &postId,
                                    const QString &commentId);
    Q_INVOKABLE void createCommentWithMedia(const QString &postId,
                                            const QString &parentId,
                                            const QString &text,
                                            const QStringList &paths,
                                            const QStringList &names,
                                            const QStringList &attachMediaInfohashes,
                                            const QString &altText = QString());
    Q_INVOKABLE void assessPost(const QString &postId,
                                const QString &assessment, bool remove);
    Q_INVOKABLE void fetchCatalogMedia(const QString &collection, const QString &path);
    Q_INVOKABLE void fetchCommentAttachment(const QString &postId,
                                            const QString &commentId,
                                            const QString &collection,
                                            const QString &path);
    Q_INVOKABLE void openLocalPath(const QString &path);
    Q_INVOKABLE QVariantMap localMediaPreview(const QString &path, const QString &name) const;
    Q_INVOKABLE QString videoPosterUrl(const QString &source);
    Q_INVOKABLE QString linkifyText(const QString &text) const;
    Q_INVOKABLE QString stripLinkPreviews(const QString &text) const;
    Q_INVOKABLE void openExternalUrl(const QString &url);
    Q_INVOKABLE void requestLinkPreview(const QString &url);
    Q_INVOKABLE void playVideoLink(const QString &url);
    Q_INVOKABLE void setLinkPreviewsEnabled(bool enabled);
    Q_INVOKABLE void setDhtReadOnly(bool enabled);
    Q_INVOKABLE void setExpertMode(bool enabled);
    Q_INVOKABLE void setIconOnlyButtons(bool enabled);
    Q_INVOKABLE void setDiscoverableHashtagPosts(bool enabled);
    Q_INVOKABLE void setSearchMessagesEnabled(bool enabled);
    Q_INVOKABLE void searchAll(const QString &query, const QString &scope);
    Q_INVOKABLE QVariantMap postDetail(const QString &postId) const;
    Q_INVOKABLE void openTag(const QString &tag);
    Q_INVOKABLE void subscribeChannel(const QString &tag);
    Q_INVOKABLE void unsubscribeChannel(const QString &tag);
    Q_INVOKABLE void setChannelInMainFeed(const QString &tag, bool enabled);
    Q_INVOKABLE bool isChannelSubscribed(const QString &tag) const;
    Q_INVOKABLE QVariantList channelPosts(const QString &tag, int limit = 60) const;
    Q_INVOKABLE QVariantList localHashtags(int limit = 80) const;
    Q_INVOKABLE void setChannelRelays(const QStringList &relays);
    Q_INVOKABLE void setChannelMuted(const QString &tag, bool muted);
    Q_INVOKABLE void refreshChannels();
    Q_INVOKABLE int channelUnreadCount(const QString &tag) const;
    Q_INVOKABLE void markChannelSeen(const QString &tag);
    Q_INVOKABLE void setChannelCacheLimit(const QString &tag, int limit);
    Q_INVOKABLE void setChannelPush(const QString &tag, bool enabled);
    Q_INVOKABLE void setChannelRelayProxy(const QString &proxyText);
    Q_INVOKABLE void setChannelCacheLimitDefault(int limit);
    Q_INVOKABLE QString channelSourceStatus(const QString &tag) const;
    Q_INVOKABLE QVariantList channelSourceDetails(const QString &tag) const;
    Q_INVOKABLE QVariantList channelManifests(const QString &tag) const;
    Q_INVOKABLE void publishChannelManifest(const QString &tag,
                                            const QString &title,
                                            const QString &description,
                                            const QString &rules,
                                            const QStringList &moderators);
    Q_INVOKABLE QVariantList channelActions(const QString &tag) const;
    Q_INVOKABLE void moderateChannelPost(const QString &tag,
                                         const QString &owner,
                                         const QString &action,
                                         const QString &postId,
                                         const QString &targetAuthor);
    Q_INVOKABLE QVariantList moderationAudit() const;
    Q_INVOKABLE QVariantList channelBlocks() const;
    Q_INVOKABLE bool isChannelBlocked(const QString &targetType,
                                      const QString &target) const;
    Q_INVOKABLE void setChannelBlock(const QString &targetType,
                                     const QString &target, bool blocked);
    Q_INVOKABLE void setMessagePolicy(const QString &policy);
    Q_INVOKABLE void setCommentPolicy(const QString &policy);
    Q_INVOKABLE void allowConversation(const QString &pkHex, bool allowed);
    Q_INVOKABLE void moderateComment(const QString &postId, const QString &activityId, bool hide);
    Q_INVOKABLE void banPostCommentAuthor(const QString &postId, const QString &authorPk, bool ban);
    Q_INVOKABLE void delegatePostModerator(const QString &postId, const QString &moderatorPk);
    Q_INVOKABLE void revokePostModerator(const QString &postId, const QString &grantId);
    Q_INVOKABLE void setPostDiscoverable(const QString &postId, bool discoverable);
    Q_INVOKABLE void retractPost(const QString &postId);
    Q_INVOKABLE void acceptConversationRequest(const QString &pkHex);
    Q_INVOKABLE void declineConversationRequest(const QString &pkHex);
    Q_INVOKABLE void setPeerBlocked(const QString &pkHex, bool blocked);
    Q_INVOKABLE bool isConversationAllowed(const QString &pkHex) const;
    Q_INVOKABLE bool isPeerBlocked(const QString &pkHex) const;
    Q_INVOKABLE bool isMessageRequest(const QString &pkHex) const;
    Q_INVOKABLE bool peerIsFollower(const QString &pkHex) const;
    Q_INVOKABLE bool peerIsFriend(const QString &pkHex) const;
    Q_INVOKABLE QString peerRelationLabel(const QString &pkHex) const;
    Q_INVOKABLE QString peerName(const QString &pkHex) const;
    Q_INVOKABLE QVariantList relationPeers(const QString &kind) const;
    Q_INVOKABLE int relationCount(const QString &kind) const;
    Q_INVOKABLE void checkForUpdates();
    Q_INVOKABLE void refreshRetentionSettings();
    Q_INVOKABLE void saveRetentionPolicyJson(const QString &jsonText);
    Q_INVOKABLE void saveRetentionOverrideJson(const QString &scope,
                                               const QString &id,
                                               const QString &overrideJson);
    Q_INVOKABLE void clearRetentionConflicts();
    Q_INVOKABLE void setRetentionRole(const QString &role);
    Q_INVOKABLE bool setIdentityAnchor(const QString &anchor);
    Q_INVOKABLE void moveIdentityToServer(const QString &serverUrl,
                                          const QString &apiToken,
                                          const QString &deviceName);
    Q_INVOKABLE void exportMigrationBundle(const QString &passphrase,
                                           const QString &targetUrl);
    Q_INVOKABLE void restartApp();
    Q_INVOKABLE void completeDeviceHeldOnboarding();
    Q_INVOKABLE void completeServerHeldOnboarding(const QString &serverUrl,
                                                  const QString &apiToken,
                                                  const QString &deviceName);
    Q_INVOKABLE QVariantMap storageStats() const;
    Q_INVOKABLE QString logTail(int maxLines = 80) const;
    WorkerControllerClient *workerController() const { return m_workerController; }
    ByoVmClient *byoVm() const { return m_byoVm; }

    Q_INVOKABLE void addContact(const QString &pkHex, const QString &name, bool autoDownload);
    Q_INVOKABLE void editContact(const QString &pkHex, const QString &name, bool autoDownload);
    Q_INVOKABLE void removeContact(const QString &pkHex);
    Q_INVOKABLE void shareContact(const QString &pkHex,
                                  const QString &profileEntryId,
                                  const QString &viaId,
                                  const QString &note,
                                  const QStringList &recipients);
    Q_INVOKABLE void dismissContactShare(const QString &shareId);
    Q_INVOKABLE void setCollectionPinned(const QString &collection, bool pinned);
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
    Q_INVOKABLE void copyMediaImage(const QString &path, const QString &name = QString());
    Q_INVOKABLE void shareMediaFile(const QString &path, const QString &name = QString());
    Q_INVOKABLE void saveMediaFile(const QString &path, const QString &name = QString());
    Q_INVOKABLE void showToast(const QString &message) { toast(message); }
    Q_INVOKABLE QString qrDataUrl(const QString &text, int size = 512) const;
    Q_INVOKABLE QString createContactCard();
    Q_INVOKABLE bool saveContactCardTo(const QString &targetUrl);
    Q_INVOKABLE void shareContactCard();
    Q_INVOKABLE void saveContactCard();
    Q_INVOKABLE QVariantMap postShareInfo(const QString &postId) const;
    Q_INVOKABLE void copyPostShareText(const QString &postId);
    Q_INVOKABLE bool savePostShareCardTo(const QString &postId,
                                         const QString &targetUrl);
    Q_INVOKABLE void sharePostCard(const QString &postId);
    Q_INVOKABLE void startLiveBroadcast(const QString &text,
                                        const QString &mediaKind,
                                        const QString &audience,
                                        qint64 scheduledAt = 0);
    Q_INVOKABLE void beginScheduledLive(const QString &eventId);
    Q_INVOKABLE void cancelLiveBroadcast(const QString &eventId);
    Q_INVOKABLE void endLiveBroadcast();
    Q_INVOKABLE void joinLiveEvent(const QString &eventId);
    Q_INVOKABLE void leaveLiveEvent(const QString &eventId);
    Q_INVOKABLE void removeLiveReplay(const QString &eventId);
    Q_INVOKABLE QString liveStreamUrl(const QString &eventId,
                                      const QString &media = QStringLiteral("video")) const;
    Q_INVOKABLE QVariantMap liveEventInfo(const QString &eventId) const;
    Q_INVOKABLE void setLiveBackgroundSeeding(bool enabled, int maxStorageMb,
                                              int maxEvents);
    Q_INVOKABLE QVariantMap aiConfig() const;
    Q_INVOKABLE bool saveAiConfig(bool enabled, bool allowRemote,
                                  const QString &endpoint, const QString &model,
                                  const QString &apiKey, bool clearApiKey,
                                  int timeoutMs, int maxOutputTokens,
                                  int maxContextChars, int maxRate,
                                  double temperature, double topP,
                                  const QString &systemPrompt,
                                  int maxHistoryMessages);
    Q_INVOKABLE bool clearAiApiKey();
    Q_INVOKABLE bool setAiSyncEnabled(bool enabled);
    Q_INVOKABLE bool setAiUseRelay(bool enabled);
    Q_INVOKABLE QVariantMap aiStartTask(const QString &task,
                                        const QString &postId,
                                        const QString &question = QString(),
                                        bool includeCommentAttachments = false);
    Q_INVOKABLE QVariantMap aiStartChat(const QString &messagesJson,
                                        const QString &contextText = QString());
    Q_INVOKABLE QVariantMap aiStartCommentChat(
        const QString &postId, const QString &messagesJson,
        bool includeCommentAttachments = false);
    Q_INVOKABLE bool aiCancel(int requestId = 0);
    Q_INVOKABLE QString aiConversationExcerpt(const QString &pkHex,
                                              int maxMessages = 40) const;
    Q_INVOKABLE QVariantList aiConversationMessages(
        const QString &pkHex, int maxMessages = 80) const;
    Q_INVOKABLE QString aiSelectedMessagesExcerpt(
        const QString &pkHex, const QVariantList &indices) const;
    Q_INVOKABLE QString aiContactContext(const QString &pkHex) const;
    Q_INVOKABLE QVariantList aiInsertTargets() const;
    Q_INVOKABLE QString aiChatHistoryJson() const;
    Q_INVOKABLE bool saveAiChatHistoryJson(const QString &jsonText);
    Q_INVOKABLE void clearAiChatHistory();
    Q_INVOKABLE QString aiThreadHistoryJson(const QString &postId) const;
    Q_INVOKABLE bool saveAiThreadHistoryJson(const QString &postId,
                                             const QString &jsonText);
    Q_INVOKABLE void clearAiThreadHistory(const QString &postId);
    Q_INVOKABLE void scanQrCode(const QString &purpose);
    Q_INVOKABLE void pairFromQrPayload(const QString &payload,
                                       const QString &deviceName);
    Q_INVOKABLE bool contactExists(const QString &pkHex) const;
    void onAndroidFilePicked(int purpose, bool ok, const QString &path,
                             const QString &name, const QString &error);
    void onAndroidSharedContent(const QString &text, const QString &path,
                                const QString &name);
    void onAndroidSharedContentBatch(const QString &text,
                                     const QStringList &paths,
                                     const QStringList &names);
    void onAndroidFolderPicked(const QString &path, const QString &name);
    void onAndroidFolderPickFailed(const QString &error);
    void onAndroidQrScanned(const QString &payload, const QString &error,
                            const QString &purpose);

signals:
    void identityPkHexChanged();
    void profileNameChanged();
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
    void postLinkOpenRequested(const QString &postId);
    void shareResult(const QString &collectionId, const QString &error);
    void mediaFilePicked(const QString &purpose, const QString &path,
                         const QString &name);
    void mediaPickFailed(const QString &purpose, const QString &error);
    void sharedContentReceived(const QString &text, const QString &path,
                               const QString &name);
    void sharedContentBatchReceived(const QString &text,
                                    const QStringList &paths,
                                    const QStringList &names);
    void folderPicked(const QString &path, const QString &name);
    void folderPickFailed(const QString &error);
    void contactQrScanned(const QString &pkHex);
    void pairQrScanned(const QString &payload);
    void postShared();
    void conversationReset();
    void videoPosterReady(const QString &source, const QString &url);
    void linkPreviewsChanged();
    void dhtReadOnlyChanged();
    void expertModeChanged();
    void iconOnlyButtonsChanged();
    void discoverabilityChanged();
    void searchMessagesChanged();
    void searchResultsChanged();
    void searchBusyChanged();
    void searchRequested(const QString &query);
    void channelSubscriptionsChanged();
    void channelRelaysChanged();
    void channelPostsChanged();
    void channelRevisionChanged();
    void channelSourcesChanged();
    void channelManifestsChanged();
    void channelActionsChanged();
    void moderationAuditChanged();
    void channelBlocksChanged();
    void channelCacheLimitChanged();
    void channelRelayProxyChanged();
    void peerPolicyChanged();
    void moderationChanged();
    void postOverlaysChanged();
    void postStatsChanged(const QString &postId);
    void identityAnchorChanged();
    void anchorMigrationChanged();
    void onboardingChanged();
    void primaryLinkStatusChanged();
    void versionCheckChanged();
    void retentionSettingsChanged();
    void liveChanged();
    void liveSettingsChanged();
    void aiConfigChanged();
    void aiHistoryChanged();
    void aiRequestActiveChanged();
    void aiRequestStarted(int requestId, const QString &task);
    void aiDelta(int requestId, const QString &text);
    void aiDone(int requestId, const QString &text, const QString &model);
    void aiError(int requestId, const QString &message);
    void aiCancelled(int requestId);
    void videoPlaybackRequested(const QString &url, const QString &streamUrl,
                                const QString &title, const QString &mediaKind);
    void videoPlaybackFailed(const QString &url, const QString &error,
                             bool openedExternally);

private slots:
    void onDaemonReady();
    void onContactsLoaded(const QVector<ContactEntry> &contacts);
    void onMessageReceived(const QByteArray &senderPk, const QString &msg);
    void onPeerConnected(const QString &peerId);
    void onPeerDisconnected(const QString &peerId);
    void onDhtStatsUpdated(int good, int dubious, int cached, int incoming);
    void onErrorOccurred(const QString &error);
    void refreshFeed();
    void catalogTick();
    void onLinkPreviewUpdated(const QString &url, const QVariantMap &preview);

private:
    struct StoredMessage {
        QString peerPkHex;
        QString text; /* raw wire payload (plain text or structured JSON) */
        QString timestamp;
        QString status; /* sending | sent | failed (outgoing) */
        bool outgoing = false;
        qint64 epoch = 0; /* Unix seconds for ordering/dedup/sync */
    };

    void rebuildConversation();
    QVariantList previewLinksForText(const QString &text);
    void loadPersistedState();
    void savePersistedMessages() const;
    void saveReadState() const;
    void saveRemovedContacts() const;
    void handleDirectoryEnvelope(const QString &author, const QByteArray &payload);
    void handleSyncEnvelope(const QString &author, const QByteArray &payload);
    void handleOwnShareEnvelope(const QString &author, const QByteArray &payload);
    void applyOwnSyncState(const QByteArray &json);
    void scheduleOwnStateSync();
    void sendOwnStateSyncNow();
    void updateAiRelayConnection();
    void loadLinkPreviewSettings();
    void saveLinkPreviewSettings() const;
    void loadAppPreferences();
    void saveAppPreferences() const;
    void startCoreAfterOnboarding();
    void finishOnboarding(const QString &anchor);
    void startServerPairing(const QString &serverUrl, const QString &apiToken,
                            const QString &deviceName);
    void startServerPairingWithSession(const QString &serverUrl,
                                       const QString &apiToken,
                                       const QString &deviceName,
                                       const QString &qrCode,
                                       const QString &qrSecret,
                                       const QString &expectedIdentity);
    void connectPrimaryP2p(const QString &host, int port);
    void pairPostJson(const QString &url, const QJsonObject &body,
                      const QString &token,
                      std::function<void(bool, const QJsonObject &, const QString &)> done);
    void pairGetJson(const QString &url, const QString &token,
                     std::function<void(bool, const QJsonObject &, const QString &)> done);
    void pollServerPairing();
    void completeServerPairing(const QJsonObject &status);
    int loadSeedBytes(const char *name, uint8_t out[32]);
    int saveSeedBytes(const char *name, const uint8_t seed[32]);
    static int androidSeedLoadCallback(void *userdata, const char *name,
                                       uint8_t out[32]);
    static int androidSeedSaveCallback(void *userdata, const char *name,
                                       const uint8_t seed[32]);
    void failServerPairing(const QString &message);
    bool backupLocalPrimaryIdentityForMigration();
    void setupRemotePrimaryLink();
    void pollRemotePrimaryLink();
    void setPrimaryLinkStatus(const QString &status, bool connected);
    void saveVersionCheckResult() const;
    void updateUnreadTotal();
    void loadAutoShare();
    void saveAutoShare() const;
    void scanAutoShareFolder();
    void loadChannelSubscriptions();
    void saveChannelSubscriptions() const;
    void loadChannelCache();
    void saveChannelCache() const;
    void recordSignedUserBan(const QString &peer, bool banned);
    bool pruneChannelCacheForTag(const QString &tag, int limit);
    void touchChannelRevision();
    void updateChannelSource(const QString &tag, const QString &sourceKey,
                             const QVariantMap &fields);
    void fetchChannelFromRelays(const QString &tag);
    bool ingestRelayChannelEntry(const QByteArray &rawEntryJson,
                                 const QString &sourceTag);
    void loadPeerPolicy();
    void savePeerPolicy() const;
    void loadFollowStates();
    void saveFollowStates() const;
    QString followStateKey(const QString &follower, const QString &followee) const;
    void sendOwnFollowRecord(const QString &followee, const QString &action);
    void handleIncomingFollowEnvelope(const QString &rawEnvelope,
                                      const QByteArray &payload);
    bool isDirectMessageAllowed(const QString &pkHex) const;
    bool isRequestPeer(const QString &pkHex) const;
    QJsonObject peerPolicyObject() const;
    void applyPeerPolicySync(const QJsonObject &obj);
    QJsonArray channelSubscriptionsSyncArray() const;
    QJsonArray followRecordsSyncArray() const;
    void loadEndorsements();
    void saveEndorsements() const;
    void applyEndorsementToken(const QString &token, const QString &withdrawalToken);
    void refreshEndorsementSummary();
    void withdrawEndorsementWithReason(const QString &endorsementId,
                                       const QString &reason, bool announce);
    QString peerDisplayName(const QString &pkHex) const;
    void rebuildConversationList();
    void syncCurrentPeer();
    struct DirectContactShareRecord {
        QString id;
        QString sharer;
        QString subject;
        QString profileEntryId;
        QString profileEntryRaw;
        QString profileName;
        QString note;
        QString via;
        qint64 timestamp = 0;
    };
    struct ContactDirectoryInfo {
        QByteArray rawJson;
        qint64 revision = 0;
        int activeDevices = 0;
    };
    void loadContactShares();
    void saveContactShares() const;
    void handleContactShareEnvelope(const QString &author, const QByteArray &payload);
    void loadContactDirectories();
    void saveContactDirectories() const;
    bool applyContactDirectorySnapshot(const QString &subject,
                                       const QByteArray &rawJson);
    void toast(const QString &message) { emit toastRequested(message); }
    static QString cleanDisplayName(const QString &pkHex, const QString &name);
    void startLiveCaptureFor(const QString &eventId, const QString &mediaKind);
    void stopLiveCapture();
    void onLiveEncoderChunk(const QByteArray &data);
    void onLiveEncoderError(const QString &message);
    void loadLiveSeedSettings();
    void saveLiveSeedSettings() const;
    bool loadAiPostContext(const QString &postId, QString &postText,
                           QStringList &comments,
                           bool includeCommentAttachments,
                           QString &error) const;
    QVariantMap liveEffectiveMap(const QString &eventId, const QString &media,
                                 const QString &state, qint64 scheduledAt,
                                 qint64 startedAt, qint64 endedAt,
                                 bool replayRemoved,
                                 const QVariantMap &replay, bool self) const;

    TorrentModel *m_torrents = nullptr;
    ContactModel *m_contacts = nullptr;
    ContactModel *m_conversations = nullptr;
    ContactShareModel *m_contactShares = nullptr;
    FeedModel *m_feed = nullptr;
    QHash<QString, FeedPost> m_catalogAllPosts;
    ConversationModel *m_conversation = nullptr;
    CoreThread *m_core = nullptr;
    VideoPosterCache *m_posters = nullptr;
    LinkPreviewService *m_linkPreviewService = nullptr;
    VideoLinkResolver *m_videoResolver = nullptr;
    LocalMediaStreamServer *m_mediaStreamServer = nullptr;
    WorkerControllerClient *m_workerController = nullptr;
    ByoVmClient *m_byoVm = nullptr;
    AiService *m_aiService = nullptr;
    bool m_linkPreviewsEnabled = true;
    bool m_dhtReadOnly = false;
    bool m_expertMode = false;
    bool m_iconOnlyButtons = false;
    bool m_discoverableHashtagPosts = false;
    bool m_searchMessagesEnabled = false;
    QVariantList m_searchResults;
    bool m_searchBusy = false;
    quint64 m_searchSerial = 0;
    QVariantList m_channelSubscriptions;
    QStringList m_channelRelays;
    QVariantList m_channelCachedPosts;
    int m_channelCacheLimit = 100;
    QString m_channelRelayProxy;
    int m_channelRevision = 0;
    QNetworkAccessManager *m_channelNam = nullptr;
    QString m_messagePolicy = QStringLiteral("following");
    QString m_commentPolicy = QStringLiteral("anyone");
    QSet<QString> m_allowConversation;
    QSet<QString> m_blockedPeers;
    QHash<QString, qint64> m_declinedRequests;
    int m_policyRevision = 0;
    qint64 m_peerPolicyUpdatedAt = 0;
    struct FollowState {
        QString action;
        qint64 seq = 0;
        QString raw;
    };
    QHash<QString, FollowState> m_followStates;
    bool m_anchorMigrationBusy = false;
    QString m_anchorMigrationStatus;
    QString m_anchorMigrationError;
    bool m_migrationRestartRequired = false;
    bool m_pairMigrate = false;
    bool m_feedRefreshQueued = false;
    QString m_identityAnchor = QStringLiteral("devices");
    bool m_onboardingRequired = false;
    bool m_onboardingBusy = false;
    bool m_coreStarted = false;
    QString m_onboardingStatus;
    QString m_onboardingError;
    void *m_androidSeedContext = nullptr;
    QNetworkAccessManager *m_pairNam = nullptr;
    QTimer *m_pairPollTimer = nullptr;
    bool m_pairPollInFlight = false;
    QByteArray m_pairSeed;
    QString m_pairDevicePk;
    QString m_pairEncPk;
    QString m_pairServerUrl;
    QString m_pairToken;
    QString m_pairName;
    QString m_pairKind;
    QString m_pairRequestId;
    QString m_pairSecret;
    QString m_pairExpectedIdentity;
    bool m_pairFromQr = false;
    QString m_primaryP2pHost;
    int m_primaryP2pPort = 0;
    QString m_contactCardPath;
    qint64 m_pairDeadlineMs = 0;
    QTimer *m_feedTimer = nullptr;
    QTimer *m_catalogTimer = nullptr;
    QNetworkAccessManager *m_primaryNam = nullptr;
    QTimer *m_primaryLinkTimer = nullptr;
    bool m_primaryLinkInFlight = false;
    bool m_primaryLinkConnected = false;
    QString m_primaryLinkStatus;
    qint64 m_lastPrimaryP2pAttemptAt = 0;
    QString m_lastPrimaryP2pTarget;
    QNetworkAccessManager *m_versionNam = nullptr;
    QString m_latestVersion;
    QString m_versionCheckStatus;
    bool m_updateAvailable = false;
    bool m_versionCheckBusy = false;
    QString m_updateUrl = QStringLiteral("https://github.com/antzi/p2pp/releases/latest");
    QString m_versionSourceUrl = QStringLiteral("https://api.github.com/repos/antzi/p2pp/releases/latest");
    QString m_retentionSettingsJson;
    QString m_retentionStatus;
    QString m_retentionRole = QStringLiteral("opportunistic");
    QString m_retentionInventorySyncJson;
    QString m_retentionInventoryJson;
    OwnDeviceDirectoryState m_ownDirectory;
    OwnDeviceSyncChunkMap m_syncChunks;
    QHash<QString, quint64> m_readState;
    QHash<QString, bool> m_contactAutoDownload;
    QSet<QString> m_removedContacts;
    QTimer *m_syncDebounceTimer = nullptr;
    QByteArray m_lastSentSyncDigest;
    bool m_applyingSyncState = false;
    QVariantList m_sharedMedia;
    QHash<QString, QVariantMap> m_catalogMediaRefs;

    QHash<QString, QString> m_contactNames;
    QStringList m_contactOrder;
    QHash<QString, QString> m_peerProfileNames;
    QHash<QString, QVariantList> m_moderationActionsByPost;
    QHash<QString, QVariantList> m_moderationGrantsByPost;
    QHash<QString, QVariantList> m_channelManifestsByTag;
    QHash<QString, QVariantList> m_channelActionsByTag;
    QVariantList m_moderationAudit;
    QVariantList m_channelBlocks;
    QStringList m_channelBlockRecords;
    QVector<StoredMessage> m_messages;
    QHash<QString, int> m_unread;
    QHash<QString, QVariantMap> m_messageMediaInfo;

    struct EndorsementRecord {
        QString token;
        QString withdrawalToken;
    };
    QHash<QString, EndorsementRecord> m_endorsements;
    QSet<QString> m_endorsedContacts;
    QSet<QString> m_sharedContactSubjects;
    QHash<QString, DirectContactShareRecord> m_directContactShares;
    QSet<QString> m_dismissedContactShares;
    QHash<QString, ContactDirectoryInfo> m_contactDirectories;
    int m_ownEndorsementCount = 0;
    QVariantList m_ownEndorsers;

    QString m_dataDir;
    QString m_identityPkHex;
    QString m_devicePkHex;
    bool m_delegatedDevice = false;
    int m_deviceCertDaysLeft = 0;
    QString m_deviceCertSerial;
    QString m_profileName;
    bool m_profilePublished = false;
    QString m_profileEntryId;
    bool m_autoShareEnabled = false;
    QString m_autoShareFolder;
    bool m_autoShareRecursive = false;
    bool m_autoShareConfigLoaded = false;
    bool m_autoShareScanPending = false;
    qint64 m_lastAutoShareScanMs = 0;
    QSet<QString> m_autoSharedKeys;
    int m_dhtGood = 0;
    int m_peerCount = 0;
    QString m_currentPeerPk;
    QString m_currentPeerName;
    int m_unreadTotal = 0;
    bool m_daemonReady = false;
    bool m_feedPending = false;
    LiveEncoder *m_liveEncoder = nullptr;
    QTimer *m_liveScheduleTimer = nullptr;
    QString m_liveBroadcastEventId;
    QString m_liveBroadcastMedia = QStringLiteral("video");
    QString m_liveBroadcastAudience = QStringLiteral("anyone");
    qint64 m_liveBroadcastStartedAt = 0;
    qint64 m_liveBroadcastScheduledAt = 0;
    bool m_liveBroadcastActive = false;
    bool m_liveCaptureStopping = false;
    bool m_liveBackgroundSeeding = true;
    int m_liveSeedMaxStorageMb = 512;
    int m_liveSeedMaxEvents = 16;
    QHash<QString, QVariantMap> m_liveEvents;
};

#endif
