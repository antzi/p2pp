#ifndef PEERIA_SERVER_NODE_H
#define PEERIA_SERVER_NODE_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "ai_assist.h"
#include "catalog_store.h"
#include "collection_content.h"
#include "content_sync.h"
#include "catalog_sync.h"
#include "retention.h"
#include "worker_directory.h"
#include "config.h"
#include "media.h"
extern "C" {
#include "p2pp/daemon.h"
}

class Companion;
class Mailbox;
class LinkPreviewService;
class WorkerController;
namespace peeria {
namespace json {
struct Value;
}
}

struct ContactDeviceItem {
    std::string name;
    std::string kind;
    std::string device_pk;
    std::string serial;
    uint64_t expires_at = 0;
    bool revoked = false;
    bool is_primary = false;
};

struct ContactItem {
    std::string pk_hex;
    std::string name;
    bool auto_download = false;
    std::string profile_name;
    std::string root_pk_hex;
    uint64_t directory_revision = 0;
    bool fork_warning = false;
    int endorsement_count = 0;
    bool endorsed_by_me = false;
    bool follower = false;
    bool following = false;
    bool friend_rel = false;
    bool blocked = false;
    bool allow_conversation = false;
    std::vector<ContactDeviceItem> devices;
};

struct EndorsementClaimItem {
    std::string type;
    std::string value;
};

struct EndorsementViewItem {
    std::string id;
    std::string token;
    std::string withdrawal_token;
    std::string endorser_identity;
    std::string endorser_name;
    std::string endorser_root;
    std::string subject_identity;
    std::string subject_root;
    uint64_t subject_chain_seq = 0;
    uint64_t issued_at = 0;
    uint64_t expires_at = 0;
    std::string visibility;
    std::string note;
    std::string withdrawal_reason;
    std::vector<EndorsementClaimItem> claims;
    bool self = false;
    bool from_contact = false;
    bool trusted = false;
    bool withdrawn = false;
    bool expired = false;
    bool verified = false;
    std::string relation; /* self | contact | other */
};

struct ForkWarningItem {
    std::string identity_pk;
    std::string message;
    uint64_t detected_at = 0;
    std::string existing_root;
    std::string conflicting_root;
};

struct BackupShareRecord {
    std::string bundle_id;
    std::string peer_pk;
    uint64_t issued_at = 0;
    uint64_t root_seq = 0;
};

struct ReceivedBackupRecord {
    std::string bundle_id;
    std::string owner_identity;
    std::string from_peer;
    std::string bundle_json;
    uint64_t received_at = 0;
    uint64_t root_seq = 0;
};

struct BackupAlertRecord {
    std::string id;
    std::string peer_pk;
    std::string bundle_id;
    std::string reason;
    uint64_t received_at = 0;
    bool acknowledged = false;
};

struct BackupReplicaTarget {
    std::string id;
    std::string label;
    std::string url;
    std::string token;
    std::string last_bundle_id;
    uint64_t last_root_seq = 0;
    uint64_t last_pushed_at = 0;
    uint64_t last_attempt_at = 0;
    std::string last_error;
    std::string last_snapshot_id;
    uint64_t last_snapshot_root_seq = 0;
    uint64_t last_snapshot_pushed_at = 0;
    uint64_t last_state_attempt_at = 0;
    std::string last_state_error;
};

struct MediaItem {
    std::string infohash;
    std::string collection;
    std::string path;
    std::string name;
    std::string mime;
    std::string kind;
    uint64_t size = 0;
    uint64_t downloaded = 0;
    double progress = 0.0;
    bool available = false;
    std::string text_preview;
};

struct MessageItem {
    uint64_t timestamp = 0;
    std::string peer_pk_hex;
    std::string text;
    bool outgoing = false;
};

struct ActivityItem {
    uint64_t timestamp = 0;
    std::string type;
    std::string text;
};

struct CatalogMediaStatus {
    bool known = false;
    uint64_t blocks_present = 0;
    uint64_t block_count = 0;
    bool available = false;
    uint64_t size = 0;
    std::string mime;
    std::string text_preview;
};

struct NodeSnapshot {
    bool ok = false;
    std::string error;
    std::string identity_pk_hex;
    std::string root_pk_hex;
    std::string device_pk_hex;
    std::string device_cert_token;
    std::vector<std::string> root_chain_tokens;
    bool delegated_device = false;
    bool profile_signed = false;
    std::string profile_name;
    std::string profile_entry_id;
    bool profile_published = false;
    bool auto_share_enabled = false;
    std::string auto_share_folder;
    bool auto_share_recursive = false;
    bool seed_at_rest = false;
    bool backup_all = false;
    bool auto_rotate_on_compromise = false;
    bool link_previews_enabled = false;
    int listen_port = 0;
    int dht_port = 0;
    int dht_good = 0;
    int dht_dubious = 0;
    int dht_cached = 0;
    int dht_incoming = 0;
    int peers = 0;
    std::vector<ContactItem> contacts;
    std::vector<MessageItem> messages;
    std::vector<ActivityItem> activity;
    std::map<std::string, uint64_t> read_state;
    std::vector<ForkWarningItem> fork_warnings;
    std::vector<EndorsementViewItem> endorsements;
    uint64_t cache_quota_bytes = 0;
    uint64_t cache_used_bytes = 0;
    int cache_pinned_count = 0;
    std::map<std::string, CatalogMediaStatus> catalog_media;
    std::string peer_policy_json;
    std::string message_requests_json;
    std::string channel_subscriptions_json;
};

struct StreamEvent {
    uint64_t seq = 0;
    std::string type;
    std::string data;
};

/* Headless Peeria Node: owns the C core daemon on a worker thread and
   exposes thread-safe actions plus an event-derived state snapshot. */
bool peeriaHttpPostJson(const std::string &base_url, const std::string &token,
                        const std::string &path, const std::string &body,
                        int &status, std::string &response);

class Node {
public:
    explicit Node(const ServerConfig &cfg);
    ~Node();

    Node(const Node &) = delete;
    Node &operator=(const Node &) = delete;

    bool start(std::string &error);
    bool startWorkerController(std::string &error);
    void stopWorkerController();
    WorkerController *workerController() const { return m_worker_controller.get(); }
    void stop();
    void join();
    bool isRunning() const { return m_running.load() && !m_finished.load(); }
    bool isFinished() const { return m_finished.load(); }
    int result() const { return m_result.load(); }

    bool callSync(const std::function<void(p2pp_daemon_t *)> &fn, int timeout_ms = 30000);

    NodeSnapshot snapshot();
    std::string networkDiagnosticsJson();

    bool publishProfile(std::string &entry_id, std::string &error);
    void recordOutgoingMessage(const std::string &peer_pk_hex, const std::string &text);
    void addActivity(const std::string &type, const std::string &text);
    bool allowInboundRate(const std::string &key, uint32_t limit_per_min);

    /* Phase 7.8 catalog sync (new signed feed segments/collections). */
    bool publishCatalogPost(const std::string &text,
                            const std::vector<peeria::catalog::FeedMediaRef> &media,
                            const std::string &repost_of,
                            std::string &response_json, std::string &error,
                            bool discoverable = false,
                            const std::string &comment_policy = std::string());
    bool publishCatalogComment(
        const std::string &post_id, const std::string &parent_id,
        const std::string &text,
        const std::vector<peeria::catalog::FeedMediaRef> &media,
        std::string &response_json, std::string &error,
        const std::vector<std::string> &media_alt = {});
    bool retractCatalogComment(const std::string &post_id,
                               const std::string &comment_id,
                               const std::string &reason,
                               std::string &response_json,
                               std::string &error,
                               bool delete_attachments = true);
    bool catalogCommentsJson(const std::string &post_id, size_t limit,
                             std::string &response_json, std::string &error);
    bool fetchCommentAttachment(const std::string &post_id,
                                const std::string &activity_id,
                                const std::string &collection,
                                const std::string &path,
                                std::string &response_json,
                                std::string &error);
    bool catalogPostActivityJson(const std::string &post_id, size_t limit,
                                 std::string &response_json, std::string &error);
    void appendCommentMediaInfoJson(
        std::ostringstream &out,
        const std::vector<const peeria::catalog::StoredPostActivity *> &comments);
    std::string catalogPostPeerReviewJson(const std::string &post_id);
    bool catalogPostOverlayJson(const std::string &post_id,
                                std::string &response_json, std::string &error);
    bool updateCatalogPost(const std::string &post_id, bool has_discoverable,
                           bool discoverable, bool has_hashtags,
                           const std::vector<std::string> &hashtags,
                           const std::string &comment_policy,
                           std::string &response_json, std::string &error);
    bool retractCatalogPost(const std::string &post_id,
                            const std::string &reason,
                            std::string &response_json, std::string &error);
    bool publishChannelManifest(const std::string &tag,
                                const std::string &title,
                                const std::string &description,
                                const std::string &rules,
                                const std::vector<std::string> &moderators,
                                std::string &response_json, std::string &error);
    bool channelManifestsJson(const std::string &tag,
                              std::string &response_json, std::string &error);
    bool setChannelBlock(const std::string &target_type,
                         const std::string &target, bool blocked,
                         std::string &response_json, std::string &error);
    bool fetchChannelFromRelay(const std::string &relay_url,
                               const std::string &tag,
                               const std::string &token,
                               std::string &response_json, std::string &error);
    bool updateChannelSourceStatus(const std::string &tag,
                                   const std::string &source_key,
                                   const std::string &fields_json);
    bool createChannelAction(const std::string &tag,
                             const std::string &owner,
                             const std::string &action,
                             const std::string &post_id,
                             const std::string &target_author,
                             std::string &response_json, std::string &error);
    bool channelActionsJson(const std::string &tag, const std::string &owner,
                            size_t limit, std::string &response_json,
                            std::string &error);
    std::string retentionSettingsJson() const;
    /* Live events: signed announcement/state feed entries, background chunk
       seeding/relaying, and replay collection metadata. */
    std::string liveEventsJson(std::string &error);
    bool liveEventJson(const std::string &event_id, std::string &response_json,
                       std::string &error);
    std::string liveSeedSettingsJson() const;
    bool setLiveSeedSettingsJson(const std::string &raw,
                                 std::string &response_json,
                                 std::string &error);
    /* Headless Node ingest/recording: create a signed live announcement,
       accept externally encoded chunk bytes, finalize signing/replay on end,
       and answer Web UI live playback stream requests. */
    bool createLiveEvent(const std::string &raw, std::string &response_json,
                         std::string &error);
    bool startLiveEvent(const std::string &event_id,
                        std::string &response_json, std::string &error);
    bool ingestLiveChunk(const std::string &event_id,
                         const std::string &data, const std::string &mime,
                         bool final_chunk, std::string &response_json,
                         std::string &error);
    bool endLiveEvent(const std::string &event_id,
                      std::string &response_json, std::string &error);
    bool cancelLiveEvent(const std::string &event_id,
                         std::string &response_json, std::string &error);
    bool removeLiveReplay(const std::string &event_id,
                          std::string &response_json, std::string &error);
    bool liveEventStreamInfo(const std::string &event_id, std::string &mime,
                             std::string &state, std::string &error);
    bool liveStreamChunk(const std::string &event_id, uint64_t seq,
                         std::string &payload, bool &final_chunk) const;
    std::string liveStreamState(const std::string &event_id) const;
    bool handleLiveFrame(const std::string &sender_pk_hex,
                         const std::string &raw, uint64_t now,
                         p2pp_daemon_t *daemon);
    /* Local-first AI assistance: mode-0600 local provider config, explicit
       context prompt builders and streaming OpenAI-compatible completion. */
    std::string aiConfigStatusJson() const;
    bool setAiConfigJson(const std::string &raw, std::string &response_json,
                         std::string &error);
    bool aiSyncEnabled() const;
    std::string aiSyncStateJson() const;
    bool applyAiSyncState(const peeria::json::Value &ai);
    void loadAiSyncState();
    void handleAiChatStream(
        const std::string &request_json,
        const std::function<bool(const char *, size_t)> &writer);
    void handleAiRelayStream(
        const std::string &request_json,
        const std::function<bool(const char *, size_t)> &writer);
    bool applyRetentionPolicyRequest(const std::string &raw,
                                     std::string &response_json,
                                     std::string &error);
    bool applyRetentionOverrideRequest(const std::string &raw,
                                       std::string &response_json,
                                       std::string &error);
    bool clearRetentionConflictsRequest(std::string &response_json,
                                        std::string &error);
    bool retentionShouldAutoFetch(const std::string &post_id,
                                  const std::string &action) const;
    std::string retentionPlanJson(const std::string &post_id = "");
    std::string retentionInventoryJson();
    std::string retentionInventorySyncJson();
    bool applyRetentionNodeRequest(const std::string &raw,
                                   std::string &response_json,
                                   std::string &error);
    void runRetentionMaintenance();
    bool cleanupCatalogCollections(bool dry_run, uint64_t min_age_seconds,
                                   size_t max_collections,
                                   bool include_sanitized,
                                   std::string &response_json,
                                   std::string &error);
    bool publishCatalogReaction(const std::string &post_id,
                                const std::string &reaction, bool remove,
                                std::string &response_json, std::string &error,
                                const std::string &scope = "content");
    bool publishCatalogProfile(const std::string &name,
                               std::string &response_json, std::string &error);
    bool publishContactShare(const std::string &subject_hex,
                             const std::string &profile_entry_id,
                             const std::string &note,
                             const std::string &via,
                             std::string &response_json, std::string &error);
    bool sendDirectContactShare(const std::vector<std::string> &recipients,
                                const std::string &subject_hex,
                                const std::string &profile_entry_id,
                                const std::string &note,
                                const std::string &via,
                                std::string &response_json,
                                std::string &error);
    bool dismissContactShare(const std::string &share_id,
                             std::string &response_json, std::string &error);
    std::string contactSharesJson();
    bool importCatalogCollectionRaw(const std::string &raw,
                                    std::string &response_json, std::string &error);
    bool publishCatalogCollectionLocal(
        const std::string &title,
        const std::vector<peeria::catalog::ContentFileSource> &sources,
        std::string &response_json, std::string &error,
        bool allow_internal_data_source = false);
    bool publishCatalogCollectionsFromFolder(
        const std::string &folder, bool recursive, const std::string &title,
        size_t max_files, uint64_t max_bytes, std::string &response_json,
        std::string &error);
    bool catalogFeedJson(size_t limit, uint64_t before_ts,
                         const std::string &before_id,
                         const std::vector<std::string> &authors,
                         std::string &response_json, std::string &error);
    std::string searchJson(const std::string &query, const std::string &scope,
                           size_t limit);
    std::string channelPostsJson(const std::string &tag, size_t limit,
                                 uint64_t before_ts,
                                 const std::string &before_id,
                                 bool &ok, std::string &error);
    std::string channelsJson(size_t limit);
    bool catalogCollectionJson(const std::string &id,
                               std::string &response_json,
                               std::string &error);
    bool catalogCollectionsJson(size_t limit, std::string &response_json,
                                std::string &error);
    /* Explicit public BitTorrent/WebSeed export (discoverable public
       collections only; never automatic and never for private content). */
    bool collectionPublicExportEligible(const std::string &id,
                                        std::string &error);
    bool createPublicCollectionExport(const std::string &id,
                                      std::string &response_json,
                                      std::string &error);
    bool createPublicCollectionExportWithFormat(const std::string &id,
                                                const std::string &format,
                                                std::string &response_json,
                                                std::string &error);
    bool publicCollectionSelectedMagnetJson(
        const std::string &id, const std::vector<std::string> &files,
        std::string &response_json, std::string &error);
    bool publicFetchCollectionContent(
        const std::string &id, const std::vector<std::string> &files,
        const std::string &webseed, const std::string &torrent_url,
        std::string &response_json, std::string &error);
    bool collectionPublicExportJson(const std::string &id,
                                    std::string &response_json,
                                    std::string &error);
    bool removePublicCollectionExport(const std::string &id,
                                      std::string &response_json,
                                      std::string &error);
    bool getPublicCollectionTorrent(const std::string &id,
                                    std::string &torrent_bytes,
                                    std::string &error);
    bool publicCollectionWebseedFileInfo(
        const std::string &id, const std::string &torrent_name,
        const std::string &path,
        peeria::catalog::CollectionFile &out_file, std::string &local_path,
        std::string &mime, uint64_t &size, bool &complete,
        std::string &error);
    bool isCollectionPublicExported(const std::string &id) const;
    bool requestCatalogCollectionMessage(const std::string &peer_pk_hex,
                                         const std::string &collection_id,
                                         bool blocks_only);
    bool fetchCatalogCollectionContent(const std::string &id,
                                       const std::vector<std::string> &files,
                                       std::string &response_json,
                                       std::string &error);
    bool storeCatalogBlockBytes(const std::string &collection, uint64_t block,
                                const std::vector<uint8_t> &data,
                                std::string &error);
    bool requestCatalogBlocks(const std::string &id,
                              const std::vector<uint64_t> &blocks,
                              std::string &error,
                              size_t *sent_count_out = nullptr,
                              std::set<std::string> *used_providers_out = nullptr);
    bool catalogCollectionStreamInfo(const std::string &id,
                                     const std::string &path,
                                     peeria::catalog::CollectionFile &out_file,
                                     std::string &local_path, std::string &mime,
                                     uint64_t &size, bool &complete,
                                     std::string &error);
    bool waitCatalogBlock(const std::string &id, uint64_t block,
                          int timeout_ms);
    bool catalogCollectionBlockSize(const std::string &id,
                                    uint64_t &block_size,
                                    std::string &error) const;
    void trackCatalogStream(const std::string &id, int delta);
    bool catalogCollectionFileInfo(const std::string &id,
                                   const std::string &path,
                                   std::string &local_path, std::string &mime,
                                   uint64_t &size, std::string &error);
    bool setCatalogCollectionPinned(const std::string &id, bool pinned,
                                    std::string &response_json,
                                    std::string &error);
    std::string catalogPinsJson() const;
    bool catalogCacheStats(uint64_t &bytes, uint64_t &pinned_count,
                           std::string &error) const;
    bool enrollWorker(const peeria::json::Value &body,
                      std::string &response_json, std::string &error);
    bool removeWorker(const std::string &id, std::string &response_json,
                      std::string &error);
    bool workersStatusJson(std::string &response_json, std::string &error);
    bool workerDirectoryJson(std::string &response_json, std::string &error);
    bool collectionPlacementJson(const std::string &id, size_t replicas,
                                 std::string &response_json,
                                 std::string &error);
    bool contentStatusJson(std::string &response_json, std::string &error);
    bool workerAutoscalePlanJson(int collections_per_worker, int min_workers,
                                 int max_workers, std::string &response_json,
                                 std::string &error);

    bool backupAll() const;
    bool setBackupAll(bool enabled);
    bool autoRotateOnCompromise() const;
    bool setAutoRotateOnCompromise(bool enabled);
    void setContactAutoDownload(const std::string &pk_hex, bool enabled);
    void removeContactAutoDownload(const std::string &pk_hex);
    bool contactAutoDownload(const std::string &pk_hex) const;
    bool setAutoShare(bool enabled, const std::string &folder,
                      bool recursive, std::string &error);

    std::string linkPreviewJson(const std::string &url, bool fetch,
                                std::string &error, bool force = false);
    bool linkPreviewImage(const std::string &key, std::string &path,
                          std::string &mime, std::string &error) const;
    bool resolveVideoLink(const std::string &url, std::string &stream_url,
                          std::string &media_kind, std::string &title,
                          std::string &error);
    bool linkPreviewsEnabled() const;
    bool setLinkPreviews(bool enabled, std::string &error);
    std::string companionStatusJson();
    std::string companionDhtAssistJson() const;
    bool companionPairStart(std::string &response_json, std::string &error);
    bool companionCompletePairing(const peeria::json::Value &body,
                                  std::string &error);
    bool companionUnpair(std::string &error);

    bool companionControlVerify(const std::string &method, const std::string &path,
                                const std::string &timestamp, const std::string &nonce,
                                const std::string &signature, const std::string &body,
                                const std::string &device_cert_token,
                                const std::string &root_chain_csv,
                                std::string &error);
    void companionRecordHeartbeat();
    std::string companionPresenceJson();
    std::string mailboxStatusJson();
    std::string mailboxPollJson(size_t limit);
    bool mailboxAck(const std::vector<std::string> &ids, size_t &acked);
    bool companionRevokeDevice(const std::string &key_or_fingerprint, bool &removed,
                               std::string &error);

    bool companionEnabled() const { return m_cfg.companion_enabled; }
    std::string companionParentPk() const;
    bool companionAcceptDirectory(const std::string &raw,
                                  std::string &response_json,
                                  std::string &error);
    std::string companionDirectoryStatusJson();
    bool companionDirectoryRejectsCert(const std::string &cert_token,
                                       std::string &error);

    /* Phase 7.6 M2: device directory, pairing, renewal, root rotation. */
    std::string devicesStatusJson();
    bool deviceDirectoryJson(std::string &directory_json,
                             std::string &error);
    bool devicePairStart(std::string &response_json, std::string &error);
    bool devicePairRequest(const std::string &code,
                           const std::string &device_pk,
                           const std::string &name, const std::string &kind,
                           std::string &response_json, std::string &error,
                           const std::string &secret = std::string(),
                           bool require_secret = false);
    bool devicePairApprove(const std::string &request_id,
                           std::string &response_json, std::string &error);
    bool devicePairReject(const std::string &request_id,
                          std::string &response_json, std::string &error);
    bool devicePairRequestStatus(const std::string &request_id,
                                 std::string &response_json,
                                 std::string &error,
                                 const std::string &secret = std::string(),
                                 bool require_secret = false);
    bool deviceRenew(const std::string &serial, int expires_days,
                     std::string &response_json, std::string &error);
    bool deviceRevoke(const std::string &serial, std::string &response_json,
                      std::string &error);
    bool deviceRotate(const std::string &serial,
                      const std::string &new_device_pk,
                      std::string &response_json, std::string &error);
    bool identityRootStatus(std::string &response_json, std::string &error);
    bool identityAddWitness(const std::string &witness_token,
                            std::string &response_json, std::string &error);
    bool identityRotateRoot(const std::string &reason,
                            std::string &response_json, std::string &error);
    bool identityBackup(const std::string &passphrase,
                        std::string &response_json, std::string &error);
    bool deviceEmergencyRotate(const std::string &lost_serial,
                               const std::string &reason,
                               std::string &response_json, std::string &error);
    bool identityRecoveryBundle(const std::string &passphrase,
                                std::string &response_json,
                                std::string &error);
    bool identityRecoveryVerify(const std::string &bundle_json,
                                std::string &response_json,
                                std::string &error);
    bool identityOwnDeviceShare(const std::string &device_pk_hex,
                                std::string &response_json,
                                std::string &error);
    bool identityBackupShare(const std::string &peer_hex,
                             const std::string &passphrase,
                             std::string &response_json,
                             std::string &error);
    std::string backupSharesJson();
    std::string receivedBackupsJson();
    bool identityBackupNotifyCompromise(const std::string &owner_hex,
                                        const std::string &bundle_id,
                                        const std::string &reason,
                                        std::string &response_json,
                                        std::string &error);
    std::string backupAlertsJson();
    bool backupAlertsAck(const std::string &id, bool all,
                         std::string &response_json, std::string &error);
    bool identityReplicaTargetAdd(const std::string &url,
                                  const std::string &token,
                                  const std::string &label,
                                  std::string &response_json,
                                  std::string &error);
    bool identityReplicaTargetRemove(const std::string &id,
                                     std::string &response_json,
                                     std::string &error);
    std::string backupReplicasJson();
    bool identityReplicaPush(const std::string &target_id,
                             bool force, std::string &response_json,
                             std::string &error);
    bool vaultStoreBackup(const std::string &bundle_json,
                          std::string &response_json, std::string &error);
    std::string vaultBackupsJson(const std::string &owner_hex,
                                 const std::string &bundle_id,
                                 std::string &error);
    bool identityStateExport(const std::string &passphrase,
                             std::string &response_json,
                             std::string &error);
    bool identityStateVerify(const std::string &snapshot_json,
                             std::string &response_json,
                             std::string &error);
    bool identityStateImport(const std::string &snapshot_json,
                             const std::string &passphrase,
                             std::string &response_json,
                             std::string &error);
    bool vaultStoreState(const std::string &snapshot_json,
                         std::string &response_json, std::string &error);
    std::string vaultStateSnapshotsJson(const std::string &owner_hex,
                                        const std::string &snapshot_id,
                                        std::string &error);
    void maybeReplicateRecoveryBundles();

    std::string mirrorStatusJson();
    bool mirrorUnpinCollections(const std::string &post_id,
                                const std::string &collection_id, bool all,
                                std::string &error);

    /* Phase 7.7: realtime events, storage pins and cache policy. */
    uint64_t streamSeq() const;
    std::vector<StreamEvent> waitStreamEvents(uint64_t since, int timeout_ms,
                                              uint64_t &current_seq);
    void publishStreamEvent(const std::string &type,
                            const std::string &data_json);
    bool setCacheQuotaMb(int quota_mb, std::string &error);
    bool pruneCache(std::string &response_json, std::string &error);

    /* Phase 7.6 M4: cross-person endorsements (web of trust). */
    bool createEndorsement(const std::string &subject_hex,
                           const std::vector<std::pair<std::string, std::string>> &claims,
                           const std::string &note,
                           const std::string &visibility,
                           int expires_days,
                           const std::string &subject_root_hex,
                           uint64_t subject_chain_seq,
                           std::string &response_json, std::string &error);
    bool withdrawEndorsement(const std::string &endorsement_id,
                             const std::string &reason,
                             std::string &response_json, std::string &error);

    /* Phase 7.6 M3: own-device sync, read state and profile envelopes. */
    void syncOwnDevices();
    bool markMessagesRead(const std::string &peer_hex, uint64_t timestamp);
    void broadcastProfileEnvelope(const std::string &name);

    /* Peer policies, follow records, message requests and channels. */
    std::string peerPolicyJson() const;
    std::string peerPolicyStateJson() const;
    std::string peerRelationsJson();
    std::string followRecordsSyncJson() const;
    void refreshKnownContactsCache();
    bool peerIsBlocked(const std::string &peer_hex) const;
    bool applyPeerPolicyRequest(const std::string &raw,
                                std::string &response_json,
                                std::string &error);
    bool acceptMessageRequest(const std::string &peer_hex,
                              std::string &response_json,
                              std::string &error);
    bool declineMessageRequest(const std::string &peer_hex,
                               std::string &response_json,
                               std::string &error);
    bool allowConversation(const std::string &peer_hex, bool allowed,
                           std::string &response_json, std::string &error);
    bool blockPeer(const std::string &peer_hex, bool blocked,
                   std::string &response_json, std::string &error);
    bool sendFollowRecord(const std::string &followee_hex,
                          const std::string &action, std::string &error);
    bool commentProofsForPost(const std::string &post_author,
                              const peeria::catalog::PostMetadata &meta,
                              std::vector<std::string> &proofs,
                              std::string &error);
    bool peerRelationState(const std::string &peer_hex,
                           peeria::peer::RelationState &out) const;
    std::string messageRequestsJson() const;
    std::string channelSubscriptionsJson() const;
    std::string channelBlocksJson() const;
    std::string channelBlocksSyncJson() const;
    bool subscribeChannel(const std::string &tag,
                          const std::string &raw_body,
                          std::string &response_json, std::string &error);
    bool unsubscribeChannel(const std::string &tag, std::string &response_json,
                            std::string &error);
    bool setChannelIncludeMainFeed(const std::string &tag, bool enabled,
                                   std::string &response_json,
                                   std::string &error);
    bool setChannelMuted(const std::string &tag, bool muted,
                         std::string &response_json, std::string &error);
    std::vector<std::string> includedChannelTags() const;
    bool ingestChannelEntry(const std::string &raw_entry,
                            std::string &response_json, std::string &error);
    /* Signed moderation/delegation/ban records. */
    bool createModerationGrant(const std::string &moderator,
                               const std::string &scope,
                               const std::string &post_id,
                               uint64_t expires_at,
                               std::string &response_json, std::string &error);
    bool revokeModerationGrant(const std::string &grant_id, uint64_t seq,
                               std::string &response_json, std::string &error);
    bool createModerationAction(const std::string &action,
                                const std::string &author,
                                const std::string &post_id,
                                const std::string &activity_id,
                                const std::string &target_author,
                                const std::string &delegation_raw,
                                std::string &response_json, std::string &error);
    bool moderationRecordsJson(const std::string &post_id,
                               std::string &response_json, std::string &error);
    bool moderationBanRecordsJson(const std::string &owner,
                                  std::string &response_json,
                                  std::string &error);
    bool moderationAuditJson(size_t limit, const std::string &action,
                             const std::string &actor,
                             const std::string &post_id,
                             const std::string &channel,
                             std::string &response_json, std::string &error);

    const ServerConfig &config() const { return m_cfg; }
    std::string identityPkHex() const;

private:
    struct Task {
        std::function<void()> fn;
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    static void taskTrampoline(void *userdata);
    static void eventCallback(const p2pp_event_t *event, void *userdata);
    static int seedLoadCallback(void *userdata, const char *name,
                                uint8_t out[32]);
    static int seedSaveCallback(void *userdata, const char *name,
                                const uint8_t seed[32]);
    int loadSeedBytes(const char *name, uint8_t out[32]);
    int saveSeedBytes(const char *name, const uint8_t seed[32]);
    void setSeedError(const std::string &error);
    std::string seedError() const;
    void threadMain();
    void onEvent(const p2pp_event_t *event);

    void loadPeerPolicy();
    void savePeerPolicyLocked() const;
    bool directMessageAllowedFor(const std::string &peer_hex) const;
    void handleFollowEnvelope(const std::string &raw_envelope);
    void loadChannelSubscriptions();
    void saveChannelSubscriptionsLocked() const;
    void loadMessages();
    void appendMessageFile(const MessageItem &msg);
    void storeMessage(const MessageItem &msg);
    bool hasRecentIncomingMessage(const std::string &peer_pk_hex,
                                  const std::string &text,
                                  uint64_t timestamp) const;
    void loadAutoShare();
    void saveAutoShare() const;
    void scanAutoShareFolder();
    void enqueueMessageMediaFetch(const std::string &sender_pk_hex,
                                  const std::string &raw_message);
    void processPendingMessageMediaFetches();
    bool filterCompanionCatalogMessage(
        const std::string &sender_pk_hex,
        peeria::catalog::CatalogSyncMessage &message);
    void runMirrorMaintenance();
    void runBackupAllMaintenance();
    void assistCompanionDht();
    void maybeConnectParentTunnel();
    void loadMirrorUnpinned();
    void saveMirrorUnpinnedLocked() const;
    void loadContactAutoDownloadPrefs();
    void saveContactAutoDownloadPrefsLocked() const;
    void enqueueMailbox(const std::string &kind, const std::string &payload,
                        const std::string &dedupe_key);
    void resetCompanionPresence();

    struct PairingSession {
        std::string id;
        std::string code;
        std::string secret;
        uint64_t created_at = 0;
        uint64_t expires_at = 0;
    };
    struct PairingRequest {
        std::string id;
        std::string code;
        std::string secret;
        std::string device_pk;
        std::string name;
        std::string kind;
        std::string status; /* pending | approved | rejected */
        uint64_t created_at = 0;
        uint64_t expires_at = 0;
        std::string cert_token;
        std::string serial;
        uint64_t cert_expires_at = 0;
    };
    std::string deviceDirectoryPath() const;
    std::string companionDirectoryPath() const;
    bool refreshIdentityCache(std::string &error);
    bool initDeviceState(std::string &error);
    bool rebuildDeviceDirectoryLocked(std::string &error);
    bool loadCompanionDirectoryLocked(std::string &error);
    bool companionDirectoryRejectsCertLocked(const std::string &cert_token,
                                             std::string &error);
    void clearCompanionDirectoryLocked();
    void saveRootWitnesses();
    void loadRootWitnesses();

    /* Phase 7.6 M3: directory exchange, witness gossip and own-device sync. */
    std::string contactDirectoryPath() const;
    void loadContactDirectories();
    void saveContactDirectoriesLocked();
    void setOwnDirectoryRaw(const std::string &raw);
    std::vector<ContactDeviceItem> contactDevicesFor(const std::string &identity_hex) const;
    std::vector<std::string> takeReceivedWitnesses();
    void onContactOnline(const uint8_t *pk, const uint8_t *device_pk,
                         bool has_device_pk);
    void sendCatalogHello(p2pp_daemon_t *d, const uint8_t pk[32]);
    void sendOwnCatalogHeadTo(p2pp_daemon_t *d, const std::string &peer_hex);
    void requestCatalogAuthorFeed(p2pp_daemon_t *d, const std::string &peer_hex,
                                  const std::string &author_hex);
    void handleCatalogMessage(const std::string &sender_pk_hex,
                              const std::string &raw);
    void handleContentMessage(const std::string &sender_pk_hex,
                              const std::string &raw);
    void sendContentAvailability(p2pp_daemon_t *d,
                                 const uint8_t recipient_pk[32]);
    /* BEP-54-style content-protocol eviction notice (drop_blocks). */
    void announceBlocksDropped(
        const std::string &collection,
        const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
        const std::string &exclude_pk_hex = "");
    void retryContentBlockOnDaemon(p2pp_daemon_t *d, const std::string &key,
                                   const std::string &failed_provider);
    void contentMaintenanceLoop();
    void runContentMaintenance();
    void loadWorkers();
    bool publishCatalogEntry(const std::string &kind, const std::string &text,
                             const std::vector<peeria::catalog::FeedMediaRef> &media,
                             const std::string &repost_of,
                             const std::string &extra,
                             std::string &response_json, std::string &error);
    bool signAndStorePostActivity(peeria::catalog::PostActivity &activity,
                                  std::string &error);
    void broadcastPostActivity(const peeria::catalog::PostActivity &activity,
                               const std::string &exclude_peer = "",
                               p2pp_daemon_t *direct_daemon = nullptr);
    void requestPostActivity(const std::string &post_id,
                             const std::string &peer_pk = "",
                             p2pp_daemon_t *direct_daemon = nullptr);
    void ensurePostMediaRetained(const std::string &post_id,
                                 const std::string &action = "");
    void flushPendingCatalog();
    bool signModerationEnvelope(const std::string &kind,
                                const std::string &payload,
                                std::string &raw_envelope, std::string &error);
    bool recordSignedUserBan(const std::string &target_hex, bool banned,
                             p2pp_daemon_t *direct_daemon = nullptr);
    void broadcastUserBanRecord(const std::string &raw_record);
    void broadcastModerationRecord(const std::string &post_id,
                                   const std::string &raw_record);
    void requestPostModeration(const std::string &post_id,
                               const std::string &peer_pk = "",
                               p2pp_daemon_t *direct_daemon = nullptr);
    void broadcastPostOverlayRecord(const std::string &post_id,
                                    const std::string &raw_record);
    void requestPostOverlay(const std::string &post_id,
                            const std::string &peer_pk = "",
                            p2pp_daemon_t *direct_daemon = nullptr);
    void broadcastChannelUpdate(const std::string &tag,
                                const std::string &raw_entry);
    void announceChannelPush(const std::string &tag, bool enabled);
    void broadcastChannelManifest(const std::string &tag,
                                  const std::string &raw_record);
    void broadcastChannelAction(const std::string &raw_record);
    bool saveWorkersLocked(std::string &error) const;
    bool buildWorkerDirectoryLocked(uint64_t now, std::string &error);
    bool ingestContactDirectory(const std::string &expected_identity,
                                const std::string &raw, std::string &error);
    bool handleDirectoryEnvelope(const std::string &author_hex,
                                 const std::string &directory_raw);
    bool handleWitnessEnvelope(const std::string &author_hex,
                               const std::string &witness_token);
    bool handleSyncEnvelope(const std::string &author_hex,
                            const std::string &sealed_payload);
    bool handleBackupShareEnvelope(const std::string &author_hex,
                                   const std::string &payload);
    bool handleBackupCompromiseEnvelope(const std::string &author_hex,
                                        const std::string &payload);
    bool buildOwnDeviceShareFor(const std::string &device_pk_hex,
                                bool on_daemon_thread,
                                std::string &share_json,
                                std::string &error);
    void sendOwnRecoveryShareToDevice(const std::string &device_pk_hex);
    bool handleOwnDeviceShareEnvelope(const std::string &author_hex,
                                      const std::string &payload);
    bool buildRecoveryBundle(const std::string &passphrase,
                             std::string &bundle_json,
                             std::string &bundle_id,
                             uint64_t &root_seq, std::string &error);
    void loadBackupShares();
    void saveBackupShares();
    void loadReceivedBackups();
    void saveReceivedBackups();
    void loadBackupAlerts();
    void saveBackupAlerts();
    void loadReplicaTargets();
    void saveReplicaTargets();
    void loadVaultBackups();
    void saveVaultBackups();
    void loadVaultStates();
    void saveVaultStates();
    bool cacheLatestRecoveryBundle(const std::string &bundle_json);
    bool pushReplicaBundleToTargets(const std::string &target_id,
                                    bool force,
                                    std::string &response_json,
                                    std::string &error);
    bool pushStateSnapshotToTargets(const std::string &target_id,
                                    bool force,
                                    std::string &response_json,
                                    std::string &error);
    bool isTrustedContactDirect(const std::string &pk_hex) const;
    std::string buildSyncStateJson();
    void applySyncStateJson(const std::string &json);
    void sendSyncToOwnDevices(const std::string &directory_raw,
                              bool exclude_self);
    void sendOwnStateSync();
    void broadcastOwnDirectory();
    void resolveContactDevices(const std::string &identity_hex,
                               const DeviceDirectory &dir);
    void loadForkWarnings();
    void saveForkWarningsLocked();
    void loadReadState();
    void saveReadState();
    bool handleProfileEnvelope(const std::string &author_hex,
                               const std::string &payload);
    bool handleEndorsementEnvelope(const std::string &kind,
                                   const std::string &payload,
                                   bool from_daemon_thread);
    struct DirectContactShareRecord {
        std::string id;
        std::string sharer;
        std::string subject;
        std::string profile_entry_id;
        std::string profile_entry_raw;
        std::string profile_name;
        std::string note;
        std::string via;
        uint64_t timestamp = 0;
        uint64_t received_at = 0;
    };
    bool resolveContactShareSubject(const std::string &subject,
                                    const std::string &requested_profile,
                                    std::string &profile_entry_id,
                                    std::string &profile_entry_raw,
                                    std::string &device_directory_raw,
                                    std::string &error);
    bool handleContactShareEnvelope(const std::string &sender,
                                    const std::string &payload,
                                    bool from_daemon_thread);
    void requestCatalogSegmentsFrom(const std::string &peer_pk_hex,
                                    const std::string &author_hex,
                                    uint64_t after_seq,
                                    bool daemon_thread);
    void loadDirectContactShares();
    void saveDirectContactSharesLocked() const;
    mutable std::mutex m_contact_shares_mutex;
    std::map<std::string, DirectContactShareRecord> m_direct_contact_shares;
    std::set<std::string> m_dismissed_contact_shares;
    void loadEndorsements();
    int pruneCacheOnDaemon(uint64_t *freed_out);
    void saveEndorsementsLocked();
    void sendEndorsementEnvelope(const std::string &kind,
                                 const std::string &payload,
                                 const std::string &subject_hex,
                                 const std::string &exclude_pk,
                                 bool daemon_thread);
    void fillEndorsementSnapshot(NodeSnapshot &s) const;
    bool applyEndorsementTokenLocked(const std::string &token,
                                     const std::string &withdrawal_token,
                                     bool &changed);
    bool contactDirectoryMetaFor(const std::string &identity_hex,
                                 std::string &root_pk_hex,
                                 uint64_t &revision, bool &fork) const;
    bool storeWitnessTokenLocked(const std::string &witness_token,
                                 std::string &error);
    void pushCompanionDirectoryLocked();

    bool nodeLiveContact(const std::string &pk_hex) const;
    std::vector<std::string> nodeLiveProofsFor(const std::string &viewer,
                                               const std::string &author) const;
    bool nodeLiveViewerAllowed(const std::string &event_id,
                               const peeria::live::LiveEffectiveState &state,
                               const std::string &viewer,
                               const std::vector<std::string> &proofs,
                               uint64_t now, std::string &error) const;
    bool nodeLiveSeedingAllowed(const std::string &event_id,
                                const std::string &author) const;
    bool nodeLiveStorageAvailable(const std::string &event_id,
                                  size_t incoming_bytes) const;
    void sendNodeLiveFrame(const std::string &recipient,
                           const peeria::live::LiveWireMessage &message,
                           p2pp_daemon_t *daemon);
    void sendNodeLiveChunk(const std::string &recipient,
                           const peeria::live::LiveChunk &chunk,
                           const std::string &media, p2pp_daemon_t *daemon);
    void loadLiveSeedSettings();
    void saveLiveSeedSettings() const;
    void purgeNodeCollection(const std::string &id);
    void enqueueLiveReplayFetch(const std::string &peer_pk,
                                const std::string &collection_id);
    void processPendingLiveReplays();
    bool loadNodeLiveEvent(const std::string &event_id,
                           peeria::catalog::FeedEntry &entry,
                           peeria::live::LiveEffectiveState &state,
                           peeria::live::LiveStateRecord &current,
                           bool &has_current, std::string &error) const;
    bool publishNodeLiveState(const std::string &event_id,
                              const peeria::live::LiveStateRecord &record,
                              std::string &response_json, std::string &error);
    void broadcastNodeLiveAnnounce(const std::string &event_id,
                                   const peeria::live::LiveEffectiveState &state);
    void broadcastNodeLiveChunk(const peeria::live::LiveChunk &chunk,
                                const peeria::live::LiveEffectiveState &state);

    ServerConfig m_cfg;
    p2pp_daemon_t *m_daemon = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_finished{false};
    std::atomic<int> m_result{0};
    std::atomic<uint64_t> m_lastProfileSeq{0};

    mutable std::mutex m_state_mutex;
    mutable std::mutex m_seed_error_mutex;
    std::string m_seed_error;
    int m_dht_good = 0;
    int m_dht_dubious = 0;
    int m_dht_cached = 0;
    int m_dht_incoming = 0;
    bool m_backup_all = false;
    bool m_auto_rotate_on_compromise = false;
    std::atomic<bool> m_auto_rotation_pending{false};
    mutable std::mutex m_contact_prefs_mutex;
    std::map<std::string, bool> m_contact_auto_download;
    mutable std::mutex m_peer_policy_mutex;
    peeria::peer::AudiencePolicy m_message_policy =
        peeria::peer::defaultMessagePolicy();
    peeria::peer::AudiencePolicy m_comment_policy =
        peeria::peer::defaultCommentPolicy();
    std::set<std::string> m_allow_conversation;
    std::set<std::string> m_blocked_peers;
    std::map<std::string, uint64_t> m_declined_requests;
    std::set<std::string> m_known_contacts;
    uint64_t m_peer_policy_updated_at = 0;
    struct ChannelSubscription {
        std::string tag;
        uint64_t added_at = 0;
        uint64_t last_seen = 0;
        uint64_t last_sync_at = 0;
        bool include_in_main_feed = false;
        bool muted = false;
        uint32_t cache_limit = 200;
        bool push_enabled = false;
        std::string sources_json = "{}";
    };
    mutable std::mutex m_channels_mutex;
    std::map<std::string, ChannelSubscription> m_channel_subscriptions;
    std::vector<MessageItem> m_messages;
    std::vector<ActivityItem> m_activity;
    std::map<std::string, std::pair<uint64_t, uint32_t>> m_inbound_rates;
    std::string m_identity_pk_hex;
    std::string m_root_pk_hex;
    std::string m_device_pk_hex;
    std::string m_device_cert_token;
    std::vector<std::string> m_root_chain_tokens;
    bool m_delegated_device = false;
    bool m_has_root_key = false;
    std::unique_ptr<Companion> m_companion;

    mutable std::mutex m_devices_mutex;
    DeviceDirectory m_device_directory;
    bool m_device_directory_loaded = false;
    std::vector<PairingSession> m_pair_sessions;
    std::vector<PairingRequest> m_pair_requests;
    std::vector<std::string> m_root_witnesses;

    mutable std::mutex m_recovery_mutex;
    std::vector<BackupShareRecord> m_backup_shares;
    bool m_backup_shares_loaded = false;
    std::vector<ReceivedBackupRecord> m_received_backups;
    bool m_received_backups_loaded = false;
    std::vector<BackupAlertRecord> m_backup_alerts;
    bool m_backup_alerts_loaded = false;
    std::vector<BackupReplicaTarget> m_replica_targets;
    bool m_replica_targets_loaded = false;
    std::vector<ReceivedBackupRecord> m_vault_backups;
    bool m_vault_backups_loaded = false;
    std::vector<ReceivedBackupRecord> m_vault_states;
    bool m_vault_states_loaded = false;
    uint64_t m_replica_last_scan = 0;

    mutable std::mutex m_sync_mutex;
    std::map<std::string, std::string> m_contact_directory_raw;
    std::map<std::string, DeviceDirectory> m_contact_directories;
    std::string m_own_directory_raw;
    std::vector<std::string> m_received_witnesses;
    std::map<std::string, uint64_t> m_read_state;
    std::map<std::string, ForkWarningItem> m_fork_warnings;
    std::map<std::string, std::vector<std::string>> m_sync_chunks;
    std::map<std::string, std::string> m_contact_profile_names;
    bool m_profile_signed = false;
    std::string m_profile_entry_id;
    std::atomic<bool> m_profile_republish_pending{false};
    struct PendingMessageMedia {
        std::string sender_pk;
        std::string collection;
        std::string path;
        int attempts = 0;
    };
    mutable std::mutex m_message_media_mutex;
    std::vector<PendingMessageMedia> m_pending_message_media;

    struct StoredEndorsementRecord {
        std::string token;
        std::string withdrawal_token;
        uint64_t received_at = 0;
    };
    mutable std::mutex m_endorsements_mutex;
    std::map<std::string, StoredEndorsementRecord> m_endorsements;

    mutable std::mutex m_stream_mutex;
    std::condition_variable m_stream_cv;
    std::deque<StreamEvent> m_stream_events;
    uint64_t m_stream_seq = 0;
    mutable std::mutex m_pins_mutex;
    uint64_t m_cache_quota_bytes = 0;
    mutable std::mutex m_auto_share_mutex;
    bool m_auto_share_loaded = false;
    bool m_auto_share_enabled = false;
    std::string m_auto_share_folder;
    bool m_auto_share_recursive = false;
    std::set<std::string> m_auto_share_published;
    std::atomic<bool> m_auto_share_scanning{false};
    uint64_t m_auto_share_last_scan = 0;

    mutable std::mutex m_mirror_mutex;
    std::set<std::string> m_mirror_unpinned;
    bool m_mirror_unpinned_loaded = false;
    uint64_t m_mirror_quota_bytes = 0;
    mutable std::mutex m_companion_directory_mutex;
    DeviceDirectory m_companion_directory;
    bool m_companion_directory_loaded = false;
    std::string m_companion_witness_token;

    std::unique_ptr<Mailbox> m_mailbox;
    std::unique_ptr<LinkPreviewService> m_link_previews;
    std::unique_ptr<WorkerController> m_worker_controller;
    mutable std::mutex m_catalog_mutex;
    std::mutex m_catalog_publish_mutex;
    mutable std::mutex m_public_export_mutex;
    mutable std::mutex m_retention_mutex;
    peeria::catalog::RetentionSettings m_retention_settings;
    bool m_retention_dirty = false;
    mutable std::mutex m_ai_mutex;
    peeria::ai::AiConfig m_ai_config;
    std::deque<uint64_t> m_ai_request_times;
    mutable std::mutex m_ai_sync_mutex;
    uint64_t m_ai_sync_chat_updated = 0;
    std::string m_ai_sync_chat_messages_json = "[]";
    std::map<std::string, std::pair<uint64_t, std::string>> m_ai_sync_threads;
    uint64_t m_ai_sync_config_updated = 0;
    std::string m_ai_sync_config_json;
    void saveAiSyncStateLocked() const;
    struct RetentionCollectionPlan {
        std::string collection;
        bool has_references = false;
        bool keep = true;
        bool evict_allowed = false;
        bool protected_item = false;
        bool availability_hold = false;
        bool auto_fetch = false;
        bool stop_seeding = false;
        bool pinned = false;
        bool complete = false;
        bool blocks_known = false;
        uint64_t retain_until = 0;
        int priority = 0;
        uint64_t min_complete_replicas = 0;
        uint64_t observed_complete_replicas = 0;
        uint64_t observed_partial_replicas = 0;
        uint64_t availability_hold_until = 0;
        std::vector<std::string> reasons;
    };
    struct RetentionPostPlan {
        std::string post_id;
        std::string author;
        int64_t ts = 0;
        peeria::catalog::RetentionDecision decision;
        uint64_t observed_complete_replicas = 0;
        std::vector<std::string> collections;
    };
    void buildRetentionPlan(
        const std::string &post_filter,
        std::vector<RetentionPostPlan> &posts,
        std::map<std::string, RetentionCollectionPlan> &collections);
    void observedReplicaCounts(const std::string &collection,
                               uint64_t block_count,
                               uint64_t freshness_seconds,
                               uint64_t &complete, uint64_t &partial) const;
    struct RemoteRetentionInventory {
        std::string device_pk;
        std::string role;
        uint64_t used_bytes = 0;
        uint64_t quota_bytes = 0;
        uint64_t complete_collections = 0;
        uint64_t partial_collections = 0;
        uint64_t protected_collections = 0;
        uint64_t comment_only_collections = 0;
        std::vector<std::string> retained_collections;
        std::vector<std::string> complete_collection_ids;
        std::vector<std::string> comment_only_collection_ids;
        uint64_t updated_at = 0;
    };
    std::string m_retention_role = "archive";
    std::map<std::string, RemoteRetentionInventory> m_remote_retention_inventories;
    void loadRetentionSettings();
    void loadAiConfig();
    void streamAiPrompt(
        const peeria::ai::AiConfig &config,
        const peeria::ai::AiPrompt &prompt, const std::string &task_name,
        const std::function<bool(const char *, size_t)> &writer);
    void saveRetentionSettingsLocked() const;
    void saveRetentionNodeSettingsLocked() const;
    void saveRemoteRetentionInventoriesLocked() const;
    bool retentionPlacementAllowsFetch(const std::string &collection,
                                       uint64_t size, bool protected_item,
                                       uint64_t min_replicas) const;
    std::atomic<uint64_t> m_last_retention_maintenance{0};
    std::map<std::string, uint64_t> m_retention_fetch_attempts;
    mutable std::mutex m_availability_state_mutex;
    std::map<std::string, uint64_t> m_availability_hold_until;
    std::thread m_content_thread;
    std::atomic<bool> m_content_stop{false};
    std::mutex m_content_cv_mutex;
    std::condition_variable m_content_cv;
    mutable std::mutex m_block_wait_mutex;
    std::condition_variable m_block_wait_cv;
    std::unique_ptr<peeria::catalog::CatalogStore> m_catalog;
    std::unique_ptr<peeria::catalog::CatalogSyncSession> m_catalog_sync;
    peeria::live::LiveChunkStore m_live_chunks;
    bool m_live_seed_enabled = true;
    bool m_live_background_seeding = true;
    uint64_t m_live_max_storage_bytes = 512ULL * 1024ULL * 1024ULL;
    uint64_t m_live_max_events = 16;
    uint32_t m_live_max_chunks_per_relay = 4;
    mutable std::recursive_mutex m_live_mutex;
    std::mutex m_live_control_mutex;
    std::map<std::string, std::set<std::string>> m_live_interested;
    std::map<std::string, uint64_t> m_live_join_sent;
    std::set<std::string> m_live_denied;
    struct PendingLiveReplay {
        std::string peer_pk;
        std::string collection;
        int attempts = 0;
    };
    std::mutex m_live_replay_mutex;
    std::vector<PendingLiveReplay> m_pending_live_replays;
    struct PendingContentBlock {
        std::string collection;
        uint64_t block = 0;
        std::string provider_pk;
        std::set<std::string> tried_providers;
        int connect_rounds = 0;
        uint64_t requested_at = 0;
        peeria::catalog::BlockAssembly assembly;
    };
    struct ContentProviderHint {
        uint64_t last_seen = 0;
        std::string endpoint;
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
    };
    mutable std::mutex m_content_mutex;
    std::map<std::string, PendingContentBlock> m_pending_blocks;
    std::map<std::string, int> m_active_streams;
    std::map<std::string, std::map<std::string, ContentProviderHint>> m_content_providers;
    std::atomic<uint64_t> m_content_blocks_received{0};
    std::atomic<uint64_t> m_content_blocks_served{0};
    std::atomic<uint64_t> m_content_retries{0};
    mutable std::mutex m_workers_mutex;
    std::vector<peeria::catalog::WorkerEntry> m_workers;
    uint64_t m_worker_epoch = 0;
    std::string m_worker_directory_raw;
    bool m_workers_loaded = false;

    mutable std::mutex m_presence_mutex;
    uint64_t m_parent_last_seen = 0;
    uint64_t m_parent_last_heartbeat = 0;

    /* Optional node-assisted DHT reachability (companion announces parent). */
    mutable std::mutex m_dht_assist_mutex;
    uint64_t m_dht_assist_last = 0;
    uint64_t m_dht_assist_count = 0;
    std::vector<std::string> m_dht_assist_targets;
    std::string m_dht_assist_error;

    /* Optional mobile/delegated tunnel reuse (connect to primary via paired
       companion reverse tunnel). */
    std::atomic<uint64_t> m_parent_tunnel_last_attempt{0};
    std::atomic<uint64_t> m_parent_tunnel_attempts{0};
    std::atomic<uint64_t> m_parent_tunnel_last_connected{0};
};

#endif
