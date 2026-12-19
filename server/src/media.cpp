#include "media.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

#include <sodium.h>
#include <ctime>

#include "json.h"
extern "C" {
#include "p2pp/identity.h"
}

namespace {

using peeria::json::Value;
using peeria::json::quote;

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

std::string mediaExtension(const std::string &name)
{
    size_t slash = name.find_last_of("/\\");
    size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return std::string();
    return lower(name.substr(dot + 1));
}

std::string mediaMime(const std::string &name)
{
    const std::string ext = mediaExtension(name);
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "png") return "image/png";
    if (ext == "gif") return "image/gif";
    if (ext == "webp") return "image/webp";
    if (ext == "bmp") return "image/bmp";
    if (ext == "avif") return "image/avif";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "mp4" || ext == "m4v") return "video/mp4";
    if (ext == "webm") return "video/webm";
    if (ext == "ogv") return "video/ogg";
    if (ext == "mov") return "video/quicktime";
    if (ext == "mkv") return "video/x-matroska";
    if (ext == "mp3") return "audio/mpeg";
    if (ext == "m4a" || ext == "aac") return "audio/mp4";
    if (ext == "wav") return "audio/wav";
    if (ext == "flac") return "audio/flac";
    if (ext == "ogg" || ext == "oga") return "audio/ogg";
    if (ext == "opus") return "audio/opus";
    if (ext == "txt" || ext == "log") return "text/plain; charset=utf-8";
    if (ext == "md" || ext == "markdown") return "text/markdown; charset=utf-8";
    if (ext == "csv") return "text/csv; charset=utf-8";
    if (ext == "json") return "application/json; charset=utf-8";
    if (ext == "html" || ext == "htm") return "text/html; charset=utf-8";
    if (ext == "pdf") return "application/pdf";
    return "application/octet-stream";
}

std::string mediaKind(const std::string &name)
{
    const std::string ext = mediaExtension(name);
    if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" ||
        ext == "webp" || ext == "bmp" || ext == "avif" || ext == "svg")
        return "image";
    if (ext == "mp4" || ext == "m4v" || ext == "webm" || ext == "ogv" ||
        ext == "mov" || ext == "mkv")
        return "video";
    if (ext == "mp3" || ext == "m4a" || ext == "aac" || ext == "wav" ||
        ext == "flac" || ext == "ogg" || ext == "oga" || ext == "opus")
        return "audio";
    if (ext == "txt" || ext == "log" || ext == "md" || ext == "markdown" ||
        ext == "csv" || ext == "json")
        return "text";
    return "file";
}

bool looksLikeHex(const std::string &text, size_t hex_chars)
{
    if (text.size() != hex_chars)
        return false;
    for (unsigned char c : text) {
        if (!std::isxdigit(c))
            return false;
    }
    return true;
}

std::string makePostId()
{
    std::random_device rd;
    std::ostringstream out;
    out << std::hex << static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    out << "-";
    for (int i = 0; i < 4; ++i)
        out << std::hex << (rd() & 0xFFFF);
    return out.str();
}

namespace {

void writeMediaArray(std::ostringstream &out, const std::vector<MediaRef> &media)
{
    out << "[";
    bool first = true;
    for (const MediaRef &m : media) {
        if (!first) out << ",";
        first = false;
        out << "{";
        if (!m.collection.empty() && !m.path.empty()) {
            out << "\"collection\":" << quote(m.collection)
                << ",\"path\":" << quote(m.path);
        } else {
            out << "\"infohash\":" << quote(m.infohash);
        }
        out << ",\"name\":" << quote(m.name)
            << ",\"size\":" << m.size
            << ",\"mime\":" << quote(m.mime)
            << ",\"kind\":" << quote(m.kind)
            << "}";
    }
    out << "]";
}

std::vector<MediaRef> parseMediaArray(const Value *media)
{
    std::vector<MediaRef> out;
    if (!media || !media->isArray())
        return out;
    for (const Value &mv : media->array) {
        if (!mv.isObject())
            continue;
        MediaRef m;
        m.infohash = mv.getString("infohash", "");
        m.name = mv.getString("name", "");
        m.size = static_cast<uint64_t>(mv.getInt("size", 0));
        m.mime = mv.getString("mime", "");
        m.kind = mv.getString("kind", "");
        if (!looksLikeHex(m.infohash, 40))
            continue;
        if (m.name.empty()) m.name = m.infohash.substr(0, 12);
        if (m.mime.empty()) m.mime = mediaMime(m.name);
        if (m.kind.empty()) m.kind = mediaKind(m.name);
        out.push_back(std::move(m));
    }
    return out;
}

} // namespace

std::string buildPostJson(const ParsedPost &post)
{
    std::ostringstream out;
    const bool v4 = post.version >= 4 || !post.device_cert_token.empty() ||
                    !post.device_pk_hex.empty();
    const int version = v4 ? 4 : (post.version >= 3 || !post.sig_hex.empty() ? 3 : 2);
    out << "{\"v\":" << version << ",\"type\":\"post\""
        << ",\"id\":" << quote(post.id)
        << ",\"author\":" << quote(post.author_pk_hex);
    if (v4) {
        out << ",\"root_pk\":"
            << quote(post.root_pk_hex.empty() ? post.author_pk_hex : post.root_pk_hex)
            << ",\"device_pk\":" << quote(post.device_pk_hex)
            << ",\"device_cert\":" << quote(post.device_cert_token)
            << ",\"root_chain\":[";
        bool cfirst = true;
        for (const std::string &tok : post.root_chain_tokens) {
            if (!cfirst) out << ",";
            cfirst = false;
            out << quote(tok);
        }
        out << "]";
    }
    out << ",\"ts\":" << post.timestamp
        << ",\"text\":" << quote(post.text)
        << ",\"media\":";
    writeMediaArray(out, post.media);
    if (!post.repost_of.empty())
        out << ",\"repost_of\":" << quote(post.repost_of);
    if (!post.repost_infohash.empty())
        out << ",\"repost_infohash\":" << quote(post.repost_infohash);
    out << ",\"embedded_posts\":[";
    bool first = true;
    for (const EmbeddedPostRef &e : post.embedded) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(e.id)
            << ",\"infohash\":" << quote(e.infohash)
            << ",\"author\":" << quote(e.author_pk_hex)
            << ",\"author_name\":" << quote(e.author_name)
            << ",\"ts\":" << e.timestamp
            << ",\"text\":" << quote(e.text)
            << ",\"media\":";
        writeMediaArray(out, e.media);
        out << "}";
    }
    out << "]";
    if (!post.sig_hex.empty())
        out << ",\"sig\":" << quote(post.sig_hex);
    out << "}\n";
    return out.str();
}

bool parsePostJson(const std::string &text, ParsedPost &out)
{
    Value root;
    if (!peeria::json::parse(text, root) || !root.isObject())
        return false;
    out = ParsedPost();
    out.version = static_cast<int>(root.getInt("v", 2));
    out.id = root.getString("id", "");
    out.author_pk_hex = lower(root.getString("author", ""));
    out.root_pk_hex = lower(root.getString("root_pk", ""));
    if (out.root_pk_hex.empty())
        out.root_pk_hex = out.author_pk_hex;
    out.device_pk_hex = lower(root.getString("device_pk", ""));
    out.device_cert_token = root.getString("device_cert", "");
    if (const Value *chain = root.get("root_chain")) {
        if (chain->isArray())
            for (const Value &tv : chain->array)
                if (tv.isString() && !tv.string.empty())
                    out.root_chain_tokens.push_back(tv.string);
    }
    out.timestamp = static_cast<uint64_t>(root.getInt("ts", 0));
    out.text = root.getString("text", "");
    out.media = parseMediaArray(root.get("media"));
    out.repost_of = root.getString("repost_of", "");
    out.repost_infohash = root.getString("repost_infohash", "");
    out.sig_hex = lower(root.getString("sig", ""));
    const Value *embedded = root.get("embedded_posts");
    if (embedded && embedded->isArray()) {
        for (const Value &ev : embedded->array) {
            if (!ev.isObject())
                continue;
            EmbeddedPostRef e;
            e.id = ev.getString("id", "");
            e.infohash = ev.getString("infohash", "");
            e.author_pk_hex = lower(ev.getString("author", ""));
            e.author_name = ev.getString("author_name", "");
            e.timestamp = static_cast<uint64_t>(ev.getInt("ts", 0));
            e.text = ev.getString("text", "");
            e.media = parseMediaArray(ev.get("media"));
            if (e.id.empty() && e.infohash.empty())
                continue;
            out.embedded.push_back(std::move(e));
        }
    }
    return true;
}

namespace {

void signField(std::string &out, const std::string &value)
{
    out += std::to_string(value.size());
    out.push_back(':');
    out += value;
    out.push_back('\n');
}

void signField(std::string &out, uint64_t value)
{
    signField(out, std::to_string(value));
}

void signMediaList(std::string &out, const std::vector<MediaRef> &media)
{
    signField(out, static_cast<uint64_t>(media.size()));
    for (const MediaRef &m : media) {
        signField(out, m.infohash);
        signField(out, m.name);
        signField(out, m.size);
        signField(out, m.mime);
        signField(out, m.kind);
    }
}

} // namespace

std::string postSigningBytes(const ParsedPost &post)
{
    std::string out = "peeria-post-sign-v3\n";
    signField(out, post.id);
    signField(out, post.author_pk_hex);
    signField(out, post.timestamp);
    signField(out, post.text);
    signMediaList(out, post.media);
    signField(out, post.repost_of);
    signField(out, post.repost_infohash);
    signField(out, static_cast<uint64_t>(post.embedded.size()));
    for (const EmbeddedPostRef &e : post.embedded) {
        signField(out, e.id);
        signField(out, e.infohash);
        signField(out, e.author_pk_hex);
        signField(out, e.author_name);
        signField(out, e.timestamp);
        signField(out, e.text);
        signMediaList(out, e.media);
    }
    return out;
}

std::string postSigningBytesV4(const ParsedPost &post)
{
    std::string out = "peeria-post-sign-v4\n";
    char cert_hash[65] = {0};
    if (!post.device_cert_token.empty())
        p2pp_device_cert_token_hash_hex(post.device_cert_token.c_str(), cert_hash);
    signField(out, std::string(cert_hash));
    signField(out, post.root_pk_hex.empty() ? post.author_pk_hex : post.root_pk_hex);
    signField(out, post.device_pk_hex);
    signField(out, post.id);
    signField(out, post.author_pk_hex);
    signField(out, post.timestamp);
    signField(out, post.text);
    signMediaList(out, post.media);
    signField(out, post.repost_of);
    signField(out, post.repost_infohash);
    signField(out, static_cast<uint64_t>(post.embedded.size()));
    for (const EmbeddedPostRef &e : post.embedded) {
        signField(out, e.id);
        signField(out, e.infohash);
        signField(out, e.author_pk_hex);
        signField(out, e.author_name);
        signField(out, e.timestamp);
        signField(out, e.text);
        signMediaList(out, e.media);
    }
    return out;
}

namespace {

bool parseHex64(const std::string &hex, uint8_t out[32])
{
    if (hex.size() != 64)
        return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < 32; ++i) {
        int hi = nibble(hex[i * 2]);
        int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool parseHex64Bytes(const std::string &hex, uint8_t out[64])
{
    if (hex.size() != 128)
        return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < 64; ++i) {
        int hi = nibble(hex[i * 2]);
        int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string hexOf(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

} // namespace

bool signPostDescriptor(ParsedPost &post, const uint8_t sk[64])
{
    if (!sk)
        return false;
    if (sodium_init() < 0)
        return false;
    const std::string bytes = postSigningBytes(post);
    uint8_t sig[64];
    if (crypto_sign_detached(sig, nullptr,
                             reinterpret_cast<const unsigned char *>(bytes.data()),
                             bytes.size(), sk) != 0)
        return false;
    post.sig_hex = hexOf(sig, sizeof(sig));
    post.version = 3;
    return true;
}

bool signPostDescriptorV4(ParsedPost &post, const uint8_t device_sk[64])
{
    if (!device_sk || post.device_cert_token.empty() ||
        !looksLikeHex(post.device_pk_hex, 64) ||
        !looksLikeHex(post.author_pk_hex, 64))
        return false;
    if (sodium_init() < 0)
        return false;
    if (post.root_pk_hex.empty())
        post.root_pk_hex = post.author_pk_hex;
    const std::string bytes = postSigningBytesV4(post);
    uint8_t sig[64];
    if (crypto_sign_detached(sig, nullptr,
                             reinterpret_cast<const unsigned char *>(bytes.data()),
                             bytes.size(), device_sk) != 0)
        return false;
    post.sig_hex = hexOf(sig, sizeof(sig));
    post.version = 4;
    return true;
}

bool verifyPostSignature(const ParsedPost &post)
{
    if (post.sig_hex.empty() || !looksLikeHex(post.author_pk_hex, 64))
        return false;
    if (sodium_init() < 0)
        return false;
    uint8_t sig[64];
    if (!parseHex64Bytes(post.sig_hex, sig))
        return false;

    const bool v4 = post.version >= 4 || !post.device_pk_hex.empty() ||
                    !post.device_cert_token.empty();
    if (!v4) {
        uint8_t pk[32];
        if (!parseHex64(post.author_pk_hex, pk))
            return false;
        const std::string bytes = postSigningBytes(post);
        return crypto_sign_verify_detached(
                   sig, reinterpret_cast<const unsigned char *>(bytes.data()),
                   bytes.size(), pk) == 0;
    }

    if (post.device_cert_token.empty() ||
        !looksLikeHex(post.device_pk_hex, 64) ||
        !looksLikeHex(post.root_pk_hex, 64))
        return false;
    uint8_t author_pk[32], root_pk[32], device_pk[32];
    if (!parseHex64(post.author_pk_hex, author_pk) ||
        !parseHex64(post.root_pk_hex, root_pk) ||
        !parseHex64(post.device_pk_hex, device_pk))
        return false;
    p2pp_device_cert_t cert;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (p2pp_device_cert_from_token(post.device_cert_token.c_str(), &cert) != 0 ||
        !p2pp_device_cert_verify(&cert, now, P2PP_CLOCK_SKEW_SECONDS, nullptr))
        return false;
    if (memcmp(cert.root_pk, root_pk, 32) != 0 ||
        memcmp(cert.device_pk, device_pk, 32) != 0 ||
        !p2pp_device_cert_has_capability(&cert, "post"))
        return false;
    if (post.root_chain_tokens.empty()) {
        if (memcmp(cert.root_pk, author_pk, 32) != 0)
            return false;
    } else {
        std::vector<const char *> chain_ptrs;
        chain_ptrs.reserve(post.root_chain_tokens.size());
        for (const std::string &tok : post.root_chain_tokens)
            chain_ptrs.push_back(tok.c_str());
        p2pp_root_chain_t chain;
        const char *reason = nullptr;
        if (p2pp_root_chain_from_tokens(author_pk, 0, chain_ptrs.data(),
                                        chain_ptrs.size(), now,
                                        P2PP_CLOCK_SKEW_SECONDS, &chain,
                                        &reason) != 0)
            return false;
        uint8_t cur_pk[32];
        char cur_alg[16];
        if (p2pp_root_chain_current(&chain, now, P2PP_CLOCK_SKEW_SECONDS,
                                    cur_pk, cur_alg, nullptr, &reason) != 0)
            return false;
        if (memcmp(cur_pk, root_pk, 32) != 0 ||
            strcmp(cur_alg, cert.root_alg) != 0)
            return false;
    }
    const std::string bytes = postSigningBytesV4(post);
    return crypto_sign_verify_detached(
               sig, reinterpret_cast<const unsigned char *>(bytes.data()),
               bytes.size(), cert.device_pk) == 0;
}

bool parseMessagePayload(const std::string &raw, std::string &text,
                         std::vector<MediaRef> &media)
{
    text = raw;
    media.clear();
    if (raw.empty() || raw[0] != '{')
        return false;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return false;
    const Value *ver = root.get("peeria_message");
    if (!ver || !ver->isNumber() || ver->number != 1)
        return false;
    text = root.getString("text", "");
    const Value *arr = root.get("media");
    if (arr && arr->isArray()) {
        for (const Value &mv : arr->array) {
            if (!mv.isObject())
                continue;
            MediaRef m;
            m.infohash = mv.getString("infohash", "");
            m.collection = mv.getString("collection", "");
            m.path = mv.getString("path", "");
            const bool catalog = looksLikeHex(m.collection, 64) && !m.path.empty();
            if (!catalog && !looksLikeHex(m.infohash, 40))
                continue;
            if (catalog) {
                size_t slash = m.path.find_last_of('/');
                m.name = mv.getString("name", slash == std::string::npos
                                                  ? m.path
                                                  : m.path.substr(slash + 1));
            } else {
                m.name = mv.getString("name", m.infohash.substr(0, 12));
            }
            m.size = static_cast<uint64_t>(mv.getInt("size", 0));
            m.mime = mv.getString("mime", mediaMime(m.name));
            m.kind = mv.getString("kind", mediaKind(m.name));
            media.push_back(std::move(m));
        }
    }
    return true;
}

std::string buildMessagePayload(const std::string &text,
                                const std::vector<MediaRef> &media)
{
    std::ostringstream out;
    out << "{\"peeria_message\":1,\"text\":" << quote(text) << ",\"media\":[";
    bool first = true;
    for (const MediaRef &m : media) {
        if (!first) out << ",";
        first = false;
        out << "{";
        if (!m.collection.empty() && !m.path.empty()) {
            out << "\"collection\":" << quote(m.collection)
                << ",\"path\":" << quote(m.path);
        } else {
            out << "\"infohash\":" << quote(m.infohash);
        }
        out << ",\"name\":" << quote(m.name)
            << ",\"size\":" << m.size
            << ",\"mime\":" << quote(m.mime)
            << ",\"kind\":" << quote(m.kind)
            << "}";
    }
    out << "]}";
    return out.str();
}

std::string buildSignedEnvelopeJson(p2pp_daemon_t *d,
                                    const std::string &kind,
                                    const std::string &author_identity_hex,
                                    const std::string &cert_token,
                                    const std::string &payload)
{
    if (!d || kind.empty() || !looksLikeHex(author_identity_hex, 64) ||
        cert_token.empty())
        return std::string();
    if (sodium_init() < 0)
        return std::string();
    const uint8_t *root_pk = p2pp_daemon_get_root_pk(d);
    if (!root_pk) return std::string();
    const std::string root_hex = hexOf(root_pk, 32);
    std::vector<std::string> chain_tokens;
    const size_t chain_count = p2pp_daemon_root_chain_count(d);
    for (size_t i = 0; i < chain_count; i++) {
        char tok[1024] = {0};
        if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
            chain_tokens.emplace_back(tok);
    }
    char *bytes = nullptr;
    size_t bytes_len = 0;
    if (p2pp_envelope_signing_bytes(
            kind.c_str(), lower(author_identity_hex).c_str(), root_hex.c_str(),
            cert_token.c_str(),
            reinterpret_cast<const uint8_t *>(payload.data()), payload.size(),
            &bytes, &bytes_len) != 0)
        return std::string();
    uint8_t sig[64];
    bool signed_ok = p2pp_daemon_sign(
        d, reinterpret_cast<const unsigned char *>(bytes), bytes_len, sig) == 0;
    free(bytes);
    if (!signed_ok)
        return std::string();
    char *payload_b64 = p2pp_base64url_encode(
        reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    if (!payload_b64)
        return std::string();
    std::ostringstream out;
    out << "{\"peeria_envelope\":1,\"kind\":" << quote(kind)
        << ",\"author\":" << quote(lower(author_identity_hex))
        << ",\"root_pk\":" << quote(root_hex)
        << ",\"device_cert\":" << quote(cert_token)
        << ",\"root_chain\":[";
    bool cfirst = true;
    for (const std::string &tok : chain_tokens) {
        if (!cfirst) out << ",";
        cfirst = false;
        out << quote(tok);
    }
    out << "],\"payload\":" << quote(payload_b64)
        << ",\"sig_alg\":\"ed25519\",\"sig\":" << quote(hexOf(sig, sizeof(sig)))
        << "}";
    free(payload_b64);
    return out.str();
}

bool parseSignedEnvelopeJson(const std::string &raw, SignedEnvelope &out)
{
    if (raw.empty() || raw[0] != '{')
        return false;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return false;
    const Value *ver = root.get("peeria_envelope");
    if (!ver || !ver->isNumber() || ver->number != 1)
        return false;
    SignedEnvelope env;
    env.version = 1;
    env.kind = root.getString("kind", "");
    env.author_hex = lower(root.getString("author", ""));
    env.root_hex = lower(root.getString("root_pk", ""));
    env.device_cert_token = root.getString("device_cert", "");
    if (const Value *chain = root.get("root_chain")) {
        if (chain->isArray())
            for (const Value &tv : chain->array)
                if (tv.isString() && !tv.string.empty())
                    env.root_chain_tokens.push_back(tv.string);
    }
    env.sig_alg = root.getString("sig_alg", "");
    env.sig_hex = lower(root.getString("sig", ""));
    const std::string payload_b64 = root.getString("payload", "");
    if (payload_b64.empty() || env.kind.empty() || env.author_hex.empty())
        return false;
    uint8_t *decoded = nullptr;
    size_t decoded_len = 0;
    if (p2pp_base64url_decode(payload_b64.c_str(), &decoded, &decoded_len) != 0)
        return false;
    env.payload.assign(reinterpret_cast<const char *>(decoded), decoded_len);
    free(decoded);
    out = std::move(env);
    return true;
}

bool verifySignedEnvelopeJson(const std::string &raw,
                              const std::string &expected_kind,
                              const char *required_capability,
                              SignedEnvelope &out,
                              std::string &error)
{
    SignedEnvelope env;
    if (!parseSignedEnvelopeJson(raw, env)) {
        error = "invalid signed envelope JSON";
        return false;
    }
    if (!expected_kind.empty() && env.kind != expected_kind) {
        error = "signed envelope kind mismatch";
        return false;
    }
    std::vector<const char *> chain_ptrs;
    chain_ptrs.reserve(env.root_chain_tokens.size());
    for (const std::string &tok : env.root_chain_tokens)
        chain_ptrs.push_back(tok.c_str());
    const char *reason = nullptr;
    if (!p2pp_envelope_verify_chain(
            env.kind.c_str(), env.author_hex.c_str(), env.root_hex.c_str(),
            env.device_cert_token.c_str(),
            chain_ptrs.empty() ? nullptr : chain_ptrs.data(),
            chain_ptrs.size(),
            reinterpret_cast<const uint8_t *>(env.payload.data()),
            env.payload.size(), env.sig_alg.c_str(), env.sig_hex.c_str(),
            required_capability,
            static_cast<uint64_t>(std::time(nullptr)),
            P2PP_CLOCK_SKEW_SECONDS, &reason)) {
        error = reason ? reason : "invalid signed envelope signature";
        return false;
    }
    out = std::move(env);
    return true;
}

std::string deviceDirectorySigningBytes(const DeviceDirectory &dir)
{
    std::string out = "peeria-device-directory-v1\n";
    signField(out, lower(dir.identity_pk_hex));
    signField(out, lower(dir.root_pk_hex));
    signField(out, dir.revision);
    signField(out, dir.issued_at);
    signField(out, static_cast<uint64_t>(dir.root_chain_tokens.size()));
    for (const std::string &tok : dir.root_chain_tokens)
        signField(out, tok);
    std::vector<std::string> certs;
    certs.reserve(dir.devices.size());
    for (const DeviceDirectoryEntry &d : dir.devices)
        certs.push_back(d.cert_token);
    std::sort(certs.begin(), certs.end());
    signField(out, static_cast<uint64_t>(certs.size()));
    for (const std::string &c : certs)
        signField(out, c);
    std::vector<std::string> revoked = dir.revoked_serials;
    std::sort(revoked.begin(), revoked.end());
    signField(out, static_cast<uint64_t>(revoked.size()));
    for (const std::string &s : revoked)
        signField(out, s);
    return out;
}

std::string buildDeviceDirectoryJson(const DeviceDirectory &dir)
{
    std::ostringstream out;
    out << "{\"v\":" << dir.version
        << ",\"identity_pk\":" << quote(lower(dir.identity_pk_hex))
        << ",\"root_pk\":" << quote(lower(dir.root_pk_hex))
        << ",\"revision\":" << dir.revision
        << ",\"issued_at\":" << dir.issued_at
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : dir.root_chain_tokens) {
        if (!first) out << ",";
        first = false;
        out << quote(tok);
    }
    out << "],\"devices\":[";
    first = true;
    for (const DeviceDirectoryEntry &d : dir.devices) {
        if (!first) out << ",";
        first = false;
        out << "{\"cert\":" << quote(d.cert_token)
            << ",\"name\":" << quote(d.name)
            << ",\"kind\":" << quote(d.kind)
            << ",\"device_pk\":" << quote(lower(d.device_pk))
            << ",\"serial\":" << quote(lower(d.serial))
            << ",\"issued_at\":" << d.issued_at
            << ",\"expires_at\":" << d.expires_at
            << ",\"revoked\":" << (d.revoked ? "true" : "false")
            << ",\"revoked_at\":" << d.revoked_at << "}";
    }
    out << "],\"revoked_serials\":[";
    std::vector<std::string> revoked = dir.revoked_serials;
    std::sort(revoked.begin(), revoked.end());
    first = true;
    for (const std::string &s : revoked) {
        if (!first) out << ",";
        first = false;
        out << quote(lower(s));
    }
    out << "],\"sig_alg\":" << quote(dir.sig_alg)
        << ",\"sig\":" << quote(lower(dir.sig_hex)) << "}";
    return out.str();
}

bool deviceDirectoryRejectsSerial(const DeviceDirectory &dir,
                                  const std::string &serial)
{
    const std::string s = lower(serial);
    if (s.empty()) return true;
    for (const std::string &rs : dir.revoked_serials)
        if (lower(rs) == s) return true;
    return false;
}

bool verifyDeviceDirectoryJson(const std::string &raw,
                               const std::string &expected_identity_hex,
                               DeviceDirectory &out, std::string &error)
{
    if (raw.empty() || raw[0] != '{') {
        error = "invalid device directory JSON";
        return false;
    }
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "invalid device directory JSON";
        return false;
    }
    DeviceDirectory dir;
    dir.version = static_cast<int>(root.getInt("v", 1));
    dir.identity_pk_hex = lower(root.getString("identity_pk", ""));
    dir.root_pk_hex = lower(root.getString("root_pk", ""));
    dir.revision = static_cast<uint64_t>(root.getInt("revision", 0));
    dir.issued_at = static_cast<uint64_t>(root.getInt("issued_at", 0));
    if (!looksLikeHex(dir.identity_pk_hex, 64) ||
        !looksLikeHex(dir.root_pk_hex, 64) ||
        dir.issued_at == 0) {
        error = "device directory missing identity/root/timestamp";
        return false;
    }
    if (!expected_identity_hex.empty() &&
        dir.identity_pk_hex != lower(expected_identity_hex)) {
        error = "device directory is for a different identity";
        return false;
    }
    if (const Value *chain = root.get("root_chain")) {
        if (chain->isArray())
            for (const Value &tv : chain->array)
                if (tv.isString() && !tv.string.empty())
                    dir.root_chain_tokens.push_back(tv.string);
    }
    const Value *devices = root.get("devices");
    if (devices && devices->isArray()) {
        for (const Value &dv : devices->array) {
            if (!dv.isObject()) continue;
            DeviceDirectoryEntry e;
            e.cert_token = dv.getString("cert", "");
            e.name = dv.getString("name", "");
            e.kind = dv.getString("kind", "");
            e.device_pk = lower(dv.getString("device_pk", ""));
            e.serial = lower(dv.getString("serial", ""));
            e.issued_at = static_cast<uint64_t>(dv.getInt("issued_at", 0));
            e.expires_at = static_cast<uint64_t>(dv.getInt("expires_at", 0));
            e.revoked = dv.getBool("revoked", false);
            e.revoked_at = static_cast<uint64_t>(dv.getInt("revoked_at", 0));
            if (e.cert_token.empty()) {
                error = "device directory entry missing certificate";
                return false;
            }
            dir.devices.push_back(std::move(e));
        }
    }
    if (const Value *rv = root.get("revoked_serials")) {
        if (rv->isArray())
            for (const Value &sv : rv->array)
                if (sv.isString() && !sv.string.empty())
                    dir.revoked_serials.push_back(lower(sv.string));
    }
    dir.sig_alg = root.getString("sig_alg", "");
    dir.sig_hex = lower(root.getString("sig", ""));
    if (!p2pp_identity_alg_is_signing(dir.sig_alg.c_str()) ||
        !looksLikeHex(dir.sig_hex, 128)) {
        error = "device directory signature metadata invalid";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    uint8_t identity_pk[32], root_pk[32], sig[64];
    if (!parseHex64(dir.identity_pk_hex, identity_pk) ||
        !parseHex64(dir.root_pk_hex, root_pk) ||
        !parseHex64Bytes(dir.sig_hex, sig)) {
        error = "device directory key/signature invalid";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (!dir.root_chain_tokens.empty()) {
        std::vector<const char *> ptrs;
        ptrs.reserve(dir.root_chain_tokens.size());
        for (const std::string &tok : dir.root_chain_tokens)
            ptrs.push_back(tok.c_str());
        p2pp_root_chain_t chain;
        const char *reason = nullptr;
        if (p2pp_root_chain_from_tokens(identity_pk, 0, ptrs.data(), ptrs.size(),
                                        now, P2PP_CLOCK_SKEW_SECONDS, &chain,
                                        &reason) != 0) {
            error = reason ? reason : "invalid directory root chain";
            return false;
        }
        uint8_t cur_pk[32];
        char cur_alg[16];
        if (p2pp_root_chain_current(&chain, now, P2PP_CLOCK_SKEW_SECONDS,
                                    cur_pk, cur_alg, nullptr, &reason) != 0) {
            error = reason ? reason : "directory root chain expired";
            return false;
        }
        if (memcmp(cur_pk, root_pk, 32) != 0 ||
            strcmp(cur_alg, P2PP_ALG_ED25519) != 0) {
            error = "device directory root key does not match rotation chain";
            return false;
        }
    } else if (memcmp(identity_pk, root_pk, 32) != 0) {
        error = "device directory is missing root rotation chain";
        return false;
    }
    const std::string bytes = deviceDirectorySigningBytes(dir);
    if (crypto_sign_verify_detached(
            sig, reinterpret_cast<const unsigned char *>(bytes.data()),
            bytes.size(), root_pk) != 0) {
        error = "invalid device directory signature";
        return false;
    }
    for (DeviceDirectoryEntry &e : dir.devices) {
        p2pp_device_cert_t cert;
        const char *reason = nullptr;
        if (p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) != 0 ||
            !p2pp_device_cert_verify(&cert, cert.issued_at, 0, &reason) ||
            memcmp(cert.root_pk, root_pk, 32) != 0) {
            error = reason ? reason : "invalid certificate in device directory";
            return false;
        }
        char dev_hex[65], serial_hex[65];
        p2pp_bytes_to_hex(cert.device_pk, 32, dev_hex);
        snprintf(serial_hex, sizeof(serial_hex), "%s", cert.serial);
        if (!e.device_pk.empty() && e.device_pk != lower(dev_hex)) {
            error = "device directory entry device key mismatch";
            return false;
        }
        if (e.serial.empty()) e.serial = lower(serial_hex);
        else if (e.serial != lower(serial_hex)) {
            error = "device directory entry serial mismatch";
            return false;
        }
        if (e.name.empty()) e.name = cert.name;
        if (e.kind.empty()) e.kind = cert.kind;
        if (e.issued_at == 0) e.issued_at = cert.issued_at;
        if (e.expires_at == 0) e.expires_at = cert.expires_at;
    }
    out = std::move(dir);
    return true;
}

std::string readTextFileLimited(const std::string &path, size_t max_bytes)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return std::string();
    std::string data;
    data.resize(max_bytes);
    f.read(&data[0], static_cast<std::streamsize>(max_bytes));
    data.resize(static_cast<size_t>(f.gcount()));
    return data;
}
