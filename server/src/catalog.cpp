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
#include "hashtags.h"
#include "peer_policy.h"
#include "live_events.h"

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

bool pathIsWithin(const std::filesystem::path &path,
                  const std::filesystem::path &root)
{
    if (root.empty()) return false;
    auto it = root.begin();
    auto pit = path.begin();
    for (; it != root.end(); ++it, ++pit) {
        if (it->empty()) continue;
        if (pit == path.end() || *pit != *it)
            return false;
    }
    return true;
}

/* The collection/message import endpoints share arbitrary local files by
   design, but must never expose the node's own identity/backup state or
   kernel pseudo-files through the HTTP API. */
bool isForbiddenLocalSourcePath(const std::string &raw,
                                const std::string &data_dir,
                                const std::string &seed_key_file = "")
{
    if (raw.empty()) return true;
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(raw, ec);
    if (ec) {
        ec.clear();
        p = std::filesystem::absolute(raw, ec);
        if (ec) return true;
    }
    static const char *const kForbiddenRoots[] = {"/proc", "/sys", "/dev"};
    for (const char *root : kForbiddenRoots) {
        if (pathIsWithin(p, std::filesystem::path(root)))
            return true;
    }
    if (!data_dir.empty()) {
        std::error_code dec;
        const std::filesystem::path data_root =
            std::filesystem::weakly_canonical(data_dir, dec);
        if (!dec && pathIsWithin(p, data_root))
            return true;
    }
    if (!seed_key_file.empty()) {
        std::error_code kec;
        const std::filesystem::path key_path =
            std::filesystem::canonical(seed_key_file, kec);
        if (!kec && p == key_path)
            return true;
    }
    return false;
}

} // namespace

void Node::sendCatalogHello(p2pp_daemon_t *d, const uint8_t pk[32])
{
    if (!d || !pk || !m_catalog_sync)
        return;
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    cat::CatalogSyncMessage hello;
    std::string error;
    const std::string recipient = cat::toHex(pk, 32);
    if (!m_catalog_sync->makeHelloFor(identityPkHex(), recipient, hello,
                                      error)) {
        P2PP_WARN("catalog hello build failed: %s", error.c_str());
        return;
    }
    if (!sendCatalogFrame(d, pk, hello, error))
        P2PP_DEBUG("catalog hello not delivered: %s", error.c_str());
}

void Node::sendOwnCatalogHeadTo(p2pp_daemon_t *d, const std::string &peer_hex)
{
    if (!d || !m_catalog || !cat::isHex(peer_hex, 64))
        return;
    const std::string peer = lower(peer_hex);
    const std::string self = identityPkHex();
    if (!cat::isHex(self, 64) || peer == self)
        return;
    cat::FeedHead head;
    std::string err;
    {
        std::lock_guard<std::mutex> lock(m_catalog_mutex);
        if (!m_catalog->head(self, head, err) || head.head_seq == 0)
            return;
    }
    const cat::CatalogSyncMessage update =
        cat::CatalogSyncSession::makeHeadUpdate(head);
    uint8_t pk[32];
    if (!cat::fromHex(peer, pk, 32))
        return;
    if (!sendCatalogFrame(d, pk, update, err))
        P2PP_DEBUG("catalog head update not delivered: %s", err.c_str());
}

void Node::requestCatalogAuthorFeed(p2pp_daemon_t *d,
                                    const std::string &peer_hex,
                                    const std::string &author_hex)
{
    if (!d || !m_catalog || !cat::isHex(peer_hex, 64) ||
        !cat::isHex(author_hex, 64))
        return;
    const std::string peer = lower(peer_hex);
    const std::string author = lower(author_hex);
    uint64_t after_seq = 0;
    {
        std::lock_guard<std::mutex> lock(m_catalog_mutex);
        cat::FeedHead head;
        std::string err;
        if (m_catalog->head(author, head, err))
            after_seq = head.head_seq;
    }
    cat::CatalogSyncMessage req;
    req.type = cat::CatalogSyncType::WantSegments;
    req.author = author;
    req.after_seq = after_seq;
    req.limit = 16;
    std::string wire, err;
    if (!cat::encodeCatalogSyncMessage(req, wire, err))
        return;
    uint8_t pk[32];
    if (!cat::fromHex(peer, pk, 32))
        return;
    p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
}

void Node::handleCatalogMessage(const std::string &sender_pk_hex,
                                const std::string &raw)
{
    uint8_t sender_pk[32];
    if (!parsePkHex(sender_pk_hex, sender_pk))
        return;
    const std::string sender = lower(sender_pk_hex);
    if (peeria::live::isLiveWireFrame(raw)) {
        handleLiveFrame(sender, raw,
                        static_cast<uint64_t>(std::time(nullptr)), m_daemon);
        return;
    }
    cat::CatalogSyncMessage incoming;
    std::string error;
    if (!cat::decodeCatalogSyncMessage(raw, incoming, error)) {
        P2PP_WARN("rejecting malformed catalog frame from %s: %s",
                  sender.substr(0, 12).c_str(), error.c_str());
        return;
    }
    if (!filterCompanionCatalogMessage(sender, incoming))
        return;
    /* Directional follow relation: accept feed announcements only from peers
       we follow (or our own identity). A peer we do not follow cannot push its
       feed merely because it added us as a contact; followed peers may relay
       public signed feeds they hold for contextual post-swarm resolution. */
    if ((incoming.type == cat::CatalogSyncType::Hello ||
         incoming.type == cat::CatalogSyncType::HeadUpdate) &&
        !incoming.heads.empty()) {
        const std::string self = identityPkHex();
        bool followed = cat::isHex(self, 64) && sender == lower(self);
        if (!followed) {
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            followed = m_known_contacts.count(sender) != 0;
        }
        if (!followed && m_catalog) {
            std::vector<std::string> following;
            std::string ferr;
            {
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                m_catalog->listFollowing(self, following, ferr);
            }
            for (const std::string &pk : following) {
                if (lower(pk) == sender) {
                    followed = true;
                    break;
                }
            }
        }
        if (!followed)
            return;
        std::set<std::string> allowed_authors;
        allowed_authors.insert(lower(self));
        allowed_authors.insert(sender);
        {
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            for (const std::string &pk : m_known_contacts)
                if (cat::isHex(lower(pk), 64))
                    allowed_authors.insert(lower(pk));
        }
        if (m_catalog) {
            std::vector<std::string> following;
            std::string ferr;
            {
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                m_catalog->listFollowing(self, following, ferr);
            }
            for (const std::string &pk : following)
                if (cat::isHex(lower(pk), 64))
                    allowed_authors.insert(lower(pk));
        }
        incoming.heads.erase(
            std::remove_if(incoming.heads.begin(), incoming.heads.end(),
                           [&](const cat::FeedHead &head) {
                               return allowed_authors.count(lower(head.author)) == 0;
                           }),
            incoming.heads.end());
        if (incoming.heads.empty())
            return;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (incoming.type == cat::CatalogSyncType::WantChannelPush ||
        incoming.type == cat::CatalogSyncType::CancelChannelPush) {
        const std::string canon =
            peeria::hashtags::canonicalize(incoming.channel_tag);
        if (peeria::hashtags::isValidCanonical(canon) && m_catalog) {
            std::string serr;
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            if (incoming.type == cat::CatalogSyncType::WantChannelPush)
                (void)m_catalog->addChannelPushSubscriber(canon, sender, now,
                                                           serr);
            else
                (void)m_catalog->removeChannelPushSubscriber(canon, sender,
                                                              serr);
        }
        return;
    }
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
        if (m_catalog->getEntryById(incoming.post_id, target, err)) {
            m_catalog->recordPostActivityPeer(incoming.post_id, sender, now, err);
            requestPostModeration(incoming.post_id, sender, daemon);
            requestPostOverlay(incoming.post_id, sender, daemon);
        }
    }
    for (const cat::FeedEntry &entry : imported_entries) {
        if (entry.kind == "live_state") {
            peeria::live::LiveStateRecord record;
            bool present = false;
            std::string perr;
            if (peeria::live::parseLiveStateExtra(entry.extra, record,
                                                  present, perr) &&
                present) {
                if (record.replay_removed) {
                    if (record.replay.present)
                        purgeNodeCollection(record.replay.collection);
                    std::lock_guard<std::recursive_mutex> live_lock(m_live_mutex);
                    std::string perr2;
                    m_live_chunks.purgeEvent(record.event_id, perr2);
                    m_live_interested.erase(record.event_id);
                } else if (record.state == "ended" && record.replay.present &&
                           (lower(entry.author) == lower(identityPkHex()) ||
                            contactAutoDownload(entry.author))) {
                    enqueueLiveReplayFetch(sender, record.replay.collection);
                }
                publishStreamEvent(
                    "live", "{\"type\":\"live_state\",\"event_id\":" +
                                quote(record.event_id) + ",\"state\":" +
                                quote(record.state) + "}");
            }
            continue;
        }
        if (entry.kind == "profile") {
            std::string profile_name;
            if (cat::parseProfileEntryName(entry.extra, profile_name, error)) {
                std::lock_guard<std::mutex> lock(m_sync_mutex);
                m_contact_profile_names[lower(entry.author)] = profile_name;
            }
            error.clear();
        }
        if (entry.kind == "contact_share") {
            cat::ContactShareInfo info;
            if (cat::parseContactShareExtra(entry.extra, info, error) &&
                !info.device_directory.empty()) {
                DeviceDirectory dir;
                std::string dir_error;
                if (verifyDeviceDirectoryJson(info.device_directory,
                                              info.subject, dir, dir_error)) {
                    std::string ingest_error;
                    if (!ingestContactDirectory(info.subject,
                                                info.device_directory,
                                                ingest_error))
                        P2PP_WARN("contact share directory ignored: %s",
                                  ingest_error.c_str());
                } else {
                    P2PP_WARN("contact share directory rejected: %s",
                              dir_error.c_str());
                }
            }
            error.clear();
        }
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty()))
            continue;
        std::string err;
        m_catalog->recordPostActivityPeer(entry.id, sender, now, err);
        requestPostActivity(entry.id, sender, daemon);
        requestPostModeration(entry.id, sender, daemon);
        requestPostOverlay(entry.id, sender, daemon);
    }
    /* Enforce local channel cache limits for entries imported through every
       ingest path (channel posts, single entries and push updates). */
    {
        std::vector<std::pair<std::string, uint32_t>> limits;
        {
            std::lock_guard<std::mutex> lock(m_channels_mutex);
            if (!m_channel_subscriptions.empty()) {
                for (const cat::FeedEntry &entry : imported_entries) {
                    if (!(entry.kind == "post" || entry.kind == "repost" ||
                          entry.kind.empty()))
                        continue;
                    cat::PostMetadata meta;
                    std::string perr;
                    if (!entry.extra.empty() &&
                        !cat::parsePostMetadataExtra(entry.extra, meta, perr))
                        continue;
                    if (!meta.has_discoverable || !meta.discoverable)
                        continue;
                    for (const std::string &tag : meta.hashtags) {
                        auto it = m_channel_subscriptions.find(tag);
                        if (it != m_channel_subscriptions.end())
                            limits.emplace_back(tag, it->second.cache_limit);
                    }
                }
            }
        }
        std::sort(limits.begin(), limits.end());
        limits.erase(std::unique(limits.begin(), limits.end()),
                     limits.end());
        for (const auto &item : limits) {
            size_t removed = 0;
            std::string perr;
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            (void)m_catalog->purgeChannelEntries(
                item.first, item.second, now, removed, perr);
        }
    }
    if (incoming.type == cat::CatalogSyncType::Moderation)
        publishStreamEvent("catalog", "{\"type\":\"moderation\",\"post_id\":" +
                                          quote(incoming.post_id) + "}");
    if (incoming.type == cat::CatalogSyncType::UserBans)
        publishStreamEvent("catalog", "{\"type\":\"moderation\",\"owner\":" +
                                          quote(incoming.ban_owner) + "}");
    if (incoming.type == cat::CatalogSyncType::PostOverlay)
        publishStreamEvent("catalog", "{\"type\":\"post_overlay\",\"post_id\":" +
                                          quote(incoming.post_id) + "}");
    if (incoming.type == cat::CatalogSyncType::ChannelManifests)
        publishStreamEvent("catalog", "{\"type\":\"channel_manifest\",\"tag\":" +
                                          quote(incoming.channel_tag) +
                                          ",\"owner\":" +
                                          quote(incoming.manifest_owner) + "}");
    if (incoming.type == cat::CatalogSyncType::ChannelActions)
        publishStreamEvent("catalog", "{\"type\":\"channel_action\",\"tag\":" +
                                          quote(incoming.channel_tag) +
                                          ",\"owner\":" +
                                          quote(incoming.manifest_owner) + "}");
    if (incoming.type == cat::CatalogSyncType::ChannelUpdate)
        publishStreamEvent("catalog", "{\"type\":\"channel_update\",\"tag\":" +
                                          quote(incoming.channel_tag) + "}");
    for (const cat::PostActivity &activity : imported_activity) {
        requestPostModeration(activity.post_id, sender, daemon);
        requestPostOverlay(activity.post_id, sender, daemon);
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
    std::string &response_json, std::string &error, bool discoverable,
    const std::string &comment_policy)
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
    cat::PostMetadata meta;
    if (!extra.empty() && !cat::parsePostMetadataExtra(extra, meta, error))
        return false;
    std::string effective_comment_policy = comment_policy;
    if (effective_comment_policy.empty()) {
        std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
        effective_comment_policy =
            peeria::peer::audiencePolicyName(m_comment_policy);
    }
    std::string merged = cat::mergePostMetadataExtra(
        extra, peeria::hashtags::extractCanonical(text, 32), true,
        discoverable, error, effective_comment_policy);
    if (!error.empty())
        return false;
    extra = merged;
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
    std::set<std::string> seen;
    for (const cat::FeedMediaRef &ref : target.media) {
        if (!seen.insert(ref.collection).second)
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
        if (!retentionPlacementAllowsFetch(ref.collection,
                                           manifest.total_size, true, 3))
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
    std::string &response_json, std::string &error,
    const std::vector<std::string> &media_alt)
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
    if (media.size() > cat::kMaxCommentMediaRefs) {
        error = "comment has too many media attachments";
        return false;
    }
    if (media_alt.size() > media.size()) {
        error = "comment media_alt has more entries than attachments";
        return false;
    }
    for (const std::string &alt : media_alt) {
        if (alt.size() > cat::kMaxCommentMediaAltBytes) {
            error = "comment attachment alt text is too large";
            return false;
        }
    }
    if (!m_catalog->validateCommentMediaReferences(media, true, error))
        return false;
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
    cat::PostMetadata pmeta;
    if (!target.extra.empty() &&
        !cat::parsePostMetadataExtra(target.extra, pmeta, error))
        return false;
    std::vector<std::string> proofs;
    if (!commentProofsForPost(target.author, pmeta, proofs, error))
        return false;
    std::string comment_extra = cat::buildCommentExtra(pid, parent, media_alt);
    if (!proofs.empty()) {
        const std::string merged =
            peeria::peer::mergeCommentProofsExtra(comment_extra, proofs, error);
        if (merged.empty() && !error.empty())
            return false;
        comment_extra = merged;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    cat::PostActivity activity;
    activity.kind = "comment";
    activity.post_id = pid;
    activity.parent_id = parent;
    activity.text = clean_text;
    activity.media = media;
    activity.ts = static_cast<uint64_t>(std::time(nullptr));
    activity.extra = comment_extra;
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

bool Node::retractCatalogComment(const std::string &post_id,
                                 const std::string &comment_id,
                                 const std::string &reason,
                                 std::string &response_json,
                                 std::string &error,
                                 bool delete_attachments)
{
    error.clear();
    const std::string pid = lower(post_id);
    const std::string cid = lower(comment_id);
    if (!cat::isHex(pid, 64) || !cat::isHex(cid, 64)) {
        error = "post_id and comment_id must be 64 hexadecimal characters";
        return false;
    }
    if (reason.size() > cat::kMaxCommentRetractReasonBytes) {
        error = "comment retraction reason is too large";
        return false;
    }
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::string raw;
    cat::PostActivity target;
    if (!m_catalog->getPostActivityRaw(cid, raw, error) ||
        !cat::parsePostActivityJson(raw, target, error)) {
        error = "comment not found locally";
        return false;
    }
    if (target.kind != "comment" || target.post_id != pid) {
        error = "comment retraction target does not match post";
        return false;
    }
    if (lower(target.author) != lower(m_identity_pk_hex)) {
        error = "only the comment author can retract a comment";
        return false;
    }
    std::set<std::string> attachment_collections;
    for (const cat::FeedMediaRef &m : target.media)
        attachment_collections.insert(m.collection);
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    cat::PostActivity activity;
    activity.kind = "comment_retract";
    activity.post_id = pid;
    activity.ts = static_cast<uint64_t>(std::time(nullptr));
    activity.extra = "{\"target_id\":" + quote(cid) +
                     ",\"reason\":" + quote(reason) + "}";
    if (!signAndStorePostActivity(activity, error))
        return false;
    const std::string activity_raw =
        trimTrailingNewline(cat::buildPostActivityJson(activity));
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(activity.id)
        << ",\"kind\":\"comment_retract\",\"post_id\":" << quote(pid)
        << ",\"comment_id\":" << quote(cid)
        << ",\"reason\":" << quote(reason)
        << ",\"retracted\":true,\"activity\":" << activity_raw << "}\n";
    response_json = out.str();
    broadcastPostActivity(activity);
    if (delete_attachments) {
        for (const std::string &collection_id : attachment_collections) {
            cat::CollectionManifest manifest;
            std::string rerr;
            if (!m_catalog->getCollection(collection_id, manifest, rerr) ||
                lower(manifest.author) != lower(m_identity_pk_hex))
                continue;
            bool referenced = false;
            if (!m_catalog->isCollectionReferenced(collection_id, referenced,
                                                   rerr) ||
                referenced)
                continue;
            {
                std::lock_guard<std::mutex> slock(m_state_mutex);
                bool in_messages = false;
                for (const MessageItem &msg : m_messages) {
                    if (msg.text.find(collection_id) != std::string::npos) {
                        in_messages = true;
                        break;
                    }
                }
                if (in_messages)
                    continue;
            }
            purgeNodeCollection(collection_id);
        }
    }
    addActivity("catalog", "Retracted comment " + cid.substr(0, 12));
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
    if (kind == "post" || kind == "repost" || kind.empty()) {
        cat::PostMetadata pmeta;
        if (!entry.extra.empty() &&
            !cat::parsePostMetadataExtra(entry.extra, pmeta, error))
            return false;
        std::vector<std::string> tags = peeria::hashtags::extractCanonical(text, 32);
        if (tags.empty())
            tags = pmeta.hashtags;
        if (!tags.empty() || pmeta.has_discoverable) {
            entry.extra = cat::mergePostMetadataExtra(
                entry.extra, tags, pmeta.has_discoverable, pmeta.discoverable,
                error);
            if (!error.empty())
                return false;
        }
    }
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
    if (kind == "post" || kind == "repost" || kind.empty()) {
        cat::PostMetadata pmeta;
        std::string perr;
        if (!entry.extra.empty() &&
            cat::parsePostMetadataExtra(entry.extra, pmeta, perr) &&
            pmeta.has_discoverable && pmeta.discoverable) {
            for (const std::string &tag : pmeta.hashtags)
                broadcastChannelUpdate(tag, entry_raw);
        }
    }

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
        std::set<std::string> followers;
        {
            std::vector<std::string> edge_list;
            std::string ferr;
            m_catalog->listFollowers(author, edge_list, ferr);
            for (const std::string &pk : edge_list)
                followers.insert(lower(pk));
        }
        if (cat::encodeCatalogSyncMessage(update, update_wire, encode_error)) {
            callSync([&, followers, update_wire](p2pp_daemon_t *d) {
                std::set<std::string> targets = followers;
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i)
                        targets.insert(peeria::catalog::toHex(contacts[i].pk, 32));
                }
                targets.insert(author);
                for (const std::string &peer : targets) {
                    uint8_t pk[32];
                    if (!cat::fromHex(peer, pk, 32))
                        continue;
                    p2pp_send_catalog_message(d, pk, update_wire.data(),
                                              update_wire.size());
                }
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
    if (isForbiddenLocalSourcePath(root.string(), m_cfg.data_dir,
                                   m_cfg.seed_key_file)) {
        error = "folder path is not allowed";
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
        if (isForbiddenLocalSourcePath(p.string(), m_cfg.data_dir,
                                       m_cfg.seed_key_file))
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
    std::string &response_json, std::string &error,
    bool allow_internal_data_source)
{
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    if (!allow_internal_data_source) {
        for (const cat::ContentFileSource &src : sources) {
            if (!src.allow_internal_data_source &&
                isForbiddenLocalSourcePath(src.source_path, m_cfg.data_dir,
                                           m_cfg.seed_key_file)) {
                error = "source path is not allowed: " + src.path;
                return false;
            }
        }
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
    std::set<std::string> explicit_channel_ids;
    if (authors.empty() && !before.valid) {
        const std::vector<std::string> tags = includedChannelTags();
        if (!tags.empty()) {
            std::set<std::string> seen;
            for (const cat::FeedEntry &e : entries)
                seen.insert(e.id);
            bool added = false;
            for (const std::string &tag : tags) {
                std::vector<cat::FeedEntry> chan;
                cat::FeedCursor cnext;
                bool more = false;
                if (!m_catalog->entriesByHashtag(tag, true, limit,
                                                 cat::FeedCursor(), chan, cnext,
                                                 more, error, identityPkHex()))
                    continue;
                for (const cat::FeedEntry &e : chan) {
                    explicit_channel_ids.insert(e.id);
                    if (peerIsBlocked(e.author))
                        continue;
                    if (!seen.insert(e.id).second)
                        continue;
                    entries.push_back(e);
                    added = true;
                }
            }
            if (added) {
                std::sort(entries.begin(), entries.end(),
                          [](const cat::FeedEntry &a, const cat::FeedEntry &b) {
                              if (a.ts != b.ts)
                                  return a.ts > b.ts;
                              return a.id < b.id;
                          });
                if (entries.size() > limit) {
                    entries.resize(limit);
                    next.valid = true;
                    next.ts = entries.back().ts;
                    next.id = entries.back().id;
                }
            }
        }
    }
    if (authors.empty()) {
        /* Default feed visibility: own posts, contacts/followed authors,
           explicitly included channel posts, and posts explicitly shared by
           one of those trusted authors. Non-contact posts remain searchable. */
        const std::string self = lower(identityPkHex());
        std::set<std::string> allowed_authors;
        if (cat::isHex(self, 64))
            allowed_authors.insert(self);
        {
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            for (const std::string &pk : m_known_contacts)
                if (cat::isHex(lower(pk), 64))
                    allowed_authors.insert(lower(pk));
        }
        if (m_catalog && cat::isHex(self, 64)) {
            std::vector<std::string> following;
            std::string ferr;
            m_catalog->listFollowing(self, following, ferr);
            for (const std::string &pk : following)
                if (cat::isHex(lower(pk), 64))
                    allowed_authors.insert(lower(pk));
        }
        std::set<std::string> shared_ids;
        for (const cat::FeedEntry &e : entries) {
            if (!(e.kind == "post" || e.kind == "repost" || e.kind.empty()))
                continue;
            if (!allowed_authors.count(lower(e.author)))
                continue;
            if (!e.repost_of.empty())
                shared_ids.insert(lower(e.repost_of));
            if (!e.extra.empty()) {
                peeria::json::Value extra;
                if (peeria::json::parse(e.extra, extra) && extra.isObject()) {
                    if (const peeria::json::Value *ids = extra.get("embedded_ids")) {
                        if (ids->isArray()) {
                            for (const peeria::json::Value &iv : ids->array) {
                                if (iv.isString() && cat::isHex(lower(iv.string), 64))
                                    shared_ids.insert(lower(iv.string));
                            }
                        }
                    }
                }
            }
        }
        entries.erase(
            std::remove_if(entries.begin(), entries.end(),
                           [&](const cat::FeedEntry &e) {
                               const std::string author = lower(e.author);
                               if (allowed_authors.count(author))
                                   return false;
                               if (shared_ids.count(e.id))
                                   return false;
                               if (explicit_channel_ids.count(e.id))
                                   return false;
                               return true;
                           }),
            entries.end());
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"entries\":[";
    bool first = true;
    for (const cat::FeedEntry &e : entries) {
        if (e.kind == "comment" || e.kind == "reaction" ||
            e.kind == "assessment" || e.kind == "live_state")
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

void Node::appendCommentMediaInfoJson(
    std::ostringstream &out,
    const std::vector<const cat::StoredPostActivity *> &comments)
{
    out << "{";
    bool first = true;
    std::set<std::string> seen;
    for (const cat::StoredPostActivity *record : comments) {
        if (!record)
            continue;
        for (const cat::FeedMediaRef &m : record->activity.media) {
            const std::string key = m.collection + ":" + m.path;
            if (!seen.insert(key).second)
                continue;
            if (!first)
                out << ",";
            first = false;
            bool available = false;
            uint64_t size = m.size;
            std::string mime = m.mime;
            std::string local_path;
            std::string cerr;
            bool known = false;
            uint64_t blocks_present = 0;
            uint64_t block_count = 0;
            cat::CollectionManifest manifest;
            if (m_catalog && m_catalog->getCollection(m.collection, manifest, cerr)) {
                known = true;
                bool hashes = false;
                if (m_catalog->hasCollectionBlockHashes(m.collection, hashes, cerr) &&
                    hashes) {
                    block_count = manifest.block_size > 0
                        ? (manifest.total_size + manifest.block_size - 1) /
                              manifest.block_size
                        : 0;
                    m_catalog->countPresentBlocks(m.collection, blocks_present, cerr);
                }
                for (const cat::CollectionFile &f : manifest.files) {
                    if (f.path == m.path) {
                        if (f.size > 0)
                            size = f.size;
                        if (!f.mime.empty())
                            mime = f.mime;
                        break;
                    }
                }
                if (catalogCollectionFileInfo(m.collection, m.path, local_path,
                                              mime, size, cerr))
                    available = true;
            }
            double progress = available
                ? 1.0
                : (block_count > 0
                       ? static_cast<double>(blocks_present) /
                             static_cast<double>(block_count)
                       : 0.0);
            out << quote(key) << ":{\"collection\":" << quote(m.collection)
                << ",\"path\":" << quote(m.path)
                << ",\"kind\":" << quote(m.kind)
                << ",\"mime\":" << quote(mime)
                << ",\"size\":" << size
                << ",\"known\":" << (known ? "true" : "false")
                << ",\"available\":" << (available ? "true" : "false")
                << ",\"progress\":" << progress << "}";
        }
    }
    out << "}";
}

bool Node::fetchCommentAttachment(const std::string &post_id,
                                  const std::string &activity_id,
                                  const std::string &collection,
                                  const std::string &path,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    const std::string cid = lower(activity_id);
    const std::string coll = lower(collection);
    if (!cat::isHex(pid, 64) || !cat::isHex(cid, 64) ||
        !cat::isHex(coll, 64) || path.empty()) {
        error = "invalid comment attachment reference";
        return false;
    }
    std::vector<cat::StoredPostActivity> records;
    if (!m_catalog->listPostActivity(pid, 2048, records, error))
        return false;
    const cat::StoredPostActivity *found = nullptr;
    for (const cat::StoredPostActivity &record : records) {
        if (record.activity.kind == "comment" && record.activity.id == cid) {
            found = &record;
            break;
        }
    }
    if (!found) {
        error = "comment is not available";
        return false;
    }
    const cat::PostActivity &activity = found->activity;
    const cat::FeedMediaRef *ref = nullptr;
    for (const cat::FeedMediaRef &m : activity.media) {
        if (m.collection == coll && m.path == path) {
            ref = &m;
            break;
        }
    }
    if (!ref) {
        error = "comment attachment reference not found";
        return false;
    }
    if (!m_catalog->validateCommentMediaReferences({*ref}, false, error))
        return false;
    cat::CollectionManifest manifest;
    std::string lerr;
    if (!m_catalog->getCollection(coll, manifest, lerr)) {
        bool requested = false;
        if (cat::isHex(activity.author, 64))
            requested = requestCatalogCollectionMessage(activity.author, coll,
                                                        false) || requested;
        cat::FeedEntry post;
        std::string perr;
        if (m_catalog->getEntryById(pid, post, perr) &&
            cat::isHex(post.author, 64) && post.author != activity.author)
            requested = requestCatalogCollectionMessage(post.author, coll,
                                                        false) || requested;
        if (!requested) {
            error = "comment attachment author is not reachable for metadata";
            return false;
        }
        response_json = "{\"ok\":true,\"metadata_requested\":true,\"collection\":" +
                        quote(coll) + ",\"activity_id\":" + quote(cid) + "}\n";
        return true;
    }
    if (!m_catalog->validateCommentMediaReferences({*ref}, true, error))
        return false;
    return fetchCatalogCollectionContent(coll, {path}, response_json, error);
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
    if (!m_catalog->listPostActivity(pid, limit, records, error))
        return false;
    std::vector<const cat::StoredPostActivity *> comments;
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(pid)
        << ",\"records\":[";
    bool first = true;
    for (const cat::StoredPostActivity &record : records) {
        if (record.activity.kind == "comment" &&
            peerIsBlocked(record.activity.author))
            continue;
        if (record.activity.kind == "comment")
            comments.push_back(&record);
        if (!first) out << ",";
        first = false;
        out << trimTrailingNewline(record.raw);
    }
    out << "],\"media_info\":";
    appendCommentMediaInfoJson(out, comments);
    out << "}\n";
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
    std::vector<const cat::StoredPostActivity *> comments;
    if (!m_catalog->listPostActivity(pid, 2048, records, error))
        return false;
    for (const cat::StoredPostActivity &record : records) {
        if (record.activity.kind != "comment")
            continue;
        if (peerIsBlocked(record.activity.author))
            continue;
        comments.push_back(&record);
        if (comments.size() >= limit)
            break;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(pid)
        << ",\"count\":" << comments.size() << ",\"comments\":[";
    bool first = true;
    for (const cat::StoredPostActivity *record : comments) {
        if (!first) out << ",";
        first = false;
        out << trimTrailingNewline(record->raw);
    }
    out << "],\"media_info\":";
    appendCommentMediaInfoJson(out, comments);
    out << "}\n";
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
        cat::CollectionPublicExport public_export;
        bool public_exported = false;
        std::string ierr;
        m_catalog->hasCollectionBlockHashes(meta.id, blocks_known, ierr);
        m_catalog->countPresentBlocks(meta.id, blocks_present, ierr);
        m_catalog->isCollectionPinned(meta.id, pinned, ierr);
        m_catalog->getCollectionPublicExport(meta.id, public_export,
                                             public_exported, ierr);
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
            << ",\"public_exported\":"
            << (public_exported ? "true" : "false");
        if (public_exported)
            out << ",\"public_infohash\":" << quote(public_export.infohash);
        out << "}";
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
    cat::CollectionPublicExport public_export;
    bool public_exported = false;
    if (!m_catalog->getCollectionPublicExport(id, public_export,
                                              public_exported, error))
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
                    (pinned ? "true" : "false") +
                    ",\"public_exported\":" +
                    (public_exported ? "true" : "false") +
                    (public_exported
                         ? ",\"public_infohash\":" + quote(public_export.infohash)
                         : std::string()) +
                    "}\n";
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
               message.type == cat::CatalogSyncType::WantCollectionBlocks ||
               message.type == cat::CatalogSyncType::WantUserBans;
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
        std::vector<uint64_t> dropped_blocks;
        std::string derr;
        m_catalog->listPresentBlocks(id, dropped_blocks, derr);
        std::error_code ec;
        const std::string root =
            (std::filesystem::path(m_cfg.data_dir) / "collections" / id)
                .string();
        std::filesystem::remove_all(root, ec);
        m_catalog->clearPresentBlocks(id, perr);
        if (!dropped_blocks.empty())
            announceBlocksDropped(
                id, peeria::catalog::compressBlockRanges(dropped_blocks));
    }
    addActivity("mirror", all ? "Unpinned all mirrored parent collections"
                              : "Unpinned mirrored parent collection");
    return true;
}

std::string Node::searchJson(const std::string &query,
                             const std::string &scope, size_t limit)
{
    const std::string q = trimWhitespace(query);
    if (limit == 0)
        limit = 60;
    if (limit > 200)
        limit = 200;
    std::ostringstream out;
    out << "{\"ok\":true,\"query\":" << quote(q) << ",\"results\":[";
    if (q.empty() || !m_catalog) {
        out << "]}";
        return out.str();
    }
    const std::string sc = lower(scope.empty() ? "all" : scope);
    const bool all = sc == "all";
    std::vector<cat::SearchResult> posts;
    std::vector<cat::SearchResult> comments;
    std::vector<cat::CollectionMeta> collections;
    std::vector<cat::HashtagCount> tags;
    std::string err;
    if (all || sc == "posts") {
        m_catalog->searchEntries(q, all ? 40 : limit, posts, err);
        err.clear();
    }
    if (all || sc == "comments") {
        m_catalog->searchComments(q, all ? 20 : limit, comments, err);
        err.clear();
    }
    if (all || sc == "files") {
        m_catalog->searchCollections(q, all ? 20 : limit, collections, err);
        err.clear();
    }
    if (all || sc == "tags") {
        m_catalog->listHashtags(300, false, tags, err, identityPkHex());
        std::string needle = q;
        if (!needle.empty() && needle[0] == '#')
            needle.erase(needle.begin());
        needle = peeria::hashtags::canonicalize(needle);
        std::vector<cat::HashtagCount> filtered;
        for (const auto &t : tags) {
            if (t.tag.find(needle) != std::string::npos)
                filtered.push_back(t);
        }
        tags = std::move(filtered);
    }
    bool first = true;
    auto beginItem = [&]() {
        if (!first)
            out << ",";
        first = false;
        out << "{";
    };
    for (const auto &hit : posts) {
        if (out.tellp() > 240000)
            break;
        cat::FeedEntry entry;
        if (!m_catalog->getEntryById(hit.id, entry, err))
            continue;
        if (peerIsBlocked(entry.author))
            continue;
        std::string title = hit.snippet;
        if (title.empty())
            title = entry.text.empty() ? "(media post)" : entry.text.substr(0, 120);
        std::string title_clean;
        for (size_t p = 0; p < title.size();) {
            if (title.compare(p, 2, "[[") == 0 ||
                title.compare(p, 2, "]]") == 0) {
                p += 2;
                continue;
            }
            title_clean.push_back(title[p++]);
        }
        beginItem();
        out << "\"kind\":\"post\",\"id\":" << quote(entry.id)
            << ",\"postId\":" << quote(entry.id)
            << ",\"pk\":" << quote(entry.author)
            << ",\"title\":" << quote(title_clean)
            << ",\"subtitle\":" << quote(entry.author.substr(0, 12) + "…")
            << ",\"timestamp\":" << entry.ts << ",\"page\":0}";
    }
    for (const auto &hit : comments) {
        if (peerIsBlocked(hit.author))
            continue;
        cat::FeedEntry post;
        if (!m_catalog->getEntryById(hit.post_id, post, err))
            continue;
        std::string title = hit.snippet;
        while (title.find("[[") != std::string::npos)
            title.erase(title.find("[["), 2);
        while (title.find("]]") != std::string::npos)
            title.erase(title.find("]]"), 2);
        beginItem();
        out << "\"kind\":\"comment\",\"id\":" << quote(hit.id)
            << ",\"postId\":" << quote(hit.post_id)
            << ",\"pk\":" << quote(hit.author)
            << ",\"title\":" << quote(title)
            << ",\"subtitle\":" << quote("comment on " + post.author.substr(0, 12) + "…")
            << ",\"timestamp\":" << hit.ts << ",\"page\":0}";
    }
    if (all || sc == "tags") {
        for (const auto &tag : tags) {
            beginItem();
            out << "\"kind\":\"tag\",\"id\":" << quote(tag.tag)
                << ",\"tag\":" << quote(tag.tag)
                << ",\"title\":" << quote("#" + tag.tag)
                << ",\"subtitle\":" << quote(std::to_string(tag.count) +
                                             (tag.count == 1 ? " post" : " posts"))
                << ",\"page\":6}";
        }
    }
    for (const auto &c : collections) {
        beginItem();
        std::string title = c.title.empty() ? c.id.substr(0, 12) : c.title;
        out << "\"kind\":\"collection\",\"id\":" << quote(c.id)
            << ",\"pk\":" << quote(c.author)
            << ",\"title\":" << quote(title)
            << ",\"subtitle\":" << quote("Shared file · " + c.author.substr(0, 12) + "…")
            << ",\"page\":3}";
    }
    if (all || sc == "people" || sc == "messages") {
        NodeSnapshot snap = snapshot();
        const std::string needle = lower(q);
        if (all || sc == "people") {
            for (const ContactItem &c : snap.contacts) {
                const std::string name = !c.name.empty() ? c.name :
                    (!c.profile_name.empty() ? c.profile_name : c.pk_hex.substr(0, 8));
                if (lower(name).find(needle) == std::string::npos &&
                    lower(c.pk_hex).find(needle) == std::string::npos)
                    continue;
                beginItem();
                out << "\"kind\":\"contact\",\"id\":" << quote(c.pk_hex)
                    << ",\"pk\":" << quote(c.pk_hex)
                    << ",\"title\":" << quote(name)
                    << ",\"subtitle\":" << quote(c.pk_hex)
                    << ",\"page\":2}";
            }
        }
        if (all || sc == "messages") {
            size_t added = 0;
            for (size_t idx = snap.messages.size(); idx > 0 && added < 30; --idx) {
                const MessageItem &m = snap.messages[idx - 1];
                if (peerIsBlocked(m.peer_pk_hex))
                    continue;
                if (lower(m.text).find(needle) == std::string::npos)
                    continue;
                ++added;
                beginItem();
                out << "\"kind\":\"message\",\"id\":" << quote(m.peer_pk_hex + ":" +
                                                             std::to_string(m.timestamp))
                    << ",\"pk\":" << quote(m.peer_pk_hex)
                    << ",\"title\":" << quote(m.text.substr(0, 140))
                    << ",\"subtitle\":" << quote(std::string(m.outgoing ? "You → " : "From ") +
                                                 m.peer_pk_hex.substr(0, 12) + "…")
                    << ",\"page\":1}";
            }
        }
    }
    out << "]}";
    return out.str();
}

std::string Node::channelsJson(size_t limit)
{
    std::ostringstream out;
    out << "{\"ok\":true,\"channels\":[";
    if (!m_catalog) {
        out << "]}";
        return out.str();
    }
    if (limit == 0 || limit > 300)
        limit = 100;
    std::vector<cat::HashtagCount> tags;
    std::string err;
    m_catalog->listHashtags(limit, true, tags, err, identityPkHex());
    bool first = true;
    for (const auto &tag : tags) {
        if (!first) out << ",";
        first = false;
        out << "{\"tag\":" << quote(tag.tag)
            << ",\"count\":" << tag.count << "}";
    }
    out << "]}";
    return out.str();
}

std::string Node::channelPostsJson(const std::string &tag, size_t limit,
                                   uint64_t before_ts,
                                   const std::string &before_id,
                                   bool &ok, std::string &error)
{
    ok = false;
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return std::string();
    }
    const std::string canon =
        peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return std::string();
    }
    if (limit == 0 || limit > 100)
        limit = 40;
    cat::FeedCursor before;
    if (!before_id.empty()) {
        before.valid = true;
        before.ts = before_ts;
        before.id = before_id;
    }
    std::vector<cat::FeedEntry> entries;
    cat::FeedCursor next;
    bool more = false;
    if (!m_catalog->entriesByHashtag(canon, true, limit, before, entries,
                                     next, more, error, identityPkHex()))
        return std::string();
    std::ostringstream out;
    out << "{\"ok\":true,\"tag\":" << quote(canon) << ",\"entries\":[";
    bool first = true;
    for (const cat::FeedEntry &e : entries) {
        if (peerIsBlocked(e.author))
            continue;
        if (!first) out << ",";
        first = false;
        out << trimTrailingNewline(cat::buildFeedEntryJson(e));
    }
    out << "],\"more\":" << (more ? "true" : "false") << ",\"next\":";
    if (next.valid)
        out << "{\"ts\":" << next.ts << ",\"id\":" << quote(next.id) << "}";
    else
        out << "null";
    out << "}";
    ok = true;
    return out.str();
}
