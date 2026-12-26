#include "post_update.h"

#include "catalog_protocol.h"
#include "json.h"
#include "hashtags.h"
#include "moderation.h"

#include <algorithm>
#include <cctype>

namespace peeria {
namespace post {

namespace {

std::string lowerCopy(std::string s)
{
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool parseU64(const json::Value &root, const char *key, uint64_t &out)
{
    const json::Value *v = root.get(key);
    if (!v || !v->isNumber() || v->number < 0)
        return false;
    out = static_cast<uint64_t>(v->number);
    return true;
}

} // namespace

const char *postOverlayEnvelopeKind(const std::string &action)
{
    if (action == "update")
        return kUpdateEnvelopeKind;
    if (action == "retract")
        return kRetractEnvelopeKind;
    return "";
}

std::string postOverlayPayloadJson(const PostOverlayRecord &record)
{
    PostOverlayRecord canonical = record;
    canonical.action = lowerCopy(canonical.action);
    canonical.post_id = lowerCopy(canonical.post_id);
    canonical.author = lowerCopy(canonical.author);
    std::string out = "{\"v\":1,\"action\":" + json::quote(canonical.action) +
                      ",\"author\":" + json::quote(canonical.author) +
                      ",\"post_id\":" + json::quote(canonical.post_id) +
                      ",\"seq\":" + std::to_string(canonical.seq) +
                      ",\"issued_at\":" + std::to_string(canonical.issued_at);
    if (canonical.action == "update") {
        std::vector<std::string> tags;
        for (const std::string &raw : canonical.hashtags) {
            const std::string canon = hashtags::canonicalize(raw);
            if (!hashtags::isValidCanonical(canon))
                continue;
            if (std::find(tags.begin(), tags.end(), canon) == tags.end()) {
                if (tags.size() >= 32)
                    break;
                tags.push_back(canon);
            }
        }
        out += ",\"hashtags\":[";
        for (size_t i = 0; i < tags.size(); ++i) {
            if (i)
                out += ",";
            out += json::quote(tags[i]);
        }
        out += "],\"discoverable\":";
        out += canonical.discoverable ? "true" : "false";
        if (canonical.has_comment_policy) {
            out += ",\"comment_policy\":";
            out += json::quote(peer::audiencePolicyName(canonical.comment_policy));
        }
    } else {
        out += ",\"reason\":" + json::quote(canonical.reason);
    }
    out += "}";
    return out;
}

bool parsePostOverlayPayload(const std::string &kind, const std::string &payload,
                             PostOverlayRecord &out, std::string &error)
{
    error.clear();
    const std::string expected_action =
        kind == kUpdateEnvelopeKind ? "update"
        : kind == kRetractEnvelopeKind ? "retract"
                                       : "";
    if (expected_action.empty()) {
        error = "unsupported post overlay envelope kind";
        return false;
    }
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "post overlay payload must be a JSON object";
        return false;
    }
    PostOverlayRecord record;
    record.action = lowerCopy(root.getString("action", ""));
    if (record.action != expected_action) {
        error = "post overlay action does not match envelope kind";
        return false;
    }
    record.author = lowerCopy(root.getString("author", ""));
    record.post_id = lowerCopy(root.getString("post_id", ""));
    if (!catalog::isHex(record.author, 64) ||
        !catalog::isHex(record.post_id, 64)) {
        error = "post overlay author/post_id must be 64 hex";
        return false;
    }
    if (!parseU64(root, "seq", record.seq) || record.seq == 0 ||
        !parseU64(root, "issued_at", record.issued_at) ||
        record.issued_at == 0) {
        error = "post overlay requires seq and issued_at";
        return false;
    }
    if (record.action == "update") {
        if (const json::Value *tags = root.get("hashtags")) {
            if (!tags->isArray()) {
                error = "post overlay hashtags must be an array";
                return false;
            }
            for (const json::Value &v : tags->array) {
                if (!v.isString()) {
                    error = "post overlay hashtags must be strings";
                    return false;
                }
                const std::string canon = hashtags::canonicalize(v.string);
                if (!hashtags::isValidCanonical(canon)) {
                    error = "invalid post overlay hashtag";
                    return false;
                }
                if (std::find(record.hashtags.begin(), record.hashtags.end(),
                              canon) == record.hashtags.end()) {
                    if (record.hashtags.size() >= 32)
                        break;
                    record.hashtags.push_back(canon);
                }
            }
        }
        if (const json::Value *d = root.get("discoverable")) {
            if (!d->isBool()) {
                error = "post overlay discoverable must be a boolean";
                return false;
            }
            record.discoverable = d->boolean;
        }
        if (const json::Value *cp = root.get("comment_policy")) {
            if (!cp->isString()) {
                error = "post overlay comment_policy must be a string";
                return false;
            }
            peer::AudiencePolicy policy;
            if (!peer::parseAudiencePolicyName(cp->string, policy, error))
                return false;
            record.has_comment_policy = true;
            record.comment_policy = policy;
        }
        if (record.discoverable && record.hashtags.empty()) {
            error = "discoverable post update requires at least one hashtag";
            return false;
        }
    } else {
        record.reason = root.getString("reason", "");
        if (record.reason.size() > 280)
            record.reason.resize(280);
    }
    out = std::move(record);
    return true;
}

bool verifyPostOverlayEnvelope(const std::string &raw_envelope, uint64_t now,
                               uint64_t skew_seconds, PostOverlayRecord &out,
                               std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw_envelope, root) || !root.isObject()) {
        error = "post overlay record must be a signed envelope JSON object";
        return false;
    }
    const std::string kind = root.getString("kind", "");
    if (kind != kUpdateEnvelopeKind && kind != kRetractEnvelopeKind) {
        error = "signed envelope kind mismatch";
        return false;
    }
    moderation::VerifiedEnvelope env;
    if (!moderation::verifySignedEnvelopeJson(raw_envelope, kind.c_str(), now,
                                              skew_seconds, env, error))
        return false;
    PostOverlayRecord record;
    if (!parsePostOverlayPayload(kind, env.payload, record, error))
        return false;
    if (record.author != env.author) {
        error = "post overlay author does not match signer";
        return false;
    }
    if (record.issued_at > now + skew_seconds) {
        error = "post overlay issued_at is in the future";
        return false;
    }
    out = std::move(record);
    return true;
}

} // namespace post
} // namespace peeria
