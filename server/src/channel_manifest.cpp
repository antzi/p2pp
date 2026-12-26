#include "node.h"

#include "catalog_sync.h"
#include "channel_manifest.h"
#include "hashtags.h"
#include "json.h"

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

std::string manifestJson(const peeria::channel::ChannelManifest &m,
                         const std::string &raw)
{
    std::ostringstream out;
    out << "{\"tag\":" << quote(m.tag)
        << ",\"owner\":" << quote(m.owner)
        << ",\"title\":" << quote(m.title)
        << ",\"description\":" << quote(m.description)
        << ",\"rules\":" << quote(m.rules)
        << ",\"moderators\":[";
    for (size_t i = 0; i < m.moderators.size(); ++i) {
        if (i) out << ",";
        out << quote(m.moderators[i]);
    }
    out << "],\"seq\":" << m.seq
        << ",\"issued_at\":" << m.issued_at
        << ",\"raw\":" << quote(raw) << "}";
    return out.str();
}

} // namespace

bool Node::publishChannelManifest(const std::string &tag_in,
                                  const std::string &title,
                                  const std::string &description,
                                  const std::string &rules,
                                  const std::vector<std::string> &moderators,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string tag = peeria::hashtags::canonicalize(tag_in);
    if (!peeria::hashtags::isValidCanonical(tag)) {
        error = "invalid hashtag";
        return false;
    }
    const std::string self = lowerCopy(identityPkHex());
    if (!cat::isHex(self, 64)) {
        error = "identity is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::channel::ChannelManifest manifest;
    manifest.owner = self;
    manifest.tag = tag;
    manifest.title = title;
    manifest.description = description;
    manifest.rules = rules;
    manifest.moderators = moderators;
    peeria::channel::ChannelManifest existing;
    bool exists = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getChannelManifest(tag, self, existing, exists,
                                           error))
            return false;
    }
    manifest.seq = std::max<uint64_t>(microsNow(),
                                      exists ? existing.seq + 1 : 1);
    manifest.issued_at = now;
    std::string raw;
    if (!signModerationEnvelope(
            peeria::channel::kManifestEnvelopeKind,
            peeria::channel::manifestPayloadJson(manifest), raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyChannelManifestEnvelope(raw, now, changed,
                                                     nullptr, error))
            return false;
    }
    broadcastChannelManifest(tag, raw);
    addActivity("channel", "Published channel manifest #" + tag);
    std::ostringstream out;
    out << "{\"ok\":true,\"changed\":" << (changed ? "true" : "false")
        << ",\"manifest\":" << manifestJson(manifest, raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::channelManifestsJson(const std::string &tag_in,
                                std::string &response_json,
                                std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string tag = peeria::hashtags::canonicalize(tag_in);
    if (!peeria::hashtags::isValidCanonical(tag)) {
        error = "invalid hashtag";
        return false;
    }
    std::vector<cat::StoredChannelManifest> manifests;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listChannelManifests(tag, "", 64, manifests, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"tag\":" << quote(tag) << ",\"manifests\":[";
    for (size_t i = 0; i < manifests.size(); ++i) {
        if (i) out << ",";
        out << manifestJson(manifests[i].manifest, manifests[i].raw);
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

void Node::broadcastChannelManifest(const std::string &tag,
                                    const std::string &raw_record)
{
    if (!m_catalog || !m_catalog_sync || raw_record.empty())
        return;
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    const std::string self = lowerCopy(identityPkHex());
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::ChannelManifests;
    msg.channel_tag = canon;
    msg.manifest_owner = self;
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    if (cat::isHex(self, 64)) {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        std::string lerr;
        m_catalog->listFollowers(self, peers, lerr);
        m_catalog->listFollowing(self, peers, lerr);
    }
    callSync([&, peers, wire](p2pp_daemon_t *d) mutable {
        p2pp_contact_t contacts[128];
        int contact_count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &contact_count) == 0) {
            for (int i = 0; i < contact_count; ++i)
                peers.push_back(cat::toHex(contacts[i].pk, 32));
        }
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

bool Node::createChannelAction(const std::string &tag_in,
                               const std::string &owner_in,
                               const std::string &action_in,
                               const std::string &post_id_in,
                               const std::string &target_author_in,
                               std::string &response_json,
                               std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string self = lowerCopy(identityPkHex());
    const std::string tag = peeria::hashtags::canonicalize(tag_in);
    const std::string action_name = lowerCopy(action_in);
    const std::string owner =
        owner_in.empty() ? self : lowerCopy(owner_in);
    const std::string post_id = lowerCopy(post_id_in);
    const std::string target_author = lowerCopy(target_author_in);
    if (!cat::isHex(self, 64) || !cat::isHex(owner, 64)) {
        error = "identity/owner must be 64 hex";
        return false;
    }
    if (!peeria::hashtags::isValidCanonical(tag)) {
        error = "invalid hashtag";
        return false;
    }
    if (!peeria::channel::validActionName(action_name)) {
        error = "unsupported channel action";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string manifest_raw;
    bool manifest_exists = false;
    peeria::channel::ChannelManifest manifest;
    cat::FeedEntry target_post;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getChannelManifest(tag, owner, manifest,
                                           manifest_exists, error))
            return false;
        if (manifest_exists &&
            !m_catalog->getChannelManifestRaw(tag, owner, manifest_raw,
                                              manifest_exists, error))
            return false;
        if (!manifest_exists) {
            error = "channel manifest not found for owner";
            return false;
        }
        if (self != owner &&
            !peeria::channel::manifestModeratorAuthorized(manifest, self)) {
            error = "caller is not the channel owner or a listed moderator";
            return false;
        }
        if ((action_name == "hide_post" || action_name == "unhide_post") &&
            !m_catalog->getEntryById(post_id, target_post, error)) {
            if (error.empty())
                error = "post not found";
            return false;
        }
    }
    peeria::channel::ChannelAction action;
    action.action = action_name;
    action.channel_tag = tag;
    action.owner = owner;
    action.actor = self;
    action.post_id = post_id;
    action.target_author = target_author;
    action.manifest =
        (self != owner || manifest_exists) ? manifest_raw : std::string();
    action.issued_at = now;
    action.seq = microsNow();
    std::string raw;
    if (!signModerationEnvelope(
            peeria::channel::kActionEnvelopeKind,
            peeria::channel::actionPayloadJson(action), raw, error))
        return false;
    bool changed = false;
    peeria::channel::ChannelAction parsed;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyChannelActionEnvelope(raw, now, changed, &parsed,
                                                   error))
            return false;
    }
    broadcastChannelAction(raw);
    addActivity("channel", "Channel action " + action_name + " #" + tag);
    std::ostringstream out;
    out << "{\"ok\":true,\"changed\":" << (changed ? "true" : "false")
        << ",\"action\":{\"action\":" << quote(parsed.action)
        << ",\"channel_tag\":" << quote(parsed.channel_tag)
        << ",\"owner\":" << quote(parsed.owner)
        << ",\"actor\":" << quote(parsed.actor)
        << ",\"post_id\":" << quote(parsed.post_id)
        << ",\"target_author\":" << quote(parsed.target_author)
        << ",\"issued_at\":" << parsed.issued_at
        << ",\"seq\":" << parsed.seq << "},\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::channelActionsJson(const std::string &tag_in,
                              const std::string &owner_in, size_t limit,
                              std::string &response_json,
                              std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string tag = peeria::hashtags::canonicalize(tag_in);
    if (!peeria::hashtags::isValidCanonical(tag)) {
        error = "invalid hashtag";
        return false;
    }
    const std::string owner =
        owner_in.empty() ? std::string() : lowerCopy(owner_in);
    if (!owner.empty() && !cat::isHex(owner, 64)) {
        error = "owner must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 200;
    std::vector<cat::StoredChannelAction> records;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listChannelActions(tag, owner, limit, records, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"tag\":" << quote(tag)
        << ",\"owner\":" << quote(owner) << ",\"actions\":[";
    for (size_t i = 0; i < records.size(); ++i) {
        if (i) out << ",";
        const auto &a = records[i].action;
        out << "{\"action\":" << quote(a.action)
            << ",\"channel_tag\":" << quote(a.channel_tag)
            << ",\"owner\":" << quote(a.owner)
            << ",\"actor\":" << quote(a.actor)
            << ",\"post_id\":" << quote(a.post_id)
            << ",\"target_author\":" << quote(a.target_author)
            << ",\"issued_at\":" << a.issued_at
            << ",\"seq\":" << a.seq
            << ",\"raw\":" << quote(records[i].raw) << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

void Node::broadcastChannelAction(const std::string &raw_record)
{
    if (!m_catalog || !m_catalog_sync || raw_record.empty())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::channel::ChannelAction action;
    std::string error;
    if (!peeria::channel::verifyActionEnvelope(raw_record, now, 300, action,
                                               nullptr, error))
        return;
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::ChannelActions;
    msg.channel_tag = action.channel_tag;
    msg.manifest_owner = action.owner;
    msg.items.push_back(raw_record);
    std::string wire;
    if (!cat::encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    const std::string self = lowerCopy(identityPkHex());
    if (cat::isHex(self, 64)) {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        std::string lerr;
        m_catalog->listFollowers(self, peers, lerr);
        m_catalog->listFollowing(self, peers, lerr);
    }
    peers.push_back(action.owner);
    peers.push_back(self);
    callSync([&, peers, wire](p2pp_daemon_t *d) mutable {
        p2pp_contact_t contacts[128];
        int contact_count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &contact_count) == 0) {
            for (int i = 0; i < contact_count; ++i)
                peers.push_back(cat::toHex(contacts[i].pk, 32));
        }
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
