#include "link_preview.h"
#include "hashtags.h"
#include "json.h"

extern "C" {
#include "p2pp/merkle.h" /* SHA-256 helper: p2pp_merkle_hash_block */
}

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

namespace peeria {
namespace links {

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool isSchemeChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.'; }
bool isHexChar(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
bool isUrlChar(char c)
{
    unsigned char u = static_cast<unsigned char>(c);
    return u > 0x20 && u < 0x7f && c != '"' && c != '<' && c != '>' && c != '\\';
}
bool isTokenChar(char c)
{
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '~';
}

std::string htmlDecode(const std::string &in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '&') {
            out.push_back(in[i]);
            continue;
        }
        size_t semi = in.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 12) {
            out.push_back(in[i]);
            continue;
        }
        std::string ent = in.substr(i + 1, semi - i - 1);
        std::string low = lower(ent);
        if (low == "amp") out.push_back('&');
        else if (low == "lt") out.push_back('<');
        else if (low == "gt") out.push_back('>');
        else if (low == "quot") out.push_back('"');
        else if (low == "apos" || low == "#39" || low == "#x27") out.push_back('\'');
        else if (low == "nbsp") out.push_back(' ');
        else if (!low.empty() && low[0] == '#') {
            unsigned long cp = 0;
            try {
                if (low.size() > 1 && low[1] == 'x')
                    cp = std::stoul(low.substr(2), nullptr, 16);
                else
                    cp = std::stoul(low.substr(1), nullptr, 10);
            } catch (...) {
                cp = 0;
            }
            if (cp >= 32 && cp < 0x7f) out.push_back(static_cast<char>(cp));
            else if (cp == 0x2014) out += "--";
            else if (cp == 0x2013) out += "-";
            else if (cp == 0x2018 || cp == 0x2019) out.push_back('\'');
            else if (cp == 0x201c || cp == 0x201d) out.push_back('"');
            else out.push_back(' ');
        } else {
            out.push_back(in[i]);
            continue;
        }
        i = semi;
    }
    return out;
}

std::string stripTags(const std::string &in)
{
    std::string out;
    bool in_tag = false;
    for (char c : in) {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; out.push_back(' '); continue; }
        if (!in_tag) out.push_back(c);
    }
    return trim(htmlDecode(out));
}

std::string limitString(std::string s, size_t max_len)
{
    s = trim(s);
    if (s.size() > max_len) {
        s.resize(max_len);
        while (!s.empty() &&
               (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)
            s.pop_back();
        s += "...";
    }
    return s;
}

bool extractAttribute(const std::string &tag, const std::string &name,
                      std::string &value)
{
    const std::string ltag = lower(tag);
    const std::string lname = lower(name);
    size_t pos = 0;
    while (pos < ltag.size()) {
        size_t found = ltag.find(lname, pos);
        if (found == std::string::npos) return false;
        if (found > 0 && (std::isalnum(static_cast<unsigned char>(ltag[found - 1])) ||
                          ltag[found - 1] == '-' || ltag[found - 1] == '_')) {
            pos = found + lname.size();
            continue;
        }
        size_t after = found + lname.size();
        while (after < ltag.size() && std::isspace(static_cast<unsigned char>(ltag[after]))) ++after;
        if (after >= ltag.size() || ltag[after] != '=') {
            pos = found + lname.size();
            continue;
        }
        ++after;
        while (after < ltag.size() && std::isspace(static_cast<unsigned char>(ltag[after]))) ++after;
        if (after >= tag.size()) return false;
        char quote = tag[after];
        if (quote == '"' || quote == '\'') {
            ++after;
            size_t end = tag.find(quote, after);
            if (end == std::string::npos) end = tag.size();
            value = htmlDecode(tag.substr(after, end - after));
            return true;
        }
        size_t end = after;
        while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>') ++end;
        value = htmlDecode(tag.substr(after, end - after));
        return true;
    }
    return false;
}

std::string queryParam(const std::string &query, const std::string &key)
{
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t amp = query.find('&', pos);
        std::string item = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = item.find('=');
        std::string k = eq == std::string::npos ? item : item.substr(0, eq);
        std::string v = eq == std::string::npos ? "" : item.substr(eq + 1);
        if (lower(k) == lower(key))
            return percentDecode(v);
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return std::string();
}

std::vector<std::string> splitPath(const std::string &path)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < path.size()) {
        while (pos < path.size() && path[pos] == '/') ++pos;
        if (pos >= path.size()) break;
        size_t next = path.find('/', pos);
        out.push_back(percentDecode(path.substr(pos, next == std::string::npos ? std::string::npos : next - pos)));
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return out;
}

bool validVideoId(const std::string &id, size_t min_len = 6, size_t max_len = 64)
{
    if (id.size() < min_len || id.size() > max_len) return false;
    for (char c : id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'))
            return false;
    }
    return true;
}

std::string lowerHost(const std::string &host)
{
    std::string h = lower(host);
    if (h.rfind("www.", 0) == 0) h = h.substr(4);
    if (h.rfind("mobile.", 0) == 0 && h.size() > 7) h = h.substr(7);
    if (h.rfind("m.", 0) == 0 && h.size() > 2) h = h.substr(2);
    return h;
}

void applyPlatformImpl(LinkPreviewData &out, const LinkPlatform &p)
{
    if (out.platform.empty()) {
        out.platform = p.id;
        out.platform_label = p.label;
        out.video_id = p.video_id;
        out.embed_url = p.embed_url;
        out.direct_media = p.direct_media;
    }
    out.social = out.social || p.social;
    if (p.social) {
        out.media_kind = "page";
    } else if (!p.media_kind.empty() &&
               (out.media_kind.empty() || out.media_kind == "page")) {
        out.media_kind = p.media_kind;
    }
}

std::string resolveAgainstBase(const UrlParts &base, const std::string &base_url,
                               const std::string &ref)
{
    if (ref.empty()) return std::string();
    if (ref.rfind("http://", 0) == 0 || ref.rfind("https://", 0) == 0)
        return ref;
    if (ref.rfind("//", 0) == 0)
        return base.scheme + ":" + ref;
    const std::string origin = base.scheme + "://" + base.host +
        (base.port > 0 ? ":" + std::to_string(base.port) : "");
    if (ref[0] == '/') return origin + ref;
    size_t slash = base_url.find_last_of('/');
    std::string dir = slash == std::string::npos ? origin + "/" : base_url.substr(0, slash + 1);
    return dir + ref;
}

} // namespace

std::string percentEncode(const std::string &text)
{
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string approvedEmbedFrameSources()
{
    return "https://www.youtube-nocookie.com https://www.youtube.com "
           "https://consent.youtube.com https://player.vimeo.com "
           "https://www.dailymotion.com https://rumble.com "
           "https://www.bitchute.com https://odysee.com "
           "https://player.twitch.tv https://www.tiktok.com "
           "https://platform.twitter.com https://platform.x.com "
           "https://www.instagram.com https://www.facebook.com";
}

bool isApprovedEmbedUrl(const std::string &url)
{
    UrlParts parts;
    if (!parseUrl(url, parts, nullptr) || parts.scheme != "https" ||
        parts.port != 0)
        return false;
    static const char *const hosts[] = {
        "www.youtube-nocookie.com", "www.youtube.com",
        "consent.youtube.com", "player.vimeo.com",
        "www.dailymotion.com", "rumble.com", "www.bitchute.com",
        "odysee.com", "player.twitch.tv", "www.tiktok.com",
        "platform.twitter.com", "platform.x.com",
        "www.instagram.com", "www.facebook.com"
    };
    for (const char *host : hosts) {
        if (parts.host == host)
            return true;
    }
    return false;
}

std::string percentDecode(const std::string &text)
{
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() &&
            isHexChar(text[i + 1]) && isHexChar(text[i + 2])) {
            auto val = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                return c - 'A' + 10;
            };
            out.push_back(static_cast<char>((val(text[i + 1]) << 4) | val(text[i + 2])));
            i += 2;
        } else if (text[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

bool parseUrl(const std::string &url, UrlParts &out, std::string *error)
{
    out = UrlParts();
    auto fail = [&](const char *msg) {
        if (error) *error = msg;
        return false;
    };
    if (url.empty() || url.size() > 2048) return fail("URL is empty or too long");
    for (unsigned char c : url)
        if (c < 0x20 || c == 0x7f) return fail("URL contains control characters");
    std::string rest;
    if (url.rfind("https://", 0) == 0) {
        out.scheme = "https";
        rest = url.substr(8);
    } else if (url.rfind("http://", 0) == 0) {
        out.scheme = "http";
        rest = url.substr(7);
    } else {
        return fail("only http and https URLs are allowed");
    }
    if (rest.empty()) return fail("URL has no host");
    size_t hash = rest.find('#');
    if (hash != std::string::npos) {
        out.fragment = rest.substr(hash + 1);
        rest = rest.substr(0, hash);
    }
    size_t q = rest.find('?');
    std::string authority;
    if (q != std::string::npos) {
        authority = rest.substr(0, q);
        out.query = rest.substr(q + 1);
    } else {
        authority = rest;
    }
    size_t slash = authority.find('/');
    if (slash != std::string::npos) {
        out.path = authority.substr(slash);
        authority = authority.substr(0, slash);
    } else {
        out.path = "/";
    }
    if (authority.empty()) return fail("URL has no host");
    if (authority.find('@') != std::string::npos)
        return fail("credentials in URLs are not allowed");
    std::string host;
    std::string port_str;
    if (authority.front() == '[') {
        size_t close = authority.find(']');
        if (close == std::string::npos) return fail("malformed IPv6 host");
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size() && authority[close + 1] == ':')
            port_str = authority.substr(close + 2);
    } else {
        size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            host = authority.substr(0, colon);
            port_str = authority.substr(colon + 1);
        } else {
            host = authority;
        }
    }
    if (host.empty()) return fail("URL has no host");
    if (!port_str.empty()) {
        char *end = nullptr;
        long p = std::strtol(port_str.c_str(), &end, 10);
        if (!end || *end || p < 1 || p > 65535)
            return fail("invalid URL port");
        if (!((out.scheme == "http" && p == 80) ||
              (out.scheme == "https" && p == 443)))
            out.port = static_cast<int>(p);
    }
    for (char c : host) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' ||
              c == '-' || c == ':'))
            return fail("invalid URL host");
    }
    out.host = lower(host);
    if (out.path.empty() || out.path.front() != '/')
        out.path = "/" + out.path;
    if (error) error->clear();
    return true;
}

bool isSafeHttpUrl(const std::string &url, std::string *error)
{
    UrlParts parts;
    if (!parseUrl(url, parts, error))
        return false;
    if (isBlockedHostname(parts.host, error))
        return false;
    /* Restrict to standard web ports to keep SSRF surface small. */
    if (parts.port != 0) {
        if (error) *error = "non-standard URL ports are not fetched";
        return false;
    }
    return true;
}

bool isBlockedHostname(const std::string &host, std::string *reason)
{
    const std::string h = lower(host);
    if (h.empty()) {
        if (reason) *reason = "empty host";
        return true;
    }
    if (h == "localhost" || h == "localhost.localdomain" ||
        h.size() > 6 && h.compare(h.size() - 6, 6, ".local") == 0 ||
        h.size() > 9 && h.compare(h.size() - 9, 9, ".localhost") == 0 ||
        h.size() > 9 && h.compare(h.size() - 9, 9, ".internal") == 0 ||
        h == "metadata.google.internal") {
        if (reason) *reason = "local host names are not fetched";
        return true;
    }
    if (isBlockedAddress(h, reason))
        return true;
    return false;
}

bool isBlockedAddress(const std::string &ip, std::string *reason)
{
    struct in_addr v4;
    if (inet_pton(AF_INET, ip.c_str(), &v4) == 1) {
        const uint32_t x = ntohl(v4.s_addr);
        const uint32_t a = (x >> 24) & 0xff;
        const uint32_t b = (x >> 16) & 0xff;
        bool blocked = a == 0 || a == 10 || a == 127 || a >= 224 ||
                       (a == 169 && b == 254) ||
                       (a == 172 && b >= 16 && b <= 31) ||
                       (a == 192 && b == 168) ||
                       (a == 100 && b >= 64 && b <= 127) ||
                       (a == 192 && b == 0 && ((x >> 8) & 0xff) == 0) ||
                       (a == 198 && (b == 18 || b == 19)) ||
                       (a == 198 && b == 51 && ((x >> 8) & 0xff) == 100) ||
                       (a == 203 && b == 0 && ((x >> 8) & 0xff) == 113);
        if (blocked) {
            if (reason) *reason = "private/local IP addresses are not fetched";
            return true;
        }
        return false;
    }
    struct in6_addr v6;
    if (inet_pton(AF_INET6, ip.c_str(), &v6) == 1) {
        const unsigned char *b = v6.s6_addr;
        static const unsigned char zero[16] = {0};
        if (std::memcmp(b, zero, 15) == 0 && (b[15] == 0 || b[15] == 1)) {
            if (reason) *reason = "private/local IP addresses are not fetched";
            return true; /* :: and ::1 */
        }
        if ((b[0] & 0xfe) == 0xfc || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) ||
            b[0] == 0xff) {
            if (reason) *reason = "private/local IP addresses are not fetched";
            return true;
        }
        /* IPv4-mapped ::ffff:a.b.c.d */
        bool mapped = true;
        for (int i = 0; i < 10; ++i) if (b[i] != 0) { mapped = false; break; }
        if (mapped && b[10] == 0xff && b[11] == 0xff) {
            char v4s[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, b + 12, v4s, sizeof(v4s));
            return isBlockedAddress(v4s, reason);
        }
        return false;
    }
    return false;
}

std::string normalizeUrlForCache(const std::string &url)
{
    UrlParts p;
    if (!parseUrl(url, p, nullptr))
        return url;
    std::string out = p.scheme + "://" + p.host +
        (p.port > 0 ? ":" + std::to_string(p.port) : "") + p.path;
    std::vector<std::pair<std::string, std::string>> params;
    if (!p.query.empty()) {
        size_t pos = 0;
        while (pos <= p.query.size()) {
            size_t amp = p.query.find('&', pos);
            std::string item = p.query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
            if (!item.empty()) {
                size_t eq = item.find('=');
                std::string k = eq == std::string::npos ? item : item.substr(0, eq);
                std::string kl = lower(k);
                if (kl.rfind("utm_", 0) != 0 && kl != "fbclid" && kl != "gclid" &&
                    kl != "si" && kl != "feature")
                    params.emplace_back(k, eq == std::string::npos ? "" : item.substr(eq + 1));
            }
            if (amp == std::string::npos) break;
            pos = amp + 1;
        }
    }
    if (!params.empty()) {
        out += "?";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i) out += "&";
            out += params[i].first;
            if (!params[i].second.empty()) out += "=" + params[i].second;
        }
    }
    return out;
}

std::string urlCacheKey(const std::string &url)
{
    const std::string norm = normalizeUrlForCache(url);
    unsigned char hash[32];
    if (p2pp_merkle_hash_block(
            reinterpret_cast<const unsigned char *>(norm.data()),
            norm.size(), hash) != 0)
        return std::string();
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (unsigned char b : hash) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0f]);
    }
    return out;
}

std::vector<std::string> extractLinks(const std::string &text, size_t max_links)
{
    std::vector<std::string> links;
    if (max_links == 0) return links;
    std::set<std::string> seen;
    size_t i = 0;
    while (i < text.size() && links.size() < max_links) {
        size_t http = text.find("http://", i);
        size_t https = text.find("https://", i);
        size_t start = std::min(http == std::string::npos ? text.size() : http,
                                https == std::string::npos ? text.size() : https);
        if (start >= text.size()) break;
        if (start > 0) {
            unsigned char prev = static_cast<unsigned char>(text[start - 1]);
            if (std::isalnum(prev) || prev == '_' || prev == '@') {
                i = start + 4;
                continue;
            }
        }
        size_t end = start;
        while (end < text.size() && isUrlChar(text[end])) ++end;
        std::string raw = text.substr(start, end - start);
        while (!raw.empty() && (raw.back() == '.' || raw.back() == ',' ||
                                raw.back() == ';' || raw.back() == ':' ||
                                raw.back() == '!' || raw.back() == '?'))
            raw.pop_back();
        while (!raw.empty() && (raw.back() == ')' || raw.back() == ']' || raw.back() == '}')) {
            char open = raw.back() == ')' ? '(' : (raw.back() == ']' ? '[' : '{');
            char close = raw.back();
            size_t opens = std::count(raw.begin(), raw.end(), open);
            size_t closes = std::count(raw.begin(), raw.end(), close);
            if (closes > opens) raw.pop_back();
            else break;
        }
        if (!raw.empty() && raw.size() <= 2048 && isSafeHttpUrl(raw, nullptr)) {
            const std::string key = normalizeUrlForCache(raw);
            if (seen.insert(key).second)
                links.push_back(raw);
        }
        i = start + std::max<size_t>(1, end - start);
    }
    return links;
}

std::string escapeHtml(const std::string &text)
{
    std::string out;
    out.reserve(text.size() + 16);
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

static std::string linkifyHashtagsInPlain(const std::string &text)
{
    std::vector<peeria::hashtags::Token> tokens =
        peeria::hashtags::findTokens(text, 32);
    if (tokens.empty())
        return escapeHtml(text);
    std::string out;
    size_t pos = 0;
    for (const auto &tok : tokens) {
        if (tok.start < pos)
            continue;
        out += escapeHtml(text.substr(pos, tok.start - pos));
        std::string href = "peeria-tag:" + tok.canonical;
        out += "<a href=\"" + escapeHtml(href) + "\">" +
               escapeHtml(tok.display) + "</a>";
        pos = tok.start + tok.length;
    }
    out += escapeHtml(text.substr(pos));
    return out;
}

std::string linkifyHtml(const std::string &text)
{
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        size_t http = text.find("http://", i);
        size_t https = text.find("https://", i);
        size_t start = std::min(http == std::string::npos ? text.size() : http,
                                https == std::string::npos ? text.size() : https);
        if (start >= text.size()) {
            out += linkifyHashtagsInPlain(text.substr(i));
            break;
        }
        if (start > 0) {
            unsigned char prev = static_cast<unsigned char>(text[start - 1]);
            if (std::isalnum(prev) || prev == '_' || prev == '@') {
                out += escapeHtml(text.substr(i, start - i + 4));
                i = start + 4;
                continue;
            }
        }
        out += linkifyHashtagsInPlain(text.substr(i, start - i));
        size_t end = start;
        while (end < text.size() && isUrlChar(text[end])) ++end;
        std::string url = text.substr(start, end - start);
        std::string suffix;
        while (!url.empty() && (url.back() == '.' || url.back() == ',' ||
                                url.back() == ';' || url.back() == ':' ||
                                url.back() == '!' || url.back() == '?')) {
            suffix.insert(suffix.begin(), url.back());
            url.pop_back();
        }
        while (!url.empty() && (url.back() == ')' || url.back() == ']' || url.back() == '}')) {
            char open = url.back() == ')' ? '(' : (url.back() == ']' ? '[' : '{');
            size_t opens = std::count(url.begin(), url.end(), open);
            size_t closes = std::count(url.begin(), url.end(), url.back());
            if (closes > opens) {
                suffix.insert(suffix.begin(), url.back());
                url.pop_back();
            } else break;
        }
        if (!url.empty() && isSafeHttpUrl(url, nullptr)) {
            out += "<a href=\"" + escapeHtml(url) + "\" target=\"_blank\" rel=\"noopener noreferrer\">" +
                   escapeHtml(url) + "</a>";
        } else {
            out += escapeHtml(url);
        }
        out += escapeHtml(suffix);
        i = end;
    }
    return out;
}

std::string stripLinksForDisplay(const std::string &text)
{
    std::string raw_out;
    size_t i = 0;
    while (i < text.size()) {
        const size_t http = text.find("http://", i);
        const size_t https = text.find("https://", i);
        const size_t start = std::min(
            http == std::string::npos ? text.size() : http,
            https == std::string::npos ? text.size() : https);
        if (start >= text.size()) {
            raw_out += text.substr(i);
            break;
        }
        if (start > 0) {
            const unsigned char prev = static_cast<unsigned char>(text[start - 1]);
            if (std::isalnum(prev) || prev == '_' || prev == '@') {
                raw_out += text.substr(i, start - i + 4);
                i = start + 4;
                continue;
            }
        }
        raw_out += text.substr(i, start - i);
        size_t end = start;
        while (end < text.size() && isUrlChar(text[end])) ++end;
        std::string raw = text.substr(start, end - start);
        std::string suffix;
        while (!raw.empty() && (raw.back() == '.' || raw.back() == ',' ||
                                raw.back() == ';' || raw.back() == ':' ||
                                raw.back() == '!' || raw.back() == '?')) {
            suffix.insert(suffix.begin(), raw.back());
            raw.pop_back();
        }
        while (!raw.empty() && (raw.back() == ')' || raw.back() == ']' ||
                                raw.back() == '}')) {
            const char open = raw.back() == ')' ? '(' : (raw.back() == ']' ? '[' : '{');
            const char close = raw.back();
            const size_t opens = std::count(raw.begin(), raw.end(), open);
            const size_t closes = std::count(raw.begin(), raw.end(), close);
            if (closes > opens) {
                suffix.insert(suffix.begin(), raw.back());
                raw.pop_back();
            } else {
                break;
            }
        }
        if (!raw.empty() && isSafeHttpUrl(raw, nullptr))
            raw_out += suffix;
        else
            raw_out += text.substr(start, end - start);
        i = end;
    }

    std::string out;
    bool pending_space = false;
    auto trim_trailing_space = [&]() {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t'))
            out.pop_back();
    };
    for (size_t j = 0; j < raw_out.size(); ++j) {
        const char c = raw_out[j];
        if (c == '\r') continue;
        if (c == '\n') {
            trim_trailing_space();
            if (!out.empty() && out.back() != '\n')
                out.push_back('\n');
            pending_space = false;
        } else if (std::isspace(static_cast<unsigned char>(c))) {
            pending_space = true;
        } else {
            if (pending_space && !out.empty() && out.back() != '\n' &&
                c != '.' && c != ',' && c != ';' && c != ':' &&
                c != '!' && c != '?' && c != ')' && c != ']' && c != '}')
                out.push_back(' ');
            pending_space = false;
            out.push_back(c);
        }
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ' ||
                            out.back() == '\t'))
        out.pop_back();
    size_t begin = 0;
    while (begin < out.size() && (out[begin] == '\n' || out[begin] == ' ' ||
                                  out[begin] == '\t'))
        ++begin;
    return out.substr(begin);
}

bool detectVideoPlatform(const std::string &url, LinkPlatform &out)
{
    out = LinkPlatform();
    UrlParts p;
    if (!parseUrl(url, p, nullptr)) return false;
    const std::string host = lowerHost(p.host);
    const std::vector<std::string> segs = splitPath(p.path);
    auto finish = [&](const std::string &id, const std::string &label,
                      const std::string &canonical, const std::string &thumb,
                      const std::string &oembed, const std::string &api,
                      const std::string &embed, const std::string &kind) {
        out.id = id;
        out.label = label;
        out.media_kind = kind;
        out.canonical_url = canonical.empty() ? normalizeUrlForCache(url) : canonical;
        out.thumbnail_url = thumb;
        out.oembed_url = oembed;
        out.api_url = api;
        out.embed_url = embed;
        out.direct_media = (id == "direct");
        return true;
    };

    if (host == "youtu.be" || host == "youtube.com" || host == "youtube-nocookie.com" ||
        host == "music.youtube.com") {
        std::string id;
        if (host == "youtu.be" && !segs.empty())
            id = segs.front();
        else if (!queryParam(p.query, "v").empty())
            id = queryParam(p.query, "v");
        else if (segs.size() >= 2 && (segs[0] == "shorts" || segs[0] == "live" ||
                                      segs[0] == "embed" || segs[0] == "v"))
            id = segs[1];
        if (!validVideoId(id, 6, 24)) return false;
        const std::string canonical = "https://www.youtube.com/watch?v=" + id;
        out.video_id = id;
        return finish("youtube", "YouTube", canonical,
                      "https://i.ytimg.com/vi/" + id + "/hqdefault.jpg",
                      "https://www.youtube.com/oembed?format=json&url=" + percentEncode(canonical),
                      "", "https://www.youtube-nocookie.com/embed/" + id, "video");
    }
    if (host == "rumble.com") {
        std::string id;
        for (const std::string &s : segs) {
            if (s.size() >= 2 && s[0] == 'v' &&
                std::isalnum(static_cast<unsigned char>(s[1]))) {
                std::string candidate = s;
                size_t dash = candidate.find('-');
                if (dash != std::string::npos) candidate = candidate.substr(0, dash);
                if (validVideoId(candidate, 2, 64)) {
                    id = candidate;
                    break;
                }
            }
        }
        if (id.empty()) return false;
        out.video_id = id;
        const std::string canonical = normalizeUrlForCache(url);
        return finish("rumble", "Rumble", canonical, "",
                      "https://rumble.com/api/Media/oembed.json?url=" + percentEncode(canonical),
                      "", "https://rumble.com/embed/" + id + "/", "video");
    }
    if (host == "bitchute.com") {
        std::string id;
        if (segs.size() >= 2 && segs[0] == "video") id = segs[1];
        else if (segs.size() >= 2 && segs[0] == "embed") id = segs[1];
        if (!validVideoId(id, 4, 64)) return false;
        const std::string canonical = "https://www.bitchute.com/video/" + id + "/";
        out.video_id = id;
        return finish("bitchute", "Bitchute", canonical, "", "",
                      "https://www.bitchute.com/api/video/" + id + "/",
                      "https://www.bitchute.com/embed/" + id + "/", "video");
    }
    if (host == "vimeo.com" || host == "player.vimeo.com") {
        std::string id;
        if (host == "player.vimeo.com" && segs.size() >= 2 && segs[0] == "video")
            id = segs[1];
        else {
            for (const std::string &s : segs)
                if (s.size() >= 5 && std::all_of(s.begin(), s.end(), [](char c) {
                        return std::isdigit(static_cast<unsigned char>(c));
                    })) {
                    id = s;
                    break;
                }
        }
        if (!validVideoId(id, 5, 16)) return false;
        const std::string canonical = "https://vimeo.com/" + id;
        out.video_id = id;
        return finish("vimeo", "Vimeo", canonical, "",
                      "https://vimeo.com/api/oembed.json?url=" + percentEncode(canonical),
                      "", "https://player.vimeo.com/video/" + id, "video");
    }
    if (host == "dailymotion.com" || host == "dai.ly") {
        std::string id;
        if (host == "dai.ly" && !segs.empty()) id = segs.front();
        else {
            for (size_t i = 0; i + 1 < segs.size(); ++i)
                if (segs[i] == "video" || segs[i] == "embed") {
                    id = segs[i + 1];
                    if (segs[i] == "embed" && i + 2 < segs.size() && segs[i + 1] == "video")
                        id = segs[i + 2];
                    break;
                }
        }
        if (!validVideoId(id, 4, 40)) return false;
        const std::string canonical = "https://www.dailymotion.com/video/" + id;
        out.video_id = id;
        return finish("dailymotion", "Dailymotion", canonical, "",
                      "https://www.dailymotion.com/services/oembed?format=json&url=" + percentEncode(canonical),
                      "", "https://www.dailymotion.com/embed/video/" + id, "video");
    }
    if (host == "odysee.com" || host == "lbry.tv") {
        std::string id = segs.empty() ? "" : segs.front();
        if (!validVideoId(id, 4, 120)) return false;
        out.video_id = id;
        return finish("odysee", "Odysee", normalizeUrlForCache(url), "", "", "",
                      "https://odysee.com/$/embed/" + p.path.substr(1), "video");
    }
    if (host == "twitch.tv" || host == "clips.twitch.tv") {
        std::string id;
        if (host == "clips.twitch.tv" && !segs.empty()) id = segs.front();
        else {
            for (size_t i = 0; i + 1 < segs.size(); ++i)
                if (segs[i] == "videos") { id = segs[i + 1]; break; }
                else if (segs[i] == "clip" && i + 1 < segs.size()) { id = segs[i + 1]; break; }
        }
        if (id.empty() || id.size() > 80) return false;
        out.video_id = id;
        return finish("twitch", "Twitch", normalizeUrlForCache(url), "", "", "",
                      "https://player.twitch.tv/?video=" + id + "&parent=localhost", "video");
    }
    auto validNumericId = [](const std::string &id, size_t min_len, size_t max_len) {
        if (id.size() < min_len || id.size() > max_len) return false;
        return std::all_of(id.begin(), id.end(), [](char c) {
            return std::isdigit(static_cast<unsigned char>(c)) != 0;
        });
    };
    if (host == "x.com" || host == "twitter.com") {
        std::string user, id;
        for (size_t i = 0; i + 1 < segs.size(); ++i) {
            if (segs[i] != "status" || !validNumericId(segs[i + 1], 1, 30))
                continue;
            id = segs[i + 1];
            if (i >= 2 && segs[i - 2] == "i" && segs[i - 1] == "web")
                user = "i";
            else if (i >= 1 && segs[i - 1] != "i")
                user = segs[i - 1];
            else if (i >= 1)
                user = "i";
            break;
        }
        if (id.empty()) return false;
        const std::string canonical = "https://x.com/" +
            (user.empty() ? "i" : user) + "/status/" + id;
        out.video_id = id;
        out.social = true;
        const bool ok = finish("x", "X", canonical, "", "", "", "", "page");
        out.oembed_url = "https://publish.x.com/oembed?url=" +
            percentEncode(canonical) + "&omit_script=1&dnt=true&theme=dark";
        out.embed_url = "https://platform.twitter.com/embed/Tweet.html?id=" +
            id + "&dnt=true&theme=dark";
        return ok;
    }
    if (host == "vm.tiktok.com" || host == "vt.tiktok.com") {
        out.video_id = "short";
        const bool ok = finish("tiktok", "TikTok", normalizeUrlForCache(url),
                               "", "", "", "", "page");
        out.resolve_redirect = true;
        out.social = true;
        return ok;
    }
    if (host == "tiktok.com") {
        std::string user, id;
        for (size_t i = 0; i + 1 < segs.size(); ++i) {
            if (segs[i] == "video" && validNumericId(segs[i + 1], 8, 25)) {
                id = segs[i + 1];
                if (i >= 1 && !segs[i - 1].empty() && segs[i - 1][0] == '@')
                    user = segs[i - 1];
                break;
            }
        }
        if (id.empty() && !segs.empty() && segs[0] == "t" &&
            segs.size() >= 2 && validNumericId(segs[1], 8, 25))
            id = segs[1];
        if (id.empty()) return false;
        const std::string canonical = "https://www.tiktok.com/" +
            (user.empty() ? std::string("video/") : user + "/video/") + id;
        out.video_id = id;
        out.social = true;
        const bool ok = finish("tiktok", "TikTok", canonical, "", "", "",
                               "https://www.tiktok.com/player/v1/" + id +
                                   "?music_info=1&description=1", "page");
        out.oembed_url = "https://www.tiktok.com/oembed?url=" +
            percentEncode(canonical);
        return ok;
    }
    if (host == "instagram.com") {
        if (segs.size() >= 2 &&
            (segs[0] == "p" || segs[0] == "reel" || segs[0] == "reels" || segs[0] == "tv") &&
            validVideoId(segs[1], 4, 80)) {
            const std::string kind = segs[0] == "reels" ? "reel" : segs[0];
            const std::string canonical = "https://www.instagram.com/" +
                kind + "/" + segs[1] + "/";
            out.video_id = segs[1];
            out.social = true;
            const bool ok = finish("instagram", "Instagram", canonical,
                                   "", "", "", "", "page");
            out.oembed_url = "https://graph.facebook.com/v27.0/instagram_oembed?url=" +
                percentEncode(canonical) + "&omitscript=true";
            out.embed_url = "https://www.instagram.com/" + kind + "/" +
                segs[1] + "/embed/";
            return ok;
        }
        return false;
    }
    if (host == "fb.watch") {
        if (p.path.empty() || p.path == "/") return false;
        out.video_id = segs.empty() ? "short" : segs.front();
        const bool ok = finish("facebook", "Facebook", normalizeUrlForCache(url),
                               "", "", "", "", "page");
        out.resolve_redirect = true;
        out.social = true;
        return ok;
    }
    if (host == "facebook.com") {
        const std::string canonical = normalizeUrlForCache(url);
        bool is_video = false;
        bool is_post = false;
        for (const std::string &seg : segs) {
            if (seg == "videos" || seg == "video" || seg == "watch" || seg == "reel")
                is_video = true;
            if (seg == "posts" || seg == "permalink.php" || seg == "story.php" ||
                seg == "photo.php" || seg == "share")
                is_post = true;
        }
        if (p.path.rfind("/permalink.php", 0) == 0 ||
            p.path.rfind("/story.php", 0) == 0 ||
            p.path.rfind("/photo.php", 0) == 0)
            is_post = true;
        const std::string endpoint = is_video ? "oembed_video"
            : (is_post ? "oembed_post" : "oembed_page");
        out.video_id = !segs.empty() ? segs.back() : std::string();
        out.social = true;
        const bool ok = finish("facebook", "Facebook", canonical, "", "", "", "", "page");
        out.oembed_url = "https://graph.facebook.com/v27.0/" + endpoint +
            "?url=" + percentEncode(canonical);
        if (is_video) {
            out.embed_url = "https://www.facebook.com/plugins/video.php?href=" +
                percentEncode(canonical) + "&show_text=false";
        } else if (is_post) {
            out.embed_url = "https://www.facebook.com/plugins/post.php?href=" +
                percentEncode(canonical) + "&show_text=true";
        } else {
            out.embed_url = "https://www.facebook.com/plugins/page.php?href=" +
                percentEncode(canonical) + "&show_text=true";
        }
        return ok;
    }
    /* PeerTube-style paths (/w/<id> or /videos/watch/<id>), excluding known
       hosts above. */
    if (!segs.empty()) {
        std::string id;
        if (segs[0] == "w" && segs.size() >= 2) id = segs[1];
        else if (segs.size() >= 3 && segs[0] == "videos" &&
                 (segs[1] == "watch" || segs[1] == "embed"))
            id = segs[2];
        if (!id.empty() && validVideoId(id, 4, 80) && host.find('.') != std::string::npos) {
            const std::string origin = p.scheme + "://" + p.host +
                (p.port > 0 ? ":" + std::to_string(p.port) : "");
            out.video_id = id;
            return finish("peertube", "PeerTube",
                          origin + "/w/" + id, "", "",
                          origin + "/api/v1/videos/" + percentEncode(id),
                          origin + "/videos/embed/" + id, "video");
        }
    }
    /* Direct media URL based on extension. */
    std::string path_low = lower(p.path);
    auto endsWith = [&](const std::string &ext) {
        return path_low.size() > ext.size() &&
               path_low.compare(path_low.size() - ext.size(), ext.size(), ext) == 0;
    };
    for (const char *ext : {".mp4", ".webm", ".m4v", ".mov", ".ogv", ".mkv", ".m3u8"}) {
        if (endsWith(ext)) {
            out.video_id = "direct";
            return finish("direct", "Video", normalizeUrlForCache(url), "", "", "",
                          "", "video");
        }
    }
    for (const char *ext : {".mp3", ".m4a", ".aac", ".ogg", ".oga", ".opus", ".wav", ".flac"}) {
        if (endsWith(ext)) {
            out.video_id = "direct";
            return finish("direct", "Audio", normalizeUrlForCache(url), "", "", "",
                          "", "audio");
        }
    }
    if (!p.path.empty() && p.path != "/" && endsWith("")) { /* unreachable */ }
    return false;
}

void applyPlatform(LinkPreviewData &out, const LinkPlatform &platform)
{
    applyPlatformImpl(out, platform);
    if (platform.social) out.media_kind = "page";
}

std::string resolveUrl(const std::string &base, const std::string &ref)
{
    UrlParts parts;
    if (!parseUrl(base, parts, nullptr)) return ref;
    return resolveAgainstBase(parts, base, ref);
}

bool parseOEmbedJson(const std::string &url, const std::string &json,
                     LinkPreviewData &out)
{
    json::Value root;
    if (!json::parse(json, root) || !root.isObject())
        return false;
    out.url = url;
    out.resolved_url = url;
    UrlParts parts;
    if (parseUrl(url, parts, nullptr)) out.host = parts.host;
    out.title = limitString(root.getString("title", ""), 300);
    out.description = limitString(root.getString("description", ""), 600);
    out.site_name = limitString(root.getString("provider_name",
                                               root.getString("site_name", "")), 120);
    out.author_name = limitString(root.getString("author_name", ""), 120);
    out.author_url = root.getString("author_url", "");
    out.provider_url = root.getString("provider_url", "");
    out.oembed_type = root.getString("type", "");
    out.cache_age = root.getInt("cache_age", 0);
    if (out.cache_age == 0) {
        const std::string age_text = root.getString("cache_age", "");
        if (!age_text.empty() && age_text.size() <= 18 &&
            std::all_of(age_text.begin(), age_text.end(), [](char c) {
                return std::isdigit(static_cast<unsigned char>(c)) != 0;
            }))
            out.cache_age = std::atoll(age_text.c_str());
    }
    out.image_url = root.getString("thumbnail_url",
                                   root.getString("thumbnailUrl", ""));
    if (out.image_url.empty() && root.get("thumbnail_url")) {
        const json::Value *tv = root.get("thumbnail_url");
        if (tv && tv->isString()) out.image_url = tv->string;
    }
    const std::string type = lower(root.getString("type", ""));
    const std::string html = root.getString("html", "");
    if (out.description.empty() && !html.empty()) {
        /* Extract a safe plain-text summary (for example X's blockquote <p>),
           never storing or executing the provider HTML. */
        const std::string lhtml = lower(html);
        size_t pstart = lhtml.find("<p");
        if (pstart != std::string::npos) {
            size_t ptag = lhtml.find('>', pstart);
            size_t pend = ptag == std::string::npos ? std::string::npos
                                                     : lhtml.find("</p", ptag);
            if (ptag != std::string::npos && pend != std::string::npos &&
                pend > ptag + 1) {
                std::string extracted = stripTags(
                    html.substr(ptag + 1, pend - ptag - 1));
                std::string collapsed;
                bool prev_space = false;
                for (char c : extracted) {
                    const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
                    if (space && prev_space) continue;
                    collapsed.push_back(space ? ' ' : c);
                    prev_space = space;
                }
                out.description = limitString(trim(collapsed), 600);
            }
        }
    }
    if (type == "video" || !root.getString("video_url", "").empty() ||
        !root.getString("provider_url", "").empty())
        out.media_kind = "video";
    else if (out.media_kind.empty())
        out.media_kind = "page";
    if (!out.author_name.empty() && out.site_name.empty())
        out.site_name = out.author_name;
    LinkPlatform platform;
    if (detectVideoPlatform(url, platform)) {
        applyPlatformImpl(out, platform);
        if (out.social) out.media_kind = "page";
        if (out.title.empty()) {
            out.title = out.social && !out.author_name.empty()
                ? out.author_name : platform.label;
        }
    }
    return !out.title.empty() || !out.description.empty() ||
           !out.image_url.empty() || !out.site_name.empty();
}

bool parsePeerTubeJson(const std::string &url, const std::string &json,
                       LinkPreviewData &out)
{
    json::Value root;
    if (!json::parse(json, root) || !root.isObject())
        return false;
    out.url = url;
    out.resolved_url = url;
    UrlParts parts;
    if (parseUrl(url, parts, nullptr)) out.host = parts.host;
    out.title = limitString(root.getString("name", root.getString("title", "")), 300);
    out.description = limitString(root.getString("description", ""), 600);
    out.site_name = limitString(root.getString("channel_name", ""), 120);
    std::string thumb = root.getString("thumbnailPath", root.getString("thumbnailUrl", ""));
    if (!thumb.empty()) out.image_url = resolveUrl(url, thumb);
    out.media_kind = "video";
    LinkPlatform platform;
    if (detectVideoPlatform(url, platform)) applyPlatformImpl(out, platform);
    if (!root.getString("account_name", "").empty()) out.site_name = root.getString("account_name", "");
    return !out.title.empty() || !out.image_url.empty();
}

bool parseHtmlPreview(const std::string &url, const std::string &html,
                      LinkPreviewData &out)
{
    out.url = url;
    out.resolved_url = url;
    UrlParts parts;
    if (parseUrl(url, parts, nullptr)) out.host = parts.host;
    std::map<std::string, std::string> meta;
    std::string title_tag;
    std::string icon;
    std::string html_low = lower(html);
    size_t pos = 0;
    while (pos < html.size()) {
        size_t tag_start = html.find('<', pos);
        if (tag_start == std::string::npos) break;
        size_t tag_end = html.find('>', tag_start + 1);
        if (tag_end == std::string::npos) break;
        const std::string tag = html.substr(tag_start, tag_end - tag_start + 1);
        const std::string ltag = lower(tag);
        if (ltag.rfind("<meta", 0) == 0) {
            std::string key, content;
            if (extractAttribute(tag, "content", content)) {
                if (extractAttribute(tag, "property", key) ||
                    extractAttribute(tag, "name", key) ||
                    extractAttribute(tag, "itemprop", key)) {
                    key = lower(trim(key));
                    if (!key.empty() && content.size() < 8192 &&
                        !meta.count(key))
                        meta[key] = content;
                }
            }
        } else if (ltag.rfind("<title", 0) == 0 && title_tag.empty()) {
            size_t close = lower(html).find("</title", tag_end);
            if (close != std::string::npos)
                title_tag = stripTags(html.substr(tag_end + 1, close - tag_end - 1));
        } else if (ltag.rfind("<link", 0) == 0) {
            std::string rel, href;
            if (extractAttribute(tag, "href", href) &&
                extractAttribute(tag, "rel", rel)) {
                std::string r = lower(rel);
                if (icon.empty() && (r.find("icon") != std::string::npos))
                    icon = href;
            }
        }
        pos = tag_end + 1;
    }
    auto pick = [&](const std::vector<std::string> &keys) -> std::string {
        for (const std::string &k : keys) {
            auto it = meta.find(k);
            if (it != meta.end() && !trim(it->second).empty())
                return it->second;
        }
        return std::string();
    };
    out.title = limitString(stripTags(pick({"og:title", "twitter:title", "title"})), 300);
    if (out.title.empty()) out.title = limitString(title_tag, 300);
    out.description = limitString(stripTags(pick({
        "og:description", "twitter:description", "description"
    })), 600);
    out.site_name = limitString(stripTags(pick({"og:site_name", "application-name"})), 120);
    if (out.site_name.empty()) out.site_name = out.host;
    out.image_url = pick({"og:image:secure_url", "og:image", "twitter:image",
                          "twitter:image:src"});
    out.image_url = resolveUrl(url, out.image_url);
    out.video_url = pick({"og:video:secure_url", "og:video:url", "og:video",
                          "twitter:player:stream"});
    if (!out.video_url.empty()) out.video_url = resolveUrl(url, out.video_url);
    out.audio_url = pick({"og:audio:secure_url", "og:audio"});
    if (!out.audio_url.empty()) out.audio_url = resolveUrl(url, out.audio_url);
    if (!icon.empty()) {
        icon = resolveUrl(url, icon);
        if (isSafeHttpUrl(icon, nullptr)) out.favicon_url = icon;
    }
    auto look = [&](const std::string &k) -> std::string {
        auto it = meta.find(k);
        return it == meta.end() ? std::string() : lower(it->second);
    };
    const std::string ogtype = look("og:type");
    if (!out.video_url.empty() || ogtype.rfind("video", 0) == 0 ||
        !look("og:video").empty())
        out.media_kind = "video";
    else if (!out.audio_url.empty() || ogtype.rfind("music", 0) == 0 ||
             ogtype.rfind("audio", 0) == 0)
        out.media_kind = "audio";
    else
        out.media_kind = "page";
    if (!pick({"twitter:card"}).empty() && look("twitter:card") == "player" &&
        out.media_kind == "page")
        out.media_kind = "video";
    LinkPlatform platform;
    if (detectVideoPlatform(url, platform)) {
        applyPlatformImpl(out, platform);
        if (out.social) {
            out.media_kind = "page";
            if (out.title.empty() && !platform.label.empty())
                out.title = platform.label;
        }
        if (out.image_url.empty() && !platform.thumbnail_url.empty())
            out.image_url = platform.thumbnail_url;
        if (platform.media_kind == "video" ||
            platform.media_kind == "audio")
            out.media_kind = platform.media_kind;
    }
    if (out.site_name.empty()) out.site_name = out.host;
    return !out.title.empty() || !out.description.empty() || !out.image_url.empty();
}

} // namespace links
} // namespace peeria
