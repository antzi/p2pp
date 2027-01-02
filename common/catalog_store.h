#ifndef PEERIA_COMMON_CATALOG_STORE_H
#define PEERIA_COMMON_CATALOG_STORE_H

#include "collection.h"
#include "feed.h"
#include "live_events.h"
#include "post_activity.h"
#include "moderation.h"
#include "post_update.h"
#include "channel_manifest.h"
#include "channel_block.h"
#include "peer_policy.h"

#include <cstdint>
#include <mutex>
#include <map>
#include <string>
#include <vector>

struct sqlite3;

namespace peeria {
namespace catalog {

struct FeedHead {
    std::string author;
    uint64_t head_seq = 0;
    std::string head_segment;
    uint64_t next_seq = 0;
    uint64_t updated_at = 0;
};

struct SegmentMeta {
    std::string id;
    std::string author;
    uint64_t first_seq = 0;
    uint64_t last_seq = 0;
    std::string prev_hash;
    uint64_t created_at = 0;
    uint64_t size = 0;
    uint64_t received_at = 0;
};

struct CollectionMeta {
    std::string id;
    std::string author;
    std::string infohash;
    std::string title;
    uint64_t ts = 0;
    uint64_t block_size = 0;
    uint64_t total_size = 0;
    size_t file_count = 0;
    uint64_t received_at = 0;
};

struct CollectionCommentRef {
    std::string activity_id;
    std::string post_id;
    std::string author;
    uint64_t ts = 0;
};

/* Reference roles for a locally held collection. Feed/pending scans are
   conservative substring checks (preserving prior cleanup safety), while
   comment references are verified against signed post-activity media arrays
   and exclude retracted comments. */
struct CollectionReferences {
    bool feed_entry = false;
    bool pending_entry = false;
    bool pinned = false;
    bool public_export = false;
    uint64_t comment_count = 0;
    uint64_t latest_comment_ts = 0;
    std::vector<CollectionCommentRef> comments;

    bool referenced() const
    {
        return feed_entry || pending_entry || pinned || public_export ||
               comment_count > 0;
    }
    bool comment_only() const
    {
        return comment_count > 0 && !feed_entry && !pending_entry &&
               !pinned && !public_export;
    }
};

struct CollectionPublicExport {
    std::string collection_id;
    std::string infohash;    /* primary infohash: v1 when present, else v2 */
    std::string webseed_url; /* BEP-19 root ending in '/' */
    uint64_t exported_at = 0;
    std::string format = "v1"; /* v1, v2 or hybrid */
    std::string infohash_v1;   /* 40-char SHA-1 hex when present */
    std::string infohash_v2;   /* 64-char SHA-256 hex when present */
};

struct FeedCursor {
    bool valid = false;
    uint64_t ts = 0;
    std::string id;
};

struct PendingEntry {
    FeedEntry entry;
    std::string raw;
    uint64_t created_at = 0;
};

struct StoredPostActivity {
    PostActivity activity;
    std::string raw;
};

struct SearchResult {
    std::string id;      /* entry id or activity id */
    std::string post_id; /* post id for comments, empty otherwise */
    std::string author;
    std::string kind;
    uint64_t ts = 0;
    double score = 0;
    std::string snippet;
};

struct HashtagCount {
    std::string tag;
    uint64_t count = 0;
};

/* Persistent SQLite catalog: append-only feed segments/entries and immutable
   signed collection manifests. Independent of the active transfer table. */
struct StoredChannelManifest {
    channel::ChannelManifest manifest;
    std::string raw;
};

struct StoredChannelAction {
    channel::ChannelAction action;
    std::string raw;
};

struct StoredChannelBlock {
    channel::ChannelBlockRecord record;
    std::string raw;
};

struct ModerationAuditEntry {
    std::string kind; /* grant|revoke|action|user_ban|channel_action|channel_manifest */
    std::string action;
    std::string actor;
    std::string post_id;
    std::string activity_id;
    std::string target_author;
    std::string channel_tag;
    uint64_t issued_at = 0;
    uint64_t seq = 0;
    std::string raw;
};

class CatalogStore {
public:
    explicit CatalogStore(const std::string &path);
    ~CatalogStore();

    CatalogStore(const CatalogStore &) = delete;
    CatalogStore &operator=(const CatalogStore &) = delete;

    bool ok() const { return m_db != nullptr && m_init_ok; }
    const std::string &error() const { return m_error; }

    /* Reserve the next author-local feed sequence number. */
    bool allocateSeq(const std::string &author, uint64_t &out_seq,
                     std::string &error);

    bool head(const std::string &author, FeedHead &out, std::string &error) const;
    bool listFeeds(size_t limit, std::vector<FeedHead> &out,
                   std::string &error) const;

    /* Verify and append a contiguous signed feed segment + its entries. */
    bool addSegment(const FeedSegment &segment, uint64_t now,
                    std::string &error);
    bool importSegmentRaw(const std::string &raw, uint64_t now,
                          FeedSegment *parsed, std::string &error);

    bool getSegmentRaw(const std::string &id, std::string &raw,
                       std::string &error) const;
    bool getSegmentMeta(const std::string &id, SegmentMeta &out,
                        std::string &error) const;
    bool listSegments(const std::string &author,
                      std::vector<SegmentMeta> &out, std::string &error) const;

    bool getEntry(const std::string &author, uint64_t seq, FeedEntry &out,
                  std::string &error) const;
    bool getEntryById(const std::string &id, FeedEntry &out,
                      std::string &error) const;
    bool latestEntryOfKind(const std::string &author, const std::string &kind,
                           FeedEntry &out, std::string &error) const;
    bool entriesAfter(const std::string &author, uint64_t after_seq,
                      size_t limit, std::vector<FeedEntry> &out,
                      std::string &error) const;

    /* Locally signed entries waiting to be sealed into a feed segment. */
    bool addPendingEntry(const FeedEntry &entry, const std::string &raw,
                         uint64_t now, std::string &error);
    bool listPendingEntries(const std::string &author,
                            std::vector<PendingEntry> &out,
                            std::string &error) const;
    bool removePendingEntriesThrough(const std::string &author,
                                     uint64_t seq, std::string &error);

    /* Newest-first paginated feed across selected authors. */
    bool pageFeed(const std::vector<std::string> &authors, size_t limit,
                  const FeedCursor &before, std::vector<FeedEntry> &out,
                  FeedCursor &next, std::string &error) const;
    bool pageFeedKind(const std::string &kind, size_t limit,
                      const FeedCursor &before, std::vector<FeedEntry> &out,
                      FeedCursor &next, std::string &error) const;

    /* Signed post-swarm activity records (comments/reactions/assessments). */
    bool addPostActivity(const std::string &raw, uint64_t now,
                         PostActivity *parsed, bool &inserted,
                         std::string &error);
    bool getPostActivityRaw(const std::string &id, std::string &raw,
                            std::string &error) const;
    bool listPostActivity(const std::string &post_id, size_t limit,
                          std::vector<StoredPostActivity> &out,
                          std::string &error) const;
    bool recordPostActivityPeer(const std::string &post_id,
                                const std::string &peer_pk, uint64_t now,
                                std::string &error);
    bool listPostActivityPeers(const std::string &post_id,
                               std::vector<std::string> &peers,
                               std::string &error) const;
    /* Validate comment attachment references: count/size bounds and, when the
       collection manifest is locally known (or require_known is true), that
       every path exists with matching size and stays within comment limits. */
    bool validateCommentMediaReferences(
        const std::vector<FeedMediaRef> &media, bool require_known,
        std::string &error) const;

    /* Raw single-entry fetch by id (without fetching the author's feed). */
    bool getEntryRawById(const std::string &id, std::string &raw,
                         std::string &error) const;

    /* Local FTS/search index: signed posts, comments, collections, hashtags. */
    bool searchEntries(const std::string &query, size_t limit,
                       std::vector<SearchResult> &out,
                       std::string &error) const;
    bool searchComments(const std::string &query, size_t limit,
                        std::vector<SearchResult> &out,
                        std::string &error) const;
    bool searchCollections(const std::string &query, size_t limit,
                           std::vector<CollectionMeta> &out,
                           std::string &error) const;
    bool listHashtags(size_t limit, bool discoverable_only,
                      std::vector<HashtagCount> &out, std::string &error,
                      const std::string &viewer_owner = "") const;

    /* Signed follow/unfollow records (latest sequence per pair). */
    bool applyFollowRecordEnvelope(const std::string &raw_envelope,
                                   uint64_t now, bool &changed,
                                   peer::VerifiedFollowRecord *parsed,
                                   std::string &error);
    bool getFollowRecord(const std::string &follower,
                         const std::string &followee,
                         peer::FollowRecord &out, bool &found,
                         std::string &error) const;
    bool getFollowRecordRaw(const std::string &follower,
                            const std::string &followee, std::string &raw,
                            bool &found, std::string &error) const;
    /* Active follow edges (latest record action == follow). Used for
       directional feed announcements and receiving-head filtering. */
    bool listFollowing(const std::string &follower,
                       std::vector<std::string> &out,
                       std::string &error) const;
    bool listFollowers(const std::string &followee,
                       std::vector<std::string> &out,
                       std::string &error) const;
    bool listFollowRecordEntries(std::vector<peer::FollowRecord> &records,
                                 std::vector<std::string> &raws,
                                 std::string &error) const;

    /* Signed moderation grants/revocations/actions and comment overlay. */
    bool applyModerationRecordEnvelope(const std::string &raw_envelope,
                                       uint64_t now, bool &changed,
                                       std::string &error);
    bool listModerationRecordsForPost(const std::string &post_id,
                                      size_t limit,
                                      std::vector<std::string> &raws,
                                      std::string &error) const;
    bool listModerationActionsForPost(
        const std::string &post_id, size_t limit,
        std::vector<moderation::ModerationAction> &out,
        std::string &error) const;
    struct ModerationGrantStatus {
        moderation::ModerationGrant grant;
        bool revoked = false;
    };
    bool listModerationGrantsForPost(
        const std::string &post_id,
        std::vector<ModerationGrantStatus> &out, std::string &error) const;
    bool getModerationGrant(const std::string &grant_id,
                            moderation::ModerationGrant &out,
                            std::string &error) const;
    bool listUserBanRecords(const std::string &owner, size_t limit,
                            std::vector<std::string> &raws,
                            std::string &error) const;

    /* Author-signed post metadata update / retraction overlay. */
    bool applyPostOverlayEnvelope(const std::string &raw_envelope, uint64_t now,
                                  bool &changed,
                                  post::PostOverlayRecord *parsed,
                                  std::string &error);
    bool getPostOverlay(const std::string &post_id,
                        post::PostOverlayRecord &out, bool &exists,
                        std::string &error) const;
    bool getPostOverlayRaw(const std::string &post_id, std::string &raw,
                           bool &exists, std::string &error) const;
    bool isPostRetracted(const std::string &post_id, bool &retracted,
                         std::string &error) const;
    bool effectivePostMetadata(const std::string &post_id, PostMetadata &out,
                               bool &retracted, std::string &error) const;

    /* Live event state records derived from signed `live_state` feed entries.
       The table stores the highest-seq record accepted per event id. */
    bool getLiveStateRecord(const std::string &event_id,
                            live::LiveStateRecord &out, bool &found,
                            std::string &error) const;
    bool liveAudienceAllows(const std::string &author,
                            const live::LiveAudience &audience,
                            const std::string &viewer,
                            bool viewer_is_contact,
                            const std::vector<std::string> &proof_envelopes,
                            uint64_t now, std::string &error) const;

    /* Remove all catalog database rows for a collection (used by signed live
       replay tombstones and local replay removal). */
    bool purgeCollection(const std::string &id, std::string &error);

    /* Owner-signed curated/owned channel manifests. */
    bool applyChannelManifestEnvelope(const std::string &raw_envelope,
                                      uint64_t now, bool &changed,
                                      channel::ChannelManifest *parsed,
                                      std::string &error);
    bool getChannelManifest(const std::string &tag,
                            const std::string &owner,
                            channel::ChannelManifest &out, bool &exists,
                            std::string &error) const;
    bool listChannelManifests(const std::string &tag_filter,
                              const std::string &owner_filter, size_t limit,
                              std::vector<StoredChannelManifest> &out,
                              std::string &error) const;
    bool getChannelManifestRaw(const std::string &tag,
                               const std::string &owner, std::string &raw,
                               bool &exists, std::string &error) const;
    bool applyChannelActionEnvelope(const std::string &raw_envelope,
                                    uint64_t now, bool &changed,
                                    channel::ChannelAction *parsed,
                                    std::string &error);
    bool listChannelActions(const std::string &tag_filter,
                            const std::string &owner_filter, size_t limit,
                            std::vector<StoredChannelAction> &out,
                            std::string &error) const;

    /* Identity-signed private channel tag/author block records. */
    bool applyChannelBlockEnvelope(const std::string &raw_envelope,
                                   uint64_t now, bool &changed,
                                   channel::ChannelBlockRecord *parsed,
                                   std::string &error);
    bool getChannelBlock(const std::string &owner,
                         const std::string &target_type,
                         const std::string &target,
                         channel::ChannelBlockRecord &out, bool &exists,
                         std::string &error) const;
    bool listChannelBlocks(const std::string &owner, size_t limit,
                           std::vector<StoredChannelBlock> &out,
                           std::string &error) const;

    /* Explicit opt-in channel push subscribers (peer identities that asked
       to receive ChannelUpdate pushes for a canonical tag). */
    bool addChannelPushSubscriber(const std::string &tag,
                                  const std::string &peer_pk_hex,
                                  uint64_t now, std::string &error);
    bool removeChannelPushSubscriber(const std::string &tag,
                                     const std::string &peer_pk_hex,
                                     std::string &error);
    bool listChannelPushSubscribers(const std::string &tag,
                                    std::vector<std::string> &out,
                                    std::string &error) const;

    /* Unified signed moderation audit across standard, user-ban and channel
       records, newest first with optional filters. */
    bool listModerationAudit(size_t limit, const std::string &action_filter,
                             const std::string &actor_filter,
                             const std::string &post_id_filter,
                             const std::string &channel_filter,
                             std::vector<ModerationAuditEntry> &out,
                             std::string &error) const;

    /* Channel/relay cache: signed entries discovered through hashtag channels
       or single-entry fetch. Kept separate from followed-author feeds. */
    bool addChannelEntry(const FeedEntry &entry, const std::string &raw,
                         const std::string &source, bool require_discoverable,
                         uint64_t now, bool &inserted, std::string &error);
    bool channelCacheCount(const std::string &tag, uint64_t &count,
                           std::string &error) const;
    bool purgeChannelEntries(const std::string &tag, size_t keep_newest,
                             uint64_t now, size_t &removed,
                             std::string &error);
    bool entriesByHashtag(const std::string &tag, bool discoverable_only,
                          size_t limit, const FeedCursor &before,
                          std::vector<FeedEntry> &out, FeedCursor &next,
                          bool &more, std::string &error,
                          const std::string &viewer_owner = "") const;

    /* Verify and store an immutable collection manifest. */
    bool addCollection(const CollectionManifest &manifest, uint64_t now,
                       std::string &error);
    bool importCollectionRaw(const std::string &raw, uint64_t now,
                             CollectionManifest *parsed, std::string &error);
    bool getCollectionRaw(const std::string &id, std::string &raw,
                          std::string &error) const;
    bool hasCollection(const std::string &id, bool &exists,
                       std::string &error) const;
    bool getCollection(const std::string &id, CollectionManifest &out,
                       std::string &error) const;
    bool listCollections(const std::string &author, size_t limit,
                         std::vector<CollectionMeta> &out,
                         std::string &error) const;
    bool listAllCollections(size_t limit, std::vector<CollectionMeta> &out,
                            std::string &error) const;
    bool collectionFiles(const std::string &id,
                         std::vector<CollectionFile> &out,
                         std::string &error) const;
    bool setCollectionBlockHashes(const std::string &id,
                                  const std::string &raw,
                                  uint64_t now, std::string &error);
    bool getCollectionBlockHashesRaw(const std::string &id, std::string &raw,
                                     std::string &error) const;
    bool getCollectionBlockHashes(const std::string &id,
                                  std::vector<std::string> &out,
                                  std::string &error) const;
    bool hasCollectionBlockHashes(const std::string &id, bool &exists,
                                  std::string &error) const;
    bool setCollectionSources(const std::string &id,
                              const std::map<std::string, std::string> &sources,
                              std::string &error);
    bool getCollectionSources(const std::string &id,
                              std::map<std::string, std::string> &out,
                              std::string &error) const;
    bool markBlockPresent(const std::string &id, uint64_t block_index,
                          std::string &error);
    bool blockPresent(const std::string &id, uint64_t block_index,
                      bool &present, std::string &error) const;
    bool countPresentBlocks(const std::string &id, uint64_t &count,
                            std::string &error) const;
    bool listPresentBlocks(const std::string &id,
                           std::vector<uint64_t> &blocks,
                           std::string &error) const;
    bool listCollectionsWithPresentBlocks(size_t limit,
                                          std::vector<std::string> &ids,
                                          std::string &error) const;
    /* Bytes represented by locally present blocks of a collection. */
    bool collectionPresentBytes(const std::string &id, uint64_t &bytes,
                                std::string &error) const;
    bool clearPresentBlocks(const std::string &id, std::string &error);
    bool setCollectionPinned(const std::string &id, bool pinned,
                             uint64_t now, std::string &error);
    bool isCollectionPinned(const std::string &id, bool &pinned,
                            std::string &error) const;
    bool listPinnedCollections(std::vector<std::string> &ids,
                               std::string &error) const;
    bool countCollections(uint64_t &count, std::string &error) const;
    bool listDownloadedCollectionsWithBlocks(
        std::vector<std::pair<std::string, uint64_t>> &out,
        std::string &error) const;
    /* Explicit public BitTorrent/WebSeed exports (public content only). */
    bool setCollectionPublicExport(const std::string &id,
                                   const std::string &infohash,
                                   const std::string &webseed_url,
                                   uint64_t now, std::string &error);
    bool setCollectionPublicExportEx(const std::string &id,
                                     const std::string &infohash,
                                     const std::string &webseed_url,
                                     const std::string &format,
                                     const std::string &infohash_v1,
                                     const std::string &infohash_v2,
                                     uint64_t now, std::string &error);
    bool getCollectionPublicExport(const std::string &id,
                                   CollectionPublicExport &out, bool &exists,
                                   std::string &error) const;
    bool removeCollectionPublicExport(const std::string &id,
                                      bool &removed, std::string &error);
    bool listCollectionPublicExports(size_t limit,
                                     std::vector<CollectionPublicExport> &out,
                                     std::string &error) const;
    /* Detailed reference roles for a locally held collection. */
    bool getCollectionReferences(const std::string &id,
                                 CollectionReferences &out,
                                 std::string &error) const;
    /* True when a collection id still appears in any stored feed entry,
       pending entry, post activity, pin or public export. Used before purging
       unreferenced commenter-owned attachment collections. */
    bool isCollectionReferenced(const std::string &id, bool &referenced,
                                std::string &error) const;

private:
    bool exec(const char *sql, std::string &error);
    bool initSchema();
    bool indexEntryLocked(const FeedEntry &entry, const std::string &raw,
                          std::string &error);
    bool indexActivityLocked(const PostActivity &activity, std::string &error);
    bool indexCollectionLocked(const CollectionManifest &manifest,
                               std::string &error);
    bool ensureSearchIndex();

    sqlite3 *m_db = nullptr;
    bool m_init_ok = false;
    std::string m_error;
    mutable std::mutex m_mutex;
};

} // namespace catalog
} // namespace peeria

#endif
