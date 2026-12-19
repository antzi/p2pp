#ifndef PEERIA_SERVER_NODE_H
#define PEERIA_SERVER_NODE_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "config.h"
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
    int times_completed = 0;
    bool is_seed = false;
    bool is_profile = false;
};

struct ContactItem {
    std::string pk_hex;
    std::string name;
    bool auto_download = false;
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

struct NodeSnapshot {
    bool ok = false;
    std::string error;
    std::string identity_pk_hex;
    std::string device_pk_hex;
    std::string device_cert_token;
    bool delegated_device = false;
    std::string profile_name;
    std::string profile_magnet;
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

    bool publishProfile(std::string &magnet, std::string &error);
    void recordOutgoingMessage(const std::string &peer_pk_hex, const std::string &text);
    void addActivity(const std::string &type, const std::string &text);

    bool reactToPost(const std::string &post_id, const std::string &post_author_pk,
                     const std::string &reaction, bool remove, std::string &error);
    bool notePostReshare(const std::string &post_id, const std::string &post_author_pk,
                         const std::string &new_post_infohash);

    bool backupAll();
    bool setBackupAll(bool enabled);

    std::string companionStatusJson();
    bool companionPairStart(std::string &response_json, std::string &error);
    bool companionCompletePairing(const peeria::json::Value &body,
                                  std::string &error);
    bool companionUnpair(std::string &error);

    bool companionControlVerify(const std::string &method, const std::string &path,
                                const std::string &timestamp, const std::string &nonce,
                                const std::string &signature, const std::string &body,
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
    std::string mirrorStatusJson();
    bool mirrorUploadMedia(const std::string &infohash, const std::string &name,
                           const std::string &data, std::string &response_fields,
                           std::string &error);
    bool mirrorUploadPost(const std::string &descriptor_raw,
                          std::string &response_fields, std::string &error);
    bool mirrorUnpin(const std::string &post_id, const std::string &infohash,
                     bool all, std::string &error);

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
    void saveMirrorLocked() const;
    uint64_t mirrorUsedBytesLocked() const;
    bool mirrorParentAllowedLocked(std::string &parent_pk, std::string &error) const;
    void ensureMirrorSeeded();
    void applyCompanionPostFilter();
    void enqueueMailbox(const std::string &kind, const std::string &payload,
                        const std::string &dedupe_key);
    void resetCompanionPresence();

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
    std::string m_device_pk_hex;
    std::string m_device_cert_token;
    bool m_delegated_device = false;
    std::unordered_set<std::string> m_requested_media;
    std::map<std::string, PostStatsRecord> m_postStats;
    std::unique_ptr<Companion> m_companion;

    mutable std::mutex m_mirror_mutex;
    std::map<std::string, MirrorPostRecord> m_mirror_posts;
    std::map<std::string, MirrorMediaRecord> m_mirror_media;
    bool m_mirror_loaded = false;
    uint64_t m_mirror_quota_bytes = 0;

    std::unique_ptr<Mailbox> m_mailbox;
    mutable std::mutex m_presence_mutex;
    uint64_t m_parent_last_seen = 0;
    uint64_t m_parent_last_heartbeat = 0;
};

#endif
