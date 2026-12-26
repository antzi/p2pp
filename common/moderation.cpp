#include "moderation.h"

#include "catalog_protocol.h"
#include "json.h"

#include <cstdlib>
#include <cstring>
#include <sodium.h>

extern "C" {
#include "p2pp/identity.h"
}

namespace peeria {
namespace moderation {

namespace {

bool validHexId(const std::string &s)
{
    return catalog::isHex(s, 64);
}

std::string lowerCopy(std::string s)
{
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string quote(const std::string &s)
{
    return json::quote(s);
}

bool parseU64(const json::Value &root, const char *key, uint64_t &out)
{
    if (const json::Value *v = root.get(key)) {
        if (!v->isNumber() || v->number < 0)
            return false;
        out = static_cast<uint64_t>(v->number);
        return true;
    }
    return false;
}

} // namespace

bool validModerationActionName(const std::string &action)
{
    return action == "hide_comment" || action == "unhide_comment" ||
           action == "ban_author" || action == "unban_author";
}

bool verifySignedEnvelopeJson(const std::string &raw_envelope,
                              const char *expected_kind, uint64_t now,
                              uint64_t skew_seconds, VerifiedEnvelope &out,
                              std::string &error)
{
    error.clear();
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    json::Value root;
    if (!json::parse(raw_envelope, root) || !root.isObject()) {
        error = "moderation record must be a signed envelope JSON object";
        return false;
    }
    if (root.getInt("peeria_envelope", 0) != 1) {
        error = "invalid signed envelope version";
        return false;
    }
    const std::string kind = root.getString("kind", "");
    const std::string author = lowerCopy(root.getString("author", ""));
    const std::string root_pk = lowerCopy(root.getString("root_pk", ""));
    const std::string cert = root.getString("device_cert", "");
    const std::string payload_b64 = root.getString("payload", "");
    const std::string sig_alg = root.getString("sig_alg", "");
    const std::string sig_hex = lowerCopy(root.getString("sig", ""));
    if (!validHexId(author) || !validHexId(root_pk) || cert.empty() ||
        payload_b64.empty() || sig_alg.empty() ||
        !catalog::isHex(sig_hex, 128)) {
        error = "signed envelope fields are incomplete";
        return false;
    }
    if (expected_kind && expected_kind[0] && kind != expected_kind) {
        error = "signed envelope kind mismatch";
        return false;
    }
    uint8_t *decoded = nullptr;
    size_t decoded_len = 0;
    if (p2pp_base64url_decode(payload_b64.c_str(), &decoded, &decoded_len) != 0 ||
        !decoded) {
        error = "signed envelope payload encoding invalid";
        return false;
    }
    std::string payload(reinterpret_cast<const char *>(decoded), decoded_len);
    free(decoded);
    std::vector<std::string> chain;
    if (const json::Value *arr = root.get("root_chain")) {
        if (arr->isArray()) {
            for (const json::Value &v : arr->array) {
                if (v.isString() && !v.string.empty())
                    chain.push_back(v.string);
            }
        }
    }
    std::vector<const char *> chain_ptrs;
    for (const std::string &tok : chain)
        chain_ptrs.push_back(tok.c_str());
    const char *reason = nullptr;
    if (!p2pp_envelope_verify_chain(
            kind.c_str(), author.c_str(), root_pk.c_str(), cert.c_str(),
            chain_ptrs.empty() ? nullptr : chain_ptrs.data(), chain_ptrs.size(),
            reinterpret_cast<const uint8_t *>(payload.data()), payload.size(),
            sig_alg.c_str(), sig_hex.c_str(), "message", now, skew_seconds,
            &reason)) {
        error = std::string("moderation envelope verification failed: ") +
                (reason ? reason : "signature");
        return false;
    }
    out.kind = kind;
    out.author = author;
    out.payload = std::move(payload);
    out.raw = raw_envelope;
    return true;
}

std::string computeModerationGrantId(const ModerationGrant &grant)
{
    ModerationGrant canonical = grant;
    canonical.id.clear();
    return catalog::sha256Hex(moderationGrantPayloadJson(canonical));
}

std::string moderationGrantPayloadJson(const ModerationGrant &grant)
{
    return "{\"v\":1,\"delegator\":" + quote(lowerCopy(grant.delegator)) +
           ",\"moderator\":" + quote(lowerCopy(grant.moderator)) +
           ",\"scope\":" + quote(lowerCopy(grant.scope)) +
           ",\"post_id\":" + quote(lowerCopy(grant.post_id)) +
           ",\"issued_at\":" + std::to_string(grant.issued_at) +
           ",\"expires_at\":" + std::to_string(grant.expires_at) +
           ",\"seq\":" + std::to_string(grant.seq) + "}";
}

bool parseModerationGrantPayload(const std::string &payload,
                                 ModerationGrant &out, std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "moderation grant payload must be a JSON object";
        return false;
    }
    ModerationGrant g;
    g.delegator = lowerCopy(root.getString("delegator", ""));
    g.moderator = lowerCopy(root.getString("moderator", ""));
    g.scope = lowerCopy(root.getString("scope", "all"));
    g.post_id = lowerCopy(root.getString("post_id", ""));
    if (!validHexId(g.delegator) || !validHexId(g.moderator)) {
        error = "moderation grant identities must be 64 hex";
        return false;
    }
    if (g.delegator == g.moderator) {
        error = "moderation grant cannot delegate to self";
        return false;
    }
    if (g.scope != "all" && g.scope != "post") {
        error = "moderation grant scope must be all or post";
        return false;
    }
    if (g.scope == "post" && !validHexId(g.post_id)) {
        error = "post-scoped moderation grant requires a 64-hex post_id";
        return false;
    }
    if (g.scope == "all")
        g.post_id.clear();
    if (!parseU64(root, "issued_at", g.issued_at) || g.issued_at == 0 ||
        !parseU64(root, "expires_at", g.expires_at) ||
        !parseU64(root, "seq", g.seq) || g.seq == 0) {
        error = "moderation grant requires issued_at, expires_at and seq";
        return false;
    }
    g.id = computeModerationGrantId(g);
    out = std::move(g);
    return true;
}

bool verifyModerationGrantEnvelope(const std::string &raw_envelope,
                                   uint64_t now, uint64_t skew_seconds,
                                   ModerationGrant &out, std::string &error)
{
    VerifiedEnvelope env;
    if (!verifySignedEnvelopeJson(raw_envelope, kGrantEnvelopeKind, now,
                                  skew_seconds, env, error))
        return false;
    ModerationGrant grant;
    if (!parseModerationGrantPayload(env.payload, grant, error))
        return false;
    if (grant.delegator != env.author) {
        error = "moderation grant author does not match delegator";
        return false;
    }
    if (grant.issued_at > now + skew_seconds) {
        error = "moderation grant issued_at is in the future";
        return false;
    }
    if (grant.expires_at > 0 && now > grant.expires_at) {
        error = "moderation grant has expired";
        return false;
    }
    out = std::move(grant);
    return true;
}

std::string computeModerationRevokeId(const ModerationRevoke &revoke)
{
    return catalog::sha256Hex(moderationRevokePayloadJson(revoke));
}

std::string moderationRevokePayloadJson(const ModerationRevoke &revoke)
{
    ModerationRevoke canonical = revoke;
    canonical.grant_id = lowerCopy(canonical.grant_id);
    canonical.delegator = lowerCopy(canonical.delegator);
    return "{\"v\":1,\"grant_id\":" + quote(canonical.grant_id) +
           ",\"delegator\":" + quote(canonical.delegator) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) +
           ",\"seq\":" + std::to_string(canonical.seq) + "}";
}

bool parseModerationRevokePayload(const std::string &payload,
                                  ModerationRevoke &out, std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "moderation revoke payload must be a JSON object";
        return false;
    }
    ModerationRevoke r;
    r.grant_id = lowerCopy(root.getString("grant_id", ""));
    r.delegator = lowerCopy(root.getString("delegator", ""));
    if (!validHexId(r.grant_id) || !validHexId(r.delegator)) {
        error = "moderation revoke requires 64-hex grant_id and delegator";
        return false;
    }
    if (!parseU64(root, "issued_at", r.issued_at) || r.issued_at == 0 ||
        !parseU64(root, "seq", r.seq) || r.seq == 0) {
        error = "moderation revoke requires issued_at and seq";
        return false;
    }
    out = std::move(r);
    return true;
}

bool verifyModerationRevokeEnvelope(const std::string &raw_envelope,
                                    uint64_t now, uint64_t skew_seconds,
                                    ModerationRevoke &out, std::string &error)
{
    VerifiedEnvelope env;
    if (!verifySignedEnvelopeJson(raw_envelope, kRevokeEnvelopeKind, now,
                                  skew_seconds, env, error))
        return false;
    ModerationRevoke revoke;
    if (!parseModerationRevokePayload(env.payload, revoke, error))
        return false;
    if (revoke.delegator != env.author) {
        error = "moderation revoke author does not match delegator";
        return false;
    }
    if (revoke.issued_at > now + skew_seconds) {
        error = "moderation revoke issued_at is in the future";
        return false;
    }
    out = std::move(revoke);
    return true;
}

std::string computeModerationActionId(const ModerationAction &action)
{
    return catalog::sha256Hex(moderationActionPayloadJson(action));
}

std::string moderationActionPayloadJson(const ModerationAction &action)
{
    ModerationAction canonical = action;
    canonical.id.clear();
    canonical.action = lowerCopy(canonical.action);
    canonical.author = lowerCopy(canonical.author);
    canonical.actor = lowerCopy(canonical.actor);
    canonical.post_id = lowerCopy(canonical.post_id);
    canonical.activity_id = lowerCopy(canonical.activity_id);
    canonical.target_author = lowerCopy(canonical.target_author);
    return "{\"v\":1,\"action\":" + quote(canonical.action) +
           ",\"author\":" + quote(canonical.author) +
           ",\"actor\":" + quote(canonical.actor) +
           ",\"post_id\":" + quote(canonical.post_id) +
           ",\"activity_id\":" + quote(canonical.activity_id) +
           ",\"target_author\":" + quote(canonical.target_author) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) +
           ",\"seq\":" + std::to_string(canonical.seq) +
           ",\"delegation\":" + quote(canonical.delegation) + "}";
}

bool parseModerationActionPayload(const std::string &payload,
                                  ModerationAction &out, std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "moderation action payload must be a JSON object";
        return false;
    }
    ModerationAction a;
    a.action = lowerCopy(root.getString("action", ""));
    a.author = lowerCopy(root.getString("author", ""));
    a.actor = lowerCopy(root.getString("actor", ""));
    a.post_id = lowerCopy(root.getString("post_id", ""));
    a.activity_id = lowerCopy(root.getString("activity_id", ""));
    a.target_author = lowerCopy(root.getString("target_author", ""));
    a.delegation = root.getString("delegation", "");
    if (!validModerationActionName(a.action)) {
        error = "unsupported moderation action";
        return false;
    }
    if (!validHexId(a.author) || !validHexId(a.actor)) {
        error = "moderation action author/actor must be 64 hex";
        return false;
    }
    if (!parseU64(root, "issued_at", a.issued_at) || a.issued_at == 0 ||
        !parseU64(root, "seq", a.seq) || a.seq == 0) {
        error = "moderation action requires issued_at and seq";
        return false;
    }
    if (a.action == "hide_comment" || a.action == "unhide_comment") {
        if (!validHexId(a.post_id) || !validHexId(a.activity_id)) {
            error = "comment moderation requires 64-hex post_id and activity_id";
            return false;
        }
        if (!a.target_author.empty()) {
            error = "comment moderation cannot carry a target_author";
            return false;
        }
    } else {
        if (!validHexId(a.target_author)) {
            error = "author moderation requires 64-hex target_author";
            return false;
        }
        if (a.target_author == a.author) {
            error = "moderation cannot ban the scope owner";
            return false;
        }
        if (!a.post_id.empty() && !validHexId(a.post_id)) {
            error = "author moderation post_id must be empty or 64 hex";
            return false;
        }
        if (!a.activity_id.empty()) {
            error = "author moderation cannot carry an activity_id";
            return false;
        }
    }
    a.id = computeModerationActionId(a);
    out = std::move(a);
    return true;
}

bool verifyModerationActionEnvelope(const std::string &raw_envelope,
                                    uint64_t now, uint64_t skew_seconds,
                                    ModerationAction &out,
                                    ModerationGrant *delegation_out,
                                    std::string &error)
{
    VerifiedEnvelope env;
    if (!verifySignedEnvelopeJson(raw_envelope, kActionEnvelopeKind, now,
                                  skew_seconds, env, error))
        return false;
    ModerationAction action;
    if (!parseModerationActionPayload(env.payload, action, error))
        return false;
    if (action.actor != env.author) {
        error = "moderation action author does not match actor";
        return false;
    }
    if (action.issued_at > now + skew_seconds) {
        error = "moderation action issued_at is in the future";
        return false;
    }
    if (action.actor != action.author) {
        if (action.delegation.empty()) {
            error = "delegated moderation requires a grant proof";
            return false;
        }
        ModerationGrant grant;
        if (!verifyModerationGrantEnvelope(action.delegation, now, skew_seconds,
                                           grant, error))
            return false;
        if (grant.delegator != action.author ||
            grant.moderator != action.actor) {
            error = "moderation grant does not authorize this actor and author";
            return false;
        }
        if (grant.scope == "post") {
            if (action.post_id.empty() || action.post_id != grant.post_id) {
                error = "delegated moderator is limited to a different post";
                return false;
            }
        }
        if (delegation_out)
            *delegation_out = grant;
    } else if (delegation_out) {
        *delegation_out = ModerationGrant();
    }
    out = std::move(action);
    return true;
}

std::string computeUserBanId(const UserBanRecord &record)
{
    UserBanRecord canonical = record;
    canonical.id.clear();
    return catalog::sha256Hex(userBanPayloadJson(canonical));
}

std::string userBanPayloadJson(const UserBanRecord &record)
{
    UserBanRecord canonical = record;
    canonical.id.clear();
    canonical.owner = lowerCopy(canonical.owner);
    canonical.target = lowerCopy(canonical.target);
    canonical.action = lowerCopy(canonical.action);
    canonical.scope = lowerCopy(canonical.scope);
    return "{\"v\":1,\"owner\":" + quote(canonical.owner) +
           ",\"target\":" + quote(canonical.target) +
           ",\"action\":" + quote(canonical.action) +
           ",\"scope\":" + quote(canonical.scope) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) +
           ",\"seq\":" + std::to_string(canonical.seq) + "}";
}

bool parseUserBanPayload(const std::string &payload, UserBanRecord &out,
                         std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "user ban payload must be a JSON object";
        return false;
    }
    UserBanRecord r;
    r.owner = lowerCopy(root.getString("owner", ""));
    r.target = lowerCopy(root.getString("target", ""));
    r.action = lowerCopy(root.getString("action", ""));
    r.scope = lowerCopy(root.getString("scope", "all"));
    if (!validHexId(r.owner) || !validHexId(r.target)) {
        error = "user ban owner/target must be 64 hex";
        return false;
    }
    if (r.owner == r.target) {
        error = "user ban cannot target self";
        return false;
    }
    if (r.action != "ban" && r.action != "unban") {
        error = "user ban action must be ban or unban";
        return false;
    }
    if (r.scope != "all" && r.scope != "comments" && r.scope != "messages") {
        error = "user ban scope must be all, comments or messages";
        return false;
    }
    if (!parseU64(root, "issued_at", r.issued_at) || r.issued_at == 0 ||
        !parseU64(root, "seq", r.seq) || r.seq == 0) {
        error = "user ban requires issued_at and seq";
        return false;
    }
    r.id = computeUserBanId(r);
    out = std::move(r);
    return true;
}

bool verifyUserBanEnvelope(const std::string &raw_envelope, uint64_t now,
                           uint64_t skew_seconds, UserBanRecord &out,
                           std::string &error)
{
    VerifiedEnvelope env;
    if (!verifySignedEnvelopeJson(raw_envelope, kUserBanEnvelopeKind, now,
                                  skew_seconds, env, error))
        return false;
    UserBanRecord record;
    if (!parseUserBanPayload(env.payload, record, error))
        return false;
    if (record.owner != env.author) {
        error = "user ban author does not match owner";
        return false;
    }
    if (record.issued_at > now + skew_seconds) {
        error = "user ban issued_at is in the future";
        return false;
    }
    out = std::move(record);
    return true;
}

bool parseModerationEnvelopeKind(const std::string &raw_envelope,
                                 std::string &kind, std::string &error)
{
    error.clear();
    kind.clear();
    json::Value root;
    if (!json::parse(raw_envelope, root) || !root.isObject() ||
        root.getInt("peeria_envelope", 0) != 1) {
        error = "moderation record must be a signed envelope JSON object";
        return false;
    }
    kind = root.getString("kind", "");
    if (kind != kGrantEnvelopeKind && kind != kRevokeEnvelopeKind &&
        kind != kActionEnvelopeKind && kind != kUserBanEnvelopeKind) {
        error = "unsupported moderation envelope kind";
        return false;
    }
    return true;
}

} // namespace moderation
} // namespace peeria
