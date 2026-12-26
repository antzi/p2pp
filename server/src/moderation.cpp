#include "node.h"

#include "catalog_sync.h"
#include "json.h"
#include "moderation.h"

#include <algorithm>
#include <ctime>
#include <chrono>
#include <memory>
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

} // namespace

bool Node::signModerationEnvelope(const std::string &kind,
                                  const std::string &payload,
                                  std::string &raw_envelope,
                                  std::string &error)
{
    error.clear();
    raw_envelope.clear();
    if (!cat::isHex(m_identity_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const std::string self = m_identity_pk_hex;
    const std::string cert = m_device_cert_token;
    auto out = std::make_shared<std::string>();
    const bool synced = callSync([&, self, cert, kind, payload, out](
                                     p2pp_daemon_t *d) {
        *out = buildSignedEnvelopeJson(d, kind, self, cert, payload);
    }, 10000);
    if (!synced || out->empty()) {
        error = "failed to sign moderation record";
        return false;
    }
    raw_envelope = *out;
    return true;
}

bool Node::recordSignedUserBan(const std::string &target_in, bool banned,
                               p2pp_daemon_t *direct_daemon)
{
    if (!m_catalog)
        return false;
    const std::string self = identityPkHex();
    const std::string target = lowerCopy(target_in);
    if (!cat::isHex(self, 64) || !cat::isHex(target, 64) || self == target)
        return false;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::moderation::UserBanRecord record;
    record.owner = self;
    record.target = target;
    record.action = banned ? "ban" : "unban";
    record.scope = "all";
    record.issued_at = now;
    record.seq = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
    record.id = peeria::moderation::computeUserBanId(record);
    const std::string payload =
        peeria::moderation::userBanPayloadJson(record);
    std::string raw;
    if (direct_daemon) {
        raw = buildSignedEnvelopeJson(direct_daemon,
                                      peeria::moderation::kUserBanEnvelopeKind,
                                      self, m_device_cert_token, payload);
    } else {
        std::string err;
        if (!signModerationEnvelope(peeria::moderation::kUserBanEnvelopeKind,
                                    payload, raw, err))
            return false;
    }
    if (raw.empty())
        return false;
    bool changed = false;
    std::string err;
    bool ok = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        ok = m_catalog->applyModerationRecordEnvelope(raw, now, changed, err);
    }
    if (ok && !direct_daemon)
        broadcastUserBanRecord(raw);
    return ok;
}

void Node::broadcastUserBanRecord(const std::string &raw_record)
{
    if (!m_catalog || !m_catalog_sync || raw_record.empty())
        return;
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::UserBans;
    msg.ban_owner = lowerCopy(identityPkHex());
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        std::string lerr;
        m_catalog->listFollowers(msg.ban_owner, peers, lerr);
        m_catalog->listFollowing(msg.ban_owner, peers, lerr);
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

bool Node::createModerationGrant(const std::string &moderator_in,
                                 const std::string &scope_in,
                                 const std::string &post_id_in,
                                 uint64_t expires_at,
                                 std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string self = identityPkHex();
    const std::string moderator = lowerCopy(moderator_in);
    std::string scope = lowerCopy(scope_in.empty()
                                      ? (post_id_in.empty() ? "all" : "post")
                                      : scope_in);
    const std::string post_id = lowerCopy(post_id_in);
    if (!cat::isHex(moderator, 64) || moderator == self) {
        error = "moderator must be another 64-hex identity";
        return false;
    }
    if (scope != "all" && scope != "post") {
        error = "scope must be all or post";
        return false;
    }
    if (scope == "post" && !cat::isHex(post_id, 64)) {
        error = "post-scoped grant requires a 64-hex post_id";
        return false;
    }
    if (scope == "all" && !post_id.empty()) {
        error = "all-scoped grant cannot carry a post_id";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (expires_at != 0 && expires_at <= now) {
        error = "expires_at must be in the future";
        return false;
    }
    peeria::moderation::ModerationGrant grant;
    grant.delegator = self;
    grant.moderator = moderator;
    grant.scope = scope;
    grant.post_id = post_id;
    grant.issued_at = now;
    grant.expires_at = expires_at;
    grant.seq = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    grant.id = peeria::moderation::computeModerationGrantId(grant);
    std::string raw;
    if (!signModerationEnvelope(
            peeria::moderation::kGrantEnvelopeKind,
            peeria::moderation::moderationGrantPayloadJson(grant), raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyModerationRecordEnvelope(raw, now, changed, error))
            return false;
    }
    addActivity("moderation", "Moderation grant " + grant.id.substr(0, 12) +
                                  " delegated");
    if (grant.scope == "post" && cat::isHex(grant.post_id, 64))
        broadcastModerationRecord(grant.post_id, raw);
    std::ostringstream out;
    out << "{\"ok\":true,\"grant_id\":" << quote(grant.id)
        << ",\"delegator\":" << quote(grant.delegator)
        << ",\"moderator\":" << quote(grant.moderator)
        << ",\"scope\":" << quote(grant.scope)
        << ",\"post_id\":" << quote(grant.post_id)
        << ",\"issued_at\":" << grant.issued_at
        << ",\"expires_at\":" << grant.expires_at
        << ",\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::revokeModerationGrant(const std::string &grant_id_in,
                                 uint64_t seq,
                                 std::string &response_json,
                                 std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string grant_id = lowerCopy(grant_id_in);
    if (!cat::isHex(grant_id, 64)) {
        error = "grant_id must be 64 hex";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::moderation::ModerationRevoke revoke;
    revoke.grant_id = grant_id;
    revoke.delegator = identityPkHex();
    revoke.issued_at = now;
    revoke.seq = seq == 0 ? static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count()) : seq;
    std::string raw;
    if (!signModerationEnvelope(
            peeria::moderation::kRevokeEnvelopeKind,
            peeria::moderation::moderationRevokePayloadJson(revoke), raw,
            error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyModerationRecordEnvelope(raw, now, changed, error))
            return false;
    }
    std::string grant_post_id;
    if (m_catalog) {
        peeria::moderation::ModerationGrant existing;
        std::string gerr;
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (m_catalog->getModerationGrant(grant_id, existing, gerr))
            grant_post_id = existing.post_id;
    }
    addActivity("moderation",
                "Moderation grant " + grant_id.substr(0, 12) + " revoked");
    if (cat::isHex(grant_post_id, 64))
        broadcastModerationRecord(grant_post_id, raw);
    std::ostringstream out;
    out << "{\"ok\":true,\"grant_id\":" << quote(grant_id)
        << ",\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::createModerationAction(const std::string &action_in,
                                  const std::string &author_in,
                                  const std::string &post_id_in,
                                  const std::string &activity_id_in,
                                  const std::string &target_author_in,
                                  const std::string &delegation_raw,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string self = identityPkHex();
    const std::string action = lowerCopy(action_in);
    const std::string author = author_in.empty() ? self : lowerCopy(author_in);
    const std::string post_id = lowerCopy(post_id_in);
    const std::string activity_id = lowerCopy(activity_id_in);
    const std::string target_author = lowerCopy(target_author_in);
    if (!peeria::moderation::validModerationActionName(action)) {
        error = "unsupported moderation action";
        return false;
    }
    if (!cat::isHex(author, 64)) {
        error = "author must be 64 hex";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string delegation;
    if (author != self) {
        if (delegation_raw.empty()) {
            error = "delegated moderation requires a grant proof";
            return false;
        }
        peeria::moderation::ModerationGrant grant;
        if (!peeria::moderation::verifyModerationGrantEnvelope(
                delegation_raw, now, 300, grant, error))
            return false;
        if (grant.delegator != author || grant.moderator != self) {
            error = "grant does not authorize this moderator";
            return false;
        }
        if (grant.scope == "post" && grant.post_id != post_id) {
            error = "grant is scoped to a different post";
            return false;
        }
        delegation = delegation_raw;
    }
    peeria::moderation::ModerationAction record;
    record.action = action;
    record.author = author;
    record.actor = self;
    record.post_id = post_id;
    record.activity_id = activity_id;
    record.target_author = target_author;
    record.issued_at = now;
    record.seq = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    record.delegation = delegation;
    record.id =
        peeria::moderation::computeModerationActionId(record);
    const std::string payload =
        peeria::moderation::moderationActionPayloadJson(record);
    std::string raw;
    if (!signModerationEnvelope(peeria::moderation::kActionEnvelopeKind,
                                payload, raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyModerationRecordEnvelope(raw, now, changed, error))
            return false;
    }
    addActivity("moderation", action + " " + record.id.substr(0, 12));
    if (cat::isHex(post_id, 64))
        broadcastModerationRecord(post_id, raw);
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(record.id)
        << ",\"action\":" << quote(record.action)
        << ",\"author\":" << quote(record.author)
        << ",\"actor\":" << quote(record.actor)
        << ",\"post_id\":" << quote(record.post_id)
        << ",\"activity_id\":" << quote(record.activity_id)
        << ",\"target_author\":" << quote(record.target_author)
        << ",\"raw\":" << quote(raw) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::moderationRecordsJson(const std::string &post_id_in,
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
    std::vector<std::string> records;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listModerationRecordsForPost(post_id, 256, records,
                                                     error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << quote(post_id) << ",\"records\":[";
    for (size_t i = 0; i < records.size(); ++i) {
        if (i) out << ",";
        out << records[i];
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::moderationBanRecordsJson(const std::string &owner_in,
                                    std::string &response_json,
                                    std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string owner =
        owner_in.empty() ? identityPkHex() : lowerCopy(owner_in);
    if (!cat::isHex(owner, 64)) {
        error = "owner must be 64 hex";
        return false;
    }
    std::vector<std::string> records;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listUserBanRecords(owner, 256, records, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"owner\":" << quote(owner)
        << ",\"records\":[";
    for (size_t i = 0; i < records.size(); ++i) {
        if (i) out << ",";
        out << records[i];
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::moderationAuditJson(size_t limit, const std::string &action,
                               const std::string &actor,
                               const std::string &post_id,
                               const std::string &channel,
                               std::string &response_json,
                               std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 100;
    std::vector<cat::ModerationAuditEntry> entries;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listModerationAudit(limit, action, actor, post_id,
                                            channel, entries, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"entries\":[";
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i) out << ",";
        const cat::ModerationAuditEntry &e = entries[i];
        out << "{\"kind\":" << quote(e.kind)
            << ",\"action\":" << quote(e.action)
            << ",\"actor\":" << quote(e.actor)
            << ",\"post_id\":" << quote(e.post_id)
            << ",\"activity_id\":" << quote(e.activity_id)
            << ",\"target_author\":" << quote(e.target_author)
            << ",\"channel_tag\":" << quote(e.channel_tag)
            << ",\"issued_at\":" << e.issued_at
            << ",\"seq\":" << e.seq
            << ",\"raw\":" << quote(e.raw) << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

void Node::broadcastModerationRecord(const std::string &post_id,
                                     const std::string &raw_record)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(post_id, 64) ||
        raw_record.empty())
        return;
    cat::CatalogSyncMessage msg;
    msg.type = cat::CatalogSyncType::Moderation;
    msg.post_id = post_id;
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    m_catalog->listPostActivityPeers(post_id, peers, error);
    cat::FeedEntry target;
    if (m_catalog->getEntryById(post_id, target, error) &&
        cat::isHex(target.author, 64))
        peers.push_back(lowerCopy(target.author));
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

void Node::requestPostModeration(const std::string &post_id,
                                 const std::string &peer_pk,
                                 p2pp_daemon_t *direct_daemon)
{
    if (!m_catalog || !m_catalog_sync || !cat::isHex(post_id, 64))
        return;
    cat::CatalogSyncMessage req;
    req.type = cat::CatalogSyncType::WantModeration;
    req.post_id = post_id;
    std::string wire, error;
    if (!cat::encodeCatalogSyncMessage(req, wire, error))
        return;
    if (cat::isHex(peer_pk, 64)) {
        uint8_t pk[32];
        if (!cat::fromHex(lowerCopy(peer_pk), pk, 32))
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
    m_catalog->listPostActivityPeers(post_id, peers, error);
    cat::FeedEntry target;
    if (m_catalog->getEntryById(post_id, target, error) &&
        cat::isHex(target.author, 64))
        peers.push_back(lowerCopy(target.author));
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
