#include "node.h"

#include "catalog_sync.h"
#include "json.h"
#include "hashtags.h"
#include "post_update.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <set>
#include <sstream>

namespace cat = peeria::catalog;

namespace {

std::string lowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string quote(const std::string &s) { return peeria::json::quote(s); }

uint64_t microsNow()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

} // namespace

bool Node::catalogPostOverlayJson(const std::string &post_id_in,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string post_id = lowerCopy(post_id_in);
    if (!cat::isHex(post_id, 64)) {
        error = "post_id must be 64 hex";
        return false;
    }
    cat::FeedEntry entry;
    cat::PostMetadata meta;
    peeria::post::PostOverlayRecord overlay;
    bool retracted = false;
    bool exists = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getEntryById(post_id, entry, error))
            return false;
        if (!m_catalog->effectivePostMetadata(post_id, meta, retracted, error))
            return false;
        if (!m_catalog->getPostOverlay(post_id, overlay, exists, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(post_id)
        << ",\"author\":" << quote(entry.author)
        << ",\"retracted\":" << (retracted ? "true" : "false")
        << ",\"has_overlay\":" << (exists ? "true" : "false")
        << ",\"effective\":{\"hashtags\":[";
    for (size_t i = 0; i < meta.hashtags.size(); ++i) {
        if (i) out << ",";
        out << quote(meta.hashtags[i]);
    }
    out << "],\"discoverable\":"
        << ((meta.has_discoverable && meta.discoverable) ? "true" : "false")
        << ",\"comment_policy\":" << quote(peeria::peer::audiencePolicyName(
               meta.has_comment_policy ? meta.comment_policy
                                       : peeria::peer::defaultCommentPolicy()))
        << "}";
    if (exists) {
        out << ",\"overlay\":{\"action\":" << quote(overlay.action)
            << ",\"seq\":" << overlay.seq
            << ",\"issued_at\":" << overlay.issued_at
            << ",\"reason\":" << quote(overlay.reason)
            << ",\"hashtags\":[";
        for (size_t i = 0; i < overlay.hashtags.size(); ++i) {
            if (i) out << ",";
            out << quote(overlay.hashtags[i]);
        }
        out << "],\"discoverable\":"
            << (overlay.discoverable ? "true" : "false");
        if (overlay.has_comment_policy)
            out << ",\"comment_policy\":"
                << quote(peeria::peer::audiencePolicyName(
                       overlay.comment_policy));
        out << "}";
    } else {
        out << ",\"overlay\":null";
    }
    out << "}\n";
    response_json = out.str();
    return true;
}

bool Node::updateCatalogPost(const std::string &post_id_in,
                             bool has_discoverable, bool discoverable,
                             bool has_hashtags,
                             const std::vector<std::string> &hashtags_in,
                             const std::string &comment_policy_in,
                             std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string post_id = lowerCopy(post_id_in);
    const std::string self = lowerCopy(identityPkHex());
    if (!cat::isHex(post_id, 64) || !cat::isHex(self, 64)) {
        error = "post_id must be 64 hex";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    cat::FeedEntry entry;
    cat::PostMetadata effective;
    peeria::post::PostOverlayRecord existing;
    bool retracted = false;
    bool has_existing = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getEntryById(post_id, entry, error))
            return false;
        if (entry.author != self) {
            error = "only the post author can update post metadata";
            return false;
        }
        if (!m_catalog->effectivePostMetadata(post_id, effective, retracted,
                                              error))
            return false;
        if (retracted) {
            error = "post has been retracted";
            return false;
        }
        if (!m_catalog->getPostOverlay(post_id, existing, has_existing, error))
            return false;
    }
    std::vector<std::string> tags;
    if (has_hashtags) {
        for (const std::string &raw : hashtags_in) {
            const std::string canon = peeria::hashtags::canonicalize(raw);
            if (!peeria::hashtags::isValidCanonical(canon)) {
                error = "invalid hashtag";
                return false;
            }
            if (std::find(tags.begin(), tags.end(), canon) == tags.end()) {
                if (tags.size() >= 32)
                    break;
                tags.push_back(canon);
            }
        }
    } else if (!effective.hashtags.empty()) {
        tags = effective.hashtags;
    } else {
        tags = peeria::hashtags::extractCanonical(entry.text, 32);
    }
    const bool new_discoverable = has_discoverable
        ? discoverable
        : (effective.has_discoverable && effective.discoverable);
    if (new_discoverable && tags.empty()) {
        error = "discoverable post update requires at least one hashtag";
        return false;
    }
    peeria::post::PostOverlayRecord record;
    record.action = "update";
    record.post_id = post_id;
    record.author = self;
    record.seq = std::max<uint64_t>(microsNow(),
                                    has_existing ? existing.seq + 1 : 1);
    record.issued_at = now;
    record.hashtags = std::move(tags);
    record.discoverable = new_discoverable;
    if (!comment_policy_in.empty()) {
        peeria::peer::AudiencePolicy policy;
        if (!peeria::peer::parseAudiencePolicyName(comment_policy_in, policy,
                                                   error))
            return false;
        record.has_comment_policy = true;
        record.comment_policy = policy;
    } else if (effective.has_comment_policy) {
        record.has_comment_policy = true;
        record.comment_policy = effective.comment_policy;
    }
    std::string raw;
    if (!signModerationEnvelope(
            peeria::post::kUpdateEnvelopeKind,
            peeria::post::postOverlayPayloadJson(record), raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyPostOverlayEnvelope(raw, now, changed, nullptr,
                                                 error))
            return false;
    }
    broadcastPostOverlayRecord(post_id, raw);
    addActivity("catalog", "Updated post metadata " + post_id.substr(0, 12));
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(post_id)
        << ",\"action\":\"update\",\"seq\":" << record.seq
        << ",\"issued_at\":" << record.issued_at
        << ",\"hashtags\":[";
    for (size_t i = 0; i < record.hashtags.size(); ++i) {
        if (i) out << ",";
        out << quote(record.hashtags[i]);
    }
    out << "],\"discoverable\":"
        << (record.discoverable ? "true" : "false")
        << ",\"comment_policy\":"
        << quote(peeria::peer::audiencePolicyName(
               record.has_comment_policy ? record.comment_policy
                                         : peeria::peer::defaultCommentPolicy()))
        << ",\"changed\":" << (changed ? "true" : "false")
        << ",\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::retractCatalogPost(const std::string &post_id_in,
                              const std::string &reason,
                              std::string &response_json,
                              std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string post_id = lowerCopy(post_id_in);
    const std::string self = lowerCopy(identityPkHex());
    if (!cat::isHex(post_id, 64) || !cat::isHex(self, 64)) {
        error = "post_id must be 64 hex";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    cat::FeedEntry entry;
    peeria::post::PostOverlayRecord existing;
    bool has_existing = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getEntryById(post_id, entry, error))
            return false;
        if (entry.author != self) {
            error = "only the post author can retract a post";
            return false;
        }
        if (!m_catalog->getPostOverlay(post_id, existing, has_existing, error))
            return false;
    }
    peeria::post::PostOverlayRecord record;
    record.action = "retract";
    record.post_id = post_id;
    record.author = self;
    record.seq = std::max<uint64_t>(microsNow(),
                                    has_existing ? existing.seq + 1 : 1);
    record.issued_at = now;
    record.reason = reason;
    std::string raw;
    if (!signModerationEnvelope(
            peeria::post::kRetractEnvelopeKind,
            peeria::post::postOverlayPayloadJson(record), raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyPostOverlayEnvelope(raw, now, changed, nullptr,
                                                 error))
            return false;
    }
    broadcastPostOverlayRecord(post_id, raw);
    addActivity("catalog", "Retracted post " + post_id.substr(0, 12));
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(post_id)
        << ",\"action\":\"retract\",\"seq\":" << record.seq
        << ",\"issued_at\":" << record.issued_at
        << ",\"reason\":" << quote(record.reason)
        << ",\"changed\":" << (changed ? "true" : "false")
        << ",\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

void Node::broadcastPostOverlayRecord(const std::string &post_id,
                                      const std::string &raw_record)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(post_id, 64) ||
        raw_record.empty())
        return;
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::PostOverlay;
    msg.post_id = post_id;
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        m_catalog->listPostActivityPeers(post_id, peers, error);
        cat::FeedEntry target;
        if (m_catalog->getEntryById(post_id, target, error) &&
            cat::isHex(target.author, 64))
            peers.push_back(lowerCopy(target.author));
    }
    if (cat::isHex(m_identity_pk_hex, 64))
        peers.push_back(lowerCopy(m_identity_pk_hex));
    callSync([&, peers, wire](p2pp_daemon_t *d) {
        std::set<std::string> sent;
        for (const std::string &raw_peer : peers) {
            const std::string peer = lowerCopy(raw_peer);
            if (!cat::isHex(peer, 64) || !sent.insert(peer).second)
                continue;
            uint8_t pk[32];
            if (!cat::fromHex(peer, pk, 32))
                continue;
            p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
        }
    }, 10000);
}

void Node::requestPostOverlay(const std::string &post_id,
                              const std::string &peer_pk,
                              p2pp_daemon_t *direct_daemon)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(post_id, 64))
        return;
    cat::CatalogSyncMessage req;
    req.type = cat::CatalogSyncType::WantPostOverlay;
    req.post_id = lowerCopy(post_id);
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(req, wire, error))
        return;
    if (cat::isHex(peer_pk, 64)) {
        uint8_t pk[32];
        const std::string peer = lowerCopy(peer_pk);
        if (!cat::fromHex(peer, pk, 32))
            return;
        if (direct_daemon) {
            p2pp_send_catalog_message(direct_daemon, pk, wire.data(), wire.size());
        } else {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
            }, 10000);
        }
        return;
    }
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        m_catalog->listPostActivityPeers(post_id, peers, error);
        cat::FeedEntry target;
        if (m_catalog->getEntryById(post_id, target, error) &&
            cat::isHex(target.author, 64))
            peers.push_back(lowerCopy(target.author));
    }
    if (direct_daemon) {
        std::set<std::string> sent;
        for (const std::string &raw_peer : peers) {
            const std::string peer = lowerCopy(raw_peer);
            if (!cat::isHex(peer, 64) || !sent.insert(peer).second)
                continue;
            uint8_t pk[32];
            if (!cat::fromHex(peer, pk, 32))
                continue;
            p2pp_send_catalog_message(direct_daemon, pk, wire.data(), wire.size());
        }
    } else {
        callSync([&, peers, wire](p2pp_daemon_t *d) {
            std::set<std::string> sent;
            for (const std::string &raw_peer : peers) {
                const std::string peer = lowerCopy(raw_peer);
                if (!cat::isHex(peer, 64) || !sent.insert(peer).second)
                    continue;
                uint8_t pk[32];
                if (!cat::fromHex(peer, pk, 32))
                    continue;
                p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
            }
        }, 10000);
    }
}
