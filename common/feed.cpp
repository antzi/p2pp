#include "feed.h"
#include "hashtags.h"
#include "collection.h"
#include "json.h"
#include "live_events.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>

namespace peeria {
namespace catalog {

const char *feedEntryCapability(const std::string &kind)
{
    if (kind == "reaction")
        return "react";
    if (kind == "profile")
        return "profile";
    if (kind == "live_state")
        return "live";
    if (kind == "comment")
        return "post";
    return "post";
}

static std::string lowerText(std::string text)
{
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

static std::string trimText(const std::string &text)
{
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

static bool parseContactShareFields(const json::Value &root,
                                    ContactShareInfo &out,
                                    std::string &error)
{
    error.clear();
    out = ContactShareInfo();
    if (!root.isObject()) {
        error = "contact_share extra must be a JSON object";
        return false;
    }
    out.subject = lowerText(root.getString("subject", ""));
    if (!isHex(out.subject, 64)) {
        error = "contact_share subject must be 64 hex";
        return false;
    }
    out.referenced_author = lowerText(root.getString("referenced_author", ""));
    if (out.referenced_author.empty())
        out.referenced_author = out.subject;
    if (!isHex(out.referenced_author, 64) ||
        out.referenced_author != out.subject) {
        error = "contact_share referenced_author must match subject";
        return false;
    }
    out.profile_entry_id = lowerText(root.getString("profile_entry_id", ""));
    if (!out.profile_entry_id.empty() &&
        !isHex(out.profile_entry_id, 64)) {
        error = "contact_share profile_entry_id must be 64 hex";
        return false;
    }
    out.note = root.getString("note", "");
    if (out.note.size() > 511) {
        error = "contact_share note is too long";
        return false;
    }
    out.via = lowerText(root.getString("via", ""));
    if (!out.via.empty() && !isHex(out.via, 64)) {
        error = "contact_share via must be 64 hex";
        return false;
    }
    out.device_directory = root.getString("device_directory", "");
    if (out.device_directory.size() > 64 * 1024) {
        error = "contact_share device_directory is too large";
        return false;
    }
    return true;
}

bool parseContactShareExtra(const std::string &extra, ContactShareInfo &out,
                            std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "contact_share extra must be a JSON object";
        return false;
    }
    return parseContactShareFields(root, out, error);
}

std::string buildContactShareExtra(const ContactShareInfo &info)
{
    std::string subject = lowerText(info.subject);
    std::string referenced = lowerText(info.referenced_author);
    if (referenced.empty())
        referenced = subject;
    std::string out = "{\"subject\":" + json::quote(subject) +
                      ",\"referenced_author\":" + json::quote(referenced);
    if (!info.profile_entry_id.empty())
        out += ",\"profile_entry_id\":" +
               json::quote(lowerText(info.profile_entry_id));
    if (!info.note.empty())
        out += ",\"note\":" + json::quote(info.note);
    if (!info.via.empty())
        out += ",\"via\":" + json::quote(lowerText(info.via));
    if (!info.device_directory.empty())
        out += ",\"device_directory\":" + json::quote(info.device_directory);
    out += "}";
    return out;
}

std::string buildContactSharePayload(const ContactShareInfo &info,
                                     uint64_t issued_at,
                                     const std::string &profile_entry_raw)
{
    std::string subject = lowerText(info.subject);
    std::string referenced = lowerText(info.referenced_author);
    if (referenced.empty())
        referenced = subject;
    std::string out = "{\"peeria_contact_share\":1,\"subject\":" +
                      json::quote(subject) +
                      ",\"referenced_author\":" + json::quote(referenced) +
                      ",\"issued_at\":" + std::to_string(issued_at);
    if (!info.profile_entry_id.empty())
        out += ",\"profile_entry_id\":" +
               json::quote(lowerText(info.profile_entry_id));
    if (!info.note.empty())
        out += ",\"note\":" + json::quote(info.note);
    if (!info.via.empty())
        out += ",\"via\":" + json::quote(lowerText(info.via));
    if (!profile_entry_raw.empty())
        out += ",\"profile_entry\":" + json::quote(profile_entry_raw);
    if (!info.device_directory.empty())
        out += ",\"device_directory\":" + json::quote(info.device_directory);
    out += "}";
    return out;
}

bool parseContactSharePayload(const std::string &payload,
                              ContactShareInfo &info, uint64_t &issued_at,
                              std::string &profile_entry_raw,
                              std::string &error)
{
    error.clear();
    issued_at = 0;
    profile_entry_raw.clear();
    info = ContactShareInfo();
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        error = "contact share payload must be a JSON object";
        return false;
    }
    if (root.getInt("peeria_contact_share", 0) != 1) {
        error = "unsupported contact share payload";
        return false;
    }
    if (!parseContactShareFields(root, info, error))
        return false;
    const long long issued = root.getInt("issued_at", 0);
    if (issued < 0) {
        error = "contact share issued_at is invalid";
        return false;
    }
    issued_at = static_cast<uint64_t>(issued);
    profile_entry_raw = root.getString("profile_entry", "");
    if (profile_entry_raw.size() > 256 * 1024) {
        error = "contact share profile_entry is too large";
        return false;
    }
    return true;
}

bool parseProfileEntryName(const std::string &extra, std::string &name,
                           std::string &error)
{
    error.clear();
    name.clear();
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "profile extra must be a JSON object";
        return false;
    }
    name = trimText(root.getString("name", ""));
    if (name.empty() || name.size() > 256) {
        error = "profile name is missing or too long";
        name.clear();
        return false;
    }
    return true;
}

bool parsePostMetadataExtra(const std::string &extra, PostMetadata &out,
                            std::string &error)
{
    error.clear();
    out = PostMetadata();
    if (extra.empty())
        return true;
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "post extra must be a JSON object";
        return false;
    }
    if (const json::Value *tags = root.get("hashtags")) {
        if (!tags->isArray()) {
            error = "post hashtags must be an array";
            return false;
        }
        for (const json::Value &v : tags->array) {
            if (!v.isString()) {
                error = "post hashtag entries must be strings";
                return false;
            }
            std::string canon = hashtags::canonicalize(v.string);
            if (!hashtags::isValidCanonical(canon)) {
                error = "invalid post hashtag";
                return false;
            }
            if (std::find(out.hashtags.begin(), out.hashtags.end(), canon) ==
                out.hashtags.end()) {
                if (out.hashtags.size() >= 32) break;
                out.hashtags.push_back(std::move(canon));
            }
        }
    }
    if (root.has("discoverable")) {
        out.has_discoverable = true;
        out.discoverable = root.getBool("discoverable", false);
    }
    if (const json::Value *cp = root.get("comment_policy")) {
        peer::AudiencePolicy policy;
        if (!peer::parseAudiencePolicyValue(*cp, policy, error))
            return false;
        out.has_comment_policy = true;
        out.comment_policy = policy;
    }
    return true;
}

std::string mergePostMetadataExtra(const std::string &extra,
                                   const std::vector<std::string> &hashtags_in,
                                   bool has_discoverable, bool discoverable,
                                   std::string &error,
                                   const std::string &comment_policy)
{
    error.clear();
    json::Value root;
    if (!extra.empty()) {
        if (!json::parse(extra, root) || !root.isObject()) {
            error = "post extra must be a JSON object";
            return std::string();
        }
    } else {
        root.type = json::Type::Object;
    }
    std::vector<std::string> tags;
    for (const std::string &raw : hashtags_in) {
        std::string canon = hashtags::canonicalize(raw);
        if (!hashtags::isValidCanonical(canon)) {
            error = "invalid post hashtag";
            return std::string();
        }
        if (std::find(tags.begin(), tags.end(), canon) == tags.end()) {
            if (tags.size() >= 32) break;
            tags.push_back(std::move(canon));
        }
    }
    if (!tags.empty()) {
        json::Value arr;
        arr.type = json::Type::Array;
        for (const std::string &tag : tags) {
            json::Value v;
            v.type = json::Type::String;
            v.string = tag;
            arr.array.push_back(std::move(v));
        }
        root.object["hashtags"] = std::move(arr);
    } else if (root.object.count("hashtags")) {
        root.object.erase("hashtags");
    }
    if (has_discoverable) {
        json::Value b;
        b.type = json::Type::Bool;
        b.boolean = discoverable;
        root.object["discoverable"] = std::move(b);
    }
    if (!comment_policy.empty()) {
        peer::AudiencePolicy policy;
        if (!peer::parseAudiencePolicyName(comment_policy, policy, error))
            return std::string();
        json::Value sval;
        sval.type = json::Type::String;
        sval.string = peer::audiencePolicyName(policy);
        root.object["comment_policy"] = std::move(sval);
    } else if (root.has("comment_policy")) {
        /* Re-validate any comment policy already present so malformed extras
           cannot be published/signed. */
        peer::AudiencePolicy policy;
        if (!peer::parseAudiencePolicyValue(*root.get("comment_policy"),
                                            policy, error))
            return std::string();
    }
    return json::serialize(root);
}

static bool validateCommentExtra(const std::string &extra, std::string &error)
{
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "comment entry requires JSON extra metadata";
        return false;
    }
    const std::string post_id = root.getString("post_id", "");
    const std::string parent_id = root.getString("parent_id", "");
    if (!isHex(post_id, 64)) {
        error = "comment post_id must be 64 hex";
        return false;
    }
    if (!parent_id.empty() && !isHex(parent_id, 64)) {
        error = "comment parent_id must be empty or 64 hex";
        return false;
    }
    return true;
}

std::string genesisFeedHash()
{
    return std::string(64, '0');
}

std::string feedEntryPayload(const FeedEntry &e)
{
    std::string out = "peeria-feed-entry-v1\n";
    appendField(out, static_cast<int>(e.version));
    appendField(out, e.kind);
    appendField(out, e.author);
    appendField(out, e.seq);
    appendField(out, e.ts);
    appendField(out, e.text);
    appendField(out, static_cast<uint64_t>(e.media.size()));
    for (const FeedMediaRef &m : e.media) {
        appendField(out, m.collection);
        appendField(out, m.path);
        appendField(out, m.name);
        appendField(out, m.size);
        appendField(out, m.mime);
        appendField(out, m.kind);
    }
    appendField(out, e.repost_of);
    appendField(out, e.extra);
    return out;
}

std::string computeFeedEntryId(const FeedEntry &e)
{
    return sha256Hex(feedEntryPayload(e));
}

bool prepareFeedEntry(FeedEntry &entry, std::string &signing_bytes,
                      std::string &error)
{
    error.clear();
    signing_bytes.clear();
    entry.version = 1;
    if (entry.kind.empty() || entry.kind.size() > 32) {
        error = "invalid feed entry kind";
        return false;
    }
    if (!isHex(entry.author, 64)) {
        error = "feed entry author must be 32-byte hex identity";
        return false;
    }
    if (entry.seq == 0) {
        error = "feed entry sequence must be positive";
        return false;
    }
    if (entry.ts == 0) {
        error = "feed entry timestamp is missing";
        return false;
    }
    if (entry.text.size() > 256 * 1024 || entry.extra.size() > 256 * 1024) {
        error = "feed entry payload is too large";
        return false;
    }
    if (entry.media.size() > 1024) {
        error = "feed entry has too many media references";
        return false;
    }
    for (const FeedMediaRef &m : entry.media) {
        if (!isHex(m.collection, 64)) {
            error = "media reference collection id must be 64 hex";
            return false;
        }
        if (!isSafeCollectionPath(m.path)) {
            error = "media reference has unsafe path: " + m.path;
            return false;
        }
        if (m.name.empty() || m.name.size() > 512 || m.mime.size() > 128 ||
            m.kind.size() > 32) {
            error = "invalid media reference metadata";
            return false;
        }
    }
    if (!isHex(entry.auth.root_pk, 64) || !isHex(entry.auth.device_pk, 64) ||
        entry.auth.device_cert.empty()) {
        error = "feed entry auth fields are incomplete";
        return false;
    }
    if (entry.repost_of.size() > 256) {
        error = "repost reference is too long";
        return false;
    }
    if (entry.kind == "comment") {
        if (entry.text.empty() && entry.media.empty()) {
            error = "comment requires text or media";
            return false;
        }
        if (!validateCommentExtra(entry.extra, error))
            return false;
    }
    if (entry.kind == "contact_share") {
        ContactShareInfo info;
        if (!parseContactShareExtra(entry.extra, info, error))
            return false;
    }
    if (entry.kind == "post" || entry.kind == "repost" || entry.kind.empty()) {
        PostMetadata meta;
        if (!entry.extra.empty() && !parsePostMetadataExtra(entry.extra, meta, error))
            return false;
        live::LiveConfig live_cfg;
        bool live_present = false;
        if (!live::parseLiveConfigExtra(entry.extra, live_cfg, live_present,
                                        error))
            return false;
    }
    if (entry.kind == "live_state") {
        if (!entry.text.empty() || !entry.media.empty() ||
            !entry.repost_of.empty()) {
            error = "live_state entry cannot carry text or media";
            return false;
        }
        live::LiveStateRecord record;
        bool present = false;
        if (!live::parseLiveStateExtra(entry.extra, record, present, error))
            return false;
        if (!present) {
            error = "live_state entry is missing live_state metadata";
            return false;
        }
        if (record.author != lowerText(entry.author)) {
            error = "live_state author must match feed entry author";
            return false;
        }
    }
    entry.id = computeFeedEntryId(entry);
    const std::string payload = feedEntryPayload(entry);
    entry.auth.sig.clear();
    return envelopeSigningBytes("peeria-feed-entry-v1", payload, entry.author,
                                entry.auth.root_pk, entry.auth.device_pk,
                                entry.auth.device_cert, entry.auth.root_chain,
                                signing_bytes, error);
}

bool buildFeedEntry(FeedEntry &entry, const uint8_t signing_sk[64],
                    std::string &error)
{
    std::string signing_bytes;
    if (!prepareFeedEntry(entry, signing_bytes, error))
        return false;
    return signBytesDetached(signing_bytes, signing_sk, entry.auth.sig, error);
}

std::string buildFeedEntryJson(const FeedEntry &entry)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"feed_entry\",\"kind\":"
        << json::quote(entry.kind)
        << ",\"id\":" << json::quote(entry.id)
        << ",\"author\":" << json::quote(entry.author)
        << ",\"root_pk\":" << json::quote(entry.auth.root_pk)
        << ",\"device_pk\":" << json::quote(entry.auth.device_pk)
        << ",\"device_cert\":" << json::quote(entry.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : entry.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"seq\":" << entry.seq
        << ",\"ts\":" << entry.ts
        << ",\"text\":" << json::quote(entry.text)
        << ",\"media\":[";
    first = true;
    for (const FeedMediaRef &m : entry.media) {
        if (!first) out << ",";
        first = false;
        out << "{\"collection\":" << json::quote(m.collection)
            << ",\"path\":" << json::quote(m.path)
            << ",\"name\":" << json::quote(m.name)
            << ",\"size\":" << m.size
            << ",\"mime\":" << json::quote(m.mime)
            << ",\"kind\":" << json::quote(m.kind) << "}";
    }
    out << "],\"repost_of\":" << json::quote(entry.repost_of)
        << ",\"extra\":" << json::quote(entry.extra)
        << ",\"sig\":" << json::quote(entry.auth.sig) << "}\n";
    return out.str();
}

bool parseFeedEntryJson(const std::string &raw, FeedEntry &out,
                        std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "invalid feed entry JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("type", "") != "feed_entry") {
        error = "unsupported feed entry format";
        return false;
    }
    FeedEntry e;
    e.version = 1;
    e.kind = root.getString("kind", "");
    e.id = root.getString("id", "");
    e.author = root.getString("author", "");
    e.auth.root_pk = root.getString("root_pk", "");
    e.auth.device_pk = root.getString("device_pk", "");
    e.auth.device_cert = root.getString("device_cert", "");
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    e.auth.root_chain.push_back(v.string);
        }
    }
    e.seq = static_cast<uint64_t>(root.getInt("seq", 0));
    e.ts = static_cast<uint64_t>(root.getInt("ts", 0));
    e.text = root.getString("text", "");
    e.repost_of = root.getString("repost_of", "");
    e.extra = root.getString("extra", "");
    e.auth.sig = root.getString("sig", "");
    const json::Value *media = root.get("media");
    if (media && media->isArray()) {
        for (const json::Value &mv : media->array) {
            if (!mv.isObject()) {
                error = "feed media reference is not an object";
                return false;
            }
            FeedMediaRef m;
            m.collection = mv.getString("collection", "");
            m.path = mv.getString("path", "");
            m.name = mv.getString("name", "");
            m.size = static_cast<uint64_t>(mv.getInt("size", 0));
            m.mime = mv.getString("mime", "");
            m.kind = mv.getString("kind", "");
            e.media.push_back(std::move(m));
        }
    }
    if (e.kind.empty() || e.kind.size() > 32 || !isHex(e.author, 64) ||
        e.seq == 0 || e.ts == 0) {
        error = "feed entry is missing required fields";
        return false;
    }
    for (const FeedMediaRef &m : e.media) {
        if (!isHex(m.collection, 64) || !isSafeCollectionPath(m.path) ||
            m.name.empty()) {
            error = "feed entry has invalid media reference";
            return false;
        }
    }
    if (e.text.size() > 256 * 1024 || e.extra.size() > 256 * 1024 ||
        e.media.size() > 1024 || e.repost_of.size() > 256) {
        error = "feed entry exceeds size limits";
        return false;
    }
    if (e.id != computeFeedEntryId(e)) {
        error = "feed entry id does not match canonical payload";
        return false;
    }
    out = std::move(e);
    return true;
}

bool verifyFeedEntry(const FeedEntry &entry, uint64_t now,
                     uint64_t skew_seconds, std::string &error)
{
    error.clear();
    if (entry.version != 1 || entry.kind.empty() || !isHex(entry.author, 64) ||
        entry.seq == 0 || entry.ts == 0 || entry.text.size() > 256 * 1024 ||
        entry.extra.size() > 256 * 1024 || entry.media.size() > 1024) {
        error = "feed entry is malformed";
        return false;
    }
    if (entry.kind == "comment") {
        if (entry.text.empty() && entry.media.empty()) {
            error = "comment requires text or media";
            return false;
        }
        if (!validateCommentExtra(entry.extra, error))
            return false;
    }
    if (entry.kind == "contact_share") {
        ContactShareInfo info;
        if (!parseContactShareExtra(entry.extra, info, error))
            return false;
    }
    if (entry.kind == "post" || entry.kind == "repost" || entry.kind.empty()) {
        live::LiveConfig live_cfg;
        bool live_present = false;
        if (!live::parseLiveConfigExtra(entry.extra, live_cfg, live_present,
                                        error))
            return false;
    }
    if (entry.kind == "live_state") {
        if (!entry.text.empty() || !entry.media.empty() ||
            !entry.repost_of.empty()) {
            error = "live_state entry cannot carry text or media";
            return false;
        }
        live::LiveStateRecord record;
        bool present = false;
        if (!live::parseLiveStateExtra(entry.extra, record, present, error))
            return false;
        if (!present) {
            error = "live_state entry is missing live_state metadata";
            return false;
        }
        if (record.author != lowerText(entry.author)) {
            error = "live_state author must match feed entry author";
            return false;
        }
    }
    if (entry.id != computeFeedEntryId(entry)) {
        error = "feed entry id mismatch";
        return false;
    }
    for (const FeedMediaRef &m : entry.media) {
        if (!isHex(m.collection, 64) || !isSafeCollectionPath(m.path) ||
            m.name.empty()) {
            error = "feed entry has invalid media reference";
            return false;
        }
    }
    const std::string payload = feedEntryPayload(entry);
    return verifyEnvelopePayload("peeria-feed-entry-v1", payload, entry.author,
                                 entry.auth.root_pk, entry.auth.device_pk,
                                 entry.auth.device_cert, entry.auth.root_chain,
                                 entry.auth.sig,
                                 feedEntryCapability(entry.kind), now,
                                 skew_seconds, error);
}

std::string feedSegmentPayload(const std::string &author, uint64_t first_seq,
                               uint64_t last_seq, const std::string &prev_hash,
                               uint64_t created_at,
                               const std::vector<std::string> &entries_raw)
{
    std::string out = "peeria-feed-segment-v1\n";
    appendField(out, 1);
    appendField(out, author);
    appendField(out, first_seq);
    appendField(out, last_seq);
    appendField(out, prev_hash);
    appendField(out, created_at);
    appendField(out, static_cast<uint64_t>(entries_raw.size()));
    for (const std::string &raw : entries_raw)
        appendField(out, raw);
    return out;
}

bool prepareFeedSegment(const std::string &author,
                        const std::vector<std::string> &entries_raw,
                        const std::string &prev_hash, uint64_t created_at,
                        const AuthFields &auth, uint64_t now, FeedSegment &out,
                        std::string &signing_bytes, std::string &error)
{
    error.clear();
    signing_bytes.clear();
    out = FeedSegment();
    if (!isHex(author, 64)) {
        error = "segment author must be 32-byte hex identity";
        return false;
    }
    if (entries_raw.empty() || entries_raw.size() > 10000) {
        error = "feed segment has invalid entry count";
        return false;
    }
    if (!isHex(prev_hash, 64)) {
        error = "segment prev_hash must be 64 hex";
        return false;
    }
    if (created_at == 0) {
        error = "segment created_at is missing";
        return false;
    }
    if (!isHex(auth.root_pk, 64) || !isHex(auth.device_pk, 64) ||
        auth.device_cert.empty()) {
        error = "segment auth fields are incomplete";
        return false;
    }
    uint64_t expected_seq = 0;
    for (const std::string &raw : entries_raw) {
        FeedEntry e;
        if (!parseFeedEntryJson(raw, e, error))
            return false;
        if (e.author != author) {
            error = "segment contains entry from another author";
            return false;
        }
        if (expected_seq == 0)
            expected_seq = e.seq;
        else if (e.seq != expected_seq + 1) {
            error = "segment entries are not contiguous";
            return false;
        }
        if (!verifyFeedEntry(e, now, 300, error))
            return false;
        expected_seq = e.seq;
    }
    out.version = 1;
    out.author = author;
    FeedEntry first;
    if (!parseFeedEntryJson(entries_raw.front(), first, error))
        return false;
    out.first_seq = first.seq;
    out.last_seq = expected_seq;
    out.prev_hash = prev_hash;
    out.created_at = created_at;
    out.entries_raw = entries_raw;
    out.auth = auth;
    out.auth.sig.clear();
    out.id = sha256Hex(feedSegmentPayload(out.author, out.first_seq, out.last_seq,
                                          out.prev_hash, out.created_at,
                                          out.entries_raw));
    const std::string payload = feedSegmentPayload(out.author, out.first_seq,
                                                   out.last_seq, out.prev_hash,
                                                   out.created_at,
                                                   out.entries_raw);
    return envelopeSigningBytes("peeria-feed-segment-v1", payload, out.author,
                                out.auth.root_pk, out.auth.device_pk,
                                out.auth.device_cert, out.auth.root_chain,
                                signing_bytes, error);
}

bool buildFeedSegment(const std::string &author,
                      const std::vector<std::string> &entries_raw,
                      const std::string &prev_hash, uint64_t created_at,
                      const AuthFields &auth, const uint8_t signing_sk[64],
                      uint64_t now, FeedSegment &out, std::string &error)
{
    std::string signing_bytes;
    if (!prepareFeedSegment(author, entries_raw, prev_hash, created_at, auth,
                            now, out, signing_bytes, error))
        return false;
    return signBytesDetached(signing_bytes, signing_sk, out.auth.sig, error);
}

std::string buildFeedSegmentJson(const FeedSegment &segment)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"feed_segment\",\"id\":"
        << json::quote(segment.id)
        << ",\"author\":" << json::quote(segment.author)
        << ",\"root_pk\":" << json::quote(segment.auth.root_pk)
        << ",\"device_pk\":" << json::quote(segment.auth.device_pk)
        << ",\"device_cert\":" << json::quote(segment.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : segment.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"first_seq\":" << segment.first_seq
        << ",\"last_seq\":" << segment.last_seq
        << ",\"prev_hash\":" << json::quote(segment.prev_hash)
        << ",\"created_at\":" << segment.created_at
        << ",\"entries\":[";
    first = true;
    for (const std::string &raw : segment.entries_raw) {
        if (!first) out << ",";
        first = false;
        out << json::quote(raw);
    }
    out << "],\"sig\":" << json::quote(segment.auth.sig) << "}\n";
    return out.str();
}

bool parseFeedSegmentJson(const std::string &raw, FeedSegment &out,
                          std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "invalid feed segment JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("type", "") != "feed_segment") {
        error = "unsupported feed segment format";
        return false;
    }
    FeedSegment s;
    s.version = 1;
    s.id = root.getString("id", "");
    s.author = root.getString("author", "");
    s.auth.root_pk = root.getString("root_pk", "");
    s.auth.device_pk = root.getString("device_pk", "");
    s.auth.device_cert = root.getString("device_cert", "");
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    s.auth.root_chain.push_back(v.string);
        }
    }
    s.first_seq = static_cast<uint64_t>(root.getInt("first_seq", 0));
    s.last_seq = static_cast<uint64_t>(root.getInt("last_seq", 0));
    s.prev_hash = root.getString("prev_hash", "");
    s.created_at = static_cast<uint64_t>(root.getInt("created_at", 0));
    s.auth.sig = root.getString("sig", "");
    const json::Value *entries = root.get("entries");
    if (!entries || !entries->isArray()) {
        error = "segment entries array is missing";
        return false;
    }
    for (const json::Value &ev : entries->array) {
        if (!ev.isString()) {
            error = "segment entry is not a JSON string";
            return false;
        }
        s.entries_raw.push_back(ev.string);
    }
    if (!isHex(s.author, 64) || s.first_seq == 0 || s.last_seq < s.first_seq ||
        !isHex(s.prev_hash, 64) || s.created_at == 0 ||
        s.entries_raw.empty() || s.entries_raw.size() > 10000) {
        error = "feed segment is missing required fields";
        return false;
    }
    if (s.last_seq - s.first_seq + 1 != s.entries_raw.size()) {
        error = "feed segment sequence range does not match entries";
        return false;
    }
    const std::string payload = feedSegmentPayload(
        s.author, s.first_seq, s.last_seq, s.prev_hash, s.created_at,
        s.entries_raw);
    if (s.id != sha256Hex(payload)) {
        error = "feed segment id does not match canonical payload";
        return false;
    }
    out = std::move(s);
    return true;
}

bool verifyFeedSegment(const FeedSegment &segment, uint64_t now,
                       uint64_t skew_seconds, std::string &error)
{
    error.clear();
    if (segment.version != 1 || !isHex(segment.author, 64) ||
        segment.first_seq == 0 || segment.last_seq < segment.first_seq ||
        !isHex(segment.prev_hash, 64) || segment.created_at == 0 ||
        segment.entries_raw.empty() || segment.entries_raw.size() > 10000) {
        error = "feed segment is malformed";
        return false;
    }
    if (segment.last_seq - segment.first_seq + 1 != segment.entries_raw.size()) {
        error = "feed segment sequence range mismatch";
        return false;
    }
    const std::string payload = feedSegmentPayload(
        segment.author, segment.first_seq, segment.last_seq, segment.prev_hash,
        segment.created_at, segment.entries_raw);
    if (segment.id != sha256Hex(payload)) {
        error = "feed segment id mismatch";
        return false;
    }
    if (!verifyEnvelopePayload("peeria-feed-segment-v1", payload,
                               segment.author, segment.auth.root_pk,
                               segment.auth.device_pk, segment.auth.device_cert,
                               segment.auth.root_chain, segment.auth.sig,
                               "post", now, skew_seconds, error))
        return false;
    uint64_t seq = segment.first_seq;
    for (const std::string &raw : segment.entries_raw) {
        FeedEntry entry;
        if (!parseFeedEntryJson(raw, entry, error))
            return false;
        if (entry.author != segment.author) {
            error = "segment contains entry from another author";
            return false;
        }
        if (entry.seq != seq) {
            error = "segment entry sequence mismatch";
            return false;
        }
        if (!verifyFeedEntry(entry, now, skew_seconds, error))
            return false;
        ++seq;
    }
    if (seq - 1 != segment.last_seq) {
        error = "segment last_seq mismatch";
        return false;
    }
    return true;
}

} // namespace catalog
} // namespace peeria
