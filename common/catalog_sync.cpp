#include "catalog_sync.h"
#include "moderation.h"
#include "post_update.h"
#include "channel_manifest.h"
#include "catalog_protocol.h"
#include "collection_content.h"
#include "json.h"
#include "hashtags.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>

extern "C" {
#include "p2pp/bencode.h"
}

namespace peeria {
namespace catalog {

namespace {

constexpr size_t kMaxFrameBytes = 768 * 1024;
constexpr size_t kMaxResponseBytes = 512 * 1024;
constexpr size_t kMaxHeads = 1024;
constexpr size_t kMaxItems = 64;
constexpr size_t kMaxIds = 64;
constexpr uint32_t kMaxSegmentLimit = 64;
constexpr uint32_t kDefaultSegmentBatch = 8;

std::string lower(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bencode_t *makeString(const std::string &s)
{
    return bencode_new_string(s.data(), s.size());
}

bool getStringField(const bencode_t *dict, const char *key, std::string &out)
{
    size_t len = 0;
    const char *s = bencode_dict_get_string(dict, key, &len);
    if (!s)
        return false;
    out.assign(s, len);
    return true;
}

bool getIntField(const bencode_t *dict, const char *key, int64_t &out)
{
    const bencode_t *v = bencode_dict_get(dict, key);
    if (!v || v->type != BENCODE_INT)
        return false;
    out = v->u.integer;
    return true;
}

bool getListField(const bencode_t *dict, const char *key,
                  const bencode_t *&out)
{
    const bencode_t *v = bencode_dict_get(dict, key);
    if (!v || v->type != BENCODE_LIST)
        return false;
    out = v;
    return true;
}

void freeTree(bencode_t *root)
{
    if (root)
        bencode_free(root);
}

} // namespace

const char *catalogSyncTypeName(CatalogSyncType type)
{
    switch (type) {
    case CatalogSyncType::Hello: return "hello";
    case CatalogSyncType::HeadUpdate: return "head_update";
    case CatalogSyncType::WantSegments: return "want_segments";
    case CatalogSyncType::Segments: return "segments";
    case CatalogSyncType::WantCollections: return "want_collections";
    case CatalogSyncType::Collections: return "collections";
    case CatalogSyncType::WantCollectionBlocks: return "want_collection_blocks";
    case CatalogSyncType::CollectionBlocks: return "collection_blocks";
    case CatalogSyncType::WantPostActivity: return "want_post_activity";
    case CatalogSyncType::PostActivity: return "post_activity";
    case CatalogSyncType::WantChannel: return "want_channel";
    case CatalogSyncType::ChannelPosts: return "channel_posts";
    case CatalogSyncType::WantEntry: return "want_entry";
    case CatalogSyncType::Entry: return "entry";
    case CatalogSyncType::WantModeration: return "want_moderation";
    case CatalogSyncType::Moderation: return "moderation";
    case CatalogSyncType::WantUserBans: return "want_user_bans";
    case CatalogSyncType::UserBans: return "user_bans";
    case CatalogSyncType::WantPostOverlay: return "want_post_overlay";
    case CatalogSyncType::PostOverlay: return "post_overlay";
    case CatalogSyncType::WantChannelManifest: return "want_channel_manifest";
    case CatalogSyncType::ChannelManifests: return "channel_manifests";
    case CatalogSyncType::WantChannelActions: return "want_channel_actions";
    case CatalogSyncType::ChannelActions: return "channel_actions";
    case CatalogSyncType::WantChannelPush: return "want_channel_push";
    case CatalogSyncType::CancelChannelPush: return "cancel_channel_push";
    case CatalogSyncType::ChannelUpdate: return "channel_update";
    }
    return "unknown";
}

bool catalogSyncTypeFromName(const std::string &name, CatalogSyncType &out)
{
    if (name == "hello") out = CatalogSyncType::Hello;
    else if (name == "head_update") out = CatalogSyncType::HeadUpdate;
    else if (name == "want_segments") out = CatalogSyncType::WantSegments;
    else if (name == "segments") out = CatalogSyncType::Segments;
    else if (name == "want_collections") out = CatalogSyncType::WantCollections;
    else if (name == "collections") out = CatalogSyncType::Collections;
    else if (name == "want_collection_blocks")
        out = CatalogSyncType::WantCollectionBlocks;
    else if (name == "collection_blocks")
        out = CatalogSyncType::CollectionBlocks;
    else if (name == "want_post_activity")
        out = CatalogSyncType::WantPostActivity;
    else if (name == "post_activity")
        out = CatalogSyncType::PostActivity;
    else if (name == "want_channel") out = CatalogSyncType::WantChannel;
    else if (name == "channel_posts") out = CatalogSyncType::ChannelPosts;
    else if (name == "want_entry") out = CatalogSyncType::WantEntry;
    else if (name == "entry") out = CatalogSyncType::Entry;
    else if (name == "want_moderation") out = CatalogSyncType::WantModeration;
    else if (name == "moderation") out = CatalogSyncType::Moderation;
    else if (name == "want_user_bans") out = CatalogSyncType::WantUserBans;
    else if (name == "user_bans") out = CatalogSyncType::UserBans;
    else if (name == "want_post_overlay") out = CatalogSyncType::WantPostOverlay;
    else if (name == "post_overlay") out = CatalogSyncType::PostOverlay;
    else if (name == "want_channel_manifest")
        out = CatalogSyncType::WantChannelManifest;
    else if (name == "channel_manifests")
        out = CatalogSyncType::ChannelManifests;
    else if (name == "want_channel_actions")
        out = CatalogSyncType::WantChannelActions;
    else if (name == "channel_actions")
        out = CatalogSyncType::ChannelActions;
    else if (name == "want_channel_push")
        out = CatalogSyncType::WantChannelPush;
    else if (name == "cancel_channel_push")
        out = CatalogSyncType::CancelChannelPush;
    else if (name == "channel_update")
        out = CatalogSyncType::ChannelUpdate;
    else return false;
    return true;
}

bool encodeCatalogSyncMessage(const CatalogSyncMessage &message,
                              std::string &out, std::string &error)
{
    error.clear();
    out.clear();
    if (message.version != 1) {
        error = "unsupported catalog sync version";
        return false;
    }
    bencode_t *root = bencode_new_dict();
    if (!root) {
        error = "out of memory encoding catalog sync message";
        return false;
    }
    bencode_dict_insert(root, "v", bencode_new_int(1));
    bencode_dict_insert(root, "type",
                        makeString(catalogSyncTypeName(message.type)));

    switch (message.type) {
    case CatalogSyncType::Hello:
    case CatalogSyncType::HeadUpdate: {
        if (message.heads.size() > kMaxHeads) {
            freeTree(root);
            error = "too many feed heads in sync message";
            return false;
        }
        bencode_t *heads = bencode_new_list();
        for (const FeedHead &h : message.heads) {
            if (!isHex(h.author, 64) || h.head_seq == 0 ||
                !isHex(h.head_segment, 64)) {
                freeTree(heads);
                freeTree(root);
                error = "invalid feed head in sync message";
                return false;
            }
            bencode_t *hd = bencode_new_dict();
            bencode_dict_insert(hd, "author", makeString(h.author));
            bencode_dict_insert(hd, "head_seq",
                                bencode_new_int(static_cast<int64_t>(h.head_seq)));
            bencode_dict_insert(hd, "head_segment", makeString(h.head_segment));
            bencode_list_append(heads, hd);
        }
        bencode_dict_insert(root, "heads", heads);
        break;
    }
    case CatalogSyncType::WantSegments:
        if (!isHex(message.author, 64) || message.limit == 0 ||
            message.limit > kMaxSegmentLimit) {
            freeTree(root);
            error = "invalid want_segments request";
            return false;
        }
        bencode_dict_insert(root, "author", makeString(message.author));
        bencode_dict_insert(root, "after_seq",
                            bencode_new_int(static_cast<int64_t>(message.after_seq)));
        bencode_dict_insert(root, "limit",
                            bencode_new_int(static_cast<int64_t>(message.limit)));
        break;
    case CatalogSyncType::Segments:
        if (!isHex(message.author, 64) || message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid segments response";
            return false;
        }
        bencode_dict_insert(root, "author", makeString(message.author));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantCollections:
        if (message.ids.empty() || message.ids.size() > kMaxIds) {
            freeTree(root);
            error = "invalid want_collections request";
            return false;
        }
        {
            bencode_t *ids = bencode_new_list();
            for (const std::string &id : message.ids) {
                if (!isHex(id, 64)) {
                    freeTree(ids);
                    freeTree(root);
                    error = "invalid collection id in sync request";
                    return false;
                }
                bencode_list_append(ids, makeString(id));
            }
            bencode_dict_insert(root, "ids", ids);
        }
        break;
    case CatalogSyncType::Collections:
    case CatalogSyncType::CollectionBlocks:
        if (message.items.size() > kMaxItems) {
            freeTree(root);
            error = "too many collection items in sync response";
            return false;
        }
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantCollectionBlocks:
        if (message.ids.empty() || message.ids.size() > kMaxIds) {
            freeTree(root);
            error = "invalid want_collection_blocks request";
            return false;
        }
        {
            bencode_t *ids = bencode_new_list();
            for (const std::string &id : message.ids) {
                if (!isHex(id, 64)) {
                    freeTree(ids);
                    freeTree(root);
                    error = "invalid collection id in block request";
                    return false;
                }
                bencode_list_append(ids, makeString(id));
            }
            bencode_dict_insert(root, "ids", ids);
        }
        break;
    case CatalogSyncType::WantPostActivity:
        if (!isHex(message.post_id, 64) ||
            message.ids.size() > kMaxIds) {
            freeTree(root);
            error = "invalid want_post_activity request";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        {
            bencode_t *known = bencode_new_list();
            for (const std::string &id : message.ids) {
                if (!isHex(id, 64)) {
                    freeTree(known);
                    freeTree(root);
                    error = "invalid activity id in want_post_activity";
                    return false;
                }
                bencode_list_append(known, makeString(id));
            }
            bencode_dict_insert(root, "ids", known);
        }
        break;
    case CatalogSyncType::PostActivity:
        if (!isHex(message.post_id, 64) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid post_activity response";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantChannel: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        if (!hashtags::isValidCanonical(canon) || message.limit == 0 ||
            message.limit > kMaxSegmentLimit ||
            (message.cursor_ts == 0) != message.cursor_id.empty() ||
            (message.cursor_ts > 0 && !isHex(message.cursor_id, 64))) {
            freeTree(root);
            error = "invalid want_channel request";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "cursor_ts",
                            bencode_new_int(static_cast<int64_t>(message.cursor_ts)));
        bencode_dict_insert(root, "cursor_id", makeString(message.cursor_id));
        bencode_dict_insert(root, "limit",
                            bencode_new_int(static_cast<int64_t>(message.limit)));
        break;
    }
    case CatalogSyncType::ChannelPosts: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        if (!hashtags::isValidCanonical(canon) ||
            message.items.size() > kMaxItems ||
            (message.next_cursor_ts == 0) != message.next_cursor_id.empty() ||
            (message.next_cursor_ts > 0 &&
             !isHex(message.next_cursor_id, 64))) {
            freeTree(root);
            error = "invalid channel_posts response";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        bencode_dict_insert(root, "next_cursor_ts",
                            bencode_new_int(static_cast<int64_t>(message.next_cursor_ts)));
        bencode_dict_insert(root, "next_cursor_id",
                            makeString(message.next_cursor_id));
        bencode_t *items = bencode_new_list();
        for (const std::string &item : message.items)
            bencode_list_append(items, makeString(item));
        bencode_dict_insert(root, "items", items);
        break;
    }
    case CatalogSyncType::WantEntry:
        if (!isHex(message.entry_id, 64)) {
            freeTree(root);
            error = "invalid want_entry request";
            return false;
        }
        bencode_dict_insert(root, "entry_id", makeString(message.entry_id));
        break;
    case CatalogSyncType::Entry: {
        if (message.items.size() > kMaxItems) {
            freeTree(root);
            error = "too many entry items in sync response";
            return false;
        }
        bencode_t *items = bencode_new_list();
        for (const std::string &item : message.items)
            bencode_list_append(items, makeString(item));
        bencode_dict_insert(root, "items", items);
        break;
    }
    case CatalogSyncType::WantModeration:
        if (!isHex(message.post_id, 64)) {
            freeTree(root);
            error = "invalid want_moderation request";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        break;
    case CatalogSyncType::Moderation:
        if (!isHex(message.post_id, 64) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid moderation response";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantUserBans:
        if (!isHex(message.ban_owner, 64)) {
            freeTree(root);
            error = "invalid want_user_bans request";
            return false;
        }
        bencode_dict_insert(root, "owner", makeString(message.ban_owner));
        break;
    case CatalogSyncType::UserBans:
        if (!isHex(message.ban_owner, 64) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid user_bans response";
            return false;
        }
        bencode_dict_insert(root, "owner", makeString(message.ban_owner));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantPostOverlay:
        if (!isHex(message.post_id, 64)) {
            freeTree(root);
            error = "invalid want_post_overlay request";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        break;
    case CatalogSyncType::PostOverlay:
        if (!isHex(message.post_id, 64) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid post_overlay response";
            return false;
        }
        bencode_dict_insert(root, "post_id", makeString(message.post_id));
        bencode_dict_insert(root, "more", bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    case CatalogSyncType::WantChannelManifest: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        const std::string owner = lower(message.manifest_owner);
        if (!hashtags::isValidCanonical(canon) ||
            (!owner.empty() && !isHex(owner, 64))) {
            freeTree(root);
            error = "invalid want_channel_manifest request";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "owner", makeString(owner));
        break;
    }
    case CatalogSyncType::ChannelManifests: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        const std::string owner = lower(message.manifest_owner);
        if (!hashtags::isValidCanonical(canon) ||
            (!owner.empty() && !isHex(owner, 64)) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid channel_manifests response";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "owner", makeString(owner));
        bencode_dict_insert(root, "more",
                            bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    }
    case CatalogSyncType::WantChannelActions: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        const std::string owner = lower(message.manifest_owner);
        if (!hashtags::isValidCanonical(canon) ||
            (!owner.empty() && !isHex(owner, 64))) {
            freeTree(root);
            error = "invalid want_channel_actions request";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "owner", makeString(owner));
        break;
    }
    case CatalogSyncType::ChannelActions: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        const std::string owner = lower(message.manifest_owner);
        if (!hashtags::isValidCanonical(canon) ||
            (!owner.empty() && !isHex(owner, 64)) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid channel_actions response";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_dict_insert(root, "owner", makeString(owner));
        bencode_dict_insert(root, "more",
                            bencode_new_int(message.more ? 1 : 0));
        {
            bencode_t *items = bencode_new_list();
            for (const std::string &item : message.items)
                bencode_list_append(items, makeString(item));
            bencode_dict_insert(root, "items", items);
        }
        break;
    }
    case CatalogSyncType::WantChannelPush:
    case CatalogSyncType::CancelChannelPush: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        if (!hashtags::isValidCanonical(canon)) {
            freeTree(root);
            error = "invalid channel push subscription request";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        break;
    }
    case CatalogSyncType::ChannelUpdate: {
        const std::string canon = hashtags::canonicalize(message.channel_tag);
        if (!hashtags::isValidCanonical(canon) ||
            message.items.size() > kMaxItems) {
            freeTree(root);
            error = "invalid channel_update message";
            return false;
        }
        bencode_dict_insert(root, "tag", makeString(canon));
        bencode_t *items = bencode_new_list();
        for (const std::string &item : message.items)
            bencode_list_append(items, makeString(item));
        bencode_dict_insert(root, "items", items);
        break;
    }
    default:
        freeTree(root);
        error = "unknown catalog sync message type";
        return false;
    }

    size_t len = 0;
    char *encoded = bencode_encode(root, &len);
    freeTree(root);
    if (!encoded) {
        error = "failed to encode catalog sync message";
        return false;
    }
    if (len > kMaxFrameBytes) {
        bencode_encode_free(encoded);
        error = "catalog sync frame exceeds size limit";
        return false;
    }
    out.assign(encoded, len);
    bencode_encode_free(encoded);
    return true;
}

bool decodeCatalogSyncMessage(const std::string &raw,
                              CatalogSyncMessage &out, std::string &error)
{
    error.clear();
    if (raw.empty() || raw.size() > kMaxFrameBytes) {
        error = "catalog sync frame is empty or too large";
        return false;
    }
    size_t consumed = 0;
    bencode_t *root = bencode_decode(raw.data(), raw.size(), &consumed);
    if (!root || root->type != BENCODE_DICT || consumed != raw.size()) {
        freeTree(root);
        error = "invalid catalog sync bencode frame";
        return false;
    }
    CatalogSyncMessage msg;
    int64_t version = 0;
    if (!getIntField(root, "v", version) || version != 1) {
        freeTree(root);
        error = "unsupported catalog sync frame version";
        return false;
    }
    std::string type_name;
    if (!getStringField(root, "type", type_name) ||
        !catalogSyncTypeFromName(type_name, msg.type)) {
        freeTree(root);
        error = "unknown catalog sync message type";
        return false;
    }

    switch (msg.type) {
    case CatalogSyncType::Hello:
    case CatalogSyncType::HeadUpdate: {
        const bencode_t *heads = nullptr;
        if (!getListField(root, "heads", heads) ||
            heads->u.list.count > kMaxHeads) {
            freeTree(root);
            error = "invalid heads list in sync message";
            return false;
        }
        for (size_t i = 0; i < heads->u.list.count; ++i) {
            const bencode_t *hd = heads->u.list.items[i];
            if (!hd || hd->type != BENCODE_DICT) {
                freeTree(root);
                error = "invalid feed head object";
                return false;
            }
            FeedHead h;
            int64_t seq = 0;
            if (!getStringField(hd, "author", h.author) ||
                !getIntField(hd, "head_seq", seq) || seq <= 0 ||
                !getStringField(hd, "head_segment", h.head_segment) ||
                !isHex(h.author, 64) || !isHex(h.head_segment, 64)) {
                freeTree(root);
                error = "malformed feed head";
                return false;
            }
            h.head_seq = static_cast<uint64_t>(seq);
            msg.heads.push_back(std::move(h));
        }
        break;
    }
    case CatalogSyncType::WantSegments: {
        int64_t after = 0, limit = 0;
        if (!getStringField(root, "author", msg.author) ||
            !isHex(msg.author, 64) ||
            !getIntField(root, "after_seq", after) || after < 0 ||
            !getIntField(root, "limit", limit) || limit <= 0 ||
            limit > static_cast<int64_t>(kMaxSegmentLimit)) {
            freeTree(root);
            error = "malformed want_segments request";
            return false;
        }
        msg.after_seq = static_cast<uint64_t>(after);
        msg.limit = static_cast<uint32_t>(limit);
        break;
    }
    case CatalogSyncType::Segments: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "author", msg.author) ||
            !isHex(msg.author, 64) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed segments response";
            return false;
        }
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING ||
                it->u.string.len == 0 || it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed segment item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
            if (msg.items.back().size() > kMaxResponseBytes) {
                freeTree(root);
                error = "segment item is too large";
                return false;
            }
        }
        break;
    }
    case CatalogSyncType::WantCollections:
    case CatalogSyncType::WantCollectionBlocks: {
        const bencode_t *ids = nullptr;
        if (!getListField(root, "ids", ids) || ids->u.list.count == 0 ||
            ids->u.list.count > kMaxIds) {
            freeTree(root);
            error = msg.type == CatalogSyncType::WantCollections
                        ? "malformed want_collections request"
                        : "malformed want_collection_blocks request";
            return false;
        }
        for (size_t i = 0; i < ids->u.list.count; ++i) {
            const bencode_t *iv = ids->u.list.items[i];
            if (!iv || iv->type != BENCODE_STRING ||
                !isHex(std::string(iv->u.string.data, iv->u.string.len), 64)) {
                freeTree(root);
                error = "malformed collection id in sync request";
                return false;
            }
            msg.ids.emplace_back(iv->u.string.data, iv->u.string.len);
        }
        break;
    }
    case CatalogSyncType::Collections:
    case CatalogSyncType::CollectionBlocks: {
        const bencode_t *items = nullptr;
        if (!getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = msg.type == CatalogSyncType::Collections
                        ? "malformed collections response"
                        : "malformed collection_blocks response";
            return false;
        }
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING ||
                it->u.string.len == 0 || it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed collection item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantPostActivity: {
        const bencode_t *ids = nullptr;
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64) ||
            !getListField(root, "ids", ids) ||
            ids->u.list.count > kMaxIds) {
            freeTree(root);
            error = "malformed want_post_activity request";
            return false;
        }
        for (size_t i = 0; i < ids->u.list.count; ++i) {
            const bencode_t *iv = ids->u.list.items[i];
            if (!iv || iv->type != BENCODE_STRING) {
                freeTree(root);
                error = "malformed activity id in want_post_activity";
                return false;
            }
            std::string id(iv->u.string.data, iv->u.string.len);
            if (!isHex(id, 64)) {
                freeTree(root);
                error = "malformed activity id in want_post_activity";
                return false;
            }
            msg.ids.push_back(std::move(id));
        }
        break;
    }
    case CatalogSyncType::PostActivity: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed post_activity response";
            return false;
        }
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING ||
                it->u.string.len == 0 || it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed post activity item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantChannel: {
        int64_t cursor_ts = 0, limit = 0;
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !hashtags::isValidCanonical(hashtags::canonicalize(msg.channel_tag)) ||
            !getIntField(root, "cursor_ts", cursor_ts) || cursor_ts < 0 ||
            !getStringField(root, "cursor_id", msg.cursor_id) ||
            !getIntField(root, "limit", limit) || limit <= 0 ||
            limit > static_cast<int64_t>(kMaxSegmentLimit) ||
            ((cursor_ts == 0) != msg.cursor_id.empty()) ||
            (cursor_ts > 0 && !isHex(msg.cursor_id, 64))) {
            freeTree(root);
            error = "malformed want_channel request";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        msg.cursor_ts = static_cast<uint64_t>(cursor_ts);
        msg.limit = static_cast<uint32_t>(limit);
        break;
    }
    case CatalogSyncType::ChannelPosts: {
        int64_t cursor_ts = 0, more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !hashtags::isValidCanonical(hashtags::canonicalize(msg.channel_tag)) ||
            !getIntField(root, "more", more) ||
            !getIntField(root, "next_cursor_ts", cursor_ts) || cursor_ts < 0 ||
            !getStringField(root, "next_cursor_id", msg.next_cursor_id) ||
            ((cursor_ts == 0) != msg.next_cursor_id.empty()) ||
            (cursor_ts > 0 && !isHex(msg.next_cursor_id, 64)) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed channel_posts response";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        msg.more = more != 0;
        msg.next_cursor_ts = static_cast<uint64_t>(cursor_ts);
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed channel entry item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantEntry:
        if (!getStringField(root, "entry_id", msg.entry_id) ||
            !isHex(msg.entry_id, 64)) {
            freeTree(root);
            error = "malformed want_entry request";
            return false;
        }
        break;
    case CatalogSyncType::Entry: {
        const bencode_t *items = nullptr;
        if (!getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed entry response";
            return false;
        }
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed entry item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantModeration:
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64)) {
            freeTree(root);
            error = "malformed want_moderation request";
            return false;
        }
        break;
    case CatalogSyncType::Moderation: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed moderation response";
            return false;
        }
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed moderation item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantUserBans:
        if (!getStringField(root, "owner", msg.ban_owner) ||
            !isHex(msg.ban_owner, 64)) {
            freeTree(root);
            error = "malformed want_user_bans request";
            return false;
        }
        break;
    case CatalogSyncType::UserBans: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "owner", msg.ban_owner) ||
            !isHex(msg.ban_owner, 64) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed user_bans response";
            return false;
        }
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed user ban item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantPostOverlay:
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64)) {
            freeTree(root);
            error = "malformed want_post_overlay request";
            return false;
        }
        break;
    case CatalogSyncType::PostOverlay: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        if (!getStringField(root, "post_id", msg.post_id) ||
            !isHex(msg.post_id, 64) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed post_overlay response";
            return false;
        }
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed post overlay item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantChannelManifest: {
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !getStringField(root, "owner", msg.manifest_owner) ||
            !hashtags::isValidCanonical(
                hashtags::canonicalize(msg.channel_tag)) ||
            (!msg.manifest_owner.empty() &&
             !isHex(lower(msg.manifest_owner), 64))) {
            freeTree(root);
            error = "malformed want_channel_manifest request";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        msg.manifest_owner = lower(msg.manifest_owner);
        break;
    }
    case CatalogSyncType::ChannelManifests:
    case CatalogSyncType::ChannelActions: {
        int64_t more = 0;
        const bencode_t *items = nullptr;
        const bool is_actions =
            msg.type == CatalogSyncType::ChannelActions;
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !getStringField(root, "owner", msg.manifest_owner) ||
            !hashtags::isValidCanonical(
                hashtags::canonicalize(msg.channel_tag)) ||
            (!msg.manifest_owner.empty() &&
             !isHex(lower(msg.manifest_owner), 64)) ||
            !getIntField(root, "more", more) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = is_actions ? "malformed channel_actions response"
                               : "malformed channel_manifests response";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        msg.manifest_owner = lower(msg.manifest_owner);
        msg.more = more != 0;
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = is_actions ? "malformed channel action item"
                                   : "malformed channel manifest item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    case CatalogSyncType::WantChannelActions: {
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !getStringField(root, "owner", msg.manifest_owner) ||
            !hashtags::isValidCanonical(
                hashtags::canonicalize(msg.channel_tag)) ||
            (!msg.manifest_owner.empty() &&
             !isHex(lower(msg.manifest_owner), 64))) {
            freeTree(root);
            error = "malformed want_channel_actions request";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        msg.manifest_owner = lower(msg.manifest_owner);
        break;
    }
    case CatalogSyncType::WantChannelPush:
    case CatalogSyncType::CancelChannelPush: {
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !hashtags::isValidCanonical(
                hashtags::canonicalize(msg.channel_tag))) {
            freeTree(root);
            error = "malformed channel push subscription request";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        break;
    }
    case CatalogSyncType::ChannelUpdate: {
        const bencode_t *items = nullptr;
        if (!getStringField(root, "tag", msg.channel_tag) ||
            !hashtags::isValidCanonical(
                hashtags::canonicalize(msg.channel_tag)) ||
            !getListField(root, "items", items) ||
            items->u.list.count > kMaxItems) {
            freeTree(root);
            error = "malformed channel_update message";
            return false;
        }
        msg.channel_tag = hashtags::canonicalize(msg.channel_tag);
        for (size_t i = 0; i < items->u.list.count; ++i) {
            const bencode_t *it = items->u.list.items[i];
            if (!it || it->type != BENCODE_STRING || it->u.string.len == 0 ||
                it->u.string.len > kMaxResponseBytes) {
                freeTree(root);
                error = "malformed channel update item";
                return false;
            }
            msg.items.emplace_back(it->u.string.data, it->u.string.len);
        }
        break;
    }
    }
    freeTree(root);
    out = std::move(msg);
    return true;
}

bool CatalogSyncSession::makeHello(CatalogSyncMessage &out,
                                   std::string &error) const
{
    error.clear();
    out = CatalogSyncMessage();
    out.type = CatalogSyncType::Hello;
    if (!m_store.listFeeds(kMaxHeads, out.heads, error))
        return false;
    return true;
}

bool CatalogSyncSession::makeHelloFor(const std::string &author,
                                      CatalogSyncMessage &out,
                                      std::string &error) const
{
    return makeHelloFor(author, std::string(), out, error);
}

bool CatalogSyncSession::makeHelloFor(const std::string &author,
                                      const std::string &recipient,
                                      CatalogSyncMessage &out,
                                      std::string &error) const
{
    error.clear();
    out = CatalogSyncMessage();
    out.type = CatalogSyncType::Hello;
    auto addHead = [&](const std::string &who) {
        const std::string clean = lower(who);
        if (!isHex(clean, 64))
            return;
        for (const FeedHead &existing : out.heads) {
            if (lower(existing.author) == clean)
                return;
        }
        FeedHead head;
        std::string ignored;
        if (!m_store.head(clean, head, ignored))
            return;
        if (head.head_seq > 0)
            out.heads.push_back(head);
    };
    addHead(author);
    addHead(recipient);
    return true;
}

CatalogSyncMessage CatalogSyncSession::makeHeadUpdate(const FeedHead &head)
{
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::HeadUpdate;
    msg.heads.push_back(head);
    return msg;
}

bool CatalogSyncSession::handleMessage(const CatalogSyncMessage &in,
                                       uint64_t now,
                                       std::vector<CatalogSyncMessage> &replies,
                                       std::string &error,
                                       std::vector<FeedEntry> *imported_entries,
                                       std::vector<PostActivity> *imported_activity)
{
    error.clear();
    replies.clear();
    switch (in.type) {
    case CatalogSyncType::Hello:
    case CatalogSyncType::HeadUpdate: {
        size_t requested = 0;
        for (const FeedHead &remote : in.heads) {
            if (requested >= 8)
                break;
            FeedHead local;
            if (!m_store.head(remote.author, local, error))
                return false;
            if (remote.head_seq > local.head_seq) {
                CatalogSyncMessage req;
                req.type = CatalogSyncType::WantSegments;
                req.author = remote.author;
                req.after_seq = local.head_seq;
                req.limit = kDefaultSegmentBatch;
                replies.push_back(std::move(req));
                ++requested;
            }
        }
        return true;
    }
    case CatalogSyncType::WantSegments: {
        if (in.limit == 0 || in.limit > kMaxSegmentLimit ||
            !isHex(in.author, 64)) {
            error = "invalid want_segments request";
            return false;
        }
        std::vector<SegmentMeta> metas;
        if (!m_store.listSegments(in.author, metas, error))
            return false;
        std::vector<const SegmentMeta *> eligible;
        for (const SegmentMeta &meta : metas) {
            if (meta.last_seq > in.after_seq)
                eligible.push_back(&meta);
        }
        CatalogSyncMessage out;
        out.type = CatalogSyncType::Segments;
        out.author = in.author;
        size_t bytes = 0;
        for (const SegmentMeta *meta : eligible) {
            if (out.items.size() >= in.limit || out.items.size() >= kMaxItems)
                break;
            if (meta->size > kMaxResponseBytes) {
                error = "stored segment exceeds sync frame limit";
                return false;
            }
            if (!out.items.empty() &&
                bytes + meta->size > kMaxResponseBytes)
                break;
            std::string raw;
            if (!m_store.getSegmentRaw(meta->id, raw, error))
                return false;
            if (raw.size() > kMaxResponseBytes) {
                error = "stored segment exceeds sync frame limit";
                return false;
            }
            bytes += raw.size();
            out.items.push_back(std::move(raw));
        }
        out.more = eligible.size() > out.items.size();
        replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::Segments: {
        if (!isHex(in.author, 64) || in.items.size() > kMaxItems) {
            error = "invalid segments response";
            return false;
        }
        uint64_t last_seq = 0;
        std::set<std::string> missing_collections;
        std::set<std::string> missing_reference_authors;
        for (const std::string &raw : in.items) {
            FeedSegment parsed;
            if (!parseFeedSegmentJson(raw, parsed, error))
                return false;
            if (parsed.author != in.author) {
                error = "segment author does not match response author";
                return false;
            }
            if (!m_store.importSegmentRaw(raw, now, &parsed, error))
                return false;
            last_seq = parsed.last_seq;
            for (const std::string &eraw : parsed.entries_raw) {
                FeedEntry entry;
                if (!parseFeedEntryJson(eraw, entry, error))
                    return false;
                if (imported_entries)
                    imported_entries->push_back(entry);
                for (const FeedMediaRef &m : entry.media) {
                    bool exists = false;
                    if (!m_store.hasCollection(m.collection, exists, error))
                        return false;
                    if (!exists)
                        missing_collections.insert(m.collection);
                }
                if (!entry.repost_of.empty() &&
                    isHex(entry.repost_of, 64)) {
                    FeedEntry target;
                    if (!m_store.getEntryById(entry.repost_of, target, error)) {
                        error.clear();
                        json::Value extra;
                        if (json::parse(entry.extra, extra) &&
                            extra.isObject()) {
                            const std::string ref_author =
                                extra.getString("referenced_author", "");
                            if (isHex(ref_author, 64))
                                missing_reference_authors.insert(ref_author);
                        }
                    }
                }
                if (entry.kind == "contact_share") {
                    ContactShareInfo info;
                    if (!parseContactShareExtra(entry.extra, info, error))
                        return false;
                    bool need_subject_feed = false;
                    if (!info.profile_entry_id.empty()) {
                        FeedEntry profile_entry;
                        std::string lookup_error;
                        if (!m_store.getEntryById(info.profile_entry_id,
                                                  profile_entry,
                                                  lookup_error) ||
                            profile_entry.kind != "profile" ||
                            profile_entry.author != info.subject)
                            need_subject_feed = true;
                    } else {
                        FeedHead local;
                        std::string head_error;
                        if (!m_store.head(info.subject, local, head_error) ||
                            local.head_seq == 0)
                            need_subject_feed = true;
                    }
                    if (need_subject_feed)
                        missing_reference_authors.insert(info.subject);
                }
            }
        }
        if (!missing_collections.empty()) {
            CatalogSyncMessage want;
            want.type = CatalogSyncType::WantCollections;
            for (const std::string &id : missing_collections) {
                want.ids.push_back(id);
                if (want.ids.size() >= kMaxIds)
                    break;
            }
            replies.push_back(std::move(want));
        }
        for (const std::string &ref_author : missing_reference_authors) {
            if (replies.size() >= 12)
                break;
            FeedHead local;
            if (!m_store.head(ref_author, local, error)) {
                error.clear();
                local = FeedHead();
                local.author = ref_author;
            }
            CatalogSyncMessage req;
            req.type = CatalogSyncType::WantSegments;
            req.author = ref_author;
            req.after_seq = local.head_seq;
            req.limit = kDefaultSegmentBatch;
            replies.push_back(std::move(req));
        }
        if (in.more && last_seq > 0) {
            CatalogSyncMessage req;
            req.type = CatalogSyncType::WantSegments;
            req.author = in.author;
            req.after_seq = last_seq;
            req.limit = kDefaultSegmentBatch;
            replies.push_back(std::move(req));
        }
        return true;
    }
    case CatalogSyncType::WantCollections: {
        if (in.ids.empty() || in.ids.size() > kMaxIds) {
            error = "invalid want_collections request";
            return false;
        }
        CatalogSyncMessage out;
        out.type = CatalogSyncType::Collections;
        size_t bytes = 0;
        for (const std::string &id : in.ids) {
            if (!isHex(id, 64)) {
                error = "invalid collection id";
                return false;
            }
            std::string raw;
            std::string ignored;
            if (!m_store.getCollectionRaw(id, raw, ignored))
                continue;
            if (raw.size() > kMaxResponseBytes) {
                error = "collection manifest exceeds sync frame limit";
                return false;
            }
            if (!out.items.empty() &&
                bytes + raw.size() > kMaxResponseBytes)
                break;
            bytes += raw.size();
            out.items.push_back(std::move(raw));
            if (out.items.size() >= kMaxItems)
                break;
        }
        if (!out.items.empty())
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::Collections: {
        if (in.items.size() > kMaxItems) {
            error = "invalid collections response";
            return false;
        }
        CatalogSyncMessage want;
        want.type = CatalogSyncType::WantCollectionBlocks;
        for (const std::string &raw : in.items) {
            CollectionManifest manifest;
            if (!m_store.importCollectionRaw(raw, now, &manifest, error))
                return false;
            bool have_blocks = false;
            if (!m_store.hasCollectionBlockHashes(manifest.id, have_blocks,
                                                  error))
                return false;
            if (!have_blocks && want.ids.size() < kMaxIds)
                want.ids.push_back(manifest.id);
        }
        if (!want.ids.empty())
            replies.push_back(std::move(want));
        return true;
    }
    case CatalogSyncType::WantCollectionBlocks: {
        if (in.ids.empty() || in.ids.size() > kMaxIds) {
            error = "invalid want_collection_blocks request";
            return false;
        }
        CatalogSyncMessage out;
        out.type = CatalogSyncType::CollectionBlocks;
        size_t bytes = 0;
        for (const std::string &id : in.ids) {
            if (!isHex(id, 64)) {
                error = "invalid collection id";
                return false;
            }
            std::string raw;
            std::string ignored;
            if (!m_store.getCollectionBlockHashesRaw(id, raw, ignored))
                continue;
            if (raw.size() > kMaxResponseBytes) {
                error = "collection block index exceeds sync frame limit";
                return false;
            }
            if (!out.items.empty() &&
                bytes + raw.size() > kMaxResponseBytes)
                break;
            bytes += raw.size();
            out.items.push_back(std::move(raw));
            if (out.items.size() >= kMaxItems)
                break;
        }
        if (!out.items.empty())
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::CollectionBlocks: {
        if (in.items.size() > kMaxItems) {
            error = "invalid collection_blocks response";
            return false;
        }
        for (const std::string &raw : in.items) {
            std::string collection_id;
            std::vector<std::string> hashes;
            if (!parseCollectionBlockHashesJson(raw, collection_id, hashes,
                                                 error))
                return false;
            if (!m_store.setCollectionBlockHashes(collection_id, raw, now,
                                                  error))
                return false;
        }
        return true;
    }
    case CatalogSyncType::WantPostActivity: {
        if (!isHex(in.post_id, 64) || in.ids.size() > kMaxIds) {
            error = "invalid want_post_activity request";
            return false;
        }
        FeedEntry target;
        if (!m_store.getEntryById(in.post_id, target, error)) {
            /* Never reveal or accept activity for a post this node does not
               hold; the requester may simply not be in this post swarm. */
            error.clear();
            return true;
        }
        std::set<std::string> known(in.ids.begin(), in.ids.end());
        std::vector<StoredPostActivity> records;
        if (!m_store.listPostActivity(in.post_id, 2048, records, error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::PostActivity;
        out.post_id = in.post_id;
        size_t bytes = 0;
        bool remaining = false;
        for (const StoredPostActivity &record : records) {
            if (known.count(record.activity.id))
                continue;
            if (out.items.size() >= kMaxItems ||
                (!out.items.empty() &&
                 bytes + record.raw.size() > kMaxResponseBytes)) {
                remaining = true;
                continue;
            }
            if (record.raw.size() > kMaxResponseBytes) {
                error = "stored post activity exceeds sync frame limit";
                return false;
            }
            bytes += record.raw.size();
            out.items.push_back(record.raw);
        }
        out.more = remaining;
        if (!out.items.empty() || out.more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::PostActivity: {
        if (!isHex(in.post_id, 64) || in.items.size() > kMaxItems) {
            error = "invalid post_activity response";
            return false;
        }
        FeedEntry target;
        if (!m_store.getEntryById(in.post_id, target, error)) {
            error.clear();
            return true;
        }
        std::set<std::string> missing_collections;
        for (const std::string &raw : in.items) {
            PostActivity parsed;
            bool inserted = false;
            if (!m_store.addPostActivity(raw, now, &parsed, inserted, error))
                return false;
            if (inserted && imported_activity)
                imported_activity->push_back(parsed);
            if (!inserted)
                continue;
            for (const FeedMediaRef &m : parsed.media) {
                bool exists = false;
                if (!m_store.hasCollection(m.collection, exists, error))
                    return false;
                if (!exists)
                    missing_collections.insert(m.collection);
            }
        }
        if (!missing_collections.empty()) {
            CatalogSyncMessage want;
            want.type = CatalogSyncType::WantCollections;
            for (const std::string &id : missing_collections) {
                want.ids.push_back(id);
                if (want.ids.size() >= kMaxIds)
                    break;
            }
            replies.push_back(std::move(want));
        }
        return true;
    }
    case CatalogSyncType::WantChannel: {
        const std::string canon = hashtags::canonicalize(in.channel_tag);
        if (!hashtags::isValidCanonical(canon) || in.limit == 0 ||
            in.limit > kMaxSegmentLimit) {
            error = "invalid want_channel request";
            return false;
        }
        FeedCursor before;
        if (in.cursor_ts > 0 && isHex(in.cursor_id, 64)) {
            before.valid = true;
            before.ts = in.cursor_ts;
            before.id = in.cursor_id;
        }
        std::vector<FeedEntry> entries;
        FeedCursor next;
        bool more = false;
        if (!m_store.entriesByHashtag(canon, true, in.limit, before, entries,
                                      next, more, error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::ChannelPosts;
        out.channel_tag = canon;
        out.more = more;
        if (next.valid) {
            out.next_cursor_ts = next.ts;
            out.next_cursor_id = next.id;
        }
        size_t bytes = 0;
        for (const FeedEntry &entry : entries) {
            if (out.items.size() >= kMaxItems)
                break;
            std::string raw;
            std::string rerr;
            if (!m_store.getEntryRawById(entry.id, raw, rerr))
                raw = buildFeedEntryJson(entry);
            if (raw.size() > kMaxResponseBytes)
                continue;
            if (!out.items.empty() && bytes + raw.size() > kMaxResponseBytes)
                break;
            bytes += raw.size();
            out.items.push_back(std::move(raw));
        }
        out.more = more && !out.items.empty();
        if (!entries.empty() || more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::ChannelPosts: {
        const std::string canon = hashtags::canonicalize(in.channel_tag);
        if (!hashtags::isValidCanonical(canon) || in.items.size() > kMaxItems) {
            error = "invalid channel_posts response";
            return false;
        }
        for (const std::string &raw : in.items) {
            FeedEntry entry;
            std::string perr;
            if (!parseFeedEntryJson(raw, entry, perr))
                continue;
            PostMetadata meta;
            if (!entry.extra.empty() &&
                !parsePostMetadataExtra(entry.extra, meta, perr))
                continue;
            bool tag_match = false;
            for (const std::string &tag : meta.hashtags) {
                if (tag == canon) {
                    tag_match = true;
                    break;
                }
            }
            if (!tag_match)
                continue;
            bool inserted = false;
            std::string aerr;
            if (!m_store.addChannelEntry(entry, raw, "peer", true, now,
                                         inserted, aerr))
                continue;
            if (inserted && imported_entries)
                imported_entries->push_back(entry);
        }
        return true;
    }
    case CatalogSyncType::WantEntry: {
        if (!isHex(in.entry_id, 64)) {
            error = "invalid want_entry request";
            return false;
        }
        std::string raw;
        std::string rerr;
        if (!m_store.getEntryRawById(in.entry_id, raw, rerr))
            return true;
        if (raw.size() > kMaxResponseBytes) {
            error = "stored entry exceeds sync frame limit";
            return false;
        }
        CatalogSyncMessage out;
        out.type = CatalogSyncType::Entry;
        out.items.push_back(std::move(raw));
        replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::Entry: {
        if (in.items.size() > kMaxItems) {
            error = "invalid entry response";
            return false;
        }
        for (const std::string &raw : in.items) {
            FeedEntry entry;
            std::string perr;
            if (!parseFeedEntryJson(raw, entry, perr))
                continue;
            bool inserted = false;
            std::string aerr;
            if (!m_store.addChannelEntry(entry, raw, "entry", false, now,
                                         inserted, aerr))
                continue;
            if (inserted && imported_entries)
                imported_entries->push_back(entry);
        }
        return true;
    }
    case CatalogSyncType::WantModeration: {
        if (!isHex(in.post_id, 64)) {
            error = "invalid want_moderation request";
            return false;
        }
        FeedEntry target;
        if (!m_store.getEntryById(in.post_id, target, error)) {
            error.clear();
            return true;
        }
        std::vector<std::string> raws;
        if (!m_store.listModerationRecordsForPost(in.post_id, 256, raws,
                                                  error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::Moderation;
        out.post_id = in.post_id;
        size_t bytes = 0;
        bool remaining = false;
        for (const std::string &raw : raws) {
            if (out.items.size() >= kMaxItems ||
                (!out.items.empty() &&
                 bytes + raw.size() > kMaxResponseBytes)) {
                remaining = true;
                continue;
            }
            if (raw.size() > kMaxResponseBytes) {
                error = "moderation record exceeds sync frame limit";
                return false;
            }
            bytes += raw.size();
            out.items.push_back(raw);
        }
        out.more = remaining;
        if (!out.items.empty() || out.more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::Moderation: {
        if (!isHex(in.post_id, 64) || in.items.size() > kMaxItems) {
            error = "invalid moderation response";
            return false;
        }
        for (const std::string &raw : in.items) {
            bool changed = false;
            std::string rerr;
            if (!m_store.applyModerationRecordEnvelope(raw, now, changed, rerr)) {
                /* Untrusted transport: ignore malformed/unauthorized records. */
                error.clear();
                continue;
            }
        }
        return true;
    }
    case CatalogSyncType::WantUserBans: {
        const std::string owner = lower(in.ban_owner);
        if (!isHex(owner, 64)) {
            error = "invalid want_user_bans request";
            return false;
        }
        std::vector<std::string> raws;
        if (!m_store.listUserBanRecords(owner, 256, raws, error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::UserBans;
        out.ban_owner = owner;
        size_t bytes = 0;
        bool remaining = false;
        for (const std::string &raw : raws) {
            if (out.items.size() >= kMaxItems ||
                (!out.items.empty() &&
                 bytes + raw.size() > kMaxResponseBytes)) {
                remaining = true;
                continue;
            }
            if (raw.size() > kMaxResponseBytes) {
                error = "user ban record exceeds sync frame limit";
                return false;
            }
            bytes += raw.size();
            out.items.push_back(raw);
        }
        out.more = remaining;
        if (!out.items.empty() || out.more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::UserBans: {
        const std::string owner = lower(in.ban_owner);
        if (!isHex(owner, 64) || in.items.size() > kMaxItems) {
            error = "invalid user_bans response";
            return false;
        }
        for (const std::string &raw : in.items) {
            peeria::moderation::UserBanRecord parsed;
            std::string rerr;
            if (!peeria::moderation::verifyUserBanEnvelope(raw, now, 300,
                                                           parsed, rerr) ||
                parsed.owner != owner) {
                /* Untrusted transport: ignore malformed/mismatched records. */
                error.clear();
                continue;
            }
            bool changed = false;
            if (!m_store.applyModerationRecordEnvelope(raw, now, changed, rerr)) {
                error.clear();
                continue;
            }
        }
        return true;
    }
    case CatalogSyncType::WantPostOverlay: {
        const std::string post_id = lower(in.post_id);
        if (!isHex(post_id, 64)) {
            error = "invalid want_post_overlay request";
            return false;
        }
        std::string raw;
        bool exists = false;
        if (!m_store.getPostOverlayRaw(post_id, raw, exists, error))
            return false;
        if (exists && !raw.empty()) {
            CatalogSyncMessage out;
            out.type = CatalogSyncType::PostOverlay;
            out.post_id = post_id;
            out.items.push_back(raw);
            replies.push_back(std::move(out));
        }
        return true;
    }
    case CatalogSyncType::PostOverlay: {
        const std::string post_id = lower(in.post_id);
        if (!isHex(post_id, 64) || in.items.size() > kMaxItems) {
            error = "invalid post_overlay response";
            return false;
        }
        for (const std::string &raw : in.items) {
            peeria::post::PostOverlayRecord parsed;
            std::string rerr;
            if (!peeria::post::verifyPostOverlayEnvelope(raw, now, 300, parsed,
                                                         rerr) ||
                parsed.post_id != post_id) {
                error.clear();
                continue;
            }
            bool changed = false;
            if (!m_store.applyPostOverlayEnvelope(raw, now, changed, nullptr,
                                                  rerr)) {
                error.clear();
                continue;
            }
        }
        return true;
    }
    case CatalogSyncType::WantChannelManifest: {
        const std::string tag = hashtags::canonicalize(in.channel_tag);
        const std::string owner = lower(in.manifest_owner);
        if (!hashtags::isValidCanonical(tag) ||
            (!owner.empty() && !isHex(owner, 64))) {
            error = "invalid want_channel_manifest request";
            return false;
        }
        std::vector<StoredChannelManifest> manifests;
        if (!m_store.listChannelManifests(tag, owner, 64, manifests, error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::ChannelManifests;
        out.channel_tag = tag;
        out.manifest_owner = owner;
        size_t bytes = 0;
        bool remaining = false;
        for (const StoredChannelManifest &m : manifests) {
            if (out.items.size() >= kMaxItems ||
                (!out.items.empty() &&
                 bytes + m.raw.size() > kMaxResponseBytes)) {
                remaining = true;
                continue;
            }
            if (m.raw.size() > kMaxResponseBytes) {
                error = "channel manifest exceeds sync frame limit";
                return false;
            }
            bytes += m.raw.size();
            out.items.push_back(m.raw);
        }
        out.more = remaining;
        if (!out.items.empty() || out.more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::ChannelManifests: {
        const std::string tag = hashtags::canonicalize(in.channel_tag);
        const std::string owner = lower(in.manifest_owner);
        if (!hashtags::isValidCanonical(tag) ||
            (!owner.empty() && !isHex(owner, 64)) ||
            in.items.size() > kMaxItems) {
            error = "invalid channel_manifests response";
            return false;
        }
        for (const std::string &raw : in.items) {
            peeria::channel::ChannelManifest manifest;
            std::string rerr;
            if (!peeria::channel::verifyManifestEnvelope(raw, now, 300,
                                                         manifest, rerr) ||
                manifest.tag != tag ||
                (!owner.empty() && manifest.owner != owner)) {
                error.clear();
                continue;
            }
            bool changed = false;
            if (!m_store.applyChannelManifestEnvelope(raw, now, changed,
                                                      nullptr, rerr)) {
                error.clear();
                continue;
            }
        }
        return true;
    }
    case CatalogSyncType::WantChannelActions: {
        const std::string tag = hashtags::canonicalize(in.channel_tag);
        const std::string owner = lower(in.manifest_owner);
        if (!hashtags::isValidCanonical(tag) ||
            (!owner.empty() && !isHex(owner, 64))) {
            error = "invalid want_channel_actions request";
            return false;
        }
        std::vector<StoredChannelAction> actions;
        if (!m_store.listChannelActions(tag, owner, 200, actions, error))
            return false;
        CatalogSyncMessage out;
        out.type = CatalogSyncType::ChannelActions;
        out.channel_tag = tag;
        out.manifest_owner = owner;
        size_t bytes = 0;
        bool remaining = false;
        for (const StoredChannelAction &a : actions) {
            if (out.items.size() >= kMaxItems ||
                (!out.items.empty() &&
                 bytes + a.raw.size() > kMaxResponseBytes)) {
                remaining = true;
                continue;
            }
            if (a.raw.size() > kMaxResponseBytes) {
                error = "channel action exceeds sync frame limit";
                return false;
            }
            bytes += a.raw.size();
            out.items.push_back(a.raw);
        }
        out.more = remaining;
        if (!out.items.empty() || out.more)
            replies.push_back(std::move(out));
        return true;
    }
    case CatalogSyncType::ChannelActions: {
        const std::string tag = hashtags::canonicalize(in.channel_tag);
        const std::string owner = lower(in.manifest_owner);
        if (!hashtags::isValidCanonical(tag) ||
            (!owner.empty() && !isHex(owner, 64)) ||
            in.items.size() > kMaxItems) {
            error = "invalid channel_actions response";
            return false;
        }
        for (const std::string &raw : in.items) {
            peeria::channel::ChannelAction action;
            std::string rerr;
            if (!peeria::channel::verifyActionEnvelope(raw, now, 300, action,
                                                       nullptr, rerr) ||
                action.channel_tag != tag ||
                (!owner.empty() && action.owner != owner)) {
                error.clear();
                continue;
            }
            bool changed = false;
            if (!m_store.applyChannelActionEnvelope(raw, now, changed,
                                                    nullptr, rerr)) {
                error.clear();
                continue;
            }
        }
        return true;
    }
    case CatalogSyncType::WantChannelPush:
    case CatalogSyncType::CancelChannelPush:
        return true;
    case CatalogSyncType::ChannelUpdate: {
        const std::string tag = hashtags::canonicalize(in.channel_tag);
        if (!hashtags::isValidCanonical(tag) ||
            in.items.size() > kMaxItems) {
            error = "invalid channel_update message";
            return false;
        }
        for (const std::string &raw : in.items) {
            FeedEntry entry;
            std::string rerr;
            if (!parseFeedEntryJson(raw, entry, rerr) ||
                !verifyFeedEntry(entry, now, 300, rerr) ||
                !(entry.kind == "post" || entry.kind == "repost" ||
                  entry.kind.empty())) {
                error.clear();
                continue;
            }
            PostMetadata meta;
            if (!parsePostMetadataExtra(entry.extra, meta, rerr) ||
                !meta.has_discoverable || !meta.discoverable ||
                std::find(meta.hashtags.begin(), meta.hashtags.end(), tag) ==
                    meta.hashtags.end()) {
                error.clear();
                continue;
            }
            bool inserted = false;
            if (!m_store.addChannelEntry(entry, raw, "push", true, now,
                                         inserted, rerr)) {
                error.clear();
                continue;
            }
            if (inserted && imported_entries)
                imported_entries->push_back(entry);
        }
        return true;
    }
    }
    error = "unhandled catalog sync message type";
    return false;
}

} // namespace catalog
} // namespace peeria
