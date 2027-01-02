#include "post_activity.h"

#include "collection.h"
#include "json.h"
#include "peer_policy.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace peeria {
namespace catalog {

namespace {

bool validateReactionExtra(const std::string &extra, const std::string &kind,
                           std::string &error)
{
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = kind + " requires JSON extra metadata";
        return false;
    }
    const std::string reaction = root.getString("reaction", "");
    if (reaction.empty() || reaction.size() > 64) {
        error = kind + " requires a reaction value (max 64 bytes)";
        return false;
    }
    const std::string scope = root.getString("scope", "");
    if (!scope.empty() && scope != "content" && scope != "post") {
        error = "reaction scope must be content or post";
        return false;
    }
    if (kind == "assessment" && !scope.empty() && scope != "post") {
        error = "assessment scope must be post";
        return false;
    }
    return true;
}

bool validateMedia(const std::vector<FeedMediaRef> &media, std::string &error)
{
    if (media.size() > 1024) {
        error = "post activity has too many media references";
        return false;
    }
    for (const FeedMediaRef &m : media) {
        if (!isHex(m.collection, 64)) {
            error = "activity media reference collection id must be 64 hex";
            return false;
        }
        if (!isSafeCollectionPath(m.path)) {
            error = "activity media reference has unsafe path: " + m.path;
            return false;
        }
        if (m.name.empty() || m.name.size() > 512 || m.mime.size() > 128 ||
            m.kind.size() > 32) {
            error = "invalid activity media reference metadata";
            return false;
        }
        if (!isValidMimeString(m.mime)) {
            error = "activity media reference has invalid MIME metadata";
            return false;
        }
    }
    return true;
}

bool validateCommentLimits(const std::string &text,
                           const std::vector<FeedMediaRef> &media,
                           std::string &error)
{
    if (text.size() > kMaxCommentTextBytes) {
        error = "comment text is too large";
        return false;
    }
    if (media.size() > kMaxCommentMediaRefs) {
        error = "comment has too many media attachments";
        return false;
    }
    uint64_t total = 0;
    for (const FeedMediaRef &m : media) {
        if (m.kind != "image" && m.kind != "video" && m.kind != "audio" &&
            m.kind != "text" && m.kind != "file") {
            error = "comment attachment has unsupported kind metadata";
            return false;
        }
        if (m.mime.empty() || !isValidMimeString(m.mime)) {
            error = "comment attachment has invalid MIME metadata";
            return false;
        }
        if (m.size > kMaxCommentMediaFileBytes) {
            error = "comment attachment is too large";
            return false;
        }
        if (m.size > kMaxCommentMediaTotalBytes - total) {
            error = "comment attachments exceed total size limit";
            return false;
        }
        total += m.size;
    }
    return true;
}

bool hasUnsafeCommentTextBytes(const std::string &text)
{
    for (unsigned char c : text)
        if (c < 0x20 || c == 0x7f)
            return true;
    return false;
}

bool validateCommentAltArray(const std::vector<std::string> &alt,
                             size_t media_count, std::string &error)
{
    if (alt.size() > media_count) {
        error = "comment media_alt has more entries than attachments";
        return false;
    }
    for (const std::string &text : alt) {
        if (text.size() > kMaxCommentMediaAltBytes) {
            error = "comment attachment alt text is too large";
            return false;
        }
        if (hasUnsafeCommentTextBytes(text)) {
            error = "comment attachment alt text contains control characters";
            return false;
        }
    }
    return true;
}

bool validateCommentAltExtra(const std::string &extra, size_t media_count,
                             std::string &error)
{
    std::vector<std::string> alt;
    if (!parseCommentMediaAlt(extra, alt, error))
        return false;
    return validateCommentAltArray(alt, media_count, error);
}

void appendMedia(std::string &out, const std::vector<FeedMediaRef> &media)
{
    appendField(out, static_cast<uint64_t>(media.size()));
    for (const FeedMediaRef &m : media) {
        appendField(out, m.collection);
        appendField(out, m.path);
        appendField(out, m.name);
        appendField(out, m.size);
        appendField(out, m.mime);
        appendField(out, m.kind);
    }
}

} // namespace

const char *postActivityCapability(const std::string &kind)
{
    if (kind == "reaction" || kind == "assessment")
        return "react";
    return "post";
}

std::string buildCommentExtra(const std::string &post_id,
                              const std::string &parent_id,
                              const std::vector<std::string> &media_alt)
{
    json::Value root;
    root.type = json::Type::Object;
    auto setString = [&](const char *key, const std::string &value) {
        json::Value v;
        v.type = json::Type::String;
        v.string = value;
        root.object[key] = std::move(v);
    };
    setString("post_id", post_id);
    setString("parent_id", parent_id);
    bool have_alt = false;
    for (const std::string &text : media_alt)
        if (!text.empty())
            have_alt = true;
    if (have_alt) {
        json::Value arr;
        arr.type = json::Type::Array;
        for (size_t i = 0; i < media_alt.size(); ++i) {
            json::Value v;
            v.type = json::Type::String;
            v.string = media_alt[i];
            arr.array.push_back(std::move(v));
        }
        root.object["media_alt"] = std::move(arr);
    }
    return json::serialize(root);
}

bool parseCommentMediaAlt(const std::string &extra,
                          std::vector<std::string> &out,
                          std::string &error)
{
    error.clear();
    out.clear();
    if (extra.empty())
        return true;
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "comment extra metadata must be a JSON object";
        return false;
    }
    const json::Value *arr = root.get("media_alt");
    if (!arr)
        return true;
    if (!arr->isArray()) {
        error = "comment media_alt must be an array";
        return false;
    }
    if (arr->array.size() > kMaxCommentMediaRefs) {
        error = "comment media_alt has too many entries";
        return false;
    }
    for (const json::Value &v : arr->array) {
        if (!v.isString()) {
            error = "comment media_alt entries must be strings";
            return false;
        }
        out.push_back(v.string);
    }
    return true;
}

namespace {

std::string cleanContextField(const std::string &text, size_t max_len)
{
    std::string out;
    out.reserve(std::min(text.size(), max_len + 8));
    bool last_space = true;
    for (unsigned char c : text) {
        if (c < 0x20 || c == 0x7f) {
            if (!last_space && out.size() < max_len) {
                out.push_back(' ');
                last_space = true;
            }
            continue;
        }
        if (out.size() >= max_len)
            break;
        out.push_back(static_cast<char>(c));
        last_space = (c == ' ');
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    if (out.size() < text.size() && out.size() >= max_len)
        out += "…";
    return out;
}

} // namespace

std::string commentAttachmentContext(const std::vector<FeedMediaRef> &media,
                                     const std::string &extra)
{
    if (media.empty())
        return std::string();
    std::vector<std::string> alts;
    std::string err;
    parseCommentMediaAlt(extra, alts, err);
    std::ostringstream out;
    out << " [attachment metadata (names/alt only; no file bytes):";
    for (size_t i = 0; i < media.size(); ++i) {
        const FeedMediaRef &m = media[i];
        std::string name = cleanContextField(m.name, 120);
        if (name.empty())
            name = std::string("file");
        out << (i ? "; " : " ") << name << " (";
        if (!m.kind.empty())
            out << cleanContextField(m.kind, 24);
        if (!m.mime.empty()) {
            if (!m.kind.empty())
                out << "/";
            out << cleanContextField(m.mime, 64);
        }
        if (m.size > 0)
            out << ", " << m.size << " bytes";
        if (i < alts.size()) {
            std::string alt = cleanContextField(alts[i], 200);
            if (!alt.empty())
                out << ", alt: \"" << alt << "\"";
        }
        out << ")";
    }
    out << "]";
    return out.str();
}

bool parseCommentRetractExtra(const std::string &extra,
                              std::string &target_id, std::string &reason,
                              std::string &error)
{
    error.clear();
    target_id.clear();
    reason.clear();
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "comment retraction requires JSON extra metadata";
        return false;
    }
    target_id = root.getString("target_id", "");
    reason = root.getString("reason", "");
    if (!isHex(target_id, 64)) {
        error = "comment retraction target_id must be 64 hex";
        return false;
    }
    if (reason.size() > kMaxCommentRetractReasonBytes) {
        error = "comment retraction reason is too large";
        return false;
    }
    if (hasUnsafeCommentTextBytes(reason)) {
        error = "comment retraction reason contains control characters";
        return false;
    }
    return true;
}

std::string postActivityPayload(const PostActivity &a)
{
    std::string out = "peeria-post-activity-v1\n";
    appendField(out, static_cast<int>(a.version));
    appendField(out, a.kind);
    appendField(out, a.post_id);
    appendField(out, a.parent_id);
    appendField(out, a.author);
    appendField(out, a.ts);
    appendField(out, a.text);
    appendMedia(out, a.media);
    appendField(out, a.extra);
    return out;
}

std::string computePostActivityId(const PostActivity &a)
{
    return sha256Hex(postActivityPayload(a));
}

bool preparePostActivity(PostActivity &a, std::string &signing_bytes,
                         std::string &error)
{
    error.clear();
    signing_bytes.clear();
    a.version = 1;
    if (a.kind != "comment" && a.kind != "comment_retract" &&
        a.kind != "reaction" && a.kind != "assessment") {
        error = "unsupported post activity kind";
        return false;
    }
    if (!isHex(a.post_id, 64)) {
        error = "activity post_id must be 32-byte hex";
        return false;
    }
    if (!a.parent_id.empty() && !isHex(a.parent_id, 64)) {
        error = "activity parent_id must be empty or 32-byte hex";
        return false;
    }
    if (!isHex(a.author, 64)) {
        error = "activity author must be 32-byte hex identity";
        return false;
    }
    if (a.ts == 0) {
        error = "activity timestamp is missing";
        return false;
    }
    if (a.text.size() > 64 * 1024 || a.extra.size() > 64 * 1024) {
        error = "post activity payload is too large";
        return false;
    }
    if (!validateMedia(a.media, error))
        return false;
    if (a.kind == "comment") {
        if (a.text.empty() && a.media.empty()) {
            error = "comment requires text or media";
            return false;
        }
        if (!validateCommentLimits(a.text, a.media, error))
            return false;
        if (!peer::validateCommentProofsExtra(a.extra, error))
            return false;
        if (!validateCommentAltExtra(a.extra, a.media.size(), error))
            return false;
    } else if (a.kind == "comment_retract") {
        if (!a.text.empty() || !a.media.empty() || !a.parent_id.empty()) {
            error = "comment retraction cannot carry comment content";
            return false;
        }
        std::string target_id, reason;
        if (!parseCommentRetractExtra(a.extra, target_id, reason, error))
            return false;
    } else {
        if (!validateReactionExtra(a.extra, a.kind, error))
            return false;
        if (!a.text.empty()) {
            error = a.kind + " cannot carry comment text";
            return false;
        }
        if (!a.parent_id.empty()) {
            error = a.kind + " cannot carry a parent comment id";
            return false;
        }
        if (!a.media.empty()) {
            error = a.kind + " cannot carry media attachments";
            return false;
        }
    }
    if (!isHex(a.auth.root_pk, 64) || !isHex(a.auth.device_pk, 64) ||
        a.auth.device_cert.empty()) {
        error = "activity auth fields are incomplete";
        return false;
    }
    a.id = computePostActivityId(a);
    const std::string payload = postActivityPayload(a);
    a.auth.sig.clear();
    return envelopeSigningBytes("peeria-post-activity-v1", payload, a.author,
                                a.auth.root_pk, a.auth.device_pk,
                                a.auth.device_cert, a.auth.root_chain,
                                signing_bytes, error);
}

bool buildPostActivity(PostActivity &a, const uint8_t signing_sk[64],
                       std::string &error)
{
    std::string signing_bytes;
    if (!preparePostActivity(a, signing_bytes, error))
        return false;
    return signBytesDetached(signing_bytes, signing_sk, a.auth.sig, error);
}

std::string buildPostActivityJson(const PostActivity &a)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"post_activity\",\"kind\":"
        << json::quote(a.kind) << ",\"id\":" << json::quote(a.id)
        << ",\"post_id\":" << json::quote(a.post_id)
        << ",\"parent_id\":" << json::quote(a.parent_id)
        << ",\"author\":" << json::quote(a.author)
        << ",\"root_pk\":" << json::quote(a.auth.root_pk)
        << ",\"device_pk\":" << json::quote(a.auth.device_pk)
        << ",\"device_cert\":" << json::quote(a.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : a.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"ts\":" << a.ts << ",\"text\":" << json::quote(a.text)
        << ",\"media\":[";
    first = true;
    for (const FeedMediaRef &m : a.media) {
        if (!first) out << ",";
        first = false;
        out << "{\"collection\":" << json::quote(m.collection)
            << ",\"path\":" << json::quote(m.path)
            << ",\"name\":" << json::quote(m.name)
            << ",\"size\":" << m.size
            << ",\"mime\":" << json::quote(m.mime)
            << ",\"kind\":" << json::quote(m.kind) << "}";
    }
    out << "],\"extra\":" << json::quote(a.extra)
        << ",\"sig\":" << json::quote(a.auth.sig) << "}\n";
    return out.str();
}

bool parsePostActivityJson(const std::string &raw, PostActivity &out,
                           std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "invalid post activity JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("type", "") != "post_activity") {
        error = "unsupported post activity format";
        return false;
    }
    PostActivity a;
    a.version = 1;
    a.kind = root.getString("kind", "");
    a.id = root.getString("id", "");
    a.post_id = root.getString("post_id", "");
    a.parent_id = root.getString("parent_id", "");
    a.author = root.getString("author", "");
    a.auth.root_pk = root.getString("root_pk", "");
    a.auth.device_pk = root.getString("device_pk", "");
    a.auth.device_cert = root.getString("device_cert", "");
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    a.auth.root_chain.push_back(v.string);
        }
    }
    a.ts = static_cast<uint64_t>(root.getInt("ts", 0));
    a.text = root.getString("text", "");
    a.extra = root.getString("extra", "");
    a.auth.sig = root.getString("sig", "");
    const json::Value *media = root.get("media");
    if (media && media->isArray()) {
        for (const json::Value &mv : media->array) {
            if (!mv.isObject()) {
                error = "activity media reference is not an object";
                return false;
            }
            FeedMediaRef m;
            m.collection = mv.getString("collection", "");
            m.path = mv.getString("path", "");
            m.name = mv.getString("name", "");
            m.size = static_cast<uint64_t>(mv.getInt("size", 0));
            m.mime = mv.getString("mime", "");
            m.kind = mv.getString("kind", "");
            a.media.push_back(std::move(m));
        }
    }
    if (a.kind.empty() || a.kind.size() > 32 || !isHex(a.author, 64) ||
        !isHex(a.post_id, 64) || a.ts == 0 ||
        (!a.parent_id.empty() && !isHex(a.parent_id, 64))) {
        error = "post activity is missing required fields";
        return false;
    }
    if (a.text.size() > 64 * 1024 || a.extra.size() > 64 * 1024) {
        error = "post activity exceeds size limits";
        return false;
    }
    if (!validateMedia(a.media, error))
        return false;
    if (a.kind == "comment") {
        if (!validateCommentLimits(a.text, a.media, error) ||
            !validateCommentAltExtra(a.extra, a.media.size(), error))
            return false;
    } else if (a.kind == "comment_retract") {
        if (!a.text.empty() || !a.media.empty() || !a.parent_id.empty()) {
            error = "comment retraction cannot carry comment content";
            return false;
        }
        std::string target_id, reason;
        if (!parseCommentRetractExtra(a.extra, target_id, reason, error))
            return false;
    }
    if (a.id != computePostActivityId(a)) {
        error = "post activity id does not match canonical payload";
        return false;
    }
    out = std::move(a);
    return true;
}

bool verifyPostActivity(const PostActivity &a, uint64_t now,
                        uint64_t skew_seconds, std::string &error)
{
    error.clear();
    if (a.version != 1 ||
        (a.kind != "comment" && a.kind != "comment_retract" &&
         a.kind != "reaction" && a.kind != "assessment")) {
        error = "post activity is malformed";
        return false;
    }
    if (!isHex(a.post_id, 64) || !isHex(a.author, 64) || a.ts == 0 ||
        (!a.parent_id.empty() && !isHex(a.parent_id, 64))) {
        error = "post activity has invalid identifiers";
        return false;
    }
    if (a.text.size() > 64 * 1024 || a.extra.size() > 64 * 1024) {
        error = "post activity exceeds size limits";
        return false;
    }
    if (!validateMedia(a.media, error))
        return false;
    if (a.kind == "comment") {
        if (a.text.empty() && a.media.empty()) {
            error = "comment requires text or media";
            return false;
        }
        if (!validateCommentLimits(a.text, a.media, error) ||
            !validateCommentAltExtra(a.extra, a.media.size(), error))
            return false;
    } else if (a.kind == "comment_retract") {
        if (!a.text.empty() || !a.media.empty() || !a.parent_id.empty()) {
            error = "comment retraction cannot carry comment content";
            return false;
        }
        std::string target_id, reason;
        if (!parseCommentRetractExtra(a.extra, target_id, reason, error))
            return false;
    } else {
        if (!validateReactionExtra(a.extra, a.kind, error))
            return false;
        if (!a.text.empty() || !a.parent_id.empty() || !a.media.empty()) {
            error = "reaction records cannot carry comment fields";
            return false;
        }
    }
    if (a.id != computePostActivityId(a)) {
        error = "post activity id mismatch";
        return false;
    }
    const std::string payload = postActivityPayload(a);
    return verifyEnvelopePayload("peeria-post-activity-v1", payload, a.author,
                                 a.auth.root_pk, a.auth.device_pk,
                                 a.auth.device_cert, a.auth.root_chain,
                                 a.auth.sig, postActivityCapability(a.kind),
                                 now, skew_seconds, error);
}

} // namespace catalog
} // namespace peeria
