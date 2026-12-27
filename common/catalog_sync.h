#ifndef PEERIA_COMMON_CATALOG_SYNC_H
#define PEERIA_COMMON_CATALOG_SYNC_H

#include "catalog_store.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

enum class CatalogSyncType {
    Hello,
    HeadUpdate,
    WantSegments,
    Segments,
    WantCollections,
    Collections,
    WantCollectionBlocks,
    CollectionBlocks,
    WantPostActivity,
    PostActivity,
    WantChannel,
    ChannelPosts,
    WantEntry,
    Entry,
    WantModeration,
    Moderation,
    WantUserBans,
    UserBans,
    WantPostOverlay,
    PostOverlay,
    WantChannelManifest,
    ChannelManifests,
    WantChannelActions,
    ChannelActions,
    WantChannelPush,
    CancelChannelPush,
    ChannelUpdate,
};

struct CatalogSyncMessage {
    int version = 1;
    CatalogSyncType type = CatalogSyncType::Hello;

    /* Hello / HeadUpdate: current known feed heads. */
    std::vector<FeedHead> heads;

    /* WantSegments request and Segments response context. */
    std::string author;
    uint64_t after_seq = 0;
    uint32_t limit = 0;
    bool more = false;

    /* Segments: raw signed segment JSON. Collections: raw collection JSON.
       CollectionBlocks: raw block-hash JSON objects. */
    std::vector<std::string> items;

    /* WantCollections / WantCollectionBlocks: requested collection ids.
       WantPostActivity: known activity record ids to exclude. */
    std::vector<std::string> ids;

    /* WantPostActivity / PostActivity: target post id. PostActivity carries
       raw signed activity JSON in items; more signals additional records. */
    std::string post_id;

    /* Open hashtag channel sync: WantChannel { tag, cursor, limit } and
       ChannelPosts { tag, entries_raw, next_cursor, more }. Cursors are
       newest-first (ts, id) pairs. */
    std::string channel_tag;
    uint64_t cursor_ts = 0;
    std::string cursor_id;
    uint64_t next_cursor_ts = 0;
    std::string next_cursor_id;

    /* Bounded single-entry fetch: WantEntry carries an entry id; Entry returns
       the raw signed entry JSON in items. */
    std::string entry_id;

    /* Signed moderation records for a post (WantModeration {post_id};
       Moderation {post_id, raw records in items, more}). */

    /* Signed user-level ban/unban records owned by one identity
       (WantUserBans {ban_owner}; UserBans {ban_owner, raw records in items,
       more}). */
    std::string ban_owner;

    /* Author-signed post metadata update/retraction overlay for a post
       (WantPostOverlay {post_id}; PostOverlay {post_id, raw records in items,
       more}). */

    /* Owner-signed curated channel manifests for a canonical tag
       (WantChannelManifest {channel_tag, manifest_owner optional};
       ChannelManifests {channel_tag, manifest_owner optional, raw records in
       items, more}). */
    std::string manifest_owner;

    /* Owner/moderator-signed channel moderation actions for a canonical tag
       (WantChannelActions {channel_tag, manifest_owner optional owner filter};
       ChannelActions {channel_tag, manifest_owner optional, raw records in
       items, more}). */

    /* Explicit opt-in channel push: WantChannelPush/CancelChannelPush
       {channel_tag}; ChannelUpdate {channel_tag, signed discoverable entry raw
       JSON in items}. */
};

const char *catalogSyncTypeName(CatalogSyncType type);
bool catalogSyncTypeFromName(const std::string &name, CatalogSyncType &out);

/* Bencode wire framing. Frames are size/count bounded; cryptographic
   verification happens when objects are imported into the store. */
bool encodeCatalogSyncMessage(const CatalogSyncMessage &message,
                              std::string &out, std::string &error);
bool decodeCatalogSyncMessage(const std::string &raw,
                              CatalogSyncMessage &out, std::string &error);

/* Stateless pull-based catalog sync session. A controller feeds incoming
   messages from a peer and forwards returned replies to that peer; messages
   are serialized/deserialized by the transport layer. */
class CatalogSyncSession {
public:
    explicit CatalogSyncSession(CatalogStore &store) : m_store(store) {}

    bool makeHello(CatalogSyncMessage &out, std::string &error) const;
    /* Advertise only our own feed head instead of every feed cached locally. */
    bool makeHelloFor(const std::string &author, CatalogSyncMessage &out,
                      std::string &error) const;
    /* Advertise our own head plus (when cached) the recipient's own head so a
       delegated device can sync its root feed from a contact without exposing
       unrelated cached feeds. */
    bool makeHelloFor(const std::string &author, const std::string &recipient,
                      CatalogSyncMessage &out, std::string &error) const;
    static CatalogSyncMessage makeHeadUpdate(const FeedHead &head);

    bool handleMessage(const CatalogSyncMessage &in, uint64_t now,
                       std::vector<CatalogSyncMessage> &replies,
                       std::string &error,
                       std::vector<FeedEntry> *imported_entries = nullptr,
                       std::vector<PostActivity> *imported_activity = nullptr);

private:
    CatalogStore &m_store;
};

} // namespace catalog
} // namespace peeria

#endif
