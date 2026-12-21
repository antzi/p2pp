#include "node.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>

#include "json.h"
#include "media.h"
#include "companion.h"
#include "post_activity.h"

extern "C" {
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
using peeria::json::quote;

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parsePkHex(const std::string &hex, uint8_t pk[32])
{
    return cat::fromHex(hex, pk, 32);
}

bool sendCatalogFrame(p2pp_daemon_t *d, const uint8_t recipient_pk[32],
                      const cat::CatalogSyncMessage &message,
                      std::string &error)
{
    if (!d || !recipient_pk) {
        error = "daemon unavailable";
        return false;
    }
    std::string wire;
    if (!cat::encodeCatalogSyncMessage(message, wire, error))
        return false;
    return p2pp_send_catalog_message(d, recipient_pk, wire.data(), wire.size()) == 0;
}

std::string trimTrailingNewline(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    return text;
}

std::string trimWhitespace(const std::string &text)
{
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

} // namespace

namespace {

std::string legacyActivityJson(const cat::FeedEntry &e,
                               const std::string &pid,
                               const cat::FeedEntry *unused = nullptr)
{
    (void)unused;
    peeria::json::Value extra;
    const bool has_extra = peeria::json::parse(e.extra, extra) && extra.isObject();
    std::string kind = e.kind;
    if (kind == "reaction" && has_extra &&
        extra.getString("scope", "content") == "post")
        kind = "assessment";
    const std::string parent_id =
        kind == "comment" && has_extra ? extra.getString("parent_id", "") : "";
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"post_activity\",\"legacy\":true,\"kind\":"
        << quote(kind) << ",\"id\":" << quote(e.id)
        << ",\"post_id\":" << quote(pid)
        << ",\"parent_id\":" << quote(parent_id)
        << ",\"author\":" << quote(e.author)
        << ",\"root_pk\":" << quote(e.auth.root_pk)
        << ",\"device_pk\":" << quote(e.auth.device_pk)
        << ",\"device_cert\":" << quote(e.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : e.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << quote(tok);
    }
    out << "],\"ts\":" << e.ts << ",\"text\":" << quote(e.text)
        << ",\"media\":[";
    first = true;
    for (const cat::FeedMediaRef &m : e.media) {
        if (!first) out << ",";
        first = false;
        out << "{\"collection\":" << quote(m.collection)
            << ",\"path\":" << quote(m.path)
            << ",\"name\":" << quote(m.name) << ",\"size\":" << m.size
            << ",\"mime\":" << quote(m.mime)
            << ",\"kind\":" << quote(m.kind) << "}";
    }
    out << "],\"extra\":" << quote(e.extra)
        << ",\"sig\":" << quote(e.auth.sig) << "}";
    return out.str();
}

std::vector<std::pair<uint64_t, std::string>> collectLegacyActivityJson(
    cat::CatalogStore &store, const std::string &pid, bool comments_only)
{
    std::vector<std::pair<uint64_t, std::string>> out;
    std::vector<cat::FeedHead> heads;
    std::string err;
    if (!store.listFeeds(1024, heads, err))
        return out;
    for (const cat::FeedHead &head : heads) {
        uint64_t after = 0;
        size_t total = 0;
        while (total < 4096 && out.size() < 2048) {
            std::vector<cat::FeedEntry> batch;
            if (!store.entriesAfter(head.author, after, 256, batch, err) ||
                batch.empty())
                break;
            for (const cat::FeedEntry &e : batch) {
                after = std::max(after, e.seq);
                ++total;
                if (e.kind != "comment" && e.kind != "reaction" &&
                    e.kind != "assessment")
                    continue;
                if (comments_only && e.kind != "comment")
                    continue;
                peeria::json::Value extra;
                if (!peeria::json::parse(e.extra, extra) || !extra.isObject())
                    continue;
                if (lower(extra.getString("post_id", "")) != pid)
                    continue;
                out.emplace_back(e.ts, legacyActivityJson(e, pid));
            }
            if (batch.size() < 256)
                break;
        }
    }
    return out;
}

} // namespace

void Node::sendCatalogHello(p2pp_daemon_t *d, const uint8_t pk[32])
{
    if (!d || !pk || !m_catalog_sync)
        return;
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    cat::CatalogSyncMessage hello;
    std::string error;
    if (!m_catalog_sync->makeHello(hello, error)) {
        P2PP_WARN("catalog hello build failed: %s", error.c_str());
        return;
    }
    if (!sendCatalogFrame(d, pk, hello, error))
        P2PP_DEBUG("catalog hello not delivered: %s", error.c_str());
}

void Node::handleCatalogMessage(const std::string &sender_pk_hex,
                                const std::string &raw)
{
    uint8_t sender_pk[32];
    if (!parsePkHex(sender_pk_hex, sender_pk))
        return;
    const std::string sender = lower(sender_pk_hex);
    cat::CatalogSyncMessage incoming;
    std::string error;
    if (!cat::decodeCatalogSyncMessage(raw, incoming, error)) {
        P2PP_WARN("rejecting malformed catalog frame from %s: %s",
                  sender.substr(0, 12).c_str(), error.c_str());
        return;
    }
    if (!filterCompanionCatalogMessage(sender, incoming))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::vector<cat::CatalogSyncMessage> replies;
    std::vector<cat::FeedEntry> imported_entries;
    std::vector<cat::PostActivity> imported_activity;
    p2pp_daemon_t *daemon = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_catalog_mutex);
        if (!m_catalog_sync || !m_daemon)
            return;
        daemon = m_daemon;
        if (!m_catalog_sync->handleMessage(incoming, now, replies, error,
                                           &imported_entries,
                                           &imported_activity)) {
            P2PP_WARN("catalog sync handling failed for %s: %s",
                      sender.substr(0, 12).c_str(), error.c_str());
            return;
        }
        for (const cat::CatalogSyncMessage &reply : replies) {
            if (!sendCatalogFrame(daemon, sender_pk, reply, error))
                P2PP_DEBUG("catalog reply not delivered: %s", error.c_str());
        }
    }
    if (!m_catalog)
        return;

    /* Remember peers that belong to a post's swarm.  Activity requests for
       unknown posts are dropped by the sync session, so nothing leaks to
       contacts that do not hold the post. */
    if ((incoming.type == cat::CatalogSyncType::WantPostActivity ||
         incoming.type == cat::CatalogSyncType::PostActivity) &&
        cat::isHex(incoming.post_id, 64)) {
        cat::FeedEntry target;
        std::string err;
        if (m_catalog->getEntryById(incoming.post_id, target, err))
            m_catalog->recordPostActivityPeer(incoming.post_id, sender, now, err);
    }
    for (const cat::FeedEntry &entry : imported_entries) {
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty()))
            continue;
        std::string err;
        m_catalog->recordPostActivityPeer(entry.id, sender, now, err);
        requestPostActivity(entry.id, sender, daemon);
    }
    for (const cat::PostActivity &activity : imported_activity) {
        broadcastPostActivity(activity, sender, daemon);
        std::ostringstream ev;
        ev << "{\"type\":\"post_activity\",\"id\":" << quote(activity.id)
           << ",\"post_id\":" << quote(activity.post_id)
           << ",\"kind\":" << quote(activity.kind) << "}";
        publishStreamEvent("catalog", ev.str());
    }
}

bool Node::requestCatalogCollectionMessage(const std::string &peer_pk_hex,
                                           const std::string &collection_id,
                                           bool blocks_only)
{
    uint8_t pk[32];
    if (!cat::fromHex(peer_pk_hex, pk, 32) ||
        !cat::isHex(collection_id, 64) || !m_catalog_sync)
        return false;
    cat::CatalogSyncMessage msg;
    msg.type = blocks_only ? cat::CatalogSyncType::WantCollectionBlocks
                           : cat::CatalogSyncType::WantCollections;
    msg.ids.push_back(collection_id);
    std::string wire;
    std::string err;
    if (!cat::encodeCatalogSyncMessage(msg, wire, err))
        return false;
    bool sent = false;
    callSync([&](p2pp_daemon_t *d) {
        sent = p2pp_send_catalog_message(d, pk, wire.data(), wire.size()) == 0;
    }, 10000);
    return sent;
}

bool Node::publishCatalogPost(
    const std::string &text,
    const std::vector<cat::FeedMediaRef> &media,
    const std::string &raw_repost_of,
    std::string &response_json, std::string &error)
{
    error.clear();
    const std::string repost_of = lower(raw_repost_of);
    std::string extra;
    if (!repost_of.empty()) {
        if (!cat::isHex(repost_of, 64)) {
            error = "repost_of must be 64 hexadecimal characters";
            return false;
        }
        cat::FeedEntry target;
        if (!m_catalog || !m_catalog->getEntryById(repost_of, target, error)) {
            error = "shared post not found locally; sync the post before sharing";
            return false;
        }
        extra = "{\"referenced_author\":" + quote(lower(target.author)) + "}";
    }
    const bool ok = publishCatalogEntry("post", text, media, repost_of, extra,
                                        response_json, error);
    if (ok && cat::isHex(repost_of, 64))
        ensurePostMediaRetained(repost_of, "share");
    return ok;
}

bool Node::signAndStorePostActivity(cat::PostActivity &activity,
                                    std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (!cat::isHex(m_identity_pk_hex, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    activity.author = m_identity_pk_hex;
    if (activity.ts == 0)
        activity.ts = static_cast<uint64_t>(std::time(nullptr));
    activity.auth.root_pk = m_root_pk_hex;
    activity.auth.device_pk = m_device_pk_hex;
    activity.auth.device_cert = m_device_cert_token;
    activity.auth.root_chain = m_root_chain_tokens;
    std::string signing_bytes;
    if (!cat::preparePostActivity(activity, signing_bytes, error))
        return false;
    bool signed_ok = false;
    const bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            activity.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = "daemon signing unavailable";
        return false;
    }
    const std::string raw = cat::buildPostActivityJson(activity);
    bool inserted = false;
    if (!m_catalog->addPostActivity(raw,
                                    static_cast<uint64_t>(std::time(nullptr)),
                                    nullptr, inserted, error))
        return false;
    return true;
}

void Node::broadcastPostActivity(const cat::PostActivity &activity,
                                 const std::string &exclude_peer,
                                 p2pp_daemon_t *direct_daemon)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(activity.post_id, 64))
        return;
    std::vector<std::string> peers;
    std::string err;
    m_catalog->listPostActivityPeers(activity.post_id, peers, err);
    cat::FeedEntry target;
    if (m_catalog->getEntryById(activity.post_id, target, err) &&
        cat::isHex(target.author, 64))
        peers.push_back(lower(target.author));
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::PostActivity;
    msg.post_id = activity.post_id;
    msg.items.push_back(cat::buildPostActivityJson(activity));
    std::string wire;
    if (!cat::encodeCatalogSyncMessage(msg, wire, err))
        return;
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!cat::isHex(peer, 64) || peer == exclude_peer ||
            !sent.insert(peer).second)
            continue;
        uint8_t pk[32];
        if (!parsePkHex(peer, pk))
            continue;
        if (direct_daemon) {
            p2pp_send_catalog_message(direct_daemon, pk, wire.data(),
                                      wire.size());
        } else {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
            }, 10000);
        }
    }
}

void Node::requestPostActivity(const std::string &post_id,
                               const std::string &peer_pk,
                               p2pp_daemon_t *direct_daemon)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(post_id, 64))
        return;
    cat::CatalogSyncMessage req;
    req.type = cat::CatalogSyncType::WantPostActivity;
    req.post_id = post_id;
    std::vector<cat::StoredPostActivity> records;
    std::string err;
    if (m_catalog->listPostActivity(post_id, 2048, records, err)) {
        const size_t start = records.size() > 64 ? records.size() - 64 : 0;
        for (size_t i = start; i < records.size(); ++i)
            req.ids.push_back(records[i].activity.id);
    }
    std::string wire;
    if (!cat::encodeCatalogSyncMessage(req, wire, err))
        return;
    std::vector<std::string> peers;
    if (cat::isHex(peer_pk, 64)) {
        peers.push_back(lower(peer_pk));
    } else {
        m_catalog->listPostActivityPeers(post_id, peers, err);
        cat::FeedEntry target;
        if (m_catalog->getEntryById(post_id, target, err) &&
            cat::isHex(target.author, 64))
            peers.push_back(lower(target.author));
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!cat::isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        uint8_t pk[32];
        if (!parsePkHex(peer, pk))
            continue;
        if (direct_daemon) {
            p2pp_send_catalog_message(direct_daemon, pk, wire.data(),
                                      wire.size());
        } else {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
            }, 10000);
        }
    }
}

void Node::ensurePostMediaRetained(const std::string &post_id,
                                   const std::string &action)
{
    if (!m_catalog || !cat::isHex(post_id, 64))
        return;
    if (!action.empty() && !retentionShouldAutoFetch(post_id, action))
        return;
    cat::FeedEntry target;
    std::string err;
    if (!m_catalog->getEntryById(post_id, target, err))
        return;
    std::string role;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
    }
    std::set<std::string> seen;
    for (const cat::FeedMediaRef &ref : target.media) {
        if (!seen.insert(ref.collection).second)
            continue;
        const uint64_t remote_archives =
            remoteArchiveCompleteCount(ref.collection);
        if (role != "archive" && remote_archives > 0)
            continue;
        if (role == "archive" && remote_archives >= 3)
            continue;
        cat::CollectionManifest manifest;
        if (!m_catalog->getCollection(ref.collection, manifest, err))
            continue;
        bool blocks_known = false;
        if (!m_catalog->hasCollectionBlockHashes(ref.collection, blocks_known,
                                                 err) ||
            !blocks_known)
            continue;
        uint64_t present = 0;
        if (!m_catalog->countPresentBlocks(ref.collection, present, err))
            continue;
        const uint64_t count =
            manifest.block_size > 0
                ? (manifest.total_size + manifest.block_size - 1) /
                      manifest.block_size
                : 0;
        /* Fetch original media for comments/shares/positive reactions. Its
           retention is managed by the retention policy engine and maintenance
           pass rather than by forcing a permanent manual pin. */
        if (count == 0 || present >= count)
            continue;
        std::string response;
        std::string fetch_err;
        fetchCatalogCollectionContent(ref.collection, {}, response, fetch_err);
    }
}

bool Node::publishCatalogComment(
    const std::string &post_id, const std::string &parent_id,
    const std::string &text,
    const std::vector<cat::FeedMediaRef> &media,
    std::string &response_json, std::string &error)
{
    error.clear();
    const std::string pid = lower(post_id);
    const std::string parent = lower(parent_id);
    if (!cat::isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (!parent.empty() && !cat::isHex(parent, 64)) {
        error = "parent_id must be empty or 64 hexadecimal characters";
        return false;
    }
    const std::string clean_text = trimWhitespace(text);
    if (clean_text.empty() && media.empty()) {
        error = "comment text or media is required";
        return false;
    }
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    cat::FeedEntry target;
    if (!m_catalog->getEntryById(pid, target, error)) {
        error = "post not found locally; sync the post before commenting";
        return false;
    }
    if (!parent.empty()) {
        std::string praw;
        cat::PostActivity parent_activity;
        if (!m_catalog->getPostActivityRaw(parent, praw, error) ||
            !cat::parsePostActivityJson(praw, parent_activity, error) ||
            parent_activity.kind != "comment" ||
            parent_activity.post_id != pid) {
            error = "parent comment not found on this post";
            return false;
        }
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    cat::PostActivity activity;
    activity.kind = "comment";
    activity.post_id = pid;
    activity.parent_id = parent;
    activity.text = clean_text;
    activity.media = media;
    activity.ts = static_cast<uint64_t>(std::time(nullptr));
    activity.extra = "{\"post_id\":" + quote(pid) +
                     ",\"parent_id\":" + quote(parent) + "}";
    if (!signAndStorePostActivity(activity, error))
        return false;
    const std::string raw = trimTrailingNewline(cat::buildPostActivityJson(activity));
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(activity.id)
        << ",\"kind\":\"comment\",\"post_id\":" << quote(pid)
        << ",\"parent_id\":" << quote(parent)
        << ",\"ts\":" << activity.ts
        << ",\"pending\":false,\"activity\":" << raw << "}\n";
    response_json = out.str();
    broadcastPostActivity(activity);
    ensurePostMediaRetained(pid, "comment");
    addActivity("catalog", "Published comment " + activity.id.substr(0, 12));
    return true;
}

bool Node::publishCatalogReaction(const std::string &post_id,
                                  const std::string &reaction, bool remove,
                                  std::string &response_json,
                                  std::string &error,
                                  const std::string &scope)
{
    error.clear();
    std::string pid = lower(post_id);
    if (!cat::isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (reaction.empty() || reaction.size() > 64) {
        error = "reaction is required";
        return false;
    }
    std::string clean_scope = lower(scope);
    if (clean_scope.empty())
        clean_scope = "content";
    if (clean_scope != "content" && clean_scope != "post") {
        error = "reaction scope must be content or post";
        return false;
    }
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    cat::FeedEntry target;
    if (!m_catalog->getEntryById(pid, target, error)) {
        error = "post not found locally; sync the post before reacting";
        return false;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    cat::PostActivity activity;
    activity.kind = clean_scope == "post" ? "assessment" : "reaction";
    activity.post_id = pid;
    activity.ts = static_cast<uint64_t>(std::time(nullptr));
    activity.extra = "{\"post_id\":" + quote(pid) +
                     ",\"reaction\":" + quote(reaction) +
                     ",\"scope\":" + quote(clean_scope) +
                     ",\"remove\":" + (remove ? "true" : "false") + "}";
    if (!signAndStorePostActivity(activity, error))
        return false;
    const std::string raw = trimTrailingNewline(cat::buildPostActivityJson(activity));
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(activity.id)
        << ",\"kind\":" << quote(activity.kind)
        << ",\"post_id\":" << quote(pid)
        << ",\"scope\":" << quote(clean_scope)
        << ",\"reaction\":" << quote(reaction)
        << ",\"remove\":" << (remove ? "true" : "false")
        << ",\"pending\":false,\"activity\":" << raw << "}\n";
    response_json = out.str();
    broadcastPostActivity(activity);
    if (activity.kind == "reaction" && !remove &&
        cat::isPositiveContentReaction(reaction))
        ensurePostMediaRetained(pid, "positive_reaction");
    addActivity("catalog", "Published " + activity.kind + " " +
                               activity.id.substr(0, 12));
    return true;
}

bool Node::publishCatalogProfile(const std::string &name,
                                 std::string &response_json,
                                 std::string &error)
{
    if (name.empty() || name.size() > 128) {
        error = "profile name is required (max 128 bytes)";
        return false;
    }
    std::string extra = "{\"name\":" + quote(name) + "}";
    return publishCatalogEntry("profile", "", {}, "", extra, response_json,
                               error);
}

bool Node::publishCatalogEntry(
    const std::string &kind, const std::string &text,
    const std::vector<cat::FeedMediaRef> &media,
    const std::string &repost_of, const std::string &extra,
    std::string &response_json, std::string &error)
{
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    uint64_t seq = 0;
    if (!m_catalog->allocateSeq(author, seq, error))
        return false;

    cat::FeedEntry entry;
    entry.kind = kind;
    entry.author = author;
    entry.seq = seq;
    entry.ts = now;
    entry.text = text;
    entry.media = media;
    entry.repost_of = repost_of;
    entry.extra = extra;
    entry.auth.root_pk = m_root_pk_hex;
    entry.auth.device_pk = m_device_pk_hex;
    entry.auth.device_cert = m_device_cert_token;
    entry.auth.root_chain = m_root_chain_tokens;

    std::string signing_bytes;
    if (!cat::prepareFeedEntry(entry, signing_bytes, error))
        return false;
    bool signed_ok = false;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            entry.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = "daemon signing unavailable";
        return false;
    }
    const std::string entry_raw = cat::buildFeedEntryJson(entry);
    if (!m_catalog->addPendingEntry(entry, entry_raw, now, error))
        return false;

    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(entry.id)
        << ",\"seq\":" << entry.seq
        << ",\"kind\":" << quote(entry.kind)
        << ",\"pending\":true"
        << ",\"entry\":" << trimTrailingNewline(entry_raw) << "}\n";
    response_json = out.str();
    addActivity("catalog", "Queued catalog " + kind + " " +
                               entry.id.substr(0, 12));
    return true;
}

void Node::flushPendingCatalog()
{
    if (!m_catalog || !m_catalog_sync || !m_running.load() || m_finished.load())
        return;
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty())
        return;
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    std::vector<cat::PendingEntry> pending;
    std::string error;
    if (!m_catalog->listPendingEntries(author, pending, error) ||
        pending.empty())
        return;
    {
        cat::FeedHead initial_head;
        if (!m_catalog->head(author, initial_head, error))
            return;
        if (pending.front().entry.seq <= initial_head.head_seq) {
            if (!m_catalog->removePendingEntriesThrough(
                    author, initial_head.head_seq, error))
                return;
            if (!m_catalog->listPendingEntries(author, pending, error) ||
                pending.empty())
                return;
        }
    }

    size_t index = 0;
    while (index < pending.size()) {
        std::vector<std::string> raws;
        size_t bytes = 0;
        while (index < pending.size() && raws.size() < 256) {
            const std::string &raw = pending[index].raw;
            if (!raws.empty() && bytes + raw.size() > 400 * 1024)
                break;
            raws.push_back(raw);
            bytes += raw.size();
            ++index;
        }
        cat::FeedHead head;
        if (!m_catalog->head(author, head, error))
            return;
        const std::string prev_hash =
            head.head_seq == 0 ? cat::genesisFeedHash() : head.head_segment;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        cat::FeedEntry first_entry;
        if (!parseFeedEntryJson(raws.front(), first_entry, error))
            return;
        cat::FeedSegment segment;
        std::string signing_bytes;
        cat::AuthFields auth;
        auth.root_pk = m_root_pk_hex;
        auth.device_pk = m_device_pk_hex;
        auth.device_cert = m_device_cert_token;
        auth.root_chain = m_root_chain_tokens;
        if (!cat::prepareFeedSegment(author, raws, prev_hash, now, auth, now,
                                     segment, signing_bytes, error)) {
            P2PP_WARN("catalog flush: prepare segment failed: %s", error.c_str());
            return;
        }
        bool signed_ok = false;
        bool synced = callSync([&](p2pp_daemon_t *d) {
            uint8_t sig[64] = {0};
            if (p2pp_daemon_sign(
                    d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                    signing_bytes.size(), sig) == 0) {
                segment.auth.sig = cat::toHex(sig, sizeof(sig));
                signed_ok = true;
            }
        }, 10000);
        if (!synced || !signed_ok) {
            P2PP_WARN("catalog flush: daemon signing unavailable");
            return;
        }
        if (!m_catalog->addSegment(segment, now, error)) {
            P2PP_WARN("catalog flush: add segment failed: %s", error.c_str());
            return;
        }
        if (!m_catalog->removePendingEntriesThrough(author, segment.last_seq,
                                                    error)) {
            P2PP_WARN("catalog flush: pending cleanup failed: %s", error.c_str());
            return;
        }
        cat::FeedHead new_head;
        if (!m_catalog->head(author, new_head, error))
            return;
        const cat::CatalogSyncMessage update =
            cat::CatalogSyncSession::makeHeadUpdate(new_head);
        std::string update_wire;
        std::string encode_error;
        if (cat::encodeCatalogSyncMessage(update, update_wire, encode_error)) {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i) {
                        p2pp_send_catalog_message(d, contacts[i].pk,
                                                  update_wire.data(),
                                                  update_wire.size());
                    }
                }
                uint8_t self_pk[32];
                if (cat::fromHex(author, self_pk, 32))
                    p2pp_send_catalog_message(d, self_pk, update_wire.data(),
                                              update_wire.size());
            }, 10000);
        }
        if (segment.last_seq == pending.back().entry.seq)
            break;
    }
}

bool Node::publishCatalogCollectionsFromFolder(
    const std::string &folder, bool recursive, const std::string &title,
    size_t max_files, uint64_t max_bytes, std::string &response_json,
    std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (max_files == 0)
        max_files = 64;
    if (max_files > 256)
        max_files = 256;
    if (max_bytes == 0)
        max_bytes = 1024ULL * 1024ULL * 1024ULL;
    std::error_code ec;
    const std::filesystem::path root =
        std::filesystem::weakly_canonical(folder, ec);
    if (ec || !std::filesystem::is_directory(root, ec) || ec) {
        error = "folder does not exist or is not a directory";
        return false;
    }
    const std::filesystem::path data_root =
        std::filesystem::weakly_canonical(m_cfg.data_dir, ec);
    struct Found {
        std::string rel;
        std::string path;
        uint64_t size = 0;
    };
    std::vector<Found> found;
    auto consider = [&](const std::filesystem::directory_entry &entry) {
        std::error_code sec;
        if (!entry.is_regular_file(sec) || sec)
            return;
        const std::filesystem::path p =
            std::filesystem::weakly_canonical(entry.path(), sec);
        if (sec)
            return;
        if (!data_root.empty()) {
            auto it = data_root.begin();
            auto pit = p.begin();
            bool inside = true;
            for (; it != data_root.end(); ++it, ++pit) {
                if (it->empty())
                    continue;
                if (pit == p.end() || *pit != *it) {
                    inside = false;
                    break;
                }
            }
            if (inside)
                return;
        }
        std::filesystem::path rel = std::filesystem::relative(p, root, sec);
        if (sec || rel.empty())
            return;
        const std::string rel_str = rel.generic_string();
        if (rel_str.empty() || rel_str[0] == '/' ||
            rel_str.find('\\') != std::string::npos)
            return;
        size_t start = 0;
        while (start <= rel_str.size()) {
            size_t slash = rel_str.find('/', start);
            const std::string part = rel_str.substr(
                start, slash == std::string::npos ? std::string::npos : slash - start);
            if (part.empty() || part[0] == '.')
                return;
            if (slash == std::string::npos)
                break;
            start = slash + 1;
        }
        const uint64_t size =
            static_cast<uint64_t>(std::filesystem::file_size(p, sec));
        if (sec || size == 0)
            return;
        Found f;
        f.rel = rel_str;
        f.path = p.string();
        f.size = size;
        found.push_back(std::move(f));
    };
    if (recursive) {
        for (std::filesystem::recursive_directory_iterator it(root, ec), end;
             !ec && it != end; it.increment(ec))
            consider(*it);
    } else {
        for (std::filesystem::directory_iterator it(root, ec), end;
             !ec && it != end; it.increment(ec))
            consider(*it);
    }
    if (ec) {
        error = "folder scan failed: " + ec.message();
        return false;
    }
    if (found.empty()) {
        error = "folder has no shareable non-empty files";
        return false;
    }
    std::sort(found.begin(), found.end(),
              [](const Found &a, const Found &b) { return a.rel < b.rel; });
    const std::string base_title = title.empty()
        ? root.filename().string()
        : title;
    std::vector<std::vector<Found>> batches;
    std::vector<Found> current;
    uint64_t current_bytes = 0;
    for (const Found &f : found) {
        if (!current.empty() &&
            (current.size() >= max_files ||
             current_bytes + f.size > max_bytes)) {
            batches.push_back(current);
            current.clear();
            current_bytes = 0;
        }
        current.push_back(f);
        current_bytes += f.size;
    }
    if (!current.empty())
        batches.push_back(current);

    std::ostringstream out;
    out << "{\"ok\":true,\"folder\":" << quote(root.string())
        << ",\"collections\":[";
    uint64_t total_files = 0;
    uint64_t total_bytes = 0;
    bool first_batch = true;
    for (size_t i = 0; i < batches.size(); ++i) {
        std::vector<cat::ContentFileSource> sources;
        for (const Found &f : batches[i]) {
            const size_t slash = f.rel.rfind('/');
            const std::string name =
                slash == std::string::npos ? f.rel : f.rel.substr(slash + 1);
            sources.push_back({f.rel, f.path, mediaMime(name), mediaKind(name)});
            total_bytes += f.size;
        }
        total_files += batches[i].size();
        const std::string btitle = batches.size() > 1
            ? base_title + " (" + std::to_string(i + 1) + "/" +
                  std::to_string(batches.size()) + ")"
            : base_title;
        std::string one_response;
        if (!publishCatalogCollectionLocal(btitle, sources, one_response,
                                           error))
            return false;
        peeria::json::Value parsed;
        if (!peeria::json::parse(one_response, parsed) || !parsed.isObject()) {
            error = "internal collection response parse error";
            return false;
        }
        if (!first_batch) out << ",";
        first_batch = false;
        out << "{\"id\":" << quote(parsed.getString("id", ""))
            << ",\"infohash\":" << quote(parsed.getString("infohash", ""))
            << ",\"files\":" << parsed.getInt("files", 0)
            << ",\"blocks\":" << parsed.getInt("block_count", 0) << "}";
    }
    out << "],\"total_files\":" << total_files
        << ",\"total_bytes\":" << total_bytes << "}\n";
    response_json = out.str();
    return true;
}

bool Node::importCatalogCollectionRaw(const std::string &raw,
                                      std::string &response_json,
                                      std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    if (!m_catalog->importCollectionRaw(raw, now, &manifest, error))
        return false;
    response_json = "{\"ok\":true,\"id\":" + quote(manifest.id) +
                    ",\"infohash\":" + quote(manifest.infohash) +
                    ",\"files\":" + std::to_string(manifest.files.size()) + "}\n";
    addActivity("catalog", "Stored collection " + manifest.id.substr(0, 12));
    return true;
}

bool Node::publishCatalogCollectionLocal(
    const std::string &title,
    const std::vector<cat::ContentFileSource> &sources,
    std::string &response_json, std::string &error)
{
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    cat::CollectionContent content;
    content.manifest.author = author;
    content.manifest.ts = now;
    content.manifest.title = title;
    content.manifest.auth.root_pk = m_root_pk_hex;
    content.manifest.auth.device_pk = m_device_pk_hex;
    content.manifest.auth.device_cert = m_device_cert_token;
    content.manifest.auth.root_chain = m_root_chain_tokens;
    if (!cat::buildCollectionContent(content, sources, 0, error))
        return false;
    std::string signing_bytes;
    if (!cat::prepareCollectionManifest(content.manifest, signing_bytes, error))
        return false;
    bool signed_ok = false;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            content.manifest.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = "daemon signing unavailable";
        return false;
    }
    if (!cat::verifyCollectionManifest(content.manifest, now, 300, "post",
                                       error))
        return false;
    if (!m_catalog->addCollection(content.manifest, now, error))
        return false;
    const std::string blocks_raw = cat::buildCollectionBlockHashesJson(content);
    if (!m_catalog->setCollectionBlockHashes(content.manifest.id, blocks_raw,
                                             now, error))
        return false;
    std::map<std::string, std::string> source_map;
    for (const cat::ContentFileSource &src : sources)
        source_map[src.path] = src.source_path;
    if (!m_catalog->setCollectionSources(content.manifest.id, source_map,
                                        error))
        return false;
    for (uint64_t block = 0; block < content.block_hashes.size(); ++block) {
        if (!m_catalog->markBlockPresent(content.manifest.id, block, error))
            return false;
    }
    /* Announce newly authored content blocks to connected contacts. */
    {
        std::vector<uint64_t> all_blocks(content.block_hashes.size());
        for (size_t i = 0; i < all_blocks.size(); ++i)
            all_blocks[i] = i;
        cat::ContentMessage have;
        have.type = cat::ContentMessageType::HaveBlocks;
        have.collection = content.manifest.id;
        have.ranges = cat::compressBlockRanges(all_blocks);
        std::string have_wire;
        std::string enc_error;
        if (cat::encodeContentMessage(have, have_wire, enc_error)) {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i)
                        p2pp_send_content_message(d, contacts[i].pk,
                                                  have_wire.data(),
                                                  have_wire.size());
                }
            }, 10000);
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(content.manifest.id)
        << ",\"infohash\":" << quote(content.manifest.infohash)
        << ",\"block_size\":" << content.manifest.block_size
        << ",\"block_count\":" << content.block_hashes.size()
        << ",\"files\":" << content.manifest.files.size()
        << ",\"manifest\":"
        << trimTrailingNewline(cat::buildCollectionJson(content.manifest))
        << "}\n";
    response_json = out.str();
    addActivity("catalog", "Created collection " +
                               content.manifest.id.substr(0, 12));
    return true;
}

bool Node::catalogFeedJson(size_t limit, uint64_t before_ts,
                           const std::string &before_id,
                           const std::vector<std::string> &authors,
                           std::string &response_json, std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0)
        limit = 50;
    if (limit > 200)
        limit = 200;
    std::vector<cat::FeedHead> heads;
    if (!m_catalog->listFeeds(1024, heads, error))
        return false;
    std::vector<std::string> query_authors;
    if (authors.empty()) {
        for (const cat::FeedHead &h : heads)
            query_authors.push_back(h.author);
    } else {
        for (const std::string &a : authors) {
            const std::string low = lower(a);
            if (cat::isHex(low, 64))
                query_authors.push_back(low);
        }
    }
    cat::FeedCursor before;
    if (!before_id.empty()) {
        before.valid = true;
        before.ts = before_ts;
        before.id = before_id;
    }
    std::vector<cat::FeedEntry> entries;
    cat::FeedCursor next;
    if (!m_catalog->pageFeed(query_authors, limit, before, entries, next, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"entries\":[";
    bool first = true;
    for (const cat::FeedEntry &e : entries) {
        if (e.kind == "comment" || e.kind == "reaction" ||
            e.kind == "assessment")
            continue;
        if (!first) out << ",";
        first = false;
        out << trimTrailingNewline(cat::buildFeedEntryJson(e));
    }
    out << "],\"next\":";
    if (next.valid) {
        out << "{\"ts\":" << next.ts << ",\"id\":" << quote(next.id) << "}";
    } else {
        out << "null";
    }
    out << ",\"heads\":[";
    first = true;
    for (const cat::FeedHead &h : heads) {
        if (!first) out << ",";
        first = false;
        out << "{\"author\":" << quote(h.author)
            << ",\"head_seq\":" << h.head_seq
            << ",\"head_segment\":" << quote(h.head_segment) << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogPostActivityJson(const std::string &post_id, size_t limit,
                                   std::string &response_json,
                                   std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    if (!cat::isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (limit == 0)
        limit = 500;
    if (limit > 2048)
        limit = 2048;
    std::vector<cat::StoredPostActivity> records;
    if (!m_catalog->listPostActivity(pid, 2048, records, error))
        return false;
    std::vector<std::pair<uint64_t, std::string>> all =
        collectLegacyActivityJson(*m_catalog, pid, false);
    for (const cat::StoredPostActivity &record : records)
        all.emplace_back(record.activity.ts, trimTrailingNewline(record.raw));
    std::sort(all.begin(), all.end(),
              [](const auto &a, const auto &b) {
                  if (a.first != b.first) return a.first < b.first;
                  return a.second < b.second;
              });
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(pid)
        << ",\"records\":[";
    bool first = true;
    size_t count = 0;
    for (const auto &item : all) {
        if (count >= limit) break;
        if (!first) out << ",";
        first = false;
        out << item.second;
        ++count;
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogCommentsJson(const std::string &post_id, size_t limit,
                               std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    if (!cat::isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (limit == 0)
        limit = 200;
    if (limit > 1000)
        limit = 1000;
    std::vector<cat::StoredPostActivity> records;
    if (!m_catalog->listPostActivity(pid, 2048, records, error))
        return false;
    std::vector<std::pair<uint64_t, std::string>> comments =
        collectLegacyActivityJson(*m_catalog, pid, true);
    for (const cat::StoredPostActivity &record : records) {
        if (record.activity.kind != "comment")
            continue;
        comments.emplace_back(record.activity.ts,
                              trimTrailingNewline(record.raw));
    }
    std::sort(comments.begin(), comments.end(),
              [](const auto &a, const auto &b) {
                  if (a.first != b.first) return a.first < b.first;
                  return a.second < b.second;
              });
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(pid)
        << ",\"count\":";
    size_t count = std::min(limit, comments.size());
    out << count << ",\"comments\":[";
    bool first = true;
    for (size_t i = 0; i < count; ++i) {
        if (!first) out << ",";
        first = false;
        out << comments[i].second;
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogCollectionsJson(size_t limit, std::string &response_json,
                                  std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0)
        limit = 100;
    if (limit > 500)
        limit = 500;
    std::vector<cat::CollectionMeta> metas;
    if (!m_catalog->listAllCollections(limit, metas, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collections\":[";
    bool first = true;
    for (const cat::CollectionMeta &meta : metas) {
        bool blocks_known = false;
        uint64_t blocks_present = 0;
        bool pinned = false;
        std::string ierr;
        m_catalog->hasCollectionBlockHashes(meta.id, blocks_known, ierr);
        m_catalog->countPresentBlocks(meta.id, blocks_present, ierr);
        m_catalog->isCollectionPinned(meta.id, pinned, ierr);
        const uint64_t block_count = meta.block_size > 0
            ? (meta.total_size + meta.block_size - 1) / meta.block_size
            : 0;
        if (!first)
            out << ",";
        first = false;
        out << "{\"id\":" << quote(meta.id)
            << ",\"author\":" << quote(meta.author)
            << ",\"title\":" << quote(meta.title)
            << ",\"ts\":" << meta.ts
            << ",\"total_size\":" << meta.total_size
            << ",\"file_count\":" << meta.file_count
            << ",\"block_size\":" << meta.block_size
            << ",\"blocks_known\":" << (blocks_known ? "true" : "false")
            << ",\"block_count\":" << block_count
            << ",\"blocks_present\":" << blocks_present
            << ",\"complete\":"
            << (block_count > 0 && blocks_present >= block_count ? "true"
                                                                  : "false")
            << ",\"pinned\":" << (pinned ? "true" : "false")
            << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogCollectionJson(const std::string &id,
                                 std::string &response_json,
                                 std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    std::string raw;
    if (!m_catalog->getCollectionRaw(id, raw, error))
        return false;
    cat::CollectionManifest manifest;
    if (!cat::parseCollectionJson(raw, manifest, error))
        return false;
    bool blocks_known = false;
    if (!m_catalog->hasCollectionBlockHashes(id, blocks_known, error))
        return false;
    uint64_t blocks_present = 0;
    if (!m_catalog->countPresentBlocks(id, blocks_present, error))
        return false;
    bool pinned = false;
    if (!m_catalog->isCollectionPinned(id, pinned, error))
        return false;
    const uint64_t block_count = manifest.block_size > 0
        ? (manifest.total_size + manifest.block_size - 1) / manifest.block_size
        : 0;
    response_json = "{\"ok\":true,\"collection\":" +
                    trimTrailingNewline(raw) +
                    ",\"blocks_known\":" +
                    (blocks_known ? "true" : "false") +
                    ",\"block_count\":" + std::to_string(block_count) +
                    ",\"blocks_present\":" +
                    std::to_string(blocks_present) +
                    ",\"pinned\":" +
                    (pinned ? "true" : "false") + "}\n";
    return true;
}

bool Node::filterCompanionCatalogMessage(
    const std::string &sender_pk_hex,
    peeria::catalog::CatalogSyncMessage &message)
{
    if (!m_cfg.companion_enabled)
        return true;
    const std::string parent = lower(companionParentPk());
    if (!cat::isHex(parent, 64))
        return false;
    if (sender_pk_hex != parent) {
        /* A companion mirrors only its paired parent's catalog.  It may still
           answer direct requests so other peers can fetch cached parent
           segments/collections, but it ignores feed/collection payloads from
           other identities. */
        return message.type == cat::CatalogSyncType::WantSegments ||
               message.type == cat::CatalogSyncType::WantCollections ||
               message.type == cat::CatalogSyncType::WantCollectionBlocks;
    }
    if (message.type == cat::CatalogSyncType::Segments) {
        std::vector<std::string> kept;
        std::string err;
        for (const std::string &raw : message.items) {
            cat::FeedSegment segment;
            if (!cat::parseFeedSegmentJson(raw, segment, err))
                continue;
            if (segment.author != parent)
                continue;
            std::string reject_error;
            if (companionDirectoryRejectsCert(segment.auth.device_cert,
                                              reject_error)) {
                P2PP_WARN("catalog mirror: dropping segment signed by rejected device: %s",
                          reject_error.c_str());
                continue;
            }
            kept.push_back(raw);
        }
        message.items = std::move(kept);
        return !message.items.empty();
    }
    if (message.type == cat::CatalogSyncType::Collections) {
        std::vector<std::string> kept;
        std::string err;
        for (const std::string &raw : message.items) {
            cat::CollectionManifest manifest;
            if (!cat::parseCollectionJson(raw, manifest, err))
                continue;
            std::string reject_error;
            if (companionDirectoryRejectsCert(manifest.auth.device_cert,
                                              reject_error)) {
                P2PP_WARN("catalog mirror: dropping collection signed by rejected device: %s",
                          reject_error.c_str());
                continue;
            }
            kept.push_back(raw);
        }
        message.items = std::move(kept);
        return !message.items.empty();
    }
    return true;
}

void Node::loadMirrorUnpinned()
{
    std::lock_guard<std::mutex> lock(m_mirror_mutex);
    m_mirror_unpinned.clear();
    m_mirror_unpinned_loaded = true;
    std::ifstream f(m_cfg.data_dir + "/companion/mirror_unpinned.json");
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isArray())
        return;
    for (const peeria::json::Value &v : root.array) {
        if (v.isString() && cat::isHex(v.string, 64))
            m_mirror_unpinned.insert(v.string);
    }
}

void Node::saveMirrorUnpinnedLocked() const
{
    std::error_code ec;
    const std::string dir = m_cfg.data_dir + "/companion";
    std::filesystem::create_directories(dir, ec);
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const std::string &id : m_mirror_unpinned) {
        if (!first) out << ",";
        first = false;
        out << quote(id);
    }
    out << "]\n";
    std::ofstream f(dir + "/mirror_unpinned.json",
                    std::ios::binary | std::ios::trunc);
    if (f)
        f << out.str();
}

void Node::runMirrorMaintenance()
{
    if (!m_cfg.companion_enabled || !m_companion || !m_catalog ||
        !m_catalog_sync || !m_running.load() || m_finished.load())
        return;
    if (!m_companion->hasCapability("mirror"))
        return;
    const std::string parent = lower(companionParentPk());
    if (!cat::isHex(parent, 64))
        return;
    cat::FeedCursor before;
    cat::FeedCursor next;
    std::vector<cat::FeedEntry> entries;
    std::string error;
    if (!m_catalog->pageFeed({parent}, 200, before, entries, next, error))
        return;
    std::vector<std::string> ids;
    std::set<std::string> seen;
    for (const cat::FeedEntry &entry : entries) {
        for (const cat::FeedMediaRef &media : entry.media) {
            if (seen.insert(media.collection).second)
                ids.push_back(media.collection);
        }
    }
    std::set<std::string> unpinned;
    {
        std::lock_guard<std::mutex> lock(m_mirror_mutex);
        if (!m_mirror_unpinned_loaded)
            loadMirrorUnpinned();
        unpinned = m_mirror_unpinned;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    uint64_t projected = 0;
    std::map<std::string, uint64_t> present_bytes;
    for (const std::string &id : ids) {
        cat::CollectionManifest manifest;
        if (!m_catalog->getCollection(id, manifest, error) ||
            manifest.block_size == 0 || manifest.total_size == 0)
            continue;
        std::vector<uint64_t> blocks;
        if (!m_catalog->listPresentBlocks(id, blocks, error))
            continue;
        uint64_t bytes = 0;
        const uint64_t block_count =
            (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
        for (uint64_t block : blocks) {
            if (block >= block_count)
                continue;
            const uint64_t start = block * manifest.block_size;
            bytes += std::min<uint64_t>(manifest.block_size,
                                        manifest.total_size - start);
        }
        present_bytes[id] = bytes;
        projected += bytes;
    }
    for (const std::string &id : ids) {
        if (unpinned.count(id))
            continue;
        cat::CollectionManifest manifest;
        if (!m_catalog->getCollection(id, manifest, error) ||
            manifest.block_size == 0 || manifest.total_size == 0)
            continue;
        bool have_hashes = false;
        if (!m_catalog->hasCollectionBlockHashes(id, have_hashes, error) ||
            !have_hashes)
            continue;
        const uint64_t block_count =
            (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
        uint64_t present = 0;
        if (!m_catalog->countPresentBlocks(id, present, error))
            continue;
        bool pinned = false;
        m_catalog->isCollectionPinned(id, pinned, error);
        bool complete = block_count > 0 && present >= block_count;
        if (complete) {
            if (!pinned) {
                std::string perr;
                m_catalog->setCollectionPinned(id, true, now, perr);
            }
            continue;
        }
        if (m_mirror_quota_bytes > 0 &&
            projected + manifest.total_size > m_mirror_quota_bytes)
            continue;
        if (!pinned) {
            std::string perr;
            m_catalog->setCollectionPinned(id, true, now, perr);
        }
        bool in_flight = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (const auto &kv : m_pending_blocks) {
                if (kv.second.collection == id) {
                    in_flight = true;
                    break;
                }
            }
        }
        if (in_flight)
            continue;
        std::string response;
        if (!fetchCatalogCollectionContent(id, {}, response, error))
            P2PP_DEBUG("catalog mirror: fetch %s pending: %s",
                       id.substr(0, 12).c_str(), error.c_str());
        projected += manifest.total_size;
    }
}

void Node::runBackupAllMaintenance()
{
    if (!backupAll() || m_cfg.companion_enabled || !m_catalog ||
        !m_catalog_sync || !m_running.load() || m_finished.load())
        return;
    std::vector<std::string> contact_pks;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        for (int i = 0; i < count; ++i) {
            const std::string pk = cat::toHex(contacts[i].pk, 32);
            if (contactAutoDownload(pk))
                contact_pks.push_back(pk);
        }
    }, 10000);
    if (!synced || contact_pks.empty())
        return;
    std::vector<std::string> ids;
    std::set<std::string> seen;
    std::string error;
    for (const std::string &pk : contact_pks) {
        cat::FeedCursor before;
        cat::FeedCursor next;
        std::vector<cat::FeedEntry> entries;
        if (!m_catalog->pageFeed({pk}, 200, before, entries, next, error))
            continue;
        for (const cat::FeedEntry &entry : entries) {
            for (const cat::FeedMediaRef &media : entry.media) {
                if (seen.insert(media.collection).second)
                    ids.push_back(media.collection);
            }
        }
    }
    if (ids.empty())
        return;
    uint64_t quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
    }
    uint64_t projected = 0;
    uint64_t pinned_count = 0;
    if (!catalogCacheStats(projected, pinned_count, error))
        projected = 0;
    for (const std::string &id : ids) {
        cat::CollectionManifest manifest;
        if (!m_catalog->getCollection(id, manifest, error) ||
            manifest.block_size == 0 || manifest.total_size == 0)
            continue;
        bool have_hashes = false;
        if (!m_catalog->hasCollectionBlockHashes(id, have_hashes, error) ||
            !have_hashes)
            continue;
        const uint64_t block_count =
            (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
        uint64_t present = 0;
        if (!m_catalog->countPresentBlocks(id, present, error))
            continue;
        if (block_count > 0 && present >= block_count)
            continue;
        if (quota > 0 && projected + manifest.total_size > quota)
            continue;
        bool in_flight = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (const auto &kv : m_pending_blocks) {
                if (kv.second.collection == id) {
                    in_flight = true;
                    break;
                }
            }
        }
        if (in_flight)
            continue;
        std::string response;
        if (fetchCatalogCollectionContent(id, {}, response, error)) {
            projected += manifest.total_size;
        } else {
            P2PP_DEBUG("catalog backup-all: fetch %s pending: %s",
                       id.substr(0, 12).c_str(), error.c_str());
        }
    }
}

std::string Node::mirrorStatusJson()
{
    const std::string parent = lower(companionParentPk());
    bool capability = false;
    if (m_companion && m_cfg.companion_enabled)
        capability = m_companion->hasCapability("mirror");
    std::ostringstream out;
    out << "{\"parent_pk\":" << quote(parent)
        << ",\"mirror_capability\":" << (capability ? "true" : "false")
        << ",\"quota_bytes\":" << m_mirror_quota_bytes
        << ",\"bytes_used\":0,\"posts\":[],\"media\":[],\"collections\":[]}";
    if (!m_catalog || !cat::isHex(parent, 64))
        return out.str();

    cat::FeedCursor before;
    cat::FeedCursor next;
    std::vector<cat::FeedEntry> entries;
    std::string error;
    m_catalog->pageFeed({parent}, 200, before, entries, next, error);

    struct RefView {
        std::string collection;
        std::string path;
        std::string name;
        uint64_t size = 0;
        std::string mime;
        std::string kind;
        bool available = false;
    };
    struct CollectionView {
        std::string id;
        std::string author;
        std::string title;
        uint64_t total_size = 0;
        uint64_t block_size = 0;
        uint64_t block_count = 0;
        uint64_t blocks_present = 0;
        bool blocks_known = false;
        bool complete = false;
        bool pinned = false;
        uint64_t present_bytes = 0;
    };
    std::map<std::string, CollectionView> collections;
    std::vector<std::vector<RefView>> entry_media;
    std::vector<RefView> flat_media;
    std::set<std::string> flat_keys;
    for (const cat::FeedEntry &entry : entries) {
        std::vector<RefView> refs;
        for (const cat::FeedMediaRef &m : entry.media) {
            RefView v;
            v.collection = m.collection;
            v.path = m.path;
            v.name = m.name;
            v.size = m.size;
            v.mime = m.mime;
            v.kind = m.kind;
            if (!collections.count(m.collection)) {
                CollectionView cv;
                cv.id = m.collection;
                cat::CollectionManifest manifest;
                if (m_catalog->getCollection(m.collection, manifest, error)) {
                    cv.author = manifest.author;
                    cv.title = manifest.title;
                    cv.total_size = manifest.total_size;
                    cv.block_size = manifest.block_size;
                    if (manifest.block_size > 0)
                        cv.block_count = (manifest.total_size +
                                          manifest.block_size - 1) /
                                         manifest.block_size;
                    cv.blocks_known = false;
                    m_catalog->hasCollectionBlockHashes(m.collection,
                                                        cv.blocks_known, error);
                    if (cv.blocks_known)
                        m_catalog->countPresentBlocks(m.collection,
                                                      cv.blocks_present, error);
                    m_catalog->isCollectionPinned(m.collection, cv.pinned,
                                                  error);
                    cv.complete = cv.block_count > 0 &&
                                  cv.blocks_present >= cv.block_count;
                    std::vector<uint64_t> blocks;
                    if (m_catalog->listPresentBlocks(m.collection, blocks,
                                                     error) &&
                        manifest.block_size > 0) {
                        for (uint64_t block : blocks) {
                            if (block >= cv.block_count)
                                continue;
                            const uint64_t start = block * manifest.block_size;
                            cv.present_bytes += std::min<uint64_t>(
                                manifest.block_size,
                                manifest.total_size - start);
                        }
                    }
                    v.size = v.size ? v.size : manifest.total_size;
                }
                collections[m.collection] = std::move(cv);
            }
            std::string local_path, mime;
            uint64_t file_size = 0;
            v.available = catalogCollectionFileInfo(m.collection, m.path,
                                                    local_path, mime,
                                                    file_size, error);
            if (v.available) {
                if (v.size == 0)
                    v.size = file_size;
                if (v.mime.empty())
                    v.mime = mime;
            }
            const std::string key = m.collection + ":" + m.path;
            if (flat_keys.insert(key).second)
                flat_media.push_back(v);
            refs.push_back(std::move(v));
        }
        entry_media.push_back(std::move(refs));
    }
    uint64_t bytes_used = 0;
    for (const auto &kv : collections)
        bytes_used += kv.second.present_bytes;

    auto refs_json = [&](const std::vector<RefView> &refs) -> std::string {
        std::ostringstream r;
        r << "[";
        bool first = true;
        for (const RefView &v : refs) {
            if (!first) r << ",";
            first = false;
            r << "{\"collection\":" << quote(v.collection)
              << ",\"path\":" << quote(v.path)
              << ",\"name\":" << quote(v.name)
              << ",\"size\":" << v.size
              << ",\"mime\":" << quote(v.mime)
              << ",\"kind\":" << quote(v.kind)
              << ",\"available\":" << (v.available ? "true" : "false") << "}";
        }
        r << "]";
        return r.str();
    };

    out.str("");
    out.clear();
    out << "{\"parent_pk\":" << quote(parent)
        << ",\"mirror_capability\":" << (capability ? "true" : "false")
        << ",\"quota_bytes\":" << m_mirror_quota_bytes
        << ",\"bytes_used\":" << bytes_used << ",\"posts\":[";
    bool first = true;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!first) out << ",";
        first = false;
        const cat::FeedEntry &e = entries[i];
        out << "{\"id\":" << quote(e.id)
            << ",\"kind\":" << quote(e.kind)
            << ",\"author_pk\":" << quote(e.author)
            << ",\"timestamp\":" << e.ts
            << ",\"text\":" << quote(e.text)
            << ",\"repost_of\":" << quote(e.repost_of)
            << ",\"media\":" << refs_json(entry_media[i]) << "}";
    }
    out << "],\"media\":" << refs_json(flat_media) << ",\"collections\":[";
    first = true;
    for (const auto &kv : collections) {
        const CollectionView &cv = kv.second;
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(cv.id)
            << ",\"author\":" << quote(cv.author)
            << ",\"title\":" << quote(cv.title)
            << ",\"total_size\":" << cv.total_size
            << ",\"block_size\":" << cv.block_size
            << ",\"block_count\":" << cv.block_count
            << ",\"blocks_present\":" << cv.blocks_present
            << ",\"blocks_known\":" << (cv.blocks_known ? "true" : "false")
            << ",\"complete\":" << (cv.complete ? "true" : "false")
            << ",\"pinned\":" << (cv.pinned ? "true" : "false") << "}";
    }
    out << "]}";
    return out.str();
}

bool Node::mirrorUnpinCollections(const std::string &post_id,
                                  const std::string &collection_id, bool all,
                                  std::string &error)
{
    error.clear();
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    if (!m_catalog || !m_companion) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string parent = lower(companionParentPk());
    if (!cat::isHex(parent, 64)) {
        error = "companion node is not paired with a parent";
        return false;
    }
    if (!m_companion->hasCapability("mirror")) {
        error = "paired parent grant does not include the mirror capability";
        return false;
    }
    std::set<std::string> targets;
    if (!collection_id.empty()) {
        const std::string id = lower(collection_id);
        if (!cat::isHex(id, 64)) {
            error = "collection id must be 64 hexadecimal characters";
            return false;
        }
        targets.insert(id);
    } else {
        if (post_id.empty() && !all) {
            error = "post_id, collection or all is required";
            return false;
        }
        cat::FeedCursor before;
        cat::FeedCursor next;
        std::vector<cat::FeedEntry> entries;
        std::string feed_error;
        if (!m_catalog->pageFeed({parent}, 200, before, entries, next,
                                 feed_error)) {
            error = feed_error.empty() ? "cannot read parent catalog" : feed_error;
            return false;
        }
        bool found_post = post_id.empty();
        for (const cat::FeedEntry &entry : entries) {
            if (!all && entry.id != post_id)
                continue;
            found_post = true;
            for (const cat::FeedMediaRef &m : entry.media)
                targets.insert(m.collection);
        }
        if (!found_post) {
            error = "mirrored parent post not found";
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mirror_mutex);
        if (!m_mirror_unpinned_loaded)
            loadMirrorUnpinned();
        for (const std::string &id : targets)
            m_mirror_unpinned.insert(id);
        saveMirrorUnpinnedLocked();
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    for (const std::string &id : targets) {
        std::string perr;
        m_catalog->setCollectionPinned(id, false, now, perr);
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (auto it = m_pending_blocks.begin();
                 it != m_pending_blocks.end();) {
                if (it->second.collection == id)
                    it = m_pending_blocks.erase(it);
                else
                    ++it;
            }
        }
        std::error_code ec;
        const std::string root =
            (std::filesystem::path(m_cfg.data_dir) / "collections" / id)
                .string();
        std::filesystem::remove_all(root, ec);
        m_catalog->clearPresentBlocks(id, perr);
    }
    addActivity("mirror", all ? "Unpinned all mirrored parent collections"
                              : "Unpinned mirrored parent collection");
    return true;
}
