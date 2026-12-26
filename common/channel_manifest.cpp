#include "channel_manifest.h"

#include "catalog_protocol.h"
#include "hashtags.h"
#include "json.h"
#include "moderation.h"

#include <algorithm>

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

std::string trimCopy(std::string s)
{
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' ||
                            s[b] == '\r'))
        ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' ||
                     s[e - 1] == '\n' || s[e - 1] == '\r'))
        --e;
    return s.substr(b, e - b);
}

} // namespace

std::string manifestPayloadJson(const ChannelManifest &manifest)
{
    ChannelManifest canonical = manifest;
    canonical.owner = lowerCopy(canonical.owner);
    canonical.tag = hashtags::canonicalize(canonical.tag);
    canonical.title = trimCopy(canonical.title);
    canonical.description = trimCopy(canonical.description);
    canonical.rules = trimCopy(canonical.rules);
    std::vector<std::string> moderators;
    for (const std::string &raw : canonical.moderators) {
        const std::string pk = lowerCopy(raw);
        if (!catalog::isHex(pk, 64) || pk == canonical.owner)
            continue;
        if (std::find(moderators.begin(), moderators.end(), pk) ==
            moderators.end()) {
            if (moderators.size() >= 32)
                break;
            moderators.push_back(pk);
        }
    }
    std::string out = "{\"v\":1,\"owner\":" + json::quote(canonical.owner) +
                      ",\"tag\":" + json::quote(canonical.tag) +
                      ",\"title\":" + json::quote(canonical.title) +
                      ",\"description\":" + json::quote(canonical.description) +
                      ",\"rules\":" + json::quote(canonical.rules) +
                      ",\"moderators\":[";
    for (size_t i = 0; i < moderators.size(); ++i) {
        if (i)
            out += ",";
        out += json::quote(moderators[i]);
    }
    out += "],\"seq\":" + std::to_string(canonical.seq) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) + "}";
    return out;
}

bool parseManifestPayload(const std::string &payload, ChannelManifest &out,
                          std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "channel manifest payload must be a JSON object";
        return false;
    }
    ChannelManifest m;
    m.owner = lowerCopy(root.getString("owner", ""));
    if (!catalog::isHex(m.owner, 64)) {
        error = "channel manifest owner must be 64 hex";
        return false;
    }
    m.tag = hashtags::canonicalize(root.getString("tag", ""));
    if (!hashtags::isValidCanonical(m.tag)) {
        error = "channel manifest tag is invalid";
        return false;
    }
    m.title = trimCopy(root.getString("title", ""));
    m.description = trimCopy(root.getString("description", ""));
    m.rules = trimCopy(root.getString("rules", ""));
    if (m.title.empty() || m.title.size() > 120) {
        error = "channel manifest title is required (max 120 bytes)";
        return false;
    }
    if (m.description.size() > 1000) {
        error = "channel manifest description is too long";
        return false;
    }
    if (m.rules.size() > 2000) {
        error = "channel manifest rules are too long";
        return false;
    }
    if (const json::Value *mods = root.get("moderators")) {
        if (!mods->isArray()) {
            error = "channel manifest moderators must be an array";
            return false;
        }
        for (const json::Value &v : mods->array) {
            if (!v.isString()) {
                error = "channel manifest moderator entries must be strings";
                return false;
            }
            const std::string pk = lowerCopy(v.string);
            if (!catalog::isHex(pk, 64)) {
                error = "channel manifest moderator must be 64 hex";
                return false;
            }
            if (pk == m.owner)
                continue;
            if (std::find(m.moderators.begin(), m.moderators.end(), pk) ==
                m.moderators.end()) {
                if (m.moderators.size() >= 32)
                    break;
                m.moderators.push_back(pk);
            }
        }
    }
    if (!parseU64(root, "seq", m.seq) || m.seq == 0 ||
        !parseU64(root, "issued_at", m.issued_at) || m.issued_at == 0) {
        error = "channel manifest requires seq and issued_at";
        return false;
    }
    out = std::move(m);
    return true;
}

bool verifyManifestEnvelope(const std::string &raw_envelope, uint64_t now,
                            uint64_t skew_seconds, ChannelManifest &out,
                            std::string &error)
{
    error.clear();
    moderation::VerifiedEnvelope env;
    if (!moderation::verifySignedEnvelopeJson(raw_envelope,
                                              kManifestEnvelopeKind, now,
                                              skew_seconds, env, error))
        return false;
    ChannelManifest manifest;
    if (!parseManifestPayload(env.payload, manifest, error))
        return false;
    if (manifest.owner != env.author) {
        error = "channel manifest owner does not match signer";
        return false;
    }
    if (manifest.issued_at > now + skew_seconds) {
        error = "channel manifest issued_at is in the future";
        return false;
    }
    out = std::move(manifest);
    return true;
}

bool manifestModeratorAuthorized(const ChannelManifest &manifest,
                                 const std::string &actor)
{
    const std::string pk = lowerCopy(actor);
    if (pk == manifest.owner)
        return true;
    if (!catalog::isHex(pk, 64))
        return false;
    return std::find(manifest.moderators.begin(), manifest.moderators.end(),
                     pk) != manifest.moderators.end();
}

bool validActionName(const std::string &action)
{
    return action == "hide_post" || action == "unhide_post" ||
           action == "ban_author" || action == "unban_author";
}

std::string actionPayloadJson(const ChannelAction &action)
{
    ChannelAction canonical = action;
    canonical.action = lowerCopy(canonical.action);
    canonical.channel_tag = hashtags::canonicalize(canonical.channel_tag);
    canonical.owner = lowerCopy(canonical.owner);
    canonical.actor = lowerCopy(canonical.actor);
    canonical.post_id = lowerCopy(canonical.post_id);
    canonical.target_author = lowerCopy(canonical.target_author);
    return "{\"v\":1,\"action\":" + json::quote(canonical.action) +
           ",\"channel_tag\":" + json::quote(canonical.channel_tag) +
           ",\"owner\":" + json::quote(canonical.owner) +
           ",\"actor\":" + json::quote(canonical.actor) +
           ",\"post_id\":" + json::quote(canonical.post_id) +
           ",\"target_author\":" + json::quote(canonical.target_author) +
           ",\"manifest\":" + json::quote(canonical.manifest) +
           ",\"issued_at\":" + std::to_string(canonical.issued_at) +
           ",\"seq\":" + std::to_string(canonical.seq) + "}";
}

bool parseActionPayload(const std::string &payload, ChannelAction &out,
                        std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "channel action payload must be a JSON object";
        return false;
    }
    ChannelAction a;
    a.action = lowerCopy(root.getString("action", ""));
    a.channel_tag = hashtags::canonicalize(root.getString("channel_tag", ""));
    a.owner = lowerCopy(root.getString("owner", ""));
    a.actor = lowerCopy(root.getString("actor", ""));
    a.post_id = lowerCopy(root.getString("post_id", ""));
    a.target_author = lowerCopy(root.getString("target_author", ""));
    a.manifest = root.getString("manifest", "");
    if (!validActionName(a.action)) {
        error = "unsupported channel action";
        return false;
    }
    if (!hashtags::isValidCanonical(a.channel_tag)) {
        error = "channel action tag is invalid";
        return false;
    }
    if (!catalog::isHex(a.owner, 64) || !catalog::isHex(a.actor, 64)) {
        error = "channel action owner/actor must be 64 hex";
        return false;
    }
    if (!parseU64(root, "issued_at", a.issued_at) || a.issued_at == 0 ||
        !parseU64(root, "seq", a.seq) || a.seq == 0) {
        error = "channel action requires issued_at and seq";
        return false;
    }
    if (a.action == "hide_post" || a.action == "unhide_post") {
        if (!catalog::isHex(a.post_id, 64)) {
            error = "post channel action requires 64-hex post_id";
            return false;
        }
        if (!a.target_author.empty()) {
            error = "post channel action cannot carry target_author";
            return false;
        }
    } else {
        if (!catalog::isHex(a.target_author, 64)) {
            error = "author channel action requires 64-hex target_author";
            return false;
        }
        if (!a.post_id.empty()) {
            error = "author channel action cannot carry post_id";
            return false;
        }
        if (a.target_author == a.owner || a.target_author == a.actor) {
            error = "channel action cannot target owner or actor";
            return false;
        }
    }
    if (a.manifest.size() > 16384) {
        error = "channel action manifest proof is too large";
        return false;
    }
    out = std::move(a);
    return true;
}

bool verifyActionEnvelope(const std::string &raw_envelope, uint64_t now,
                          uint64_t skew_seconds, ChannelAction &out,
                          ChannelManifest *manifest_out, std::string &error)
{
    error.clear();
    moderation::VerifiedEnvelope env;
    if (!moderation::verifySignedEnvelopeJson(raw_envelope,
                                              kActionEnvelopeKind, now,
                                              skew_seconds, env, error))
        return false;
    ChannelAction action;
    if (!parseActionPayload(env.payload, action, error))
        return false;
    if (action.actor != env.author) {
        error = "channel action actor does not match signer";
        return false;
    }
    if (action.issued_at > now + skew_seconds) {
        error = "channel action issued_at is in the future";
        return false;
    }
    ChannelManifest verified_manifest;
    bool has_manifest = false;
    if (!action.manifest.empty()) {
        if (!verifyManifestEnvelope(action.manifest, now, skew_seconds,
                                    verified_manifest, error))
            return false;
        if (verified_manifest.owner != action.owner ||
            verified_manifest.tag != action.channel_tag) {
            error = "channel action manifest does not match owner/tag";
            return false;
        }
        has_manifest = true;
    }
    if (action.actor != action.owner) {
        if (!has_manifest) {
            error = "delegated channel action requires manifest proof";
            return false;
        }
        if (!manifestModeratorAuthorized(verified_manifest, action.actor)) {
            error = "channel action actor is not a listed moderator";
            return false;
        }
    }
    if (manifest_out && has_manifest)
        *manifest_out = verified_manifest;
    out = std::move(action);
    return true;
}

} // namespace channel
} // namespace peeria
