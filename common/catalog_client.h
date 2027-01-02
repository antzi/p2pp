#ifndef PEERIA_COMMON_CATALOG_CLIENT_H
#define PEERIA_COMMON_CATALOG_CLIENT_H

#include "catalog_store.h"
#include "catalog_sync.h"
#include "collection.h"
#include "collection_content.h"
#include "content_sync.h"
#include "feed.h"
#include "live_events.h"
#include "retention.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace peeria {
namespace catalog {

/* Transport/crypto callbacks supplied by the embedding app (desktop core
   thread, server node, or tests). All calls happen synchronously on the
   caller's thread; implementations must marshal to the daemon when needed. */
struct CatalogClientCallbacks {
    /* Sign raw canonical envelope bytes with the active device key. */
    std::function<bool(const std::string &signing_bytes, std::string &sig_hex)> sign;
    /* Send a framed catalog/content message to one identity (64 hex).
       Return 0 on success/queued delivery. */
    std::function<int(const std::string &recipient_pk_hex,
                      const std::string &wire)> send_catalog;
    std::function<int(const std::string &recipient_pk_hex,
                      const std::string &wire)> send_content;
    /* Connected/known contact identity pks (64 hex). */
    std::function<std::vector<std::string>()> list_contacts;
    /* Connected peer endpoint "host:port" if known. */
    std::function<std::string(const std::string &pk_hex)> peer_endpoint;
    /* Request auto-connect to a provider endpoint. */
    std::function<bool(const std::string &pk_hex,
                       const std::string &host, uint16_t port)> connect_contact;
    /* Optional notification when a verified content block was persisted. */
    std::function<void(const std::string &collection, uint64_t block)> on_block;
    /* Live events: contact relation check and background-seeding permission
       (tied to contact content auto-sharing settings by the host app). */
    std::function<bool(const std::string &pk_hex)> is_contact;
    std::function<bool(const std::string &event_id,
                       const std::string &author)> allow_live_seeding;
    std::function<void(const std::string &event_id, uint64_t seq)> on_live_chunk;
    std::function<void(const std::string &event_id,
                       const std::string &state)> on_live_state;
};

struct LiveSeedSettings {
    bool enabled = true;
    bool background_seeding = true;
    uint64_t max_storage_bytes = 512ULL * 1024ULL * 1024ULL;
    uint64_t max_events = 16;
    uint32_t max_chunks_per_relay = 4;
};

struct CatalogIdentity {
    std::string identity_pk; /* feed author identity_id, 64 hex */
    std::string root_pk;
    std::string device_pk;
    std::string device_cert;
    std::vector<std::string> root_chain;
};

struct CatalogFetchResult {
    size_t requested_blocks = 0;
    size_t wanted_blocks = 0;
    uint64_t blocks_present = 0;
    uint64_t block_count = 0;
    std::vector<std::string> providers_used;
};

struct CatalogCollectionStatus {
    CollectionManifest manifest;
    bool blocks_known = false;
    uint64_t block_count = 0;
    uint64_t blocks_present = 0;
};

struct CatalogContentStatus {
    size_t pending_blocks = 0;
    size_t provider_hint_collections = 0;
    size_t provider_hints = 0;
    uint64_t blocks_received = 0;
    uint64_t blocks_served = 0;
    uint64_t retries = 0;
};

struct RetentionInventory {
    std::string device_pk;
    std::string role = "opportunistic";
    uint64_t used_bytes = 0;
    uint64_t quota_bytes = 0;
    uint64_t complete_collections = 0;
    uint64_t partial_collections = 0;
    uint64_t protected_collections = 0;
    uint64_t comment_only_collections = 0;
    uint64_t updated_at = 0;
    std::vector<std::string> retained_collections;
    std::vector<std::string> complete_collection_ids;
    std::vector<std::string> comment_only_collection_ids;
};

/* Shared catalog/content client for embedded apps and tests. Owns a
   SQLite CatalogStore, catalog sync session and selective Merkle block
   fetch/serve state. Callers wire the transport callbacks and invoke all
   methods on one thread (or serialize externally). */
class CatalogClient {
public:
    explicit CatalogClient(const std::string &data_dir);
    ~CatalogClient();

    CatalogClient(const CatalogClient &) = delete;
    CatalogClient &operator=(const CatalogClient &) = delete;

    bool open(std::string &error);

    void setCallbacks(CatalogClientCallbacks callbacks);
    void setIdentity(const CatalogIdentity &identity);
    const CatalogIdentity &identity() const { return m_identity; }
    bool identityReady() const;

    CatalogStore &store() { return *m_store; }
    const CatalogStore &store() const { return *m_store; }

    /* Catalog sync (pull-based; call on peer frame events and reconnect). */
    void sendHello(const std::string &recipient_pk_hex);
    /* Ask a peer for a collection manifest + block index (used by message
       media references not present in the feed). */
    void requestCollection(const std::string &recipient_pk_hex,
                           const std::string &collection_id);
    void handleCatalogMessage(const std::string &sender_pk_hex,
                              const std::string &raw, uint64_t now);
    /* Open hashtag channel / single-entry pull requests. Channel requests are
       sent per tag to connected contacts (followed/friend peers). */
    void requestChannel(const std::string &tag, uint64_t cursor_ts = 0,
                        const std::string &cursor_id = "",
                        uint32_t limit = 40);
    void requestChannelFrom(const std::string &recipient_pk_hex,
                            const std::string &tag, uint64_t cursor_ts = 0,
                            const std::string &cursor_id = "",
                            uint32_t limit = 40);
    void requestEntryFrom(const std::string &recipient_pk_hex,
                          const std::string &entry_id);
    /* Directional feed sync helpers: pull a followed author's missing
       segments for a specific recipient, request a connected contact's feed,
       and announce our own feed head only to followers (or own devices). */
    void requestAuthorFeed(const std::string &recipient_pk_hex,
                           const std::string &author_pk_hex);
    void requestFollowedFeed(const std::string &recipient_pk_hex);
    void sendOwnHeadUpdateTo(const std::string &recipient_pk_hex);

    /* Publish signed feed events (queued in pending_entries) and seal them
       into immutable feed segments. */
    std::string retentionSettingsJson() const;
    bool applyRetentionPolicyRequest(const std::string &raw,
                                     std::string &response_json,
                                     std::string &error);
    bool applyRetentionOverrideRequest(const std::string &raw,
                                       std::string &response_json,
                                       std::string &error);
    bool clearRetentionConflictsRequest(std::string &response_json,
                                        std::string &error);
    bool applyRetentionSettingsSyncJson(const std::string &raw, bool &changed,
                                        std::string &error);
    bool retentionShouldAutoFetch(const std::string &post_id,
                                  const std::string &action) const;
    /* Embedded desktop/Android retention node role and inventory sync. */
    std::string retentionNodeSettingsJson() const;
    bool applyRetentionNodeRequest(const std::string &raw,
                                   std::string &response_json,
                                   std::string &error);
    std::string retentionInventorySyncJson() const;
    std::string retentionInventoryJson() const;
    bool applyRetentionInventorySyncJson(const std::string &from_device,
                                         const std::string &raw,
                                         bool &changed, std::string &error);
    bool retentionPlacementAllowsFetch(const std::string &collection) const;

    bool publishEntry(const std::string &kind, const std::string &text,
                      const std::vector<FeedMediaRef> &media,
                      const std::string &repost_of, const std::string &extra,
                      FeedEntry &out_entry, std::string &error);
    bool flushPending(uint64_t now, std::string &error);

    /* Post-swarm signed activity (comments/reactions/assessments). */
    bool publishComment(const std::string &post_id,
                        const std::string &parent_id, const std::string &text,
                        const std::vector<FeedMediaRef> &media,
                        PostActivity &out_activity, std::string &error,
                        uint64_t now = 0,
                        const std::vector<std::string> &relation_proofs = {},
                        const std::vector<std::string> &media_alt = {});
    bool publishCommentRetract(const std::string &post_id,
                               const std::string &comment_id,
                               const std::string &reason,
                               PostActivity &out_activity,
                               std::string &error, uint64_t now = 0,
                               bool delete_attachments = true);
    bool publishReaction(const std::string &post_id,
                         const std::string &reaction, bool remove,
                         const std::string &scope,
                         PostActivity &out_activity, std::string &error,
                         uint64_t now = 0);
    bool listPostActivity(const std::string &post_id, size_t limit,
                          std::vector<StoredPostActivity> &out,
                          std::string &error) const;
    void requestPostActivity(const std::string &post_id,
                             const std::string &recipient_pk_hex = "");
    void requestModeration(const std::string &post_id,
                           const std::string &recipient_pk_hex = "");
    void broadcastModerationRecord(const std::string &post_id,
                                   const std::string &raw_record,
                                   const std::string &exclude_pk_hex = "");
    /* Signed user-level ban/unban list transport (owner-scoped). */
    void requestUserBans(const std::string &owner_pk_hex,
                         const std::string &recipient_pk_hex = "");
    void broadcastUserBanRecord(const std::string &raw_record,
                                const std::string &exclude_pk_hex = "");
    void requestPostOverlay(const std::string &post_id,
                            const std::string &recipient_pk_hex = "");
    void broadcastPostOverlayRecord(const std::string &post_id,
                                    const std::string &raw_record,
                                    const std::string &exclude_pk_hex = "");
    void requestChannelManifest(const std::string &tag,
                                const std::string &owner_pk_hex = "",
                                const std::string &recipient_pk_hex = "");
    void broadcastChannelManifest(const std::string &raw_record,
                                  const std::string &exclude_pk_hex = "");
    void requestChannelActions(const std::string &tag,
                               const std::string &owner_pk_hex = "",
                               const std::string &recipient_pk_hex = "");
    void broadcastChannelAction(const std::string &raw_record,
                                const std::string &exclude_pk_hex = "");
    /* Explicit opt-in channel push subscriptions and updates. */
    void setChannelPushSubscription(const std::string &tag, bool enabled,
                                    const std::string &recipient_pk_hex = "");
    void broadcastChannelUpdate(const std::string &tag,
                                const std::string &raw_entry,
                                const std::string &exclude_pk_hex = "");
    void ensurePostMediaRetained(const std::string &post_id, uint64_t now,
                                 const std::string &action = "");

    /* Publish a local multi-file collection and announce available blocks. */
    bool publishLocalCollection(const std::string &title,
                                const std::vector<ContentFileSource> &sources,
                                uint64_t now, CollectionManifest &out_manifest,
                                std::string &error);

    /* Content exchange (blocks) and collection fetching/serving. */
    void handleContentMessage(const std::string &sender_pk_hex,
                              const std::string &raw, uint64_t now);
    void sendAvailability(const std::string &recipient_pk_hex);
    bool fetchCollection(const std::string &id,
                         const std::vector<std::string> &files,
                         uint64_t now, CatalogFetchResult &out,
                         std::string &error);
    /* Request a specific bounded list of blocks (used for priority streaming
       windows and seek positions). */
    bool requestBlocks(const std::string &id,
                       const std::vector<uint64_t> &blocks, uint64_t now,
                       CatalogFetchResult &out, std::string &error);
    bool collectionFileInfo(const std::string &id, const std::string &path,
                            std::string &local_path, std::string &mime,
                            uint64_t &size, std::string &error) const;
    /* Layout information for progressive streaming even while some blocks
       are not downloaded yet. target_path is the file under collections/<id>/;
       complete is true when every block of the file is present. */
    bool collectionStreamInfo(const std::string &id, const std::string &path,
                              CollectionFile &out_file,
                              std::string &local_path, std::string &mime,
                              uint64_t &size, bool &complete,
                              std::string &error) const;
    /* Live events (signed announcement post + live_state feed overlay +
       signed/hash-chained live chunks relayed over the catalog transport). */
    void setLiveSeedSettings(const LiveSeedSettings &settings);
    LiveSeedSettings liveSeedSettings() const { return m_live_seed_settings; }
    bool publishLiveAnnouncement(const std::string &text,
                                 const live::LiveConfig &config,
                                 FeedEntry &out_entry, std::string &error);
    bool publishLiveState(const std::string &event_id,
                          const live::LiveStateRecord &record,
                          FeedEntry &out_entry, std::string &error);
    bool getLiveEffectiveState(const std::string &event_id,
                               live::LiveEffectiveState &out,
                               std::string &error) const;
    bool publishLiveChunk(const std::string &event_id,
                          const std::string &data, const std::string &mime,
                          bool final_chunk, live::LiveChunk &out_chunk,
                          std::string &error);
    void announceLiveEvent(const std::string &event_id,
                           const live::LiveEffectiveState &state);
    void requestLiveJoin(const std::string &event_id, const std::string &author,
                         const std::vector<std::string> &proof_envelopes = {});
    void stopLiveWatching(const std::string &event_id);
    void handleLiveMessage(const std::string &sender_pk_hex,
                           const std::string &raw, uint64_t now);
    bool isLiveEventDenied(const std::string &event_id) const;
    bool liveEventAllowedForLocalViewer(const std::string &event_id,
                                        uint64_t now,
                                        std::string &error) const;
    bool purgeLocalCollection(const std::string &id, std::string &error);
    /* Explicit safe cleanup of unreferenced local collections and orphaned
       sanitized comment sources. Dry-run is the default caller behavior; the
       caller must pass dry_run=false to purge. */
    bool cleanupLocalCollections(bool dry_run, uint64_t min_age_seconds,
                                 size_t max_collections,
                                 std::string &response_json,
                                 std::string &error);

    /* Run timeout/retry maintenance for pending block requests. */
    void runMaintenance(uint64_t now);

    bool feedPage(size_t limit, const FeedCursor &before,
                  const std::vector<std::string> &authors,
                  std::vector<FeedEntry> &out, FeedCursor &next,
                  std::vector<FeedHead> &heads, std::string &error) const;
    bool collectionStatus(const std::string &id,
                          CatalogCollectionStatus &out,
                          std::string &error) const;
    CatalogContentStatus contentStatus() const;

private:
    struct PendingContentBlock {
        std::string collection;
        uint64_t block = 0;
        std::string provider_pk;
        std::set<std::string> tried_providers;
        uint64_t requested_at = 0;
        int connect_rounds = 0;
        BlockAssembly assembly;
    };
    struct ContentProviderHint {
        uint64_t last_seen = 0;
        std::string endpoint;
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
    };

    AuthFields authFields() const;
    bool signWithCallbacks(const std::string &signing_bytes,
                           std::string &sig_hex) const;
    bool loadCollectionContent(const std::string &id,
                               CollectionManifest &manifest,
                               CollectionContent &content,
                               std::string &error) const;
    bool collectionActualPaths(const std::string &id,
                               const CollectionManifest &manifest,
                               std::map<std::string, std::string> &paths,
                               bool &using_local_sources,
                               std::string &error) const;
    void sendHaveBlocks(const std::string &collection,
                        const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
                        const std::string &exclude_pk_hex = "");
    void sendDropBlocks(const std::string &collection,
                        const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
                        const std::string &exclude_pk_hex = "");
    void broadcastHeadUpdate(const FeedHead &head);
    void loadRetentionSettings();
    void saveRetentionSettingsLocked() const;
    void saveRetentionNodeSettingsLocked() const;
    void saveRemoteRetentionInventoriesLocked() const;
    RetentionInventory localRetentionInventory() const;
    std::map<std::string, RetentionInventory> remoteRetentionInventories() const;
    bool signAndStorePostActivity(PostActivity &activity, uint64_t now,
                                  std::string &error);
    void broadcastPostActivity(const PostActivity &activity,
                               const std::string &exclude_pk_hex = "");
    void retryContentBlock(const std::string &key,
                           const std::string &failed_provider, uint64_t now);
    bool liveContactKnown(const std::string &pk_hex) const;
    std::vector<std::string> liveProofsFor(const std::string &viewer,
                                           const std::string &author) const;
    bool liveViewerAllowed(const std::string &event_id,
                           const live::LiveEffectiveState &state,
                           const std::string &viewer,
                           const std::vector<std::string> &provided_proofs,
                           uint64_t now, std::string &error) const;
    bool liveSeedingAllowed(const std::string &event_id,
                            const std::string &author) const;
    bool liveStorageAvailable(const std::string &event_id,
                              size_t incoming_bytes) const;
    void sendLiveWire(const std::string &recipient,
                      const live::LiveWireMessage &message);
    void sendLiveChunkTo(const std::string &recipient,
                         const live::LiveChunk &chunk,
                         const std::string &media);

    std::string m_data_dir;
    std::unique_ptr<CatalogStore> m_store;
    std::unique_ptr<CatalogSyncSession> m_sync;
    CatalogIdentity m_identity;
    CatalogClientCallbacks m_cb;
    std::map<std::string, PendingContentBlock> m_pending_blocks;
    std::map<std::string, std::map<std::string, ContentProviderHint>>
        m_content_providers;
    uint64_t m_blocks_received = 0;
    uint64_t m_blocks_served = 0;
    uint64_t m_retries = 0;
    std::map<std::string, uint64_t> m_activity_requested;
    std::map<std::string, uint64_t> m_moderation_requested;
    std::map<std::string, uint64_t> m_user_bans_requested;
    std::map<std::string, uint64_t> m_post_overlay_requested;
    std::map<std::string, uint64_t> m_channel_manifest_requested;
    mutable std::mutex m_retention_mutex;
    RetentionSettings m_retention_settings;
    bool m_retention_dirty = false;
    std::string m_retention_role = "opportunistic";
    std::map<std::string, RetentionInventory> m_remote_retention_inventories;
    LiveSeedSettings m_live_seed_settings;
    live::LiveChunkStore m_live_chunks;
    std::set<std::string> m_live_watching;
    std::set<std::string> m_live_denied;
    std::map<std::string, std::set<std::string>> m_live_interested;
    std::map<std::string, uint64_t> m_live_join_sent;
};

} // namespace catalog
} // namespace peeria

#endif
