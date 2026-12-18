#include "media.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <random>
#include <sstream>

#include "json.h"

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

std::string buildPostJson(const ParsedPost &post)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"post\""
        << ",\"id\":" << quote(post.id)
        << ",\"author\":" << quote(post.author_pk_hex)
        << ",\"ts\":" << post.timestamp
        << ",\"text\":" << quote(post.text)
        << ",\"media\":[";
    bool first = true;
    for (const MediaRef &m : post.media) {
        if (!first) out << ",";
        first = false;
        out << "{\"infohash\":" << quote(m.infohash)
            << ",\"name\":" << quote(m.name)
            << ",\"size\":" << m.size
            << ",\"mime\":" << quote(m.mime)
            << ",\"kind\":" << quote(m.kind)
            << "}";
    }
    out << "]}\n";
    return out.str();
}

bool parsePostJson(const std::string &text, ParsedPost &out)
{
    Value root;
    if (!peeria::json::parse(text, root) || !root.isObject())
        return false;
    out = ParsedPost();
    out.id = root.getString("id", "");
    out.author_pk_hex = root.getString("author", "");
    out.timestamp = static_cast<uint64_t>(root.getInt("ts", 0));
    out.text = root.getString("text", "");
    const Value *media = root.get("media");
    if (media && media->isArray()) {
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
            out.media.push_back(std::move(m));
        }
    }
    return true;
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
