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
        out << "{\"infohash\":" << quote(m.infohash)
            << ",\"name\":" << quote(m.name)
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
            << ",\"device_cert\":" << quote(post.device_cert_token);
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
    if (p2pp_device_cert_from_token(post.device_cert_token.c_str(), &cert) != 0 ||
        !p2pp_device_cert_verify(&cert, static_cast<uint64_t>(std::time(nullptr)),
                                 P2PP_CLOCK_SKEW_SECONDS, nullptr))
        return false;
    if (memcmp(cert.root_pk, root_pk, 32) != 0 ||
        memcmp(cert.root_pk, author_pk, 32) != 0 ||
        memcmp(cert.device_pk, device_pk, 32) != 0 ||
        !p2pp_device_cert_has_capability(&cert, "post"))
        return false;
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
            if (!looksLikeHex(m.infohash, 40))
                continue;
            m.name = mv.getString("name", m.infohash.substr(0, 12));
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
        out << "{\"infohash\":" << quote(m.infohash)
            << ",\"name\":" << quote(m.name)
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
                                    const std::string &author_root_hex,
                                    const std::string &cert_token,
                                    const std::string &payload)
{
    if (!d || kind.empty() || !looksLikeHex(author_root_hex, 64) ||
        cert_token.empty())
        return std::string();
    if (sodium_init() < 0)
        return std::string();
    char *bytes = nullptr;
    size_t bytes_len = 0;
    if (p2pp_envelope_signing_bytes(
            kind.c_str(), author_root_hex.c_str(), author_root_hex.c_str(),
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
        << ",\"author\":" << quote(lower(author_root_hex))
        << ",\"root_pk\":" << quote(lower(author_root_hex))
        << ",\"device_cert\":" << quote(cert_token)
        << ",\"payload\":" << quote(payload_b64)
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
    const char *reason = nullptr;
    if (!p2pp_envelope_verify(
            env.kind.c_str(), env.author_hex.c_str(), env.root_hex.c_str(),
            env.device_cert_token.c_str(),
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
