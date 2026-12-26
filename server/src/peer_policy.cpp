#include "node.h"

#include "catalog_protocol.h"
#include "json.h"
#include "hashtags.h"
#include "media.h"
#include "peer_policy.h"
#include "channel_block.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <sstream>
#include <sys/stat.h>

namespace {

std::string lowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool validPkHex(const std::string &s)
{
    return peeria::catalog::isHex(s, 64);
}

std::string quote(const std::string &s)
{
    return peeria::json::quote(s);
}

std::string joinHexArray(const std::set<std::string> &items)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const std::string &pk : items) {
        if (!first) out << ",";
        first = false;
        out << quote(pk);
    }
    out << "]";
    return out.str();
}

} // namespace

void Node::loadPeerPolicy()
{
    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
    m_message_policy = peeria::peer::defaultMessagePolicy();
    m_comment_policy = peeria::peer::defaultCommentPolicy();
    m_allow_conversation.clear();
    m_blocked_peers.clear();
    m_declined_requests.clear();
    m_peer_policy_updated_at = 0;

    std::ifstream f(m_cfg.data_dir + "/peer_policy.json");
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return;
    if (const peeria::json::Value *vp = root.get("message_policy")) {
        peeria::peer::AudiencePolicy p;
        std::string err;
        if (peeria::peer::parseAudiencePolicyValue(*vp, p, err))
            m_message_policy = p;
    }
    if (const peeria::json::Value *cp = root.get("comment_policy")) {
        peeria::peer::AudiencePolicy p;
        std::string err;
        if (peeria::peer::parseAudiencePolicyValue(*cp, p, err))
            m_comment_policy = p;
    }
    auto loadSet = [&](const char *key, std::set<std::string> &set) {
        if (const peeria::json::Value *arr = root.get(key)) {
            if (arr->isArray()) {
                for (const peeria::json::Value &v : arr->array) {
                    if (!v.isString())
                        continue;
                    const std::string pk = lowerCopy(v.string);
                    if (validPkHex(pk))
                        set.insert(pk);
                }
            }
        }
    };
    loadSet("allow_conversation", m_allow_conversation);
    loadSet("blocked", m_blocked_peers);
    if (const peeria::json::Value *arr = root.get("declined_requests")) {
        if (arr->isArray()) {
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            for (const peeria::json::Value &v : arr->array) {
                if (v.isString() && validPkHex(lowerCopy(v.string)))
                    m_declined_requests[lowerCopy(v.string)] = now;
            }
        } else if (arr->isObject()) {
            for (const auto &kv : arr->object) {
                const std::string pk = lowerCopy(kv.first);
                if (!validPkHex(pk) || !kv.second.isNumber())
                    continue;
                m_declined_requests[pk] = static_cast<uint64_t>(
                    std::max<long long>(0, static_cast<long long>(kv.second.number)));
            }
        }
    }
    const long long updated = root.getInt("updated_at", 0);
    if (updated > 0)
        m_peer_policy_updated_at = static_cast<uint64_t>(updated);
}

std::string Node::peerPolicyStateJson() const
{
    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
    std::ostringstream out;
    out << "{\"message_policy\":" << quote(peeria::peer::audiencePolicyName(m_message_policy))
        << ",\"comment_policy\":" << quote(peeria::peer::audiencePolicyName(m_comment_policy))
        << ",\"allow_conversation\":" << joinHexArray(m_allow_conversation)
        << ",\"blocked\":" << joinHexArray(m_blocked_peers)
        << ",\"declined_requests\":{";
    bool first = true;
    for (const auto &kv : m_declined_requests) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "},\"updated_at\":" << m_peer_policy_updated_at << "}";
    return out.str();
}

std::string Node::peerPolicyJson() const
{
    return "{\"ok\":true," + peerPolicyStateJson().substr(1);
}

void Node::savePeerPolicyLocked() const
{
    const std::string path = m_cfg.data_dir + "/peer_policy.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    std::ostringstream out;
    out << "{\"message_policy\":"
        << quote(peeria::peer::audiencePolicyName(m_message_policy))
        << ",\"comment_policy\":"
        << quote(peeria::peer::audiencePolicyName(m_comment_policy))
        << ",\"allow_conversation\":" << joinHexArray(m_allow_conversation)
        << ",\"blocked\":" << joinHexArray(m_blocked_peers)
        << ",\"declined_requests\":{";
    bool first = true;
    for (const auto &kv : m_declined_requests) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "},\"updated_at\":" << m_peer_policy_updated_at << "}";
    f << out.str() << "\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

bool Node::peerIsBlocked(const std::string &peer_hex) const
{
    const std::string peer = lowerCopy(peer_hex);
    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
    return m_blocked_peers.count(peer) != 0;
}

void Node::refreshKnownContactsCache()
{
    if (!m_daemon)
        return;
    std::set<std::string> contacts;
    const bool ok = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t list[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, list, 128, &count) == 0) {
            for (int i = 0; i < count; ++i) {
                uint8_t pk[32];
                std::memcpy(pk, list[i].pk, 32);
                static const char hexd[] = "0123456789abcdef";
                std::string hex;
                hex.reserve(64);
                for (int b = 0; b < 32; ++b) {
                    hex.push_back(hexd[pk[b] >> 4]);
                    hex.push_back(hexd[pk[b] & 0x0f]);
                }
                contacts.insert(hex);
            }
        }
    }, 5000);
    if (!ok)
        return;
    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
    m_known_contacts = std::move(contacts);
}

std::string Node::followRecordsSyncJson() const
{
    if (!m_catalog)
        return "[]";
    std::vector<peeria::peer::FollowRecord> records;
    std::vector<std::string> raws;
    std::string err;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listFollowRecordEntries(records, raws, err))
            return "[]";
    }
    std::ostringstream out;
    out << "[";
    for (size_t i = 0; i < records.size() && i < raws.size(); ++i) {
        if (i) out << ",";
        out << "{\"follower\":" << quote(records[i].follower)
            << ",\"followee\":" << quote(records[i].followee)
            << ",\"action\":" << quote(records[i].action)
            << ",\"seq\":" << records[i].seq
            << ",\"raw\":" << quote(raws[i]) << "}";
    }
    out << "]";
    return out.str();
}

std::string Node::peerRelationsJson()
{
    std::string self = identityPkHex();
    std::map<std::string, std::string> names;
    if (m_daemon) {
        callSync([&](p2pp_daemon_t *d) {
            p2pp_contact_t contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i) {
                    static const char hexd[] = "0123456789abcdef";
                    std::string pk;
                    pk.reserve(64);
                    for (int b = 0; b < 32; ++b) {
                        pk.push_back(hexd[contacts[i].pk[b] >> 4]);
                        pk.push_back(hexd[contacts[i].pk[b] & 0x0f]);
                    }
                    const std::string nm = contacts[i].name;
                    if (!nm.empty())
                        names[pk] = nm;
                }
            }
        }, 5000);
    }
    {
        std::lock_guard<std::mutex> slock(m_sync_mutex);
        for (const auto &kv : m_contact_profile_names) {
            if (!kv.second.empty() && !names.count(lowerCopy(kv.first)))
                names[lowerCopy(kv.first)] = kv.second;
        }
    }
    std::set<std::string> following;
    std::set<std::string> followers;
    {
        std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
        following = m_known_contacts;
    }
    if (m_catalog) {
        std::vector<std::string> edges;
        std::string err;
        {
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            if (m_catalog->listFollowing(self, edges, err)) {
                for (const std::string &pk : edges)
                    following.insert(lowerCopy(pk));
            }
            edges.clear();
            if (m_catalog->listFollowers(self, edges, err)) {
                for (const std::string &pk : edges)
                    followers.insert(lowerCopy(pk));
            }
        }
    }
    following.erase(self);
    followers.erase(self);
    auto emitList = [&](std::ostringstream &out, const std::set<std::string> &set) {
        out << "[";
        bool first = true;
        for (const std::string &pk : set) {
            if (!validPkHex(pk))
                continue;
            if (!first) out << ",";
            first = false;
            auto nit = names.find(pk);
            out << "{\"pk\":" << quote(pk) << ",\"name\":"
                << quote(nit == names.end() ? pk.substr(0, 8) : nit->second)
                << "}";
        }
        out << "]";
    };
    std::set<std::string> friends;
    for (const std::string &pk : following)
        if (followers.count(pk))
            friends.insert(pk);
    std::ostringstream out;
    out << "{\"ok\":true,\"followers\":";
    emitList(out, followers);
    out << ",\"following\":";
    emitList(out, following);
    out << ",\"friends\":";
    emitList(out, friends);
    out << "}";
    return out.str();
}

bool Node::peerRelationState(const std::string &peer_hex,
                             peeria::peer::RelationState &out) const
{
    out = peeria::peer::RelationState();
    const std::string peer = lowerCopy(peer_hex);
    if (!validPkHex(peer))
        return false;
    const std::string self = identityPkHex();
    if (peer == self)
        return false;
    bool known_contact = false;
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        known_contact = m_known_contacts.count(peer) != 0;
    }
    bool self_follows_peer = false;
    bool peer_follows_self = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (m_catalog) {
            peeria::peer::FollowRecord rec;
            bool found = false;
            std::string err;
            if (m_catalog->getFollowRecord(self, peer, rec, found, err) && found)
                self_follows_peer = rec.action == "follow";
            found = false;
            if (m_catalog->getFollowRecord(peer, self, rec, found, err) && found)
                peer_follows_self = rec.action == "follow";
        }
    }
    out.following = known_contact || self_follows_peer;
    out.follower = peer_follows_self;
    out.friend_ = out.following && out.follower;
    return true;
}

bool Node::directMessageAllowedFor(const std::string &peer_hex) const
{
    const std::string peer = lowerCopy(peer_hex);
    peeria::peer::AudiencePolicy policy;
    bool allowlisted = false;
    bool blocked = false;
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        policy = m_message_policy;
        allowlisted = m_allow_conversation.count(peer) != 0;
        blocked = m_blocked_peers.count(peer) != 0;
    }
    if (blocked)
        return false;
    peeria::peer::RelationState state;
    peerRelationState(peer, state);
    return peeria::peer::directMessageAllowed(policy, state, allowlisted,
                                              blocked);
}

bool Node::applyPeerPolicyRequest(const std::string &raw,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body) || !body.isObject()) {
        error = "peer policy request must be a JSON object";
        return false;
    }
    peeria::peer::AudiencePolicy message_policy;
    peeria::peer::AudiencePolicy comment_policy;
    std::set<std::string> allow;
    std::set<std::string> blocked;
    std::map<std::string, uint64_t> declined;
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        message_policy = m_message_policy;
        comment_policy = m_comment_policy;
        allow = m_allow_conversation;
        blocked = m_blocked_peers;
        declined = m_declined_requests;
    }
    if (const peeria::json::Value *mp = body.get("message_policy")) {
        if (!peeria::peer::parseAudiencePolicyValue(*mp, message_policy, error))
            return false;
    }
    if (const peeria::json::Value *cp = body.get("comment_policy")) {
        if (!peeria::peer::parseAudiencePolicyValue(*cp, comment_policy, error))
            return false;
    }
    auto loadArray = [&](const char *key, std::set<std::string> &target,
                         bool &present) -> bool {
        present = false;
        const peeria::json::Value *arr = body.get(key);
        if (!arr)
            return true;
        present = true;
        if (!arr->isArray()) {
            error = std::string(key) + " must be an array";
            return false;
        }
        target.clear();
        for (const peeria::json::Value &v : arr->array) {
            if (!v.isString() || !validPkHex(lowerCopy(v.string))) {
                error = std::string(key) + " entries must be 64 hex keys";
                return false;
            }
            target.insert(lowerCopy(v.string));
        }
        return true;
    };
    bool have_allow = false, have_blocked = false;
    if (!loadArray("allow_conversation", allow, have_allow))
        return false;
    if (!loadArray("blocked", blocked, have_blocked))
        return false;
    if (const peeria::json::Value *dr = body.get("declined_requests")) {
        declined.clear();
        if (dr->isArray()) {
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            for (const peeria::json::Value &v : dr->array) {
                if (!v.isString() || !validPkHex(lowerCopy(v.string))) {
                    error = "declined_requests entries must be 64 hex keys";
                    return false;
                }
                declined[lowerCopy(v.string)] = now;
            }
        } else if (dr->isObject()) {
            for (const auto &kv : dr->object) {
                if (!validPkHex(lowerCopy(kv.first)) || !kv.second.isNumber()) {
                    error = "declined_requests entries must be pk: timestamp";
                    return false;
                }
                declined[lowerCopy(kv.first)] = static_cast<uint64_t>(
                    std::max<long long>(0, static_cast<long long>(kv.second.number)));
            }
        } else {
            error = "declined_requests must be an array or object";
            return false;
        }
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        m_message_policy = message_policy;
        m_comment_policy = comment_policy;
        if (have_allow)
            m_allow_conversation = std::move(allow);
        if (have_blocked)
            m_blocked_peers = std::move(blocked);
        if (body.has("declined_requests"))
            m_declined_requests = std::move(declined);
        m_peer_policy_updated_at = std::max<uint64_t>(now, m_peer_policy_updated_at + 1);
        savePeerPolicyLocked();
    }
    addActivity("policy", "Peer reception/comment policy updated");
    syncOwnDevices();
    response_json = peerPolicyJson();
    return true;
}

bool Node::acceptMessageRequest(const std::string &peer_hex,
                                std::string &response_json,
                                std::string &error)
{
    return allowConversation(peer_hex, true, response_json, error);
}

bool Node::declineMessageRequest(const std::string &peer_hex,
                                 std::string &response_json,
                                 std::string &error)
{
    error.clear();
    const std::string peer = lowerCopy(peer_hex);
    if (!validPkHex(peer)) {
        error = "peer must be 64 hexadecimal characters";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        m_declined_requests[peer] = now;
        m_peer_policy_updated_at = std::max<uint64_t>(now, m_peer_policy_updated_at + 1);
        savePeerPolicyLocked();
    }
    syncOwnDevices();
    response_json = peerPolicyJson();
    return true;
}

bool Node::allowConversation(const std::string &peer_hex, bool allowed,
                             std::string &response_json,
                             std::string &error)
{
    error.clear();
    const std::string peer = lowerCopy(peer_hex);
    if (!validPkHex(peer)) {
        error = "peer must be 64 hexadecimal characters";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        if (allowed) {
            m_allow_conversation.insert(peer);
            m_declined_requests.erase(peer);
        } else {
            m_allow_conversation.erase(peer);
        }
        m_peer_policy_updated_at = std::max<uint64_t>(now, m_peer_policy_updated_at + 1);
        savePeerPolicyLocked();
    }
    addActivity("policy", allowed ? "Allowed conversation with " + peer.substr(0, 8)
                                  : "Removed conversation allowlist entry");
    syncOwnDevices();
    response_json = peerPolicyJson();
    return true;
}

bool Node::blockPeer(const std::string &peer_hex, bool blocked,
                     std::string &response_json, std::string &error)
{
    error.clear();
    const std::string peer = lowerCopy(peer_hex);
    if (!validPkHex(peer)) {
        error = "peer must be 64 hexadecimal characters";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        if (blocked) {
            m_blocked_peers.insert(peer);
            m_allow_conversation.erase(peer);
            m_declined_requests.erase(peer);
        } else {
            m_blocked_peers.erase(peer);
        }
        m_peer_policy_updated_at = std::max<uint64_t>(now, m_peer_policy_updated_at + 1);
        savePeerPolicyLocked();
    }
    if (m_catalog && m_daemon)
        recordSignedUserBan(peer, blocked);
    addActivity("policy", blocked ? "Blocked peer " + peer.substr(0, 8)
                                  : "Unblocked peer " + peer.substr(0, 8));
    syncOwnDevices();
    response_json = peerPolicyJson();
    return true;
}

std::string Node::messageRequestsJson() const
{
    std::vector<MessageItem> messages;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        messages = m_messages;
    }
    std::map<std::string, MessageItem> latest_inbound;
    for (const MessageItem &m : messages) {
        if (m.outgoing)
            continue;
        auto it = latest_inbound.find(m.peer_pk_hex);
        if (it == latest_inbound.end() || m.timestamp >= it->second.timestamp)
            latest_inbound[m.peer_pk_hex] = m;
    }
    std::map<std::string, uint64_t> declined;
    {
        std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
        declined = m_declined_requests;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"requests\":[";
    bool first = true;
    for (auto it = latest_inbound.rbegin(); it != latest_inbound.rend(); ++it) {
        const std::string &peer = it->first;
        const MessageItem &msg = it->second;
        if (peerIsBlocked(peer))
            continue;
        if (directMessageAllowedFor(peer))
            continue;
        auto dit = declined.find(peer);
        if (dit != declined.end() && msg.timestamp <= dit->second)
            continue;
        if (!first) out << ",";
        first = false;
        out << "{\"peer\":" << quote(peer)
            << ",\"last_ts\":" << msg.timestamp
            << ",\"last_text\":" << quote(msg.text) << "}";
    }
    out << "]}";
    return out.str();
}

bool Node::sendFollowRecord(const std::string &followee_hex,
                            const std::string &action, std::string &error)
{
    error.clear();
    const std::string followee = lowerCopy(followee_hex);
    const std::string follower = identityPkHex();
    if (!validPkHex(followee) || followee == follower) {
        error = "invalid followee identity";
        return false;
    }
    if (action != "follow" && action != "unfollow") {
        error = "follow action must be follow or unfollow";
        return false;
    }
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    peeria::peer::FollowRecord record;
    record.action = action;
    record.follower = follower;
    record.followee = followee;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        peeria::peer::FollowRecord prev;
        bool found = false;
        std::string err;
        if (!m_catalog->getFollowRecord(follower, followee, prev, found, err)) {
            error = err;
            return false;
        }
        record.seq = found ? prev.seq + 1 : 1;
    }
    record.issued_at = static_cast<uint64_t>(std::time(nullptr));
    std::string verr;
    if (!peeria::peer::validateFollowRecord(record, verr)) {
        error = verr;
        return false;
    }
    const std::string payload = peeria::peer::followRecordPayloadJson(record);
    const std::string kind = peeria::peer::followRecordEnvelopeKind(record);
    const std::string cert = m_device_cert_token;
    const uint64_t now = record.issued_at;
    auto wire = std::make_shared<std::string>();
    auto send_rc = std::make_shared<int>(-1);
    const bool ok = callSync([&, follower, followee, cert, kind, payload,
                              wire, send_rc, action](p2pp_daemon_t *d) {
        *wire = buildSignedEnvelopeJson(d, kind, follower, cert, payload);
        if (wire->empty())
            return;
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(followee, pk, 32))
            return;
        *send_rc = p2pp_send_message(d, pk, wire->data(), wire->size());
        if (action == "follow")
            requestCatalogAuthorFeed(d, followee, followee);
    }, 10000);
    if (!ok || wire->empty()) {
        error = "failed to sign follow record (daemon unavailable)";
        return false;
    }
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        std::string ferr;
        if (!m_catalog->applyFollowRecordEnvelope(
                *wire, now, changed, nullptr, ferr)) {
            if (ferr.find("stale") == std::string::npos) {
                error = ferr;
                return false;
            }
        }
    }
    if (*send_rc != 0) {
        error = "failed to queue follow record";
        return false;
    }
    return true;
}

void Node::handleFollowEnvelope(const std::string &raw_envelope)
{
    if (!m_catalog)
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::peer::VerifiedFollowRecord verified;
    std::string err;
    if (!peeria::peer::verifyFollowEnvelopeJson(raw_envelope, now, 300,
                                                verified, err)) {
        addActivity("policy", "Rejected invalid follow record: " + err);
        return;
    }
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        std::string aerr;
        if (!m_catalog->applyFollowRecordEnvelope(raw_envelope, now, changed,
                                                  nullptr, aerr)) {
            if (aerr.find("stale") == std::string::npos)
                addActivity("policy", "Ignored follow record: " + aerr);
            return;
        }
    }
    if (changed) {
        if (verified.record.action == "follow" &&
            verified.record.followee == identityPkHex() && m_daemon)
            sendOwnCatalogHeadTo(m_daemon, verified.record.follower);
        addActivity("relation",
                    (verified.record.action == "follow" ? "Follow" : "Unfollow") +
                        std::string(" record from ") +
                        verified.record.follower.substr(0, 8));
        std::ostringstream ev;
        ev << "{\"follower\":" << quote(verified.record.follower)
           << ",\"followee\":" << quote(verified.record.followee)
           << ",\"action\":" << quote(verified.record.action)
           << ",\"seq\":" << verified.record.seq << "}";
        publishStreamEvent("relation", ev.str());
    }
}

bool Node::commentProofsForPost(const std::string &post_author,
                                const peeria::catalog::PostMetadata &meta,
                                std::vector<std::string> &proofs,
                                std::string &error)
{
    error.clear();
    proofs.clear();
    const std::string self = identityPkHex();
    const std::string author = lowerCopy(post_author);
    if (!validPkHex(self) || !validPkHex(author)) {
        error = "invalid post author identity";
        return false;
    }
    if (self == author)
        return true;
    peeria::peer::AudiencePolicy policy =
        meta.has_comment_policy ? meta.comment_policy
                                : peeria::peer::defaultCommentPolicy();
    if (policy.anyone)
        return true;
    if (policy.nobody) {
        error = "comments are disabled on this post";
        return false;
    }
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    auto fetchProof = [&](const std::string &follower,
                          const std::string &followee, std::string &raw) -> bool {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        bool found = false;
        std::string err;
        if (!m_catalog->getFollowRecordRaw(follower, followee, raw, found,
                                           err) || !found)
            return false;
        peeria::peer::FollowRecord rec;
        if (!m_catalog->getFollowRecord(follower, followee, rec, found, err) ||
            !found || rec.action != "follow")
            return false;
        return true;
    };
    if (policy.followers || policy.friends) {
        std::string raw;
        if (!fetchProof(self, author, raw)) {
            error = "only followers of this author can comment";
            return false;
        }
        proofs.push_back(std::move(raw));
    }
    if (policy.following || policy.friends) {
        std::string raw;
        if (!fetchProof(author, self, raw)) {
            error = "only people this author follows can comment";
            return false;
        }
        proofs.push_back(std::move(raw));
    }
    return true;
}

bool Node::ingestChannelEntry(const std::string &raw_entry,
                              std::string &response_json,
                              std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    peeria::catalog::FeedEntry entry;
    if (!peeria::catalog::parseFeedEntryJson(raw_entry, entry, error))
        return false;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    bool inserted = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->addChannelEntry(entry, raw_entry, "relay", true, now,
                                        inserted, error))
            return false;
    }
    if (inserted) {
        peeria::catalog::PostMetadata meta;
        std::string perr;
        if (!entry.extra.empty() &&
            peeria::catalog::parsePostMetadataExtra(entry.extra, meta, perr)) {
            std::vector<std::pair<std::string, uint32_t>> limits;
            {
                std::lock_guard<std::mutex> lock(m_channels_mutex);
                for (const std::string &tag : meta.hashtags) {
                    auto it = m_channel_subscriptions.find(tag);
                    if (it != m_channel_subscriptions.end())
                        limits.emplace_back(tag, it->second.cache_limit);
                }
            }
            for (const auto &item : limits) {
                size_t removed = 0;
                std::string perf;
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                (void)m_catalog->purgeChannelEntries(item.first, item.second,
                                                     now, removed, perf);
            }
            if (meta.has_discoverable && meta.discoverable) {
                for (const std::string &tag : meta.hashtags)
                    broadcastChannelUpdate(tag, raw_entry);
            }
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(entry.id)
        << ",\"inserted\":" << (inserted ? "true" : "false") << "}\n";
    response_json = out.str();
    if (inserted)
        addActivity("channel", "Cached channel entry " + entry.id.substr(0, 12));
    return true;
}


void Node::loadChannelSubscriptions()
{
    std::lock_guard<std::mutex> lock(m_channels_mutex);
    m_channel_subscriptions.clear();
    std::ifstream f(m_cfg.data_dir + "/channels.json");
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return;
    if (const peeria::json::Value *arr = root.get("subscriptions")) {
        if (!arr->isArray())
            return;
        for (const peeria::json::Value &v : arr->array) {
            if (!v.isObject())
                continue;
            ChannelSubscription sub;
            sub.tag = peeria::hashtags::canonicalize(v.getString("tag", ""));
            if (!peeria::hashtags::isValidCanonical(sub.tag))
                continue;
            sub.added_at = static_cast<uint64_t>(
                std::max<long long>(0, v.getInt("added_at", 0)));
            sub.last_seen = static_cast<uint64_t>(
                std::max<long long>(0, v.getInt("last_seen", 0)));
            sub.last_sync_at = static_cast<uint64_t>(
                std::max<long long>(0, v.getInt("last_sync_at", 0)));
            sub.include_in_main_feed = v.getBool("include_in_main_feed", false);
            sub.muted = v.getBool("muted", false);
            sub.push_enabled = v.getBool("push", false);
            const long long lim = v.getInt("cache_limit", 200);
            sub.cache_limit = static_cast<uint32_t>(
                std::min<long long>(2000, std::max<long long>(10, lim)));
            if (const peeria::json::Value *src = v.get("sources")) {
                if (src->isObject()) {
                    std::string raw = peeria::json::serialize(*src);
                    if (!raw.empty() && raw.size() <= 16384)
                        sub.sources_json = raw;
                }
            }
            m_channel_subscriptions[sub.tag] = sub;
        }
    }
}

void Node::saveChannelSubscriptionsLocked() const
{
    const std::string path = m_cfg.data_dir + "/channels.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << "{\"subscriptions\":[";
    bool first = true;
    for (const auto &kv : m_channel_subscriptions) {
        const ChannelSubscription &sub = kv.second;
        if (!first) f << ",";
        first = false;
        f << "{\"tag\":" << quote(sub.tag)
          << ",\"added_at\":" << sub.added_at
          << ",\"last_seen\":" << sub.last_seen
          << ",\"last_sync_at\":" << sub.last_sync_at
          << ",\"include_in_main_feed\":"
          << (sub.include_in_main_feed ? "true" : "false")
          << ",\"muted\":" << (sub.muted ? "true" : "false")
          << ",\"push\":" << (sub.push_enabled ? "true" : "false")
          << ",\"cache_limit\":" << sub.cache_limit
          << ",\"sources\":" << (sub.sources_json.empty() ? "{}" : sub.sources_json)
          << "}";
    }
    f << "]}\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

std::string Node::channelSubscriptionsJson() const
{
    std::lock_guard<std::mutex> lock(m_channels_mutex);
    std::ostringstream out;
    out << "{\"ok\":true,\"subscriptions\":[";
    bool first = true;
    for (const auto &kv : m_channel_subscriptions) {
        const ChannelSubscription &sub = kv.second;
        if (!first) out << ",";
        first = false;
        out << "{\"tag\":" << quote(sub.tag)
            << ",\"added_at\":" << sub.added_at
            << ",\"last_seen\":" << sub.last_seen
            << ",\"last_sync_at\":" << sub.last_sync_at
            << ",\"include_in_main_feed\":"
            << (sub.include_in_main_feed ? "true" : "false")
            << ",\"muted\":" << (sub.muted ? "true" : "false")
            << ",\"push\":" << (sub.push_enabled ? "true" : "false")
            << ",\"cache_limit\":" << sub.cache_limit
            << ",\"sources\":" << (sub.sources_json.empty() ? "{}" : sub.sources_json)
            << "}";
    }
    out << "]}";
    return out.str();
}

bool Node::subscribeChannel(const std::string &tag,
                            const std::string &raw_body,
                            std::string &response_json, std::string &error)
{
    error.clear();
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    bool include = false;
    uint32_t cache_limit = 0;
    bool has_push = false;
    bool push_enabled = false;
    std::string sources_json;
    if (!raw_body.empty()) {
        peeria::json::Value body;
        if (peeria::json::parse(raw_body, body) && body.isObject()) {
            include = body.getBool("include_in_main_feed", false);
            if (body.get("push")) {
                has_push = true;
                push_enabled = body.getBool("push", false);
            }
            if (const peeria::json::Value *cl = body.get("cache_limit")) {
                if (cl->isNumber() && cl->number >= 10)
                    cache_limit = static_cast<uint32_t>(
                        std::min<long long>(2000, static_cast<long long>(cl->number)));
            }
            if (const peeria::json::Value *src = body.get("sources")) {
                if (src->isObject()) {
                    std::string raw = peeria::json::serialize(*src);
                    if (!raw.empty() && raw.size() <= 16384)
                        sources_json = raw;
                }
            }
        }
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_channels_mutex);
        auto it = m_channel_subscriptions.find(canon);
        if (it == m_channel_subscriptions.end()) {
            ChannelSubscription sub;
            sub.tag = canon;
            sub.added_at = now;
            sub.include_in_main_feed = include;
            if (cache_limit > 0)
                sub.cache_limit = cache_limit;
            if (has_push)
                sub.push_enabled = push_enabled;
            if (!sources_json.empty())
                sub.sources_json = sources_json;
            m_channel_subscriptions[canon] = sub;
        } else {
            if (include != it->second.include_in_main_feed)
                it->second.include_in_main_feed = include;
            if (cache_limit > 0)
                it->second.cache_limit = cache_limit;
            if (has_push)
                it->second.push_enabled = push_enabled;
            if (!sources_json.empty())
                it->second.sources_json = sources_json;
        }
        saveChannelSubscriptionsLocked();
    }
    addActivity("channel", "Subscribed to #" + canon);
    if (has_push)
        announceChannelPush(canon, push_enabled);
    syncOwnDevices();
    response_json = channelSubscriptionsJson();
    return true;
}

bool Node::unsubscribeChannel(const std::string &tag, std::string &response_json,
                              std::string &error)
{
    error.clear();
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_channels_mutex);
        m_channel_subscriptions.erase(canon);
        saveChannelSubscriptionsLocked();
    }
    syncOwnDevices();
    response_json = channelSubscriptionsJson();
    return true;
}

bool Node::setChannelIncludeMainFeed(const std::string &tag, bool enabled,
                                     std::string &response_json,
                                     std::string &error)
{
    error.clear();
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_channels_mutex);
        auto it = m_channel_subscriptions.find(canon);
        if (it == m_channel_subscriptions.end()) {
            error = "channel is not subscribed";
            return false;
        }
        it->second.include_in_main_feed = enabled;
        saveChannelSubscriptionsLocked();
    }
    syncOwnDevices();
    response_json = channelSubscriptionsJson();
    return true;
}

bool Node::setChannelMuted(const std::string &tag, bool muted,
                           std::string &response_json, std::string &error)
{
    error.clear();
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_channels_mutex);
        auto it = m_channel_subscriptions.find(canon);
        if (it == m_channel_subscriptions.end()) {
            error = "channel is not subscribed";
            return false;
        }
        it->second.muted = muted;
        saveChannelSubscriptionsLocked();
    }
    syncOwnDevices();
    response_json = channelSubscriptionsJson();
    return true;
}

bool Node::setChannelBlock(const std::string &target_type_in,
                           const std::string &target_in, bool blocked,
                           std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string owner = lowerCopy(identityPkHex());
    const std::string target_type = lowerCopy(target_type_in);
    const std::string action = blocked ? "block" : "unblock";
    if (!peeria::catalog::isHex(owner, 64)) {
        error = "identity is not ready";
        return false;
    }
    if (target_type != "tag" && target_type != "author") {
        error = "target_type must be tag or author";
        return false;
    }
    std::string target;
    if (target_type == "tag") {
        target = peeria::hashtags::canonicalize(target_in);
        if (!peeria::hashtags::isValidCanonical(target)) {
            error = "invalid hashtag";
            return false;
        }
    } else {
        target = lowerCopy(target_in);
        if (!peeria::catalog::isHex(target, 64)) {
            error = "target author must be 64 hex";
            return false;
        }
        if (target == owner) {
            error = "cannot block self";
            return false;
        }
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::channel::ChannelBlockRecord record;
    record.owner = owner;
    record.action = action;
    record.target_type = target_type;
    record.target = target;
    record.issued_at = now;
    bool exists = false;
    {
        peeria::channel::ChannelBlockRecord existing;
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->getChannelBlock(owner, target_type, target, existing,
                                        exists, error))
            return false;
        record.seq = static_cast<uint64_t>(
            std::max<long long>(1,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count())));
        if (exists && existing.seq >= record.seq)
            record.seq = existing.seq + 1;
    }
    std::string raw;
    if (!signModerationEnvelope(
            peeria::channel::kBlockEnvelopeKind,
            peeria::channel::blockPayloadJson(record), raw, error))
        return false;
    bool changed = false;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->applyChannelBlockEnvelope(raw, now, changed, nullptr,
                                                  error))
            return false;
    }
    addActivity("policy", std::string(blocked ? "Blocked " : "Unblocked ") +
                              (target_type == "tag" ? "#" + target : "author") +
                              " in channels");
    syncOwnDevices();
    response_json = channelBlocksJson();
    return true;
}

std::string Node::channelBlocksJson() const
{
    const std::string owner = lowerCopy(identityPkHex());
    std::ostringstream out;
    out << "{\"ok\":true,\"owner\":" << quote(owner) << ",\"blocks\":[";
    if (!m_catalog || !peeria::catalog::isHex(owner, 64)) {
        out << "]}";
        return out.str();
    }
    std::vector<peeria::catalog::StoredChannelBlock> blocks;
    std::string err;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listChannelBlocks(owner, 256, blocks, err)) {
            out << "]}";
            return out.str();
        }
    }
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i) out << ",";
        const auto &r = blocks[i].record;
        out << "{\"owner\":" << quote(r.owner)
            << ",\"action\":" << quote(r.action)
            << ",\"target_type\":" << quote(r.target_type)
            << ",\"target\":" << quote(r.target)
            << ",\"seq\":" << r.seq
            << ",\"issued_at\":" << r.issued_at
            << ",\"raw\":" << quote(blocks[i].raw) << "}";
    }
    out << "]}";
    return out.str();
}

std::string Node::channelBlocksSyncJson() const
{
    const std::string owner = lowerCopy(identityPkHex());
    if (!m_catalog || !peeria::catalog::isHex(owner, 64))
        return "[]";
    std::vector<peeria::catalog::StoredChannelBlock> blocks;
    std::string err;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listChannelBlocks(owner, 256, blocks, err))
            return "[]";
    }
    std::ostringstream out;
    out << "[";
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i) out << ",";
        out << quote(blocks[i].raw);
    }
    out << "]";
    return out.str();
}

void Node::broadcastChannelUpdate(const std::string &tag,
                                  const std::string &raw_entry)
{
    if (!m_catalog || !m_catalog_sync || raw_entry.empty())
        return;
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    std::vector<std::string> subscribers;
    std::string error;
    {
        std::lock_guard<std::mutex> clock(m_catalog_mutex);
        if (!m_catalog->listChannelPushSubscribers(canon, subscribers, error))
            return;
    }
    if (subscribers.empty())
        return;
    peeria::catalog::CatalogSyncMessage msg;
    msg.type = peeria::catalog::CatalogSyncType::ChannelUpdate;
    msg.channel_tag = canon;
    msg.items.push_back(raw_entry);
    std::string wire;
    if (!peeria::catalog::encodeCatalogSyncMessage(msg, wire, error))
        return;
    callSync([&, subscribers, wire](p2pp_daemon_t *d) mutable {
        std::set<std::string> sent;
        for (const std::string &raw_peer : subscribers) {
            const std::string peer = lowerCopy(raw_peer);
            if (!peeria::catalog::isHex(peer, 64) || !sent.insert(peer).second)
                continue;
            uint8_t pk[32];
            if (!peeria::catalog::fromHex(peer, pk, 32))
                continue;
            p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
        }
    }, 10000);
}

void Node::announceChannelPush(const std::string &tag, bool enabled)
{
    if (!m_catalog_sync || !m_daemon)
        return;
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon))
        return;
    peeria::catalog::CatalogSyncMessage msg;
    msg.type = enabled ? peeria::catalog::CatalogSyncType::WantChannelPush
                       : peeria::catalog::CatalogSyncType::CancelChannelPush;
    msg.channel_tag = canon;
    std::string wire, error;
    if (!peeria::catalog::encodeCatalogSyncMessage(msg, wire, error))
        return;
    callSync([&, wire](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        std::set<std::string> sent;
        for (int i = 0; i < count; ++i) {
            uint8_t *pk = contacts[i].pk;
            uint8_t pk_copy[32];
            std::memcpy(pk_copy, pk, 32);
            (void)sent;
            p2pp_send_catalog_message(d, pk_copy, wire.data(), wire.size());
        }
    }, 10000);
}

std::vector<std::string> Node::includedChannelTags() const
{
    std::lock_guard<std::mutex> lock(m_channels_mutex);
    std::vector<std::string> tags;
    for (const auto &kv : m_channel_subscriptions) {
        if (kv.second.include_in_main_feed && !kv.second.muted)
            tags.push_back(kv.first);
    }
    return tags;
}
