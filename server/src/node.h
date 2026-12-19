#ifndef PEERIA_SERVER_NODE_H
#define PEERIA_SERVER_NODE_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "catalog_store.h"
#include "collection_content.h"
#include "content_sync.h"
#include "catalog_sync.h"
#include "worker_directory.h"
#include "config.h"
#include "media.h"
extern "C" {
#include "p2pp/daemon.h"
}

class Companion;
class Mailbox;
namespace peeria {
namespace json {
struct Value;
}
}

struct TorrentItem {
    std::string infohash;
    std::string name;
    std::string filepath; /* internal only, never exposed over HTTP */
    uint64_t total_size = 0;
    uint64_t downloaded = 0;
    uint64_t bytes_served = 0;
    uint64_t added_at = 0;
    uint32_t num_pieces = 0;
    int connected_peers = 0;
    int availability = 0;
    int times_completed = 0;
    bool is_seed = false;
    bool is_profile = false;
    bool pinned = false;
};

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

struct AnnouncedItem {
    std::string infohash;
    std::string name;
    std::string sender_pk_hex;
    uint64_t size = 0;
    uint64_t last_seen = 0;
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

struct PostStatsInfo {
    int seen = 0;
    int reacted = 0;
    int reshares = 0;
    std::map<std::string, int> reactions; /* emoji -> count */
    std::string my_reaction;
    bool reshared_by_me = false;
};

struct EmbeddedPostItem {
    std::string id;
    std::string infohash;
    std::string author_pk_hex;
    std::string author_name;
    uint64_t timestamp = 0;
    std::string text;
    std::vector<MediaItem> media;
};

struct PostItem {
    std::string id;
    std::string descriptor_infohash;
    std::string author_pk_hex;
    std::string author_name;
    bool self = false;
    uint64_t timestamp = 0;
    std::string text;
    std::string title;
    std::string repost_of;
    std::string repost_infohash;
    bool verified = false; /* valid v3 author signature */
    std::vector<MediaItem> media;
    std::vector<EmbeddedPostItem> embedded;
    PostStatsInfo stats;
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
    bool backup_all = false;
    int listen_port = 0;
    int dht_port = 0;
    int dht_good = 0;
    int dht_dubious = 0;
    int dht_cached = 0;
    int dht_incoming = 0;
    int peers = 0;
    std::vector<TorrentItem> torrents;
    std::vector<ContactItem> contacts;
    std::vector<AnnouncedItem> announced;
    std::vector<PostItem> posts;
    std::vector<MessageItem> messages;
    std::vector<ActivityItem> activity;
    std::map<std::string, uint64_t> read_state;
    std::vector<ForkWarningItem> fork_warnings;
    std::vector<EndorsementViewItem> endorsements;
    uint64_t cache_quota_bytes = 0;
    uint64_t cache_used_bytes = 0;
    int cache_pinned_count = 0;
    std::map<std::string, CatalogMediaStatus> catalog_media;
};

struct StreamEvent {
    uint64_t seq = 0;
    std::string type;
    std::string data;
};

/* Headless Peeria Node: owns the C core daemon on a worker thread and
   exposes thread-safe actions plus an event-derived state snapshot. */
class Node {
public:
    explicit Node(const ServerConfig &cfg);
    ~Node();

    Node(const Node &) = delete;
    Node &operator=(const Node &) = delete;

    bool start(std::string &error);
    void stop();
    void join();
    bool isRunning() const { return m_running.load() && !m_finished.load(); }
    bool isFinished() const { return m_finished.load(); }
    int result() const { return m_result.load(); }

    bool callSync(const std::function<void(p2pp_daemon_t *)> &fn, int timeout_ms = 30000);

    NodeSnapshot snapshot();

    bool publishProfile(std::string &entry_id, std::string &error);
    void recordOutgoingMessage(const std::string &peer_pk_hex, const std::string &text);
    void addActivity(const std::string &type, const std::string &text);

    /* Phase 7.8 catalog sync (new signed feed segments/collections). */
    bool publishCatalogPost(const std::string &text,
                            const std::vector<peeria::catalog::FeedMediaRef> &media,
                            const std::string &repost_of,
                            std::string &response_json, std::string &error);
    bool publishCatalogReaction(const std::string &post_id,
                                const std::string &reaction, bool remove,
                                std::string &response_json, std::string &error);
    bool publishCatalogProfile(const std::string &name,
                               std::string &response_json, std::string &error);
    bool importCatalogCollectionRaw(const std::string &raw,
                                    std::string &response_json, std::string &error);
    bool publishCatalogCollectionLocal(
        const std::string &title,
        const std::vector<peeria::catalog::ContentFileSource> &sources,
        std::string &response_json, std::string &error);
    bool publishCatalogCollectionsFromFolder(
        const std::string &folder, bool recursive, const std::string &title,
        size_t max_files, uint64_t max_bytes, std::string &response_json,
        std::string &error);
    bool catalogFeedJson(size_t limit, uint64_t before_ts,
                         const std::string &before_id,
                         const std::vector<std::string> &authors,
                         std::string &response_json, std::string &error);
    bool catalogCollectionJson(const std::string &id,
                               std::string &response_json,
                               std::string &error);
    bool catalogCollectionsJson(size_t limit, std::string &response_json,
                                std::string &error);
    bool requestCatalogCollectionMessage(const std::string &peer_pk_hex,
                                         const std::string &collection_id,
                                         bool blocks_only);
    bool fetchCatalogCollectionContent(const std::string &id,
                                       const std::vector<std::string> &files,
                                       std::string &response_json,
                                       std::string &error);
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

    bool reactToPost(const std::string &post_id, const std::string &post_author_pk,
                     const std::string &reaction, bool remove, std::string &error);
    bool notePostReshare(const std::string &post_id, const std::string &post_author_pk,
                         const std::string &new_post_infohash);

    bool backupAll();
    bool setBackupAll(bool enabled);
    bool setAutoShare(bool enabled, const std::string &folder,
                      bool recursive, std::string &error);

    std::string companionStatusJson();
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
                           std::string &response_json, std::string &error);
    bool devicePairApprove(const std::string &request_id,
                           std::string &response_json, std::string &error);
    bool devicePairReject(const std::string &request_id,
                          std::string &response_json, std::string &error);
    bool devicePairRequestStatus(const std::string &request_id,
                                 std::string &response_json,
                                 std::string &error);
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

    std::string mirrorStatusJson();
    bool mirrorUploadMedia(const std::string &infohash, const std::string &name,
                           const std::string &data, std::string &response_fields,
                           std::string &error);
    bool mirrorUploadPost(const std::string &descriptor_raw,
                          std::string &response_fields, std::string &error);
    bool mirrorUnpin(const std::string &post_id, const std::string &infohash,
                     bool all, std::string &error);

    /* Phase 7.7: realtime events, storage pins and cache policy. */
    uint64_t streamSeq() const;
    std::vector<StreamEvent> waitStreamEvents(uint64_t since, int timeout_ms,
                                              uint64_t &current_seq);
    void publishStreamEvent(const std::string &type,
                            const std::string &data_json);
    bool setTorrentPinned(const std::string &infohash, bool pinned,
                          std::string &response_json, std::string &error);
    bool isTorrentPinned(const std::string &infohash) const;
    std::string pinsJson() const;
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
    void threadMain();
    void onEvent(const p2pp_event_t *event);

    struct PostStatsRecord {
        std::string author_pk;
        std::string infohash;
        std::set<std::string> seen;
        std::map<std::string, std::string> reactions; /* user pk -> emoji */
        std::set<std::string> reshares;
        int remote_seen = 0;
        int remote_reacted = 0;
        int remote_reshares = 0;
        std::map<std::string, int> remote_reactions;
        bool has_remote = false;
        std::string my_reaction;
        bool seen_sent = false;
        bool reshared_by_me = false;
    };

    void loadMessages();
    void appendMessageFile(const MessageItem &msg);
    void storeMessage(const MessageItem &msg);
    bool hasRecentIncomingMessage(const std::string &peer_pk_hex,
                                  const std::string &text,
                                  uint64_t timestamp) const;
    void loadPostStats();
    void savePostStats() const;
    bool handlePostEvent(const std::string &sender_pk_hex, const std::string &raw);
    void sendEventTo(p2pp_daemon_t *d, const std::string &peer_pk_hex,
                     const std::string &event_json);
    void broadcastPostStats(p2pp_daemon_t *d, const std::string &post_id);
    void fillPostStats(PostItem &post, p2pp_daemon_t *d);
    std::string statsBroadcastJson(const std::string &post_id) const;

    struct MirrorMediaRecord {
        std::string infohash;
        std::string name;
        uint64_t size = 0;
        uint64_t added_at = 0;
    };
    struct MirrorPostRecord {
        std::string id;
        std::string infohash;
        std::string author_pk;
        uint64_t timestamp = 0;
        uint64_t size = 0;
        std::vector<std::string> media_ihs;
    };
    std::string mirrorDir() const;
    std::string mirrorPostsDir() const;
    std::string mirrorMediaDir() const;
    std::string mirrorPostPath(const std::string &id) const;
    std::string mirrorMediaPath(const std::string &infohash,
                                const std::string &name) const;
    bool loadMirrorLocked();
    void loadAutoShare();
    void saveAutoShare() const;
    void scanAutoShareFolder();
    void enqueueMessageMediaFetch(const std::string &sender_pk_hex,
                                  const std::string &raw_message);
    void processPendingMessageMediaFetches();
    void saveMirrorLocked() const;
    uint64_t mirrorUsedBytesLocked() const;
    bool mirrorParentAllowedLocked(std::string &parent_pk, std::string &error) const;
    void ensureMirrorSeeded();
    void applyCompanionPostFilter();
    void enqueueMailbox(const std::string &kind, const std::string &payload,
                        const std::string &dedupe_key);
    void resetCompanionPresence();

    struct PairingSession {
        std::string id;
        std::string code;
        uint64_t created_at = 0;
        uint64_t expires_at = 0;
    };
    struct PairingRequest {
        std::string id;
        std::string code;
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
    void handleCatalogMessage(const std::string &sender_pk_hex,
                              const std::string &raw);
    void handleContentMessage(const std::string &sender_pk_hex,
                              const std::string &raw);
    void sendContentAvailability(p2pp_daemon_t *d,
                                 const uint8_t recipient_pk[32]);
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
    void flushPendingCatalog();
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
    void loadEndorsements();
    void loadPins();
    void savePinsLocked() const;
    bool isPinned(const std::string &infohash) const;
    int pruneCacheOnDaemon(p2pp_daemon_t *d, uint64_t *freed_out);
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

    ServerConfig m_cfg;
    p2pp_daemon_t *m_daemon = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_finished{false};
    std::atomic<int> m_result{0};
    std::atomic<uint64_t> m_lastProfileSeq{0};

    mutable std::mutex m_state_mutex;
    int m_dht_good = 0;
    int m_dht_dubious = 0;
    int m_dht_cached = 0;
    int m_dht_incoming = 0;
    bool m_backup_all = false;
    std::vector<MessageItem> m_messages;
    std::vector<ActivityItem> m_activity;
    std::string m_identity_pk_hex;
    std::string m_root_pk_hex;
    std::string m_device_pk_hex;
    std::string m_device_cert_token;
    std::vector<std::string> m_root_chain_tokens;
    bool m_delegated_device = false;
    bool m_has_root_key = false;
    std::unordered_set<std::string> m_requested_media;
    std::map<std::string, PostStatsRecord> m_postStats;
    std::unique_ptr<Companion> m_companion;

    mutable std::mutex m_devices_mutex;
    DeviceDirectory m_device_directory;
    bool m_device_directory_loaded = false;
    std::vector<PairingSession> m_pair_sessions;
    std::vector<PairingRequest> m_pair_requests;
    std::vector<std::string> m_root_witnesses;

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
    std::set<std::string> m_pins;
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
    std::map<std::string, MirrorPostRecord> m_mirror_posts;
    std::map<std::string, MirrorMediaRecord> m_mirror_media;
    bool m_mirror_loaded = false;
    uint64_t m_mirror_quota_bytes = 0;
    mutable std::mutex m_companion_directory_mutex;
    DeviceDirectory m_companion_directory;
    bool m_companion_directory_loaded = false;
    std::string m_companion_witness_token;

    std::unique_ptr<Mailbox> m_mailbox;
    mutable std::mutex m_catalog_mutex;
    std::mutex m_catalog_publish_mutex;
    std::thread m_content_thread;
    std::atomic<bool> m_content_stop{false};
    std::mutex m_content_cv_mutex;
    std::condition_variable m_content_cv;
    std::unique_ptr<peeria::catalog::CatalogStore> m_catalog;
    std::unique_ptr<peeria::catalog::CatalogSyncSession> m_catalog_sync;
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
};

#endif
