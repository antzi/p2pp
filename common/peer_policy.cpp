#include "peer_policy.h"

#include "catalog_protocol.h"
#include "json.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <sodium.h>

extern "C" {
#include "p2pp/identity.h"
}

namespace peeria {
namespace peer {

namespace {

bool validHexId(const std::string &s)
{
    return catalog::isHex(s, 64);
}

std::string canonicalLower(const std::string &s)
{
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool parsePolicyObject(const json::Value &value, AudiencePolicy &out,
                       std::string &error)
{
    out = AudiencePolicy();
    if (value.isString()) {
        return parseAudiencePolicyName(value.string, out, error);
    }
    if (!value.isObject()) {
        error = "audience policy must be a preset name or object";
        return false;
    }
    const bool anyone = value.getBool("anyone", false);
    const bool nobody = value.getBool("nobody", false);
    const bool followers = value.getBool("followers", false);
    const bool following = value.getBool("following", false);
    const bool friends = value.getBool("friends", false);
    const bool has_any_known = anyone || nobody || followers || following || friends ||
                               value.has("anyone") || value.has("nobody") ||
                               value.has("followers") || value.has("following") ||
                               value.has("friends");
    if (!has_any_known) {
        error = "audience policy object has no recognized selection";
        return false;
    }
    out.anyone = anyone;
    out.nobody = nobody;
    out.followers = followers;
    out.following = following;
    out.friends = friends;
    return out.valid(error);
}

} // namespace

bool AudiencePolicy::valid(std::string &error) const
{
    error.clear();
    if (friends && (followers || following)) {
        error = "friends is exclusive with followers/following";
        return false;
    }
    if (anyone && (nobody || followers || following || friends)) {
        error = "anyone clears other audience selections";
        return false;
    }
    if (nobody && (followers || following || friends)) {
        error = "nobody clears other audience selections";
        return false;
    }
    if (!anyone && !nobody && !followers && !following && !friends) {
        /* Empty selection is nobody. */
    }
    return true;
}

AudiencePolicy policyAnyone()
{
    AudiencePolicy p;
    p.anyone = true;
    return p;
}

AudiencePolicy policyNobody()
{
    AudiencePolicy p;
    p.nobody = true;
    return p;
}

AudiencePolicy policyFollowers()
{
    AudiencePolicy p;
    p.followers = true;
    return p;
}

AudiencePolicy policyFollowing()
{
    AudiencePolicy p;
    p.following = true;
    return p;
}

AudiencePolicy policyFriends()
{
    AudiencePolicy p;
    p.friends = true;
    return p;
}

AudiencePolicy policyFollowersFollowing()
{
    AudiencePolicy p;
    p.followers = true;
    p.following = true;
    return p;
}

AudiencePolicy defaultMessagePolicy()
{
    return policyFollowing();
}

AudiencePolicy defaultCommentPolicy()
{
    return policyAnyone();
}

std::string audiencePolicyName(const AudiencePolicy &policy)
{
    if (policy.anyone)
        return "anyone";
    if (policy.nobody)
        return "nobody";
    if (policy.friends)
        return "friends";
    if (policy.followers && policy.following)
        return "followers+following";
    if (policy.followers)
        return "followers";
    if (policy.following)
        return "following";
    return "nobody";
}

bool parseAudiencePolicyName(const std::string &raw, AudiencePolicy &out,
                             std::string &error)
{
    error.clear();
    std::string name = canonicalLower(raw);
    /* trim whitespace */
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t'))
        name.erase(name.begin());
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t' ||
                             name.back() == '\n' || name.back() == '\r'))
        name.pop_back();
    out = AudiencePolicy();
    if (name == "anyone" || name == "any" || name == "everyone") {
        out = policyAnyone();
    } else if (name == "nobody" || name == "none" || name == "noone") {
        out = policyNobody();
    } else if (name == "followers") {
        out = policyFollowers();
    } else if (name == "following") {
        out = policyFollowing();
    } else if (name == "friends") {
        out = policyFriends();
    } else if (name == "followers+following" || name == "followers,following" ||
               name == "followers+following" || name == "followers_and_following" ||
               name == "followers following") {
        out = policyFollowersFollowing();
    } else {
        error = "unknown audience policy: " + raw;
        return false;
    }
    return out.valid(error);
}

bool parseAudiencePolicyValue(const json::Value &value, AudiencePolicy &out,
                              std::string &error)
{
    return parsePolicyObject(value, out, error);
}

bool parseAudiencePolicyJson(const std::string &raw, AudiencePolicy &out,
                             std::string &error)
{
    error.clear();
    json::Value value;
    std::string perr;
    if (!json::parse(raw, value, &perr)) {
        error = "invalid audience policy JSON";
        return false;
    }
    return parsePolicyObject(value, out, error);
}

std::string audiencePolicyToJson(const AudiencePolicy &policy)
{
    return json::quote(audiencePolicyName(policy));
}

bool isFriend(const RelationState &state)
{
    return state.friend_ || (state.follower && state.following);
}

bool audienceAllows(const AudiencePolicy &policy, const RelationState &state,
                    bool allowlisted)
{
    if (allowlisted)
        return true;
    if (policy.anyone)
        return true;
    if (policy.nobody)
        return false;
    const RelationState effective = state;
    const bool friends = isFriend(effective);
    if (policy.friends)
        return friends;
    if (policy.followers && effective.follower)
        return true;
    if (policy.following && effective.following)
        return true;
    return false;
}

bool directMessageAllowed(const AudiencePolicy &policy,
                          const RelationState &state, bool allowlisted,
                          bool blocked)
{
    if (blocked)
        return false;
    return audienceAllows(policy, state, allowlisted);
}

bool commentAllowed(const AudiencePolicy &policy, const RelationState &state)
{
    return audienceAllows(policy, state, false);
}

bool validateFollowRecord(const FollowRecord &record, std::string &error)
{
    error.clear();
    if (record.action != "follow" && record.action != "unfollow") {
        error = "follow record action must be follow or unfollow";
        return false;
    }
    if (!validHexId(record.follower) || !validHexId(record.followee)) {
        error = "follow record identities must be 64 hex";
        return false;
    }
    if (canonicalLower(record.follower) == canonicalLower(record.followee)) {
        error = "follow record cannot target self";
        return false;
    }
    if (record.seq == 0) {
        error = "follow record sequence must be positive";
        return false;
    }
    if (record.issued_at == 0) {
        error = "follow record issued_at is required";
        return false;
    }
    return true;
}

std::string followRecordEnvelopeKind(const FollowRecord &record)
{
    return record.action == "unfollow" ? "peeria-unfollow-v1"
                                       : "peeria-follow-v1";
}

std::string followRecordPayloadJson(const FollowRecord &record)
{
    return "{\"v\":1,\"action\":" + json::quote(record.action) +
           ",\"follower\":" + json::quote(canonicalLower(record.follower)) +
           ",\"followee\":" + json::quote(canonicalLower(record.followee)) +
           ",\"seq\":" + std::to_string(record.seq) +
           ",\"issued_at\":" + std::to_string(record.issued_at) + "}";
}

bool parseFollowRecordPayloadJson(const std::string &payload,
                                  FollowRecord &out, std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "follow record payload must be a JSON object";
        return false;
    }
    FollowRecord r;
    r.action = canonicalLower(root.getString("action", ""));
    r.follower = canonicalLower(root.getString("follower", ""));
    r.followee = canonicalLower(root.getString("followee", ""));
    const long long seq = root.getInt("seq", 0);
    const long long issued = root.getInt("issued_at", 0);
    if (seq <= 0 || issued <= 0) {
        error = "follow record requires positive seq and issued_at";
        return false;
    }
    r.seq = static_cast<uint64_t>(seq);
    r.issued_at = static_cast<uint64_t>(issued);
    if (!validateFollowRecord(r, error))
        return false;
    out = std::move(r);
    return true;
}

bool verifyFollowEnvelopeJson(const std::string &raw_envelope, uint64_t now,
                              uint64_t skew_seconds, VerifiedFollowRecord &out,
                              std::string &error)
{
    error.clear();
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    json::Value root;
    if (!json::parse(raw_envelope, root) || !root.isObject()) {
        error = "follow proof must be a signed envelope JSON object";
        return false;
    }
    if (root.getInt("peeria_envelope", 0) != 1) {
        error = "invalid follow proof envelope version";
        return false;
    }
    const std::string kind = root.getString("kind", "");
    const std::string author = canonicalLower(root.getString("author", ""));
    const std::string root_pk = canonicalLower(root.getString("root_pk", ""));
    const std::string cert = root.getString("device_cert", "");
    const std::string payload_b64 = root.getString("payload", "");
    const std::string sig_alg = root.getString("sig_alg", "");
    const std::string sig_hex = canonicalLower(root.getString("sig", ""));
    if (!validHexId(author) || !validHexId(root_pk) || cert.empty() ||
        payload_b64.empty() || sig_alg.empty() || !catalog::isHex(sig_hex, 128)) {
        error = "follow proof envelope fields are incomplete";
        return false;
    }
    if (kind != "peeria-follow-v1" && kind != "peeria-unfollow-v1") {
        error = "follow proof envelope has unexpected kind";
        return false;
    }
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
    uint8_t *decoded = nullptr;
    size_t decoded_len = 0;
    if (p2pp_base64url_decode(payload_b64.c_str(), &decoded, &decoded_len) != 0 ||
        !decoded) {
        error = "follow proof payload encoding invalid";
        return false;
    }
    const std::string payload(reinterpret_cast<const char *>(decoded),
                              decoded_len);
    free(decoded);
    const char *reason = nullptr;
    if (!p2pp_envelope_verify_chain(
            kind.c_str(), author.c_str(), root_pk.c_str(), cert.c_str(),
            chain_ptrs.empty() ? nullptr : chain_ptrs.data(), chain_ptrs.size(),
            reinterpret_cast<const uint8_t *>(payload.data()), payload.size(),
            sig_alg.c_str(), sig_hex.c_str(), "message", now, skew_seconds,
            &reason)) {
        error = std::string("follow proof verification failed: ") +
                (reason ? reason : "signature");
        return false;
    }
    FollowRecord record;
    if (!parseFollowRecordPayloadJson(payload, record, error))
        return false;
    if (record.follower != author) {
        error = "follow proof author does not match follower";
        return false;
    }
    if (followRecordEnvelopeKind(record) != kind) {
        error = "follow proof kind does not match record action";
        return false;
    }
    if (record.issued_at > now + skew_seconds) {
        error = "follow proof issued_at is in the future";
        return false;
    }
    out.record = std::move(record);
    out.raw_envelope = raw_envelope;
    return true;
}

std::string mergeCommentProofsExtra(const std::string &extra,
                                    const std::vector<std::string> &proofs,
                                    std::string &error)
{
    error.clear();
    json::Value root;
    if (!extra.empty()) {
        if (!json::parse(extra, root) || !root.isObject()) {
            error = "comment extra metadata must be a JSON object";
            return std::string();
        }
    } else {
        root.type = json::Type::Object;
    }
    if (proofs.size() > kMaxCommentProofs) {
        error = "too many comment relation proofs";
        return std::string();
    }
    json::Value arr;
    arr.type = json::Type::Array;
    for (const std::string &proof : proofs) {
        if (proof.size() > 64 * 1024) {
            error = "comment relation proof is too large";
            return std::string();
        }
        json::Value v;
        v.type = json::Type::String;
        v.string = proof;
        arr.array.push_back(std::move(v));
    }
    if (!arr.array.empty())
        root.object["relation_proofs"] = std::move(arr);
    else
        root.object.erase("relation_proofs");
    return json::serialize(root);
}

bool parseCommentProofs(const std::string &extra,
                        std::vector<std::string> &proofs, std::string &error)
{
    error.clear();
    proofs.clear();
    if (extra.empty())
        return true;
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "comment extra metadata must be a JSON object";
        return false;
    }
    const json::Value *arr = root.get("relation_proofs");
    if (!arr)
        return true;
    if (!arr->isArray()) {
        error = "comment relation_proofs must be an array";
        return false;
    }
    if (arr->array.size() > kMaxCommentProofs) {
        error = "too many comment relation proofs";
        return false;
    }
    for (const json::Value &v : arr->array) {
        if (!v.isString() || v.string.empty() || v.string.size() > 64 * 1024) {
            error = "comment relation proof entries must be strings";
            return false;
        }
        proofs.push_back(v.string);
    }
    return true;
}

bool validateCommentProofsExtra(const std::string &extra, std::string &error)
{
    std::vector<std::string> proofs;
    return parseCommentProofs(extra, proofs, error);
}

bool verifyCommentPolicy(const AudiencePolicy &policy,
                         bool legacy_without_policy, const std::string &op,
                         const std::string &commenter,
                         const std::vector<std::string> &proof_envelopes,
                         uint64_t now, uint64_t skew_seconds,
                         FollowStateLookup lookup, void *lookup_ctx,
                         std::string &error)
{
    error.clear();
    if (!validHexId(op) || !validHexId(commenter)) {
        error = "invalid post author or commenter identity";
        return false;
    }
    if (canonicalLower(op) == canonicalLower(commenter))
        return true;
    if (legacy_without_policy || policy.anyone)
        return true;
    if (policy.nobody) {
        error = "post comments are disabled (audience nobody)";
        return false;
    }
    const std::string author = canonicalLower(op);
    const std::string author_commenter = canonicalLower(commenter);
    bool have_commenter_follows_author = false;
    bool have_author_follows_commenter = false;
    for (const std::string &raw : proof_envelopes) {
        VerifiedFollowRecord verified;
        std::string perr;
        if (!verifyFollowEnvelopeJson(raw, now, skew_seconds, verified, perr))
            continue;
        const FollowRecord &r = verified.record;
        if (r.action != "follow")
            continue;
        if (lookup) {
            FollowRecord latest;
            bool found = false;
            (void)lookup(lookup_ctx, r.follower, r.followee, latest, found);
            if (found) {
                if (latest.action != "follow" || latest.seq > r.seq)
                    continue; /* revoked or superseded */
            }
        }
        if (r.follower == author_commenter && r.followee == author)
            have_commenter_follows_author = true;
        if (r.follower == author && r.followee == author_commenter)
            have_author_follows_commenter = true;
    }
    bool ok = false;
    if (policy.friends)
        ok = have_commenter_follows_author && have_author_follows_commenter;
    else if (policy.followers)
        ok = have_commenter_follows_author;
    else if (policy.following)
        ok = have_author_follows_commenter;
    if (!ok) {
        error = "comment not allowed by post audience policy";
        return false;
    }
    return true;
}


namespace {

bool parseHexSetField(const json::Value &root, const char *key,
                      std::set<std::string> &out, std::string &error)
{
    out.clear();
    const json::Value *arr = root.get(key);
    if (!arr)
        return true;
    if (!arr->isArray()) {
        error = std::string(key) + " must be an array";
        return false;
    }
    for (const json::Value &v : arr->array) {
        if (!v.isString() || !validHexId(v.string)) {
            error = std::string(key) + " entries must be 64 hex ids";
            return false;
        }
        out.insert(canonicalLower(v.string));
    }
    return true;
}

} // namespace

bool parseModerationHooksJson(const std::string &raw, ModerationHooks &out,
                              std::string &error)
{
    error.clear();
    out = ModerationHooks();
    if (raw.empty())
        return true;
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "moderation hooks must be a JSON object";
        return false;
    }
    return parseHexSetField(root, "hidden_activity_ids",
                            out.hidden_activity_ids, error) &&
           parseHexSetField(root, "banned_authors", out.banned_authors,
                            error) &&
           parseHexSetField(root, "delegated_moderators",
                            out.delegated_moderators, error);
}

std::string moderationHooksToJson(const ModerationHooks &hooks)
{
    auto arr = [](const std::set<std::string> &items) {
        json::Value v;
        v.type = json::Type::Array;
        for (const std::string &item : items) {
            json::Value s;
            s.type = json::Type::String;
            s.string = item;
            v.array.push_back(std::move(s));
        }
        return v;
    };
    json::Value root;
    root.type = json::Type::Object;
    root.object["hidden_activity_ids"] = arr(hooks.hidden_activity_ids);
    root.object["banned_authors"] = arr(hooks.banned_authors);
    root.object["delegated_moderators"] = arr(hooks.delegated_moderators);
    return json::serialize(root);
}

bool moderationAllowsComment(const ModerationHooks &hooks,
                             const std::string &activity_id,
                             const std::string &author)
{
    if (!hooks.active())
        return true;
    if (hooks.hidden_activity_ids.count(canonicalLower(activity_id)))
        return false;
    if (hooks.banned_authors.count(canonicalLower(author)))
        return false;
    return true;
}

bool isDelegatedModerator(const ModerationHooks &hooks,
                          const std::string &moderator)
{
    return hooks.delegated_moderators.count(canonicalLower(moderator)) != 0;
}

} // namespace peer
} // namespace peeria
