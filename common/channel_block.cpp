#include "channel_block.h"

#include "catalog_protocol.h"
#include "hashtags.h"
#include "json.h"
#include "moderation.h"

namespace peeria {
namespace channel {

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

std::string blockPayloadJson(const ChannelBlockRecord &record)
{
    ChannelBlockRecord canonical = record;
    canonical.owner = lowerCopy(canonical.owner);
    canonical.action = lowerCopy(canonical.action);
    canonical.target_type = lowerCopy(canonical.target_type);
    canonical.target = canonical.target_type == "tag"
        ? hashtags::canonicalize(canonical.target)
        : lowerCopy(canonical.target);
    return "{\"v\":1,\"owner\":" + json::quote(canonical.owner) +
           ",\"action\":" + json::quote(canonical.action) +
           ",\"target_type\":" + json::quote(canonical.target_type) +
           ",\"target\":" + json::quote(canonical.target) +
           ",\"seq\":" + std::to_string(canonical.seq) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) + "}";
}

bool parseBlockPayload(const std::string &payload, ChannelBlockRecord &out,
                       std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "channel block payload must be a JSON object";
        return false;
    }
    ChannelBlockRecord r;
    r.owner = lowerCopy(root.getString("owner", ""));
    r.action = lowerCopy(root.getString("action", ""));
    r.target_type = lowerCopy(root.getString("target_type", ""));
    const std::string raw_target = root.getString("target", "");
    if (!catalog::isHex(r.owner, 64)) {
        error = "channel block owner must be 64 hex";
        return false;
    }
    if (r.action != "block" && r.action != "unblock") {
        error = "channel block action must be block or unblock";
        return false;
    }
    if (r.target_type != "tag" && r.target_type != "author") {
        error = "channel block target_type must be tag or author";
        return false;
    }
    if (r.target_type == "tag") {
        r.target = hashtags::canonicalize(raw_target);
        if (!hashtags::isValidCanonical(r.target)) {
            error = "channel block tag target is invalid";
            return false;
        }
    } else {
        r.target = lowerCopy(raw_target);
        if (!catalog::isHex(r.target, 64)) {
            error = "channel block author target must be 64 hex";
            return false;
        }
        if (r.target == r.owner) {
            error = "channel block cannot target self";
            return false;
        }
    }
    if (!parseU64(root, "seq", r.seq) || r.seq == 0 ||
        !parseU64(root, "issued_at", r.issued_at) || r.issued_at == 0) {
        error = "channel block requires seq and issued_at";
        return false;
    }
    out = std::move(r);
    return true;
}

bool verifyBlockEnvelope(const std::string &raw_envelope, uint64_t now,
                         uint64_t skew_seconds, ChannelBlockRecord &out,
                         std::string &error)
{
    error.clear();
    moderation::VerifiedEnvelope env;
    if (!moderation::verifySignedEnvelopeJson(raw_envelope, kBlockEnvelopeKind,
                                              now, skew_seconds, env, error))
        return false;
    ChannelBlockRecord record;
    if (!parseBlockPayload(env.payload, record, error))
        return false;
    if (record.owner != env.author) {
        error = "channel block owner does not match signer";
        return false;
    }
    if (record.issued_at > now + skew_seconds) {
        error = "channel block issued_at is in the future";
        return false;
    }
    out = std::move(record);
    return true;
}

} // namespace channel
} // namespace peeria
