#include "p2pp/net_addr.h"
#include "api.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <set>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <mutex>
#include <vector>

#include <curl/curl.h>

#include "json.h"
#include "link_preview.h"
#include "media.h"
#include "media_sanitize.h"
#include "collection.h"
#include "worker_controller.h"
#include "web_ui_embedded.h"
#include "qr_codegen_embedded.h"

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.20.0"
#endif

namespace {

using peeria::json::Value;
using peeria::json::quote;

struct MediaInput {
    std::string path;
    std::string name;
    std::string mime;
    std::string kind;
    uint64_t size = 0;
};

HttpResponse jsonResponse(int status, const std::string &body)
{
    HttpResponse resp;
    resp.status = status;
    resp.contentType = "application/json; charset=utf-8";
    resp.body = body;
    return resp;
}

HttpResponse jsonError(int status, const std::string &message)
{
    return jsonResponse(status, "{\"ok\":false,\"error\":" + quote(message) + "}\n");
}

int liveActionErrorStatus(const std::string &error)
{
    if (error.find("catalog store unavailable") != std::string::npos ||
        error.find("certificate is not ready") != std::string::npos ||
        error.find("daemon signing unavailable") != std::string::npos)
        return 503;
    if (error.find("exceeds 64 KiB") != std::string::npos)
        return 413;
    if (error.rfind("live event audience", 0) == 0 ||
        error.find("audience denied") != std::string::npos)
        return 403;
    if (error.find("not found") != std::string::npos ||
        error.find("not a live announcement") != std::string::npos ||
        error.find("no replay") != std::string::npos ||
        error.find("already removed") != std::string::npos ||
        error.find("no recorded chunks") != std::string::npos ||
        error.find("no local chunks") != std::string::npos ||
        error.find("removed by the author") != std::string::npos)
        return 404;
    if (error.find("already ended") != std::string::npos ||
        error.find("not scheduled") != std::string::npos ||
        error.find("not in live state") != std::string::npos ||
        error.find("not live") != std::string::npos ||
        error.find("not playable") != std::string::npos ||
        error.find("has not started") != std::string::npos)
        return 409;
    if (error.find("was cancelled") != std::string::npos)
        return 410;
    return 400;
}

std::string trimVersionText(const std::string &raw)
{
    size_t a = 0, b = raw.size();
    while (a < b && std::isspace(static_cast<unsigned char>(raw[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) --b;
    return raw.substr(a, b - a);
}

bool parseVersionNumbers(const std::string &raw, std::vector<int> &parts)
{
    parts.clear();
    std::string v = trimVersionText(raw);
    if (v.size() > 1 && (v[0] == 'v' || v[0] == 'V'))
        v = v.substr(1);
    const size_t cut = v.find_first_of("+- ");
    if (cut != std::string::npos)
        v = v.substr(0, cut);
    if (v.empty()) return false;
    size_t pos = 0;
    while (pos <= v.size()) {
        const size_t dot = v.find('.', pos);
        const std::string part = v.substr(pos, dot == std::string::npos
                                                ? std::string::npos
                                                : dot - pos);
        if (part.empty() || part.size() > 6) return false;
        for (unsigned char c : part)
            if (!std::isdigit(c)) return false;
        parts.push_back(std::atoi(part.c_str()));
        if (dot == std::string::npos) break;
        pos = dot + 1;
    }
    return !parts.empty() && parts.size() <= 4;
}

int compareVersions(const std::string &a, const std::string &b)
{
    std::vector<int> av, bv;
    if (!parseVersionNumbers(a, av) || !parseVersionNumbers(b, bv))
        return 0;
    const size_t n = std::max(av.size(), bv.size());
    for (size_t i = 0; i < n; ++i) {
        const int ai = i < av.size() ? av[i] : 0;
        const int bi = i < bv.size() ? bv[i] : 0;
        if (ai != bi) return ai < bi ? -1 : 1;
    }
    return 0;
}

size_t versionCurlWrite(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *out = static_cast<std::string *>(userdata);
    const size_t total = size * nmemb;
    if (out->size() + total > 64 * 1024)
        return 0;
    out->append(ptr, total);
    return total;
}

bool fetchVersionText(const std::string &url, std::string &out, std::string &error)
{
    out.clear();
    CURL *curl = curl_easy_init();
    if (!curl) {
        error = "libcurl unavailable";
        return false;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 6L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Peeria-VersionCheck/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, versionCurlWrite);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(
        headers,
        "Accept: application/vnd.github+json, text/plain;q=0.9, */*;q=0.8");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (headers)
        curl_slist_free_all(headers);
    if (rc != CURLE_OK) {
        error = std::string("version check request failed: ") +
                curl_easy_strerror(rc);
        return false;
    }
    if (status < 200 || status >= 300) {
        error = "version check HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

std::string serverVersionCheckJson(bool force, std::string &error)
{
    static std::mutex mutex;
    static time_t cached_at = 0;
    static std::string cached;
    static std::string cached_url;
    std::lock_guard<std::mutex> lock(mutex);
    const time_t now = std::time(nullptr);
    /* The latest published GitHub Release is the canonical application version
       source of truth so tagged-but-not-yet-published releases are not offered
       before their downloadable assets exist; the env override is for
       tests/private mirrors only. */
    const char *env_url = std::getenv("PEERIA_VERSION_CHECK_URL");
    const std::string url = env_url && env_url[0]
        ? env_url
        : "https://api.github.com/repos/antzi/p2pp/releases/latest";
    if (!force && !cached.empty() && cached_url == url &&
        now - cached_at < 3600)
        return cached;
    std::string raw;
    if (!fetchVersionText(url, raw, error))
        return std::string();
    std::string latest;
    bool release_not_available = false;
    const std::string trimmed = trimVersionText(raw);
    if (!trimmed.empty() && trimmed[0] == '{') {
        Value obj;
        if (peeria::json::parse(trimmed, obj) && obj.isObject()) {
            const bool draft = obj.getBool("draft", false);
            const bool prerelease = obj.getBool("prerelease", false);
            const Value *assets = obj.get("assets");
            const bool empty_assets = assets && assets->isArray() &&
                                      assets->array.empty();
            if (draft || prerelease || empty_assets) {
                release_not_available = true;
            } else {
                latest = obj.getString("latest_version",
                                       obj.getString("version",
                                                     obj.getString("tag_name", "")));
            }
        }
    } else {
        const size_t nl = trimmed.find_first_of("\r\n");
        latest = nl == std::string::npos ? trimmed : trimmed.substr(0, nl);
    }
    const char *env_update = std::getenv("PEERIA_UPDATE_URL");
    const std::string update_url = env_update && env_update[0]
        ? env_update : "https://github.com/antzi/p2pp/releases/latest";
    if (release_not_available) {
        /* Do not cache: the release may finish uploading its assets shortly. */
        std::ostringstream out;
        out << "{\"ok\":true,\"current_version\":" << quote(PEERIA_VERSION)
            << ",\"latest_version\":\"\""
            << ",\"update_available\":false"
            << ",\"status\":\"Latest release is not available for download yet\""
            << ",\"update_url\":" << quote(update_url)
            << ",\"source_url\":" << quote(url) << "}\n";
        return out.str();
    }
    latest = trimVersionText(latest);
    if (latest.size() > 1 && (latest[0] == 'v' || latest[0] == 'V'))
        latest = latest.substr(1);
    std::vector<int> parsed;
    if (!parseVersionNumbers(latest, parsed)) {
        error = "could not parse latest version";
        return std::string();
    }
    const std::string current = PEERIA_VERSION;
    const bool update_available = compareVersions(current, latest) < 0;
    std::string status;
    if (update_available)
        status = "Update available: v" + latest + " (you have v" + current + ")";
    else if (compareVersions(current, latest) == 0)
        status = "You are running the latest version (v" + current + ")";
    else
        status = "Development build v" + current + " (latest release v" + latest + ")";
    std::ostringstream out;
    out << "{\"ok\":true,\"current_version\":" << quote(current)
        << ",\"latest_version\":" << quote(latest)
        << ",\"update_available\":" << (update_available ? "true" : "false")
        << ",\"status\":" << quote(status)
        << ",\"update_url\":" << quote(update_url)
        << ",\"source_url\":" << quote(url) << "}\n";
    cached = out.str();
    cached_url = url;
    cached_at = now;
    return cached;
}

HttpResponse jsonOk(const std::string &fields = "")
{
    std::string body = "{\"ok\":true";
    if (!fields.empty())
        body += "," + fields;
    body += "}\n";
    return jsonResponse(200, body);
}

bool parseJsonBody(const HttpRequest &req, Value &out, std::string &error)
{
    if (req.body.empty()) {
        error = "empty request body";
        return false;
    }
    if (!peeria::json::parse(req.body, out, &error))
        return false;
    if (!out.isObject()) {
        error = "JSON body must be an object";
        return false;
    }
    return true;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

int hexNibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseHex(const std::string &hex, uint8_t *out, size_t bytes)
{
    if (hex.size() != bytes * 2)
        return false;
    for (size_t i = 0; i < bytes; ++i) {
        int hi = hexNibble(hex[i * 2]);
        int lo = hexNibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string hexEncode(const uint8_t *data, size_t len)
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

std::string urlEncode(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string sanitizeName(const std::string &name)
{
    std::string out;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20)
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.front() == '.')
        out.erase(out.begin());
    if (out.empty() || out == "." || out == "..")
        out = "file";
    if (out.size() > 200)
        out = out.substr(0, 200);
    return out;
}

void setSafeCollectionFileHeaders(HttpResponse &resp,
                                  const std::string &mime,
                                  const std::string &file_path)
{
    const std::string safe_type = peeria::catalog::safeInlineContentType(mime);
    resp.contentType = safe_type;
    resp.headers.emplace_back("Content-Security-Policy",
                              "default-src 'none'; sandbox");
    if (safe_type == "application/octet-stream") {
        const size_t slash = file_path.find_last_of('/');
        const std::string base = slash == std::string::npos
                                     ? file_path
                                     : file_path.substr(slash + 1);
        std::string safe_name;
        for (unsigned char c : base) {
            if (c >= 0x20 && c != 0x7f && c != '"' && c != '\\' &&
                c != ';' && c != '/')
                safe_name.push_back(static_cast<char>(c));
            else
                safe_name.push_back('_');
        }
        if (safe_name.empty() || safe_name == "." || safe_name == "..")
            safe_name = "file";
        resp.headers.emplace_back(
            "Content-Disposition",
            "attachment; filename=\"" + safe_name + "\"");
    }
}

bool constantTimeEquals(const std::string &a, const std::string &b)
{
    const size_t n = std::max(a.size(), b.size());
    unsigned int diff = a.size() == b.size() ? 0u : 1u;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size()
                                    ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size()
                                    ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned int>(x ^ y);
    }
    return diff == 0;
}

std::string trimHostText(std::string s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string hostFromAuthority(std::string authority)
{
    authority = lower(trimHostText(authority));
    if (authority.empty())
        return std::string();
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string::npos)
            return std::string();
        return authority.substr(1, close - 1);
    }
    const size_t first_colon = authority.find(':');
    if (first_colon != std::string::npos &&
        authority.find(':', first_colon + 1) == std::string::npos) {
        return authority.substr(0, first_colon);
    }
    return authority;
}

bool isLiteralIpHost(const std::string &host)
{
    struct in_addr v4;
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1)
        return true;
    struct in6_addr v6;
    return inet_pton(AF_INET6, host.c_str(), &v6) == 1;
}

bool isLoopbackHost(const std::string &host)
{
    if (host == "localhost" || host == "localhost.localdomain")
        return true;
    struct in_addr v4;
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1)
        return (ntohl(v4.s_addr) >> 24) == 127;
    struct in6_addr v6;
    if (inet_pton(AF_INET6, host.c_str(), &v6) == 1)
        return IN6_IS_ADDR_LOOPBACK(&v6) != 0;
    return false;
}

void addAllowedHostList(const std::string &raw, std::vector<std::string> &out)
{
    size_t pos = 0;
    while (pos <= raw.size()) {
        const size_t comma = raw.find(',', pos);
        const std::string item = raw.substr(
            pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const std::string host = hostFromAuthority(item);
        if (!host.empty()) out.push_back(host);
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
}

std::vector<std::string> allowedHosts(const ServerConfig &cfg)
{
    std::vector<std::string> allowed;
    allowed.push_back("localhost");
    allowed.push_back("localhost.localdomain");
    allowed.push_back("::1");
    const std::string bind = hostFromAuthority(cfg.http_bind);
    if (!bind.empty()) allowed.push_back(bind);
    if (!cfg.public_host.empty()) {
        const std::string ph = hostFromAuthority(cfg.public_host);
        if (!ph.empty()) allowed.push_back(ph);
    }
    addAllowedHostList(cfg.http_allowed_hosts, allowed);
    addAllowedHostList(cfg.advertise_addrs, allowed);
    if (!cfg.public_url.empty())
        addAllowedHostList(cfg.public_url, allowed);
    return allowed;
}

bool hostAllowedForRequest(const std::string &host, const ServerConfig &cfg)
{
    const std::string h = hostFromAuthority(host);
    if (h.empty()) return false;
    if (isLoopbackHost(h)) return true;
    const std::string bind = hostFromAuthority(cfg.http_bind);
    if (isLiteralIpHost(h)) {
        if (bind == "0.0.0.0" || bind == "::" || bind.empty())
            return true;
        return h == bind;
    }
    for (const std::string &allowed : allowedHosts(cfg)) {
        if (h == allowed) return true;
    }
    return false;
}

bool hostHeaderAllowed(const HttpRequest &req, const ServerConfig &cfg)
{
    auto it = req.headers.find("host");
    if (it == req.headers.end())
        return false;
    std::string value = it->second;
    for (unsigned char c : value) {
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return hostAllowedForRequest(value, cfg);
}

bool authorityFromUrl(const std::string &raw, std::string &authority)
{
    const std::string s = trimHostText(raw);
    size_t start = std::string::npos;
    if (s.rfind("http://", 0) == 0) start = 7;
    else if (s.rfind("https://", 0) == 0) start = 8;
    if (start == std::string::npos || start >= s.size())
        return false;
    size_t end = s.find_first_of("/?#", start);
    authority = s.substr(start, end == std::string::npos
                                    ? std::string::npos : end - start);
    return !authority.empty();
}

bool crossOriginRequestAllowed(const HttpRequest &req, const ServerConfig &cfg)
{
    auto origin = req.headers.find("origin");
    if (origin != req.headers.end()) {
        std::string authority;
        if (!authorityFromUrl(origin->second, authority) ||
            !hostAllowedForRequest(authority, cfg))
            return false;
    } else {
        auto referer = req.headers.find("referer");
        if (referer != req.headers.end()) {
            std::string authority;
            if (!authorityFromUrl(referer->second, authority) ||
                !hostAllowedForRequest(authority, cfg))
                return false;
        }
    }
    auto fetchSite = req.headers.find("sec-fetch-site");
    if (fetchSite != req.headers.end() &&
        lower(trimHostText(fetchSite->second)) == "cross-site")
        return false;
    return true;
}

bool authorized(const HttpRequest &req, const ServerConfig &cfg)
{
    if (cfg.api_token.empty())
        return true;
    auto it = req.headers.find("x-peeria-token");
    if (it != req.headers.end() && constantTimeEquals(it->second, cfg.api_token))
        return true;
    it = req.headers.find("authorization");
    if (it != req.headers.end()) {
        const std::string &v = it->second;
        if (v.size() > 7 && lower(v.substr(0, 7)) == "bearer " &&
            constantTimeEquals(v.substr(7), cfg.api_token))
            return true;
    }
    auto q = req.query.find("token");
    if (q != req.query.end() && constantTimeEquals(q->second, cfg.api_token))
        return true;
    return false;
}

std::string progressText(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return buf;
}

std::string senderNameFor(const NodeSnapshot &snap, const std::string &pk_hex)
{
    if (pk_hex == snap.identity_pk_hex)
        return "You";
    for (const ContactItem &c : snap.contacts) {
        if (c.pk_hex == pk_hex && !c.name.empty())
            return c.name;
    }
    return pk_hex.substr(0, 8);
}

std::string mediaFieldsJson(const MediaItem &m)
{
    std::ostringstream out;
    out << "{\"infohash\":" << quote(m.infohash);
    if (!m.collection.empty() && !m.path.empty())
        out << ",\"collection\":" << quote(m.collection)
            << ",\"path\":" << quote(m.path);
    out << ",\"name\":" << quote(m.name)
        << ",\"mime\":" << quote(m.mime)
        << ",\"kind\":" << quote(m.kind)
        << ",\"size\":" << m.size
        << ",\"downloaded\":" << m.downloaded
        << ",\"progress\":" << progressText(m.progress)
        << ",\"available\":" << (m.available ? "true" : "false");
    if (m.kind == "text" && !m.text_preview.empty())
        out << ",\"text_preview\":" << quote(m.text_preview);
    out << "}";
    return out.str();
}

std::string mediaRefsJson(const std::vector<MediaRef> &refs, const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const MediaRef &mr : refs) {
        if (!first) out << ",";
        first = false;
        MediaItem m;
        m.infohash = mr.infohash;
        m.collection = mr.collection;
        m.path = mr.path;
        const bool catalog = !mr.collection.empty() && !mr.path.empty();
        m.name = mr.name.empty()
            ? (catalog ? mr.path.substr(mr.path.find_last_of('/') == std::string::npos
                                             ? 0
                                             : mr.path.find_last_of('/') + 1)
                       : mr.infohash.substr(0, 12))
            : mr.name;
        m.mime = mr.mime.empty() ? mediaMime(m.name) : mr.mime;
        m.kind = mr.kind.empty() ? mediaKind(m.name) : mr.kind;
        m.size = mr.size;
        if (catalog) {
            auto it = snap.catalog_media.find(mr.collection + ":" + mr.path);
            if (it != snap.catalog_media.end()) {
                const CatalogMediaStatus &st = it->second;
                m.available = st.available;
                if (st.size > 0)
                    m.size = st.size;
                if (!st.mime.empty())
                    m.mime = st.mime;
                if (st.available) {
                    m.progress = 1.0;
                    m.downloaded = m.size;
                    m.text_preview = st.text_preview;
                } else if (st.block_count > 0) {
                    m.progress = static_cast<double>(st.blocks_present) /
                                 static_cast<double>(st.block_count);
                    m.downloaded = static_cast<uint64_t>(
                        static_cast<double>(m.size) * m.progress);
                }
            }
        }
        out << mediaFieldsJson(m);
    }
    out << "]";
    return out.str();
}

std::string contactsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ContactItem &c : snap.contacts) {
        if (!first) out << ",";
        first = false;
        out << "{\"pk\":" << quote(c.pk_hex)
            << ",\"name\":" << quote(c.name)
            << ",\"display_name\":" << quote(c.name.empty() ? c.pk_hex.substr(0, 8) : c.name)
            << ",\"profile_name\":" << quote(c.profile_name)
            << ",\"root_pk\":" << quote(c.root_pk_hex)
            << ",\"directory_revision\":" << c.directory_revision
            << ",\"fork_warning\":" << (c.fork_warning ? "true" : "false")
            << ",\"endorsement_count\":" << c.endorsement_count
            << ",\"endorsed_by_me\":" << (c.endorsed_by_me ? "true" : "false")
            << ",\"endorsement_status\":"
            << quote(c.endorsed_by_me ? "self" : (c.endorsement_count > 0 ? "contacts" : "none"))
            << ",\"unendorsed\":"
            << ((c.endorsement_count == 0 && !c.endorsed_by_me) ? "true" : "false")
            << ",\"follower\":" << (c.follower ? "true" : "false")
            << ",\"following\":" << (c.following ? "true" : "false")
            << ",\"friend\":" << (c.friend_rel ? "true" : "false")
            << ",\"blocked\":" << (c.blocked ? "true" : "false")
            << ",\"allow_conversation\":" << (c.allow_conversation ? "true" : "false")
            << ",\"auto_download\":" << (c.auto_download ? "true" : "false")
            << ",\"devices\":[";
        bool dfirst = true;
        for (const ContactDeviceItem &d : c.devices) {
            if (!dfirst) out << ",";
            dfirst = false;
            out << "{\"name\":" << quote(d.name)
                << ",\"kind\":" << quote(d.kind)
                << ",\"device_pk\":" << quote(d.device_pk)
                << ",\"serial\":" << quote(d.serial)
                << ",\"expires_at\":" << d.expires_at
                << ",\"revoked\":" << (d.revoked ? "true" : "false")
                << ",\"is_primary\":" << (d.is_primary ? "true" : "false")
                << "}";
        }
        out << "]}";
    }
    out << "]";
    return out.str();
}

std::string messagesJson(const NodeSnapshot &snap, size_t max_count,
                         const std::string &peer_filter = "")
{
    size_t start = 0;
    if (max_count > 0 && snap.messages.size() > max_count)
        start = snap.messages.size() - max_count;
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (size_t i = start; i < snap.messages.size(); ++i) {
        const MessageItem &m = snap.messages[i];
        if (!peer_filter.empty() && m.peer_pk_hex != peer_filter)
            continue;
        if (!first) out << ",";
        first = false;
        std::string text;
        std::vector<MediaRef> refs;
        parseMessagePayload(m.text, text, refs);
        out << "{\"timestamp\":" << m.timestamp
            << ",\"peer\":" << quote(m.peer_pk_hex)
            << ",\"text\":" << quote(text)
            << ",\"outgoing\":" << (m.outgoing ? "true" : "false")
            << ",\"peer_name\":" << quote(senderNameFor(snap, m.peer_pk_hex))
            << ",\"media\":" << mediaRefsJson(refs, snap)
            << "}";
    }
    out << "]";
    return out.str();
}

std::string activityJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (auto it = snap.activity.rbegin(); it != snap.activity.rend(); ++it) {
        if (!first) out << ",";
        first = false;
        out << "{\"timestamp\":" << it->timestamp
            << ",\"type\":" << quote(it->type)
            << ",\"text\":" << quote(it->text)
            << "}";
    }
    out << "]";
    return out.str();
}

std::string autoShareJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "{\"enabled\":" << (snap.auto_share_enabled ? "true" : "false")
        << ",\"folder\":" << quote(snap.auto_share_folder)
        << ",\"recursive\":" << (snap.auto_share_recursive ? "true" : "false")
        << "}";
    return out.str();
}

std::string endorsementClaimsJson(const EndorsementViewItem &e)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const EndorsementClaimItem &c : e.claims) {
        if (!first) out << ",";
        first = false;
        out << "{\"type\":" << quote(c.type) << ",\"value\":" << quote(c.value) << "}";
    }
    out << "]";
    return out.str();
}

std::string endorsementViewJson(const EndorsementViewItem &e, bool include_tokens)
{
    std::ostringstream out;
    out << "{\"id\":" << quote(e.id)
        << ",\"endorser_identity\":" << quote(e.endorser_identity)
        << ",\"endorser_name\":" << quote(e.endorser_name)
        << ",\"endorser_root\":" << quote(e.endorser_root)
        << ",\"subject_identity\":" << quote(e.subject_identity)
        << ",\"subject_root\":" << quote(e.subject_root)
        << ",\"subject_chain_seq\":" << e.subject_chain_seq
        << ",\"issued_at\":" << e.issued_at
        << ",\"expires_at\":" << e.expires_at
        << ",\"visibility\":" << quote(e.visibility)
        << ",\"note\":" << quote(e.note)
        << ",\"withdrawal_reason\":" << quote(e.withdrawal_reason)
        << ",\"claims\":" << endorsementClaimsJson(e)
        << ",\"self\":" << (e.self ? "true" : "false")
        << ",\"from_contact\":" << (e.from_contact ? "true" : "false")
        << ",\"trusted\":" << (e.trusted ? "true" : "false")
        << ",\"withdrawn\":" << (e.withdrawn ? "true" : "false")
        << ",\"expired\":" << (e.expired ? "true" : "false")
        << ",\"verified\":" << (e.verified ? "true" : "false")
        << ",\"relation\":" << quote(e.relation);
    if (include_tokens) {
        out << ",\"token\":" << quote(e.token)
            << ",\"withdrawal_token\":" << quote(e.withdrawal_token);
    }
    out << "}";
    return out.str();
}

std::string endorsementsArrayJson(const NodeSnapshot &snap,
                                  const std::string &subject_filter,
                                  bool include_tokens)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const EndorsementViewItem &e : snap.endorsements) {
        if (!subject_filter.empty() && e.subject_identity != subject_filter)
            continue;
        if (!first) out << ",";
        first = false;
        out << endorsementViewJson(e, include_tokens);
    }
    out << "]";
    return out.str();
}

std::string endorsementSummaryJson(const NodeSnapshot &snap,
                                   const std::string &subject_identity)
{
    const std::string subject = lower(subject_identity);
    std::set<std::string> trusted_endorsers;
    std::set<std::string> listed_endorsers;
    bool endorsed_by_me = false;
    bool fork_warning = false;
    std::ostringstream endorsers;
    endorsers << "[";
    bool first = true;
    for (const EndorsementViewItem &e : snap.endorsements) {
        if (e.subject_identity != subject) continue;
        if (e.withdrawn || e.expired) continue;
        if (e.self) endorsed_by_me = true;
        if (!e.self && e.from_contact && e.trusted)
            trusted_endorsers.insert(e.endorser_identity);
        if (!listed_endorsers.insert(e.endorser_identity).second)
            continue;
        if (!first) endorsers << ",";
        first = false;
        endorsers << "{\"identity\":" << quote(e.endorser_identity)
                  << ",\"name\":" << quote(e.endorser_name)
                  << ",\"relation\":" << quote(e.relation)
                  << ",\"trusted\":" << (e.trusted ? "true" : "false") << "}";
    }
    endorsers << "]";
    for (const ForkWarningItem &fw : snap.fork_warnings)
        if (fw.identity_pk == subject) fork_warning = true;
    const bool unendorsed = !endorsed_by_me && trusted_endorsers.empty();
    std::ostringstream out;
    out << "{\"subject_identity\":" << quote(subject)
        << ",\"trusted_contacts\":" << trusted_endorsers.size()
        << ",\"endorsed_by_me\":" << (endorsed_by_me ? "true" : "false")
        << ",\"unendorsed\":" << (unendorsed ? "true" : "false")
        << ",\"fork_warning\":" << (fork_warning ? "true" : "false")
        << ",\"endorsers\":" << endorsers.str() << "}";
    return out.str();
}

std::string readStateJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto &kv : snap.read_state) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "}";
    return out.str();
}

std::string forkWarningsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ForkWarningItem &fw : snap.fork_warnings) {
        if (!first) out << ",";
        first = false;
        out << "{\"identity_pk\":" << quote(fw.identity_pk)
            << ",\"message\":" << quote(fw.message)
            << ",\"detected_at\":" << fw.detected_at
            << ",\"existing_root\":" << quote(fw.existing_root)
            << ",\"conflicting_root\":" << quote(fw.conflicting_root) << "}";
    }
    out << "]";
    return out.str();
}

std::string stateJson(const NodeSnapshot &snap, const ServerConfig &cfg, bool full,
                      const std::string &companion_json,
                      const std::string &mirror_json,
                      const std::string &presence_json,
                      const std::string &mailbox_json,
                      const std::string &devices_json,
                      const std::string &contact_shares_json)
{
    std::ostringstream out;
    out << "{\"ok\":" << (snap.ok ? "true" : "false")
        << ",\"version\":" << quote(PEERIA_VERSION)
        << ",\"identity_pk\":" << quote(snap.identity_pk_hex)
        << ",\"root_pk\":" << quote(snap.root_pk_hex)
        << ",\"device_pk\":" << quote(snap.device_pk_hex)
        << ",\"device_cert\":" << quote(snap.device_cert_token)
        << ",\"root_chain\":[";
    bool cfirst = true;
    for (const std::string &tok : snap.root_chain_tokens) {
        if (!cfirst) out << ",";
        cfirst = false;
        out << quote(tok);
    }
    out << "]"
        << ",\"delegated_device\":" << (snap.delegated_device ? "true" : "false")
        << ",\"seed_at_rest\":" << (snap.seed_at_rest ? "true" : "false")
        << ",\"profile_name\":" << quote(snap.profile_name)
        << ",\"profile_entry_id\":" << quote(snap.profile_entry_id)
        << ",\"profile_published\":" << (snap.profile_published ? "true" : "false")
        << ",\"listen_port\":" << snap.listen_port
        << ",\"dht_port\":" << snap.dht_port
        << ",\"network\":{\"dht_good\":" << snap.dht_good
        << ",\"dht_dubious\":" << snap.dht_dubious
        << ",\"dht_cached\":" << snap.dht_cached
        << ",\"dht_incoming\":" << snap.dht_incoming
        << ",\"peers\":" << snap.peers << "}"
        << ",\"backup_all\":" << (snap.backup_all ? "true" : "false")
        << ",\"auto_rotate_on_compromise\":"
        << (snap.auto_rotate_on_compromise ? "true" : "false")
        << ",\"link_previews_enabled\":" << (snap.link_previews_enabled ? "true" : "false")
        << ",\"auto_share\":" << autoShareJson(snap)
        << ",\"cache\":{\"quota_bytes\":" << snap.cache_quota_bytes
        << ",\"used_bytes\":" << snap.cache_used_bytes
        << ",\"pinned_count\":" << snap.cache_pinned_count << "}"
        << ",\"api_token_required\":" << (!cfg.api_token.empty() ? "true" : "false")
        << ",\"companion\":" << (companion_json.empty() ? "{\"enabled\":false,\"paired\":false}"
                                                        : companion_json)
        << ",\"mirror\":" << (mirror_json.empty()
                                     ? "{\"posts\":[],\"media\":[],\"collections\":[]}"
                                     : mirror_json)
        << ",\"presence\":" << (presence_json.empty() ? "{\"online\":false}"
                                                      : presence_json)
        << ",\"mailbox\":" << (mailbox_json.empty() ? "{\"count\":0}"
                                                    : mailbox_json)
        << ",\"devices\":" << (devices_json.empty() ? "{}" : devices_json)
        << ",\"contacts\":" << contactsJson(snap)
        << ",\"contact_shares\":"
        << (contact_shares_json.empty() ? "[]" : contact_shares_json)
        << ",\"read_state\":" << readStateJson(snap)
        << ",\"fork_warnings\":" << forkWarningsJson(snap)
        << ",\"endorsements\":" << endorsementsArrayJson(snap, "", false)
        << ",\"endorsement_summary\":"
        << endorsementSummaryJson(snap, snap.identity_pk_hex)
        << ",\"peer_policy\":"
        << (snap.peer_policy_json.empty() ? "{}" : snap.peer_policy_json)
        << ",\"message_requests\":"
        << (snap.message_requests_json.empty() ? "{\"ok\":true,\"requests\":[]}"
                                               : snap.message_requests_json)
        << ",\"channel_subscriptions\":"
        << (snap.channel_subscriptions_json.empty()
                ? "{\"ok\":true,\"subscriptions\":[]}"
                : snap.channel_subscriptions_json);
    if (full) {
        out << ",\"messages\":" << messagesJson(snap, 300)
            << ",\"activity\":" << activityJson(snap);
    }
    if (!snap.ok) {
        out << ",\"error\":" << quote(snap.error);
    }
    out << "}\n";
    return out.str();
}

HttpResponse htmlResponse()
{
    HttpResponse resp;
    resp.status = 200;
    resp.contentType = "text/html; charset=utf-8";
    resp.body = kWebUiHtml;
    resp.headers.emplace_back(
        "Content-Security-Policy",
        "default-src 'self'; style-src 'unsafe-inline'; script-src 'self' 'unsafe-inline'; "
        "media-src 'self' blob: https: http:; img-src 'self' data: https: http:; "
        "frame-src " +
            peeria::links::approvedEmbedFrameSources() + ";");
    return resp;
}

bool jsonHasField(const HttpRequest &req, const std::string &json_key)
{
    /* Quick scan for a top-level key name in a JSON object. */
    const std::string needle = "\"" + json_key + "\"";
    return req.body.find(needle) != std::string::npos;
}

bool parseMediaInputs(const Value &body, std::vector<MediaInput> &out,
                      std::string &error)
{
    out.clear();
    const Value *media = body.get("media");
    if (!media)
        return true;
    if (!media->isArray()) {
        error = "media must be an array";
        return false;
    }
    if (media->array.size() > 10) {
        error = "too many media attachments (max 10)";
        return false;
    }
    for (const Value &item : media->array) {
        std::string path, name;
        if (item.isString()) {
            path = item.string;
        } else if (item.isObject()) {
            path = item.getString("path", "");
            name = item.getString("name", "");
        } else {
            error = "media entries must be file paths or {path,name} objects";
            return false;
        }
        if (path.empty()) {
            error = "media path must not be empty";
            return false;
        }
        if (name.empty()) {
            size_t slash = path.find_last_of('/');
            name = slash == std::string::npos ? path : path.substr(slash + 1);
        }
        name = sanitizeName(name);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            error = "media file not found on server: " + path;
            return false;
        }
        const uint64_t size = static_cast<uint64_t>(std::filesystem::file_size(path, ec));
        if (ec) {
            error = "cannot read media file: " + path;
            return false;
        }
        MediaInput in;
        in.path = path;
        in.name = name;
        in.mime = mediaMime(name);
        in.kind = mediaKind(name);
        in.size = size;
        out.push_back(std::move(in));
    }
    return true;
}

} // namespace

HttpResponse handleApiRequest(const HttpRequest &req, Node &node, const ServerConfig &cfg)
{
    const std::string &path = req.path;
    const std::string &method = req.method;

    if (!hostHeaderAllowed(req, cfg))
        return jsonError(403, "request Host header is not allowed");
    const bool state_changing = method != "GET" && method != "HEAD" &&
                                method != "OPTIONS";
    if (state_changing && !crossOriginRequestAllowed(req, cfg))
        return jsonError(403, "cross-origin request rejected");

    if (path == "/" && (method == "GET" || method == "HEAD")) {
        HttpResponse resp = htmlResponse();
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }
    if (path == "/favicon.ico") {
        HttpResponse resp;
        resp.status = 204;
        resp.body.clear();
        return resp;
    }
    if (path == "/qrcode.js" && (method == "GET" || method == "HEAD")) {
        HttpResponse resp;
        resp.status = 200;
        resp.contentType = "application/javascript; charset=utf-8";
        resp.body = kQrCodegenJs;
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }
    /* Explicitly exported public collections only: tokenless torrent download
       and WebSeed range serving for legacy BitTorrent/WebSeed clients. */
    if (path.rfind("/public/collections/", 0) == 0) {
        if (method != "GET" && method != "HEAD")
            return jsonError(405, "method not allowed");
        const std::string prefix = "/public/collections/";
        const std::string suffix = ".torrent";
        const std::string rest = path.substr(prefix.size());
        if (rest.size() <= suffix.size() ||
            rest.compare(rest.size() - suffix.size(), suffix.size(), suffix) != 0)
            return jsonError(404, "not found");
        const std::string id =
            lower(rest.substr(0, rest.size() - suffix.size()));
        if (!peeria::catalog::isHex(id, 64))
            return jsonError(400, "collection id must be 64 hexadecimal characters");
        std::string torrent_bytes, err;
        if (!node.getPublicCollectionTorrent(id, torrent_bytes, err))
            return jsonError(404, err.empty() ? "not publicly exported" : err);
        HttpResponse resp;
        resp.status = 200;
        resp.contentType = "application/x-bittorrent";
        resp.body = std::move(torrent_bytes);
        resp.headers.emplace_back(
            "Content-Disposition",
            "attachment; filename=\"" + id + ".torrent\"");
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }
    if (path.rfind("/webseed/", 0) == 0) {
        if (method != "GET" && method != "HEAD")
            return jsonError(405, "method not allowed");
        const std::string prefix = "/webseed/";
        const std::string rest = path.substr(prefix.size());
        const size_t first = rest.find('/');
        if (first == std::string::npos)
            return jsonError(404, "not found");
        const std::string id = lower(rest.substr(0, first));
        const std::string remainder = rest.substr(first + 1);
        const size_t second = remainder.find('/');
        if (second == std::string::npos)
            return jsonError(404, "not found");
        const std::string torrent_name =
            urlDecode(remainder.substr(0, second));
        const std::string file_path =
            urlDecode(remainder.substr(second + 1));
        if (!peeria::catalog::isHex(id, 64) || torrent_name.empty() ||
            file_path.empty())
            return jsonError(404, "not found");
        peeria::catalog::CollectionFile file_info;
        std::string local_path, mime, err;
        uint64_t size = 0;
        bool complete = false;
        if (!node.publicCollectionWebseedFileInfo(
                id, torrent_name, file_path, file_info, local_path, mime,
                size, complete, err))
            return jsonError(404, err.empty() ? "not found" : err);
        uint64_t start = 0;
        uint64_t end = size > 0 ? size - 1 : 0;
        bool partial = false;
        bool unsatisfiable = false;
        auto rit = req.headers.find("range");
        if (rit != req.headers.end() && size > 0) {
            const std::string &range = rit->second;
            if (range.rfind("bytes=", 0) == 0) {
                std::string spec = range.substr(6);
                const size_t comma = spec.find(',');
                if (comma != std::string::npos)
                    spec = spec.substr(0, comma);
                const size_t dash = spec.find('-');
                if (dash != std::string::npos) {
                    const std::string a = spec.substr(0, dash);
                    const std::string b = spec.substr(dash + 1);
                    try {
                        if (a.empty() && !b.empty()) {
                            const uint64_t suffix = std::stoull(b);
                            if (suffix == 0) {
                                unsatisfiable = true;
                            } else {
                                start = suffix >= size ? 0 : size - suffix;
                                end = size - 1;
                                partial = true;
                            }
                        } else if (!a.empty()) {
                            start = std::stoull(a);
                            if (start >= size) {
                                unsatisfiable = true;
                            } else {
                                end = b.empty()
                                          ? size - 1
                                          : std::min<uint64_t>(
                                                size - 1, std::stoull(b));
                                if (end >= start)
                                    partial = true;
                                else
                                    unsatisfiable = true;
                            }
                        }
                    } catch (...) {
                        partial = false;
                        unsatisfiable = false;
                    }
                }
            }
        }
        if (unsatisfiable || (partial && (start >= size || end < start)))
            return jsonError(416, "range not satisfiable");
        HttpResponse resp;
        resp.status = partial ? 206 : 200;
        setSafeCollectionFileHeaders(resp, mime, file_path);
        resp.filePath = local_path;
        resp.fileOffset = partial ? start : 0;
        resp.fileLength = partial ? (end - start + 1) : size;
        resp.headers.emplace_back("Accept-Ranges", "bytes");
        if (partial) {
            resp.headers.emplace_back(
                "Content-Range", "bytes " + std::to_string(start) + "-" +
                                     std::to_string(end) + "/" +
                                     std::to_string(size));
        }
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }
    if (path == "/api/health" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"status\":\"ok\"}\n");
    }
    const bool control_path = path.rfind("/api/companion/control/", 0) == 0;
    const bool pairing_exchange_path =
        (path == "/api/devices/pair/request" && method == "POST") ||
        (path.rfind("/api/devices/pair/requests/", 0) == 0 && method == "GET");
    const bool request_authorized = authorized(req, cfg);
    if (control_path) {
        auto header = [&](const std::string &name) -> std::string {
            auto it = req.headers.find(name);
            return it == req.headers.end() ? std::string() : it->second;
        };
        std::string control_error;
        if (!node.companionControlVerify(req.method, req.path,
                                         header("x-peeria-timestamp"),
                                         header("x-peeria-nonce"),
                                         header("x-peeria-signature"),
                                         req.body,
                                         header("x-peeria-device-cert"),
                                         header("x-peeria-root-chain"),
                                         control_error))
            return jsonError(401, control_error);
    } else if (!request_authorized && !pairing_exchange_path) {
        return jsonError(401, "unauthorized: provide X-Peeria-Token or ?token=");
    }

    if (path == "/api/version" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"version\":" +
                                 quote(PEERIA_VERSION) + "}\n");
    }
    if (path == "/api/network/diagnostics" && method == "GET") {
        const std::string diagnostics = node.networkDiagnosticsJson();
        if (diagnostics.empty())
            return jsonError(503, "daemon unavailable");
        return jsonResponse(200, diagnostics);
    }
    if (path == "/api/version/check" && method == "GET") {
        bool force = false;
        auto fit = req.query.find("force");
        if (fit != req.query.end() && (fit->second == "1" || fit->second == "true"))
            force = true;
        std::string err;
        const std::string response = serverVersionCheckJson(force, err);
        if (response.empty())
            return jsonError(502, err.empty() ? "version check failed" : err);
        return jsonResponse(200, response);
    }

    if (path == "/api/state" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        return jsonResponse(200, stateJson(snap, cfg, true,
                                           node.companionStatusJson(),
                                           node.mirrorStatusJson(),
                                           node.companionPresenceJson(),
                                           node.mailboxStatusJson(),
                                           node.devicesStatusJson(),
                                           node.contactSharesJson()));
    }
    if (path == "/api/status" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        return jsonResponse(200, stateJson(snap, cfg, false,
                                           node.companionStatusJson(),
                                           node.mirrorStatusJson(),
                                           node.companionPresenceJson(),
                                           node.mailboxStatusJson(),
                                           node.devicesStatusJson(),
                                           node.contactSharesJson()));
    }
    if (path == "/api/link-preview" && method == "GET") {
        auto uit = req.query.find("url");
        const std::string url = uit == req.query.end() ? std::string() : uit->second;
        if (url.empty())
            return jsonError(400, "url query parameter is required");
        bool fetch = true;
        auto fit = req.query.find("fetch");
        if (fit != req.query.end() && (fit->second == "0" || fit->second == "false"))
            fetch = false;
        bool force = false;
        auto rfit = req.query.find("force");
        if (rfit != req.query.end() && (rfit->second == "1" || rfit->second == "true"))
            force = true;
        std::string preview, err;
        preview = node.linkPreviewJson(url, fetch, err, force);
        if (preview.empty())
            return jsonError(400, err.empty() ? "link preview failed" : err);
        return jsonResponse(200, "{\"ok\":true,\"preview\":" + preview + "}\n");
    }
    if (path.rfind("/api/link-preview/image/", 0) == 0 && method == "GET") {
        const std::string key = lower(path.substr(
            std::string("/api/link-preview/image/").size()));
        std::string local_path, mime, err;
        if (!node.linkPreviewImage(key, local_path, mime, err))
            return jsonError(err == "invalid preview key" ? 400 : 404, err);
        HttpResponse resp;
        resp.status = 200;
        resp.contentType = peeria::catalog::safeInlineContentType(
            mime.empty() ? "image/jpeg" : mime);
        resp.headers.emplace_back("Content-Security-Policy",
                                  "default-src 'none'; sandbox");
        resp.filePath = local_path;
        resp.fileLength = static_cast<uint64_t>(
            std::filesystem::file_size(local_path));
        return resp;
    }
    if (path == "/api/companion/status" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"companion\":" +
                                 node.companionStatusJson() +
                                 ",\"mirror\":" + node.mirrorStatusJson() +
                                 ",\"presence\":" + node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() +
                                 ",\"directory\":" + node.companionDirectoryStatusJson() +
                                 "}\n");
    }
    if (path == "/api/companion/directory" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"directory\":" +
                                 node.companionDirectoryStatusJson() + "}\n");
    }
    if (path == "/api/devices" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"devices\":" +
                                 node.devicesStatusJson() + "}\n");
    }
    if (path == "/api/devices/directory" && method == "GET") {
        std::string directory_json, err;
        if (!node.deviceDirectoryJson(directory_json, err))
            return jsonError(404, err);
        return jsonResponse(200, directory_json + "\n");
    }
    if (path.rfind("/api/devices/pair/requests/", 0) == 0 && method == "GET") {
        const std::string request_id = path.substr(
            std::string("/api/devices/pair/requests/").size());
        const bool need_secret = !request_authorized;
        const auto sit = req.query.find("secret");
        const std::string secret = sit == req.query.end() ? std::string() : sit->second;
        if (need_secret && secret.empty())
            return jsonError(401, "pairing secret is required");
        std::string response, err;
        if (!node.devicePairRequestStatus(request_id, response, err,
                                          secret, need_secret))
            return jsonError(404, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root" && method == "GET") {
        std::string response, err;
        if (!node.identityRootStatus(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/backup/shares" && method == "GET")
        return jsonResponse(200, node.backupSharesJson());
    if (path == "/api/identity/backup/received" && method == "GET")
        return jsonResponse(200, node.receivedBackupsJson());
    if (path == "/api/identity/backup/alerts" && method == "GET")
        return jsonResponse(200, node.backupAlertsJson());
    if (path == "/api/identity/backup/replicas" && method == "GET")
        return jsonResponse(200, node.backupReplicasJson());
    if (path == "/api/backup/vault/backups" && method == "GET") {
        auto queryValue = [&](const std::string &key) -> std::string {
            auto it = req.query.find(key);
            return it == req.query.end() ? std::string() : it->second;
        };
        std::string err;
        std::string response = node.vaultBackupsJson(
            queryValue("owner"), queryValue("bundle_id"), err);
        if (response.empty())
            return jsonError(400, err.empty() ? "invalid backup vault query" : err);
        return jsonResponse(200, response);
    }
    if (path == "/api/backup/vault/states" && method == "GET") {
        auto queryValue = [&](const std::string &key) -> std::string {
            auto it = req.query.find(key);
            return it == req.query.end() ? std::string() : it->second;
        };
        std::string err;
        std::string response = node.vaultStateSnapshotsJson(
            queryValue("owner"), queryValue("snapshot_id"), err);
        if (response.empty())
            return jsonError(400, err.empty() ? "invalid state vault query" : err);
        return jsonResponse(200, response);
    }
    if (path == "/api/companion/mirror" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"mirror\":" +
                                 node.mirrorStatusJson() + "}\n");
    }
    if (path == "/api/companion/mailbox" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/live/events" && method == "GET") {
        std::string err;
        const std::string response = node.liveEventsJson(err);
        if (response.empty())
            return jsonError(400, err.empty() ? "live events unavailable" : err);
        return jsonResponse(200, response);
    }
    if (path == "/api/live/events" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot create live events");
        std::string response, err;
        if (!node.createLiveEvent(req.body, response, err))
            return jsonError(liveActionErrorStatus(err), err);
        node.addActivity("live", "Live event created");
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/live/events/", 0) == 0) {
        const std::string live_prefix = "/api/live/events/";
        const std::string rest = path.substr(live_prefix.size());
        auto id_for_suffix = [&](const std::string &suffix,
                                 std::string &id_out) -> bool {
            if (rest.size() <= suffix.size() ||
                rest.compare(rest.size() - suffix.size(), suffix.size(),
                             suffix) != 0)
                return false;
            id_out = lower(rest.substr(0, rest.size() - suffix.size()));
            return true;
        };
        std::string id;
        if (id_for_suffix("/stream", id) &&
            (method == "GET" || method == "HEAD")) {
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string mime, state, err;
            if (!node.liveEventStreamInfo(id, mime, state, err))
                return jsonError(liveActionErrorStatus(err), err);
            HttpResponse resp;
            resp.contentType = mime;
            resp.headers.emplace_back("Content-Security-Policy",
                                      "default-src 'none'; sandbox");
            resp.headers.emplace_back("X-Accel-Buffering", "no");
            if (method == "HEAD")
                return resp;
            resp.headers.emplace_back("Transfer-Encoding", "chunked");
            resp.stream = [&node, id](const HttpResponse::StreamWriter &writer) {
                auto write_chunk = [&](const std::string &payload) -> bool {
                    if (payload.empty())
                        return true;
                    std::ostringstream sz;
                    sz << std::hex << payload.size() << "\r\n";
                    const std::string head = sz.str();
                    if (!writer(head.data(), head.size()))
                        return false;
                    if (!writer(payload.data(), payload.size()))
                        return false;
                    return writer("\r\n", 2);
                };
                auto write_done = [&]() {
                    static const char done[] = "0\r\n\r\n";
                    writer(done, sizeof(done) - 1);
                };
                uint64_t seq = 1;
                auto last_data = std::chrono::steady_clock::now();
                auto terminal_since = last_data;
                bool terminal = false;
                while (node.isRunning()) {
                    std::string payload;
                    bool final_chunk = false;
                    if (node.liveStreamChunk(id, seq, payload, final_chunk)) {
                        if (!write_chunk(payload))
                            return;
                        ++seq;
                        last_data = std::chrono::steady_clock::now();
                        terminal = false;
                        if (final_chunk) {
                            write_done();
                            return;
                        }
                        continue;
                    }
                    const std::string stream_state = node.liveStreamState(id);
                    if (stream_state == "replay_removed") {
                        write_done();
                        return;
                    }
                    const bool is_terminal = stream_state == "ended" ||
                                             stream_state == "cancelled";
                    if (is_terminal) {
                        if (!terminal) {
                            terminal = true;
                            terminal_since = std::chrono::steady_clock::now();
                        } else if (std::chrono::steady_clock::now() -
                                       terminal_since >
                                   std::chrono::milliseconds(1500)) {
                            write_done();
                            return;
                        }
                    } else {
                        terminal = false;
                    }
                    if (std::chrono::steady_clock::now() - last_data >
                        std::chrono::seconds(180)) {
                        write_done();
                        return;
                    }
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(150));
                }
                write_done();
            };
            return resp;
        }
        if (id_for_suffix("/chunks", id) && method == "POST") {
            if (cfg.companion_enabled)
                return jsonError(403,
                                 "companion mode cannot ingest live chunks");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string mime;
            auto mit = req.query.find("mime");
            if (mit != req.query.end())
                mime = lower(mit->second);
            if (mime.empty()) {
                auto hit = req.headers.find("content-type");
                if (hit != req.headers.end()) {
                    std::string ct = hit->second;
                    const size_t semi = ct.find(';');
                    if (semi != std::string::npos)
                        ct = ct.substr(0, semi);
                    while (!ct.empty() &&
                           (ct.front() == ' ' || ct.front() == '\t'))
                        ct.erase(ct.begin());
                    while (!ct.empty() &&
                           (ct.back() == ' ' || ct.back() == '\t'))
                        ct.pop_back();
                    ct = lower(ct);
                    if (!ct.empty() && ct != "application/octet-stream")
                        mime = ct;
                }
            }
            bool final_chunk = false;
            auto fit = req.query.find("final");
            if (fit != req.query.end()) {
                const std::string &f = fit->second;
                final_chunk = (f == "1" || f == "true" || f == "yes");
            }
            std::string response, err;
            if (!node.ingestLiveChunk(id, req.body, mime, final_chunk,
                                      response, err))
                return jsonError(liveActionErrorStatus(err), err);
            return jsonResponse(200, response);
        }
        if (id_for_suffix("/start", id) && method == "POST") {
            if (cfg.companion_enabled)
                return jsonError(403, "companion mode cannot start live events");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string response, err;
            if (!node.startLiveEvent(id, response, err))
                return jsonError(liveActionErrorStatus(err), err);
            return jsonResponse(200, response);
        }
        if (id_for_suffix("/end", id) && method == "POST") {
            if (cfg.companion_enabled)
                return jsonError(403, "companion mode cannot end live events");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string response, err;
            if (!node.endLiveEvent(id, response, err))
                return jsonError(liveActionErrorStatus(err), err);
            return jsonResponse(200, response);
        }
        if (id_for_suffix("/cancel", id) && method == "POST") {
            if (cfg.companion_enabled)
                return jsonError(403, "companion mode cannot cancel live events");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string response, err;
            if (!node.cancelLiveEvent(id, response, err))
                return jsonError(liveActionErrorStatus(err), err);
            return jsonResponse(200, response);
        }
        if (id_for_suffix("/replay/remove", id) && method == "POST") {
            if (cfg.companion_enabled)
                return jsonError(403,
                                 "companion mode cannot remove live replays");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "live event id must be 64 hex");
            std::string response, err;
            if (!node.removeLiveReplay(id, response, err))
                return jsonError(liveActionErrorStatus(err), err);
            return jsonResponse(200, response);
        }
        if (method == "GET") {
            const std::string event_id = lower(rest);
            std::string response, err;
            if (!node.liveEventJson(event_id, response, err))
                return jsonError(
                    err == "event is not a live announcement" ? 404 : 400, err);
            return jsonResponse(200, response);
        }
    }
    if (path == "/api/live/seed-settings" && method == "GET") {
        return jsonResponse(
            200, "{\"ok\":true,\"seed_settings\":" +
                     node.liveSeedSettingsJson() + "}\n");
    }
    if (path == "/api/live/seed-settings" && method == "POST") {
        std::string response, err;
        if (!node.setLiveSeedSettingsJson(req.body, response, err))
            return jsonError(400, err);
        node.addActivity("settings", "Live background seeding settings updated");
        return jsonResponse(200, response);
    }
    if (path == "/api/ai/config" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"ai\":" +
                                     node.aiConfigStatusJson() + "}\n");
    }
    if (path == "/api/ai/config" && method == "POST") {
        std::string response, err;
        if (!node.setAiConfigJson(req.body, response, err))
            return jsonError(400, err);
        node.addActivity("settings", "AI assistance settings updated");
        return jsonResponse(200, response);
    }
    if (path == "/api/ai/chat" && method == "POST") {
        HttpResponse resp;
        resp.contentType = "text/event-stream; charset=utf-8";
        resp.headers.emplace_back("X-Accel-Buffering", "no");
        const std::string request_body = req.body;
        resp.stream = [&node, request_body](
                          const HttpResponse::StreamWriter &writer) {
            node.handleAiChatStream(request_body, writer);
        };
        return resp;
    }
    if (path == "/api/ai/relay" && method == "POST") {
        HttpResponse resp;
        resp.contentType = "text/event-stream; charset=utf-8";
        resp.headers.emplace_back("X-Accel-Buffering", "no");
        const std::string request_body = req.body;
        resp.stream = [&node, request_body](
                          const HttpResponse::StreamWriter &writer) {
            node.handleAiRelayStream(request_body, writer);
        };
        return resp;
    }
    if (path == "/api/events" && method == "GET") {
        HttpResponse resp;
        resp.contentType = "text/event-stream; charset=utf-8";
        resp.headers.emplace_back("X-Accel-Buffering", "no");
        uint64_t since = node.streamSeq();
        auto hit = req.headers.find("last-event-id");
        if (hit != req.headers.end() && !hit->second.empty())
            since = std::strtoull(hit->second.c_str(), nullptr, 10);
        auto qit = req.query.find("since");
        if (qit != req.query.end() && !qit->second.empty())
            since = std::strtoull(qit->second.c_str(), nullptr, 10);
        resp.stream = [&node, since](const HttpResponse::StreamWriter &writer) mutable {
            const char retry[] = "retry: 1500\n\n";
            if (!writer(retry, sizeof(retry) - 1))
                return;
            uint64_t current = node.streamSeq();
            if (since > current) since = current;
            {
                std::ostringstream hello;
                hello << "event: hello\ndata: {\"seq\":" << current << "}\n\n";
                const std::string msg = hello.str();
                if (!writer(msg.data(), msg.size()))
                    return;
            }
            int idle_ticks = 0;
            for (;;) {
                uint64_t seq_now = 0;
                std::vector<StreamEvent> events =
                    node.waitStreamEvents(since, 1000, seq_now);
                for (const StreamEvent &ev : events) {
                    std::ostringstream msg;
                    msg << "id: " << ev.seq << "\nevent: " << ev.type
                        << "\ndata: " << ev.data << "\n\n";
                    const std::string text = msg.str();
                    if (!writer(text.data(), text.size()))
                        return;
                    since = ev.seq;
                    idle_ticks = 0;
                }
                if (events.empty()) {
                    idle_ticks++;
                    if (idle_ticks >= 1) {
                        const char keepalive[] = ": keepalive\n\n";
                        if (!writer(keepalive, sizeof(keepalive) - 1))
                            return;
                        idle_ticks = 0;
                    }
                }
                if (seq_now > since)
                    since = seq_now;
            }
        };
        return resp;
    }
    if (path == "/api/endorsements" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        std::string subject;
        auto sit = req.query.find("subject");
        if (sit != req.query.end())
            subject = lower(sit->second);
        if (!subject.empty() && !looksLikeHex(subject, 64))
            return jsonError(400, "subject must be 64 hexadecimal characters");
        std::ostringstream out;
        out << "{\"ok\":true,\"endorsements\":"
            << endorsementsArrayJson(snap, subject, true)
            << ",\"summary\":"
            << endorsementSummaryJson(snap, subject.empty() ? snap.identity_pk_hex : subject)
            << "}\n";
        return jsonResponse(200, out.str());
    }
    if (path.rfind("/api/endorsements/token/", 0) == 0 && method == "GET") {
        const std::string id = lower(path.substr(std::string("/api/endorsements/token/").size()));
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        for (const EndorsementViewItem &e : snap.endorsements) {
            if (e.id == id) {
                return jsonOk("\"id\":" + quote(e.id) +
                              ",\"token\":" + quote(e.token) +
                              ",\"withdrawal_token\":" + quote(e.withdrawal_token));
            }
        }
        return jsonError(404, "endorsement not found");
    }

    if (path == "/api/retention" && method == "GET") {
        return jsonResponse(200, node.retentionSettingsJson());
    }
    if (path == "/api/retention/plan" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        return jsonResponse(200, node.retentionPlanJson(post_id));
    }
    if (path == "/api/retention/inventory" && method == "GET") {
        return jsonResponse(200, node.retentionInventoryJson());
    }
    if (path == "/api/contacts/shares" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"contact_shares\":" +
                                 node.contactSharesJson() + "}\n");
    }
    if (path == "/api/contacts" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"contacts\":" + contactsJson(snap) +
                                 ",\"contact_shares\":" + node.contactSharesJson() +
                                 ",\"fork_warnings\":" + forkWarningsJson(snap) + "}\n");
    }
    if (path == "/api/catalog/posts/overlay" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        std::string response, err;
        if (!node.catalogPostOverlayJson(post_id, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/feed" && method == "GET") {
        size_t limit = 50;
        uint64_t before_ts = 0;
        std::string before_id;
        std::vector<std::string> authors;
        auto bit = req.query.find("limit");
        if (bit != req.query.end() && !bit->second.empty())
            limit = static_cast<size_t>(std::strtoull(bit->second.c_str(), nullptr, 10));
        auto tit = req.query.find("before_ts");
        if (tit != req.query.end() && !tit->second.empty())
            before_ts = std::strtoull(tit->second.c_str(), nullptr, 10);
        auto iit = req.query.find("before_id");
        if (iit != req.query.end())
            before_id = lower(iit->second);
        auto ait = req.query.find("authors");
        if (ait != req.query.end() && !ait->second.empty()) {
            std::stringstream ss(ait->second);
            std::string item;
            while (std::getline(ss, item, ',')) {
                if (!item.empty())
                    authors.push_back(item);
            }
        }
        std::string response, err;
        if (!node.catalogFeedJson(limit, before_ts, before_id, authors,
                                  response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/comments" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        size_t limit = 200;
        auto lit = req.query.find("limit");
        if (lit != req.query.end() && !lit->second.empty())
            limit = static_cast<size_t>(std::strtoull(lit->second.c_str(), nullptr, 10));
        std::string response, err;
        if (!node.catalogCommentsJson(post_id, limit, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/peer-review" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        if (!peeria::catalog::isHex(post_id, 64))
            return jsonError(400, "post_id must be 64 hexadecimal characters");
        return jsonResponse(200, node.catalogPostPeerReviewJson(post_id));
    }
    if (path == "/api/catalog/activity" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        size_t limit = 500;
        auto lit = req.query.find("limit");
        if (lit != req.query.end() && !lit->second.empty())
            limit = static_cast<size_t>(std::strtoull(lit->second.c_str(), nullptr, 10));
        std::string response, err;
        if (!node.catalogPostActivityJson(post_id, limit, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/content/status" && method == "GET") {
        std::string response, err;
        if (!node.contentStatusJson(response, err))
            return jsonError(503, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers" && method == "GET") {
        std::string response, err;
        if (!node.workersStatusJson(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/autoscale-plan" && method == "GET") {
        int cpw = 4, min_w = 1, max_w = 8;
        auto get_int = [&](const char *key, int def) {
            auto it = req.query.find(key);
            if (it == req.query.end() || it->second.empty())
                return def;
            return static_cast<int>(std::strtol(it->second.c_str(), nullptr, 10));
        };
        cpw = get_int("collections_per_worker", 4);
        min_w = get_int("min_workers", 1);
        max_w = get_int("max_workers", 8);
        std::string response, err;
        if (!node.workerAutoscalePlanJson(cpw, min_w, max_w, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/directory" && method == "GET") {
        std::string response, err;
        if (!node.workerDirectoryJson(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/providers" && method == "GET") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        return jsonResponse(200, controller->providersJson());
    }
    if (path == "/api/workers/instances" && method == "GET") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        std::string response, err;
        if (!controller->instancesJson(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/audit" && method == "GET") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        size_t limit = 100;
        auto lit = req.query.find("limit");
        if (lit != req.query.end() && !lit->second.empty())
            limit = static_cast<size_t>(
                std::strtoull(lit->second.c_str(), nullptr, 10));
        std::string response, err;
        if (!controller->auditJson(limit, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/workers/jobs/", 0) == 0 && method == "GET") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        const std::string id = path.substr(std::string("/api/workers/jobs/").size());
        std::string response, err;
        if (!controller->jobJson(id, response, err))
            return jsonError(err == "job not found" ? 404 : 400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/pins" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"pins\":" +
                                 node.catalogPinsJson() + "}\n");
    }
    if (path == "/api/catalog/collections" && method == "GET") {
        size_t limit = 100;
        auto lit = req.query.find("limit");
        if (lit != req.query.end() && !lit->second.empty())
            limit = static_cast<size_t>(
                std::strtoull(lit->second.c_str(), nullptr, 10));
        std::string response, err;
        if (!node.catalogCollectionsJson(limit, response, err))
            return jsonError(500, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/catalog/collections/", 0) == 0 &&
        (method == "GET" || method == "HEAD")) {
        const std::string prefix = "/api/catalog/collections/";
        const std::string rest = path.substr(prefix.size());
        const std::string public_export_suffix = "/public-export";
        if (rest.size() > public_export_suffix.size() &&
            rest.compare(rest.size() - public_export_suffix.size(),
                         public_export_suffix.size(),
                         public_export_suffix) == 0) {
            const std::string id =
                lower(rest.substr(0, rest.size() - public_export_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            std::string response, err;
            if (!node.collectionPublicExportJson(id, response, err))
                return jsonError(err == "not publicly exported" ||
                                         err == "collection not found"
                                     ? 404
                                     : 400,
                                 err);
            return jsonResponse(200, response);
        }
        const std::string placement_suffix = "/placement";
        if (rest.size() > placement_suffix.size() &&
            rest.compare(rest.size() - placement_suffix.size(),
                         placement_suffix.size(), placement_suffix) == 0) {
            const std::string id =
                lower(rest.substr(0, rest.size() - placement_suffix.size()));
            size_t replicas = 2;
            auto rit = req.query.find("replicas");
            if (rit != req.query.end() && !rit->second.empty())
                replicas = static_cast<size_t>(
                    std::strtoull(rit->second.c_str(), nullptr, 10));
            std::string response, err;
            if (!node.collectionPlacementJson(id, replicas, response, err))
                return jsonError(err == "no workers enrolled" ? 409 : 400, err);
            return jsonResponse(200, response);
        }
        const size_t files_pos = rest.find("/files/");
        if (files_pos != std::string::npos) {
            const std::string id = lower(rest.substr(0, files_pos));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            const std::string file_path =
                urlDecode(rest.substr(files_pos + std::string("/files/").size()));
            peeria::catalog::CollectionFile file_info;
            std::string local_path, mime, err;
            uint64_t size = 0;
            bool complete = false;
            if (!node.catalogCollectionStreamInfo(id, file_path, file_info,
                                                  local_path, mime, size, complete,
                                                  err))
                return jsonError(404, err);
            uint64_t start = 0;
            uint64_t end = size > 0 ? size - 1 : 0;
            bool partial = false;
            bool unsatisfiable = false;
            auto rit = req.headers.find("range");
            if (rit != req.headers.end() && size > 0) {
                const std::string &range = rit->second;
                if (range.rfind("bytes=", 0) == 0) {
                    std::string spec = range.substr(6);
                    size_t comma = spec.find(',');
                    if (comma != std::string::npos)
                        spec = spec.substr(0, comma);
                    size_t dash = spec.find('-');
                    if (dash != std::string::npos) {
                        const std::string a = spec.substr(0, dash);
                        const std::string b = spec.substr(dash + 1);
                        try {
                            if (a.empty() && !b.empty()) {
                                uint64_t suffix = std::stoull(b);
                                if (suffix == 0) {
                                    unsatisfiable = true;
                                } else {
                                    if (suffix > size) suffix = size;
                                    start = size - suffix;
                                    end = size - 1;
                                    partial = true;
                                }
                            } else if (!a.empty()) {
                                start = std::stoull(a);
                                if (start >= size) {
                                    unsatisfiable = true;
                                } else {
                                    end = b.empty() ? size - 1
                                                    : std::min<uint64_t>(
                                                          size - 1, std::stoull(b));
                                    if (end >= start) partial = true;
                                    else unsatisfiable = true;
                                }
                            }
                        } catch (...) {
                            partial = false;
                        }
                    }
                }
            }
            if (unsatisfiable || (partial && (start >= size || end < start)))
                return jsonError(416, "range not satisfiable");
            if (complete) {
                HttpResponse resp;
                resp.status = partial ? 206 : 200;
                setSafeCollectionFileHeaders(resp, mime, file_path);
                resp.filePath = local_path;
                resp.fileOffset = partial ? start : 0;
                resp.fileLength = partial ? (end - start + 1) : size;
                resp.headers.emplace_back("Accept-Ranges", "bytes");
                if (partial) {
                    resp.headers.emplace_back(
                        "Content-Range", "bytes " + std::to_string(start) +
                                             "-" + std::to_string(end) +
                                             "/" + std::to_string(size));
                }
                if (method == "HEAD")
                    resp.suppressBody = true;
                return resp;
            }
            uint64_t block_size = 0;
            if (!node.catalogCollectionBlockSize(id, block_size, err) ||
                block_size == 0)
                return jsonError(503, err.empty() ? "collection layout unavailable" : err);
            const uint64_t file_offset = file_info.offset;
            const uint64_t abs_start = file_offset + start;
            const uint64_t abs_end = file_offset + end;
            const uint64_t first_block = abs_start / block_size;
            const uint64_t last_block = abs_end / block_size;
            std::vector<uint64_t> initial_blocks;
            for (uint64_t b = first_block;
                 b <= last_block && b <= file_info.block_end &&
                 b <= first_block + 3; ++b)
                initial_blocks.push_back(b);
            if (!node.requestCatalogBlocks(id, initial_blocks, err))
                return jsonError(503, err.empty() ? "no provider for media" : err);
            if (!node.waitCatalogBlock(id, first_block, 15000))
                return jsonError(503, "media blocks are not available yet");
            HttpResponse resp;
            resp.status = partial ? 206 : 200;
            setSafeCollectionFileHeaders(resp, mime, file_path);
            resp.headers.emplace_back("Accept-Ranges", "bytes");
            resp.headers.emplace_back("Content-Length",
                                      std::to_string(end - start + 1));
            if (partial) {
                resp.headers.emplace_back(
                    "Content-Range", "bytes " + std::to_string(start) +
                                         "-" + std::to_string(end) +
                                         "/" + std::to_string(size));
            }
            const bool is_head = method == "HEAD";
            const std::string capture_path = local_path;
            const uint64_t capture_start = start;
            const uint64_t capture_end = end;
            const uint64_t capture_file_offset = file_offset;
            const uint64_t capture_block_size = block_size;
            const uint64_t capture_block_end = file_info.block_end;
            resp.stream = [&node, id, capture_path, capture_start, capture_end,
                           capture_file_offset, capture_block_size,
                           capture_block_end, is_head](
                              const HttpResponse::StreamWriter &writer) {
                if (is_head)
                    return;
                node.trackCatalogStream(id, 1);
                struct StreamGuard {
                    Node *node;
                    std::string id;
                    ~StreamGuard() { node->trackCatalogStream(id, -1); }
                } guard{&node, id};
                int fd = -1;
                uint64_t pos = capture_start;
                const uint64_t end_exclusive = capture_end + 1;
                while (pos < end_exclusive) {
                    const uint64_t abs_pos = capture_file_offset + pos;
                    const uint64_t block = abs_pos / capture_block_size;
                    if (!node.waitCatalogBlock(id, block, 0)) {
                        std::vector<uint64_t> wanted;
                        const uint64_t want_last = std::min<uint64_t>(
                            capture_block_end, block + 3);
                        for (uint64_t b = block; b <= want_last; ++b)
                            wanted.push_back(b);
                        std::string rerr;
                        node.requestCatalogBlocks(id, wanted, rerr);
                        if (!node.waitCatalogBlock(id, block, 30000))
                            break;
                    }
                    if (fd < 0) {
                        fd = ::open(capture_path.c_str(), O_RDONLY);
                        if (fd < 0) break;
                    }
                    const uint64_t next_block_abs =
                        (block + 1) * capture_block_size;
                    const uint64_t block_end_pos = std::min<uint64_t>(
                        end_exclusive, next_block_abs - capture_file_offset);
                    const size_t chunk = static_cast<size_t>(
                        std::min<uint64_t>(block_end_pos - pos, 64 * 1024));
                    char buf[64 * 1024];
                    const ssize_t n = ::pread(fd, buf, chunk,
                                              static_cast<off_t>(pos));
                    if (n <= 0)
                        break;
                    if (!writer(buf, static_cast<size_t>(n)))
                        break;
                    pos += static_cast<uint64_t>(n);
                }
                if (fd >= 0)
                    ::close(fd);
            };
            return resp;
        }
        const std::string id = lower(rest);
        if (!peeria::catalog::isHex(id, 64))
            return jsonError(400, "collection id must be 64 hexadecimal characters");
        std::string response, err;
        if (!node.catalogCollectionJson(id, response, err))
            return jsonError(err == "collection not found" ? 404 : 503, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/channels" && method == "GET") {
        auto lit = req.query.find("limit");
        size_t limit = 100;
        if (lit != req.query.end()) {
            const long v = std::strtol(lit->second.c_str(), nullptr, 10);
            if (v > 0) limit = static_cast<size_t>(v);
        }
        return jsonResponse(200, node.channelsJson(limit) + "\n");
    }
    if (path.rfind("/api/channels/", 0) == 0 &&
        path.size() > strlen("/api/channels/actions") &&
        path.compare(path.size() - 8, 8, "/actions") == 0 &&
        method == "GET") {
        std::string tag = urlDecode(path.substr(strlen("/api/channels/")));
        tag.resize(tag.size() - 8);
        if (tag.find('/') != std::string::npos)
            return jsonError(400, "invalid hashtag channel");
        std::string owner;
        auto oit = req.query.find("owner");
        if (oit != req.query.end())
            owner = oit->second;
        size_t limit = 200;
        auto lit = req.query.find("limit");
        if (lit != req.query.end()) {
            const long v = std::strtol(lit->second.c_str(), nullptr, 10);
            if (v > 0) limit = static_cast<size_t>(v);
        }
        std::string response, err;
        if (!node.channelActionsJson(tag, owner, limit, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path.rfind("/api/channels/", 0) == 0 &&
        path.size() > strlen("/api/channels/manifest") &&
        path.compare(path.size() - 9, 9, "/manifest") == 0 &&
        method == "GET") {
        std::string tag = urlDecode(path.substr(strlen("/api/channels/")));
        tag.resize(tag.size() - 9);
        if (tag.find('/') != std::string::npos)
            return jsonError(400, "invalid hashtag channel");
        std::string response, err;
        if (!node.channelManifestsJson(tag, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/channels/", 0) == 0 &&
        path.size() > strlen("/api/channels/posts") &&
        path.compare(path.size() - 6, 6, "/posts") == 0 &&
        method == "GET") {
        std::string tag = urlDecode(path.substr(strlen("/api/channels/")));
        tag.resize(tag.size() - 6);
        if (tag.find('/') != std::string::npos)
            return jsonError(400, "invalid hashtag channel");
        size_t limit = 40;
        uint64_t before_ts = 0;
        std::string before_id;
        auto lit = req.query.find("limit");
        if (lit != req.query.end()) {
            const long v = std::strtol(lit->second.c_str(), nullptr, 10);
            if (v > 0) limit = static_cast<size_t>(v);
        }
        auto bit = req.query.find("before_ts");
        if (bit != req.query.end())
            before_ts = static_cast<uint64_t>(
                std::strtoull(bit->second.c_str(), nullptr, 10));
        auto iid = req.query.find("before_id");
        if (iid != req.query.end())
            before_id = iid->second;
        bool ok = false;
        std::string err;
        const std::string out = node.channelPostsJson(tag, limit, before_ts,
                                                      before_id, ok, err);
        if (!ok)
            return jsonError(400, err);
        return jsonResponse(200, out + "\n");
    }
    if (path == "/api/search" && method == "GET") {
        auto qit = req.query.find("q");
        const std::string q = qit == req.query.end() ? std::string() : qit->second;
        auto sit = req.query.find("scope");
        const std::string scope = sit == req.query.end() ? std::string("all") : sit->second;
        auto lit = req.query.find("limit");
        size_t limit = 60;
        if (lit != req.query.end()) {
            const long v = std::strtol(lit->second.c_str(), nullptr, 10);
            if (v > 0) limit = static_cast<size_t>(v);
        }
        return jsonResponse(200, node.searchJson(q, scope, limit) + "\n");
    }
    if (path == "/api/activity" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"activity\":" + activityJson(snap) + "}\n");
    }
    if (path == "/api/channels/subscriptions" && method == "GET") {
        return jsonResponse(200, node.channelSubscriptionsJson() + "\n");
    }
    if (path == "/api/channels/blocks" && method == "GET") {
        return jsonResponse(200, node.channelBlocksJson() + "\n");
    }
    if (path == "/api/peer-policy" && method == "GET") {
        return jsonResponse(200, node.peerPolicyJson() + "\n");
    }
    if (path == "/api/relations" && method == "GET") {
        return jsonResponse(200, node.peerRelationsJson() + "\n");
    }
    if (path == "/api/moderation" && method == "GET") {
        auto pit = req.query.find("post_id");
        const std::string post_id = pit == req.query.end() ? std::string() : pit->second;
        std::string response, err;
        if (!node.moderationRecordsJson(post_id, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/moderation/audit" && method == "GET") {
        auto q = [&](const char *key) {
            auto it = req.query.find(key);
            return it == req.query.end() ? std::string() : it->second;
        };
        size_t limit = 100;
        const std::string lim = q("limit");
        if (!lim.empty()) {
            const long v = std::strtol(lim.c_str(), nullptr, 10);
            if (v > 0) limit = static_cast<size_t>(v);
        }
        std::string response, err;
        if (!node.moderationAuditJson(limit, q("action"), q("actor"),
                                      q("post_id"), q("channel"), response,
                                      err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/moderation/bans" && method == "GET") {
        auto oit = req.query.find("owner");
        const std::string owner = oit == req.query.end() ? std::string() : oit->second;
        std::string response, err;
        if (!node.moderationBanRecordsJson(owner, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/messages/requests" && method == "GET") {
        return jsonResponse(200, node.messageRequestsJson() + "\n");
    }
    if (path == "/api/messages" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        std::string peer;
        auto it = req.query.find("peer");
        if (it != req.query.end())
            peer = lower(it->second);
        return jsonResponse(200, "{\"ok\":true,\"messages\":" +
                                 messagesJson(snap, 0, peer) + "}\n");
    }

    if (path == "/api/files" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        std::ostringstream out;
        out << "{\"ok\":true,\"folder\":" << quote(snap.auto_share_folder)
            << ",\"files\":[";
        bool first = true;
        if (snap.auto_share_enabled && !snap.auto_share_folder.empty()) {
            std::error_code ec;
            std::vector<std::filesystem::path> files;
            if (snap.auto_share_recursive) {
                for (auto it = std::filesystem::recursive_directory_iterator(
                         snap.auto_share_folder, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); ++it) {
                    if (!it->is_regular_file(ec))
                        continue;
                    const std::string name = it->path().filename().string();
                    if (!name.empty() && name[0] == '.')
                        continue;
                    files.push_back(it->path());
                    if (files.size() >= 200)
                        break;
                }
            } else {
                for (auto it = std::filesystem::directory_iterator(
                         snap.auto_share_folder, ec);
                     !ec && it != std::filesystem::directory_iterator(); ++it) {
                    if (!it->is_regular_file(ec))
                        continue;
                    const std::string name = it->path().filename().string();
                    if (!name.empty() && name[0] == '.')
                        continue;
                    files.push_back(it->path());
                    if (files.size() >= 200)
                        break;
                }
            }
            std::sort(files.begin(), files.end());
            for (const auto &p : files) {
                std::error_code size_ec;
                const uint64_t size = static_cast<uint64_t>(
                    std::filesystem::file_size(p, size_ec));
                if (size_ec)
                    continue;
                const std::string name = p.filename().string();
                if (!first) out << ",";
                first = false;
                out << "{\"path\":" << quote(p.string())
                    << ",\"name\":" << quote(name)
                    << ",\"size\":" << size
                    << ",\"mime\":" << quote(mediaMime(name))
                    << ",\"kind\":" << quote(mediaKind(name))
                    << "}";
            }
        }
        out << "]}\n";
        return jsonResponse(200, out.str());
    }

    if (method != "POST")
        return jsonError(405, "method not allowed");

    /* Raw root-signed parent device directory upload (Phase 7.6 M2). */
    if (path == "/api/companion/directory") {
        std::string response, err;
        if (!node.companionAcceptDirectory(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/catalog/collections/cleanup" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot clean up collections");
        bool dry_run = true;
        uint64_t min_age_seconds = 86400;
        size_t max_collections = 256;
        bool include_sanitized = true;
        if (!req.body.empty()) {
            Value cbody;
            std::string cparse_error;
            if (!parseJsonBody(req, cbody, cparse_error))
                return jsonError(400, cparse_error);
            dry_run = cbody.getBool("dry_run", true);
            const long long age = cbody.getInt("min_age_seconds", 86400);
            if (age < 0)
                return jsonError(400, "min_age_seconds must be >= 0");
            min_age_seconds = static_cast<uint64_t>(age);
            const long long maxc = cbody.getInt("max_collections", 256);
            if (maxc <= 0)
                return jsonError(400, "max_collections must be positive");
            max_collections = static_cast<size_t>(
                std::min<long long>(maxc, 4096));
            include_sanitized = cbody.getBool("include_sanitized", true);
        }
        std::string response, err;
        if (!node.cleanupCatalogCollections(dry_run, min_age_seconds,
                                            max_collections, include_sanitized,
                                            response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    Value body;
    std::string parse_error;
    if (!parseJsonBody(req, body, parse_error))
        return jsonError(400, parse_error);

    if (path == "/api/peer-policy" && method == "POST") {
        std::string response, err;
        if (!node.applyPeerPolicyRequest(peeria::json::serialize(body),
                                         response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if ((path == "/api/messages/accept" ||
         path == "/api/messages/decline" ||
         path == "/api/messages/block" ||
         path == "/api/messages/unblock" ||
         path == "/api/messages/allow-conversation" ||
         path == "/api/messages/remove-allow-conversation") &&
        method == "POST") {
        const std::string peer = lower(body.getString("peer", body.getString("pk", "")));
        std::string response, err;
        bool ok = false;
        if (path == "/api/messages/accept" ||
            path == "/api/messages/allow-conversation") {
            ok = node.allowConversation(peer, true, response, err);
        } else if (path == "/api/messages/remove-allow-conversation") {
            ok = node.allowConversation(peer, false, response, err);
        } else if (path == "/api/messages/decline") {
            ok = node.declineMessageRequest(peer, response, err);
        } else if (path == "/api/messages/block") {
            ok = node.blockPeer(peer, true, response, err);
        } else if (path == "/api/messages/unblock") {
            ok = node.blockPeer(peer, false, response, err);
        }
        if (!ok)
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path.rfind("/api/channels/", 0) == 0 &&
        path.size() > strlen("/api/channels/action") &&
        path.compare(path.size() - 7, 7, "/action") == 0 &&
        method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot create channel actions");
        std::string tag = urlDecode(path.substr(strlen("/api/channels/")));
        tag.resize(tag.size() - 7);
        if (tag.find('/') != std::string::npos)
            return jsonError(400, "invalid hashtag channel");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        std::string response, err;
        if (!node.createChannelAction(
                tag, cbody.getString("owner", ""),
                cbody.getString("action", ""),
                cbody.getString("post_id", ""),
                cbody.getString("target_author", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/channels/manifest" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish channel manifests");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        std::vector<std::string> moderators;
        if (const Value *mv = cbody.get("moderators")) {
            if (!mv->isArray())
                return jsonError(400, "moderators must be an array");
            for (const Value &item : mv->array) {
                if (!item.isString())
                    return jsonError(400, "moderator entries must be strings");
                moderators.push_back(item.string);
            }
        }
        std::string response, err;
        if (!node.publishChannelManifest(
                cbody.getString("tag", ""), cbody.getString("title", ""),
                cbody.getString("description", ""),
                cbody.getString("rules", ""), moderators, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if ((path == "/api/channels/block" || path == "/api/channels/unblock") &&
        method == "POST") {
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        std::string response, err;
        if (!node.setChannelBlock(cbody.getString("target_type", ""),
                                  cbody.getString("target", ""),
                                  path == "/api/channels/block", response,
                                  err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path == "/api/channels/fetch-relay" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot fetch channel relays");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        std::string response, err;
        if (!node.fetchChannelFromRelay(cbody.getString("url", ""),
                                        cbody.getString("tag", ""),
                                        cbody.getString("token", ""),
                                        response, err)) {
            const bool upstream =
                err.rfind("relay request failed", 0) == 0 ||
                err.rfind("relay returned", 0) == 0;
            return jsonError(upstream ? 502 : 400, err);
        }
        return jsonResponse(200, response);
    }
    if (path == "/api/channels/ingest" && method == "POST") {
        std::string raw_entry;
        if (const Value *entry = body.get("entry")) {
            if (entry->isString())
                raw_entry = entry->string;
            else if (entry->isObject())
                raw_entry = peeria::json::serialize(*entry);
            else
                return jsonError(400, "entry must be a signed feed entry object");
        } else {
            raw_entry = peeria::json::serialize(body);
        }
        std::string response, err;
        if (!node.ingestChannelEntry(raw_entry, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/channels/subscribe" && method == "POST") {
        const std::string tag = body.getString("tag", "");
        std::string response, err;
        if (!node.subscribeChannel(tag, peeria::json::serialize(body),
                                   response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path == "/api/channels/unsubscribe" && method == "POST") {
        std::string response, err;
        if (!node.unsubscribeChannel(body.getString("tag", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path == "/api/channels/include-main" && method == "POST") {
        std::string response, err;
        if (!node.setChannelIncludeMainFeed(
                body.getString("tag", ""), body.getBool("enabled", false),
                response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path == "/api/channels/mute" && method == "POST") {
        std::string response, err;
        if (!node.setChannelMuted(body.getString("tag", ""),
                                  body.getBool("muted", false), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }
    if (path == "/api/moderation/grant" && method == "POST") {
        const uint64_t expires_at = static_cast<uint64_t>(
            std::max<long long>(0, body.getInt("expires_at", 0)));
        std::string response, err;
        if (!node.createModerationGrant(
                body.getString("moderator", ""),
                body.getString("scope", ""),
                body.getString("post_id", ""), expires_at, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/moderation/revoke" && method == "POST") {
        const uint64_t seq = static_cast<uint64_t>(
            std::max<long long>(0, body.getInt("seq", 0)));
        std::string response, err;
        if (!node.revokeModerationGrant(body.getString("grant_id", ""), seq,
                                        response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/moderation/action" && method == "POST") {
        std::string response, err;
        if (!node.createModerationAction(
                body.getString("action", ""),
                body.getString("author", ""),
                body.getString("post_id", ""),
                body.getString("activity_id", ""),
                body.getString("target_author", ""),
                body.getString("delegation", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/link-preview/resolve") {
        const std::string url = body.getString("url", "");
        if (url.empty())
            return jsonError(400, "url is required");
        std::string stream_url, media_kind, title, err;
        if (!node.resolveVideoLink(url, stream_url, media_kind, title, err))
            return jsonError(400, err.empty() ? "could not resolve video stream" : err);
        return jsonOk("\"stream_url\":" + quote(stream_url) +
                      ",\"media_kind\":" + quote(media_kind) +
                      ",\"title\":" + quote(title));
    }
    if (path == "/api/endorsements") {
        const std::string subject = lower(body.getString(
            "subject", body.getString("subject_pk", body.getString("pk", ""))));
        std::vector<std::pair<std::string, std::string>> claims;
        const Value *arr = body.get("claims");
        if (arr && arr->isArray()) {
            for (const Value &item : arr->array) {
                if (item.isString()) {
                    claims.emplace_back(item.string, "");
                } else if (item.isObject()) {
                    claims.emplace_back(item.getString("type", ""),
                                        item.getString("value", ""));
                }
            }
        }
        const int expires_days = static_cast<int>(body.getInt("expires_days", 730));
        const uint64_t seq = static_cast<uint64_t>(
            std::max<long long>(0, body.getInt("subject_chain_seq", 0)));
        std::string response, err;
        if (!node.createEndorsement(
                subject, claims, body.getString("note", ""),
                body.getString("visibility", "public"), expires_days,
                body.getString("subject_root", ""), seq, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/endorsements/withdraw") {
        const std::string id = lower(body.getString(
            "id", body.getString("endorsement_id", "")));
        std::string response, err;
        if (!node.withdrawEndorsement(id, body.getString("reason", ""),
                                      response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/contacts/share" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot share contacts");
        const std::string subject = body.getString(
            "subject", body.getString("pk", ""));
        const std::string profile_entry_id =
            body.getString("profile_entry_id", "");
        const std::string note = body.getString("note", "");
        const std::string via = body.getString("via", "");
        std::vector<std::string> recipients;
        if (const Value *rv = body.get("recipients")) {
            if (!rv->isArray())
                return jsonError(400, "recipients must be an array");
            for (const Value &item : rv->array) {
                if (!item.isString())
                    return jsonError(400, "recipient entries must be strings");
                recipients.push_back(item.string);
            }
        }
        std::string response, err;
        bool ok = false;
        if (!recipients.empty())
            ok = node.sendDirectContactShare(recipients, subject,
                                             profile_entry_id, note, via,
                                             response, err);
        else
            ok = node.publishContactShare(subject, profile_entry_id, note, via,
                                          response, err);
        if (!ok)
            return jsonError(400, err);
        node.syncOwnDevices();
        return jsonResponse(200, response);
    }

    if (path == "/api/contacts/shares/dismiss" && method == "POST") {
        const std::string share_id = body.getString(
            "id", body.getString("share_id", ""));
        std::string response, err;
        if (!node.dismissContactShare(share_id, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/contacts") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        const std::string name = body.getString("name", "");
        const bool auto_dl = !cfg.companion_enabled &&
                             (body.has("auto_download")
                                  ? body.getBool("auto_download")
                                  : node.backupAll());
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_add_contact(d, pk, name.c_str());
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        node.setContactAutoDownload(pk_hex, auto_dl);
        node.refreshKnownContactsCache();
        {
            std::string ferr;
            if (!node.sendFollowRecord(pk_hex, "follow", ferr) &&
                !ferr.empty())
                node.addActivity("relation", "Follow record not sent: " + ferr);
        }
        node.addActivity("contact", "Contact added: " +
                         (name.empty() ? pk_hex.substr(0, 8) : name));
        node.syncOwnDevices();
        return jsonOk();
    }

    if (path == "/api/peers/connect") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        std::vector<std::pair<std::string, int>> endpoints;
        auto addEndpoint = [&](const std::string &raw) -> bool {
            char host[128];
            uint16_t port = 0;
            if (p2pp_parse_host_port(raw.c_str(), host, sizeof(host),
                                     &port) != 0)
                return false;
            endpoints.emplace_back(host, static_cast<int>(port));
            return true;
        };
        for (const char *field : {"endpoints", "addrs"}) {
            const Value *arr = body.get(field);
            if (!arr) continue;
            if (arr->isString()) {
                addEndpoint(arr->string);
            } else if (arr->isArray()) {
                for (const Value &item : arr->array) {
                    if (item.isString()) {
                        addEndpoint(item.string);
                    } else if (item.isObject()) {
                        const std::string host = item.getString(
                            "host", item.getString("ip", item.getString("addr", "")));
                        int port = static_cast<int>(item.getInt("port", 0));
                        if (!host.empty() && port < 1) addEndpoint(host);
                        else if (!host.empty() && port >= 1 && port <= 65535)
                            endpoints.emplace_back(host, port);
                    }
                }
            }
        }
        std::string host = body.getString("host", body.getString("ip", ""));
        int port = static_cast<int>(body.getInt("port", 0));
        const std::string addr = body.getString("addr", "");
        if (!addr.empty() && addEndpoint(addr)) {
            host.clear();
            port = 0;
        } else if (!host.empty() && port >= 1 && port <= 65535) {
            endpoints.emplace_back(host, port);
        }
        const std::string device_hex = lower(body.getString("device_pk", ""));
        if (endpoints.empty() && !looksLikeHex(device_hex, 64)) {
            if (!addr.empty() && host.empty())
                return jsonError(400, "addr must be host:port");
            return jsonError(400, "host/ip and port, device_pk, or endpoints are required");
        }
        int rc = -1;
        std::string last_error;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            if (endpoints.empty()) {
                uint8_t dev_pk[32];
                if (!parseHex(device_hex, dev_pk, 32))
                    return;
                rc = p2pp_daemon_connect_device(d, pk, dev_pk);
                if (rc != 0) last_error = "failed to resolve device endpoint";
                return;
            }
            for (const auto &ep : endpoints) {
                int r = p2pp_daemon_connect_contact_addr(
                    d, pk, ep.first.c_str(), static_cast<uint16_t>(ep.second));
                if (r == 0) rc = 0;
                else if (rc != 0) last_error = "failed to connect to " + ep.first;
            }
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (rc != 0)
            return jsonError(502, last_error.empty()
                                      ? "failed to initiate connection to contact"
                                      : last_error);
        node.addActivity("contact", "Connecting to contact " + pk_hex.substr(0, 8));
        return jsonOk();
    }

    if (path == "/api/peers/holepunch") {
        const std::string relay_hex = lower(body.getString(
            "relay", body.getString("relay_pk", body.getString("public_key", ""))));
        uint8_t relay_pk[32];
        if (!parseHex(relay_hex, relay_pk, 32))
            return jsonError(400, "relay must be 64 hexadecimal characters");
        std::string host = body.getString("host", body.getString("ip", ""));
        const int port_raw = body.getInt("port", 0);
        if (port_raw < 0 || port_raw > 65535)
            return jsonError(400, "port must be between 1 and 65535");
        uint16_t port = static_cast<uint16_t>(port_raw);
        const std::string addr = body.getString("addr", "");
        if (!addr.empty()) {
            char parsed_host[128];
            uint16_t parsed_port = 0;
            if (p2pp_parse_host_port(addr.c_str(), parsed_host,
                                     sizeof(parsed_host), &parsed_port) != 0)
                return jsonError(400, "addr must be host:port");
            host = parsed_host;
            port = parsed_port;
        }
        if (host.empty() || port == 0)
            return jsonError(400, "relay and target host/port are required");
        int rc = -1;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            rc = p2pp_daemon_holepunch_via(d, relay_pk, host.c_str(), port);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (rc != 0)
            return jsonError(400, "no connected holepunch-capable relay for that identity");
        return jsonOk();
    }

    if (path == "/api/companion/pair/start") {
        std::string response;
        std::string err;
        if (!node.companionPairStart(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }

    if (path == "/api/companion/pair") {
        std::string err;
        if (!node.companionCompletePairing(body, err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/unpair") {
        std::string err;
        if (!node.companionUnpair(err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/mirror/unpin") {
        const std::string post_id = body.getString("post_id", "");
        const std::string collection = lower(body.getString("collection", ""));
        const bool all = body.getBool("all", false);
        std::string err;
        if (!node.mirrorUnpinCollections(post_id, collection, all, err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/control/heartbeat") {
        node.companionRecordHeartbeat();
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/companion/control/poll") {
        size_t limit = static_cast<size_t>(std::max<long long>(0, body.getInt("limit", 100)));
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxPollJson(limit) + "}\n");
    }
    if (path == "/api/companion/control/ack") {
        std::vector<std::string> ids;
        if (const peeria::json::Value *arr = body.get("ids")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString() && !v.string.empty())
                        ids.push_back(v.string);
        }
        size_t acked = 0;
        if (!node.mailboxAck(ids, acked))
            return jsonError(503, "mailbox unavailable");
        return jsonResponse(200, "{\"ok\":true,\"acked\":" + std::to_string(acked) +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/companion/control/status") {
        return jsonResponse(200, "{\"ok\":true,\"companion\":" +
                                 node.companionStatusJson() +
                                 ",\"mirror\":" + node.mirrorStatusJson() +
                                 ",\"presence\":" + node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/devices/pair/start") {
        std::string response, err;
        if (!node.devicePairStart(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/request") {
        const bool need_secret = !request_authorized;
        const std::string secret = body.getString("secret", "");
        if (need_secret && secret.empty())
            return jsonError(401, "pairing secret is required");
        std::string response, err;
        if (!node.devicePairRequest(
                body.getString("code", ""), body.getString("device_pk", ""),
                body.getString("name", ""), body.getString("kind", "desktop"),
                response, err, secret, need_secret))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/approve") {
        std::string response, err;
        if (!node.devicePairApprove(body.getString("request_id", ""),
                                    response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/reject") {
        std::string response, err;
        if (!node.devicePairReject(body.getString("request_id", ""),
                                   response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/renew") {
        std::string response, err;
        const int days = static_cast<int>(body.getInt("expires_days", 540));
        if (!node.deviceRenew(lower(body.getString("serial", "")), days,
                              response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/revoke") {
        std::string response, err;
        if (!node.deviceRevoke(lower(body.getString("serial", "")),
                               response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/rotate") {
        std::string response, err;
        if (!node.deviceRotate(lower(body.getString("serial", "")),
                               lower(body.getString("device_pk", "")),
                               response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root/rotate") {
        std::string response, err;
        if (!node.identityRotateRoot(body.getString("reason", "planned"),
                                     response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root/witness") {
        std::string response, err;
        std::string token = body.getString("witness",
                                           body.getString("token", ""));
        if (!node.identityAddWitness(token, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/backup") {
        std::string response, err;
        if (!node.identityBackup(body.getString("passphrase", ""),
                                 response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/devices/emergency-rotate") {
        std::string response, err;
        if (!node.deviceEmergencyRotate(body.getString("serial",
                                        body.getString("lost_serial", "")),
                                        body.getString("reason", "lost-device"),
                                        response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/recovery/export") {
        std::string response, err;
        if (!node.identityRecoveryBundle(body.getString("passphrase", ""),
                                         response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/recovery/verify") {
        std::string response, err;
        if (!node.identityRecoveryVerify(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/recovery/device-share") {
        std::string response, err;
        if (!node.identityOwnDeviceShare(body.getString("device_pk", ""),
                                         response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/replicas/targets") {
        std::string response, err;
        if (!node.identityReplicaTargetAdd(
                body.getString("url", ""), body.getString("token", ""),
                body.getString("label", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/replicas/targets/remove") {
        std::string response, err;
        if (!node.identityReplicaTargetRemove(body.getString("id", ""),
                                              response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/replicas/push") {
        std::string response, err;
        if (!node.identityReplicaPush(body.getString("id", ""),
                                      body.getBool("force", false),
                                      response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/backup/vault/store") {
        std::string response, err;
        if (!node.vaultStoreBackup(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/backup/vault/store-state") {
        std::string response, err;
        if (!node.vaultStoreState(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/state/export") {
        std::string response, err;
        if (!node.identityStateExport(body.getString("passphrase", ""),
                                      response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/state/verify") {
        std::string response, err;
        if (!node.identityStateVerify(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/state/import") {
        std::string response, err;
        if (!node.identityStateImport(
                body.getString("snapshot", ""),
                body.getString("passphrase", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/share") {
        std::string response, err;
        if (!node.identityBackupShare(
                body.getString("peer", body.getString("pk", "")),
                body.getString("passphrase", ""), response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/notify-compromise") {
        std::string response, err;
        if (!node.identityBackupNotifyCompromise(
                body.getString("owner", body.getString("owner_pk", "")),
                body.getString("bundle_id", ""),
                body.getString("reason", "backup-compromise"),
                response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/identity/backup/alerts/ack") {
        std::string response, err;
        if (!node.backupAlertsAck(body.getString("id", ""),
                                  body.getBool("all", false),
                                  response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/companion/control/revoke") {
        const std::string selector = body.getString(
            "fingerprint",
            body.getString("ssh_public_key", body.getString("ssh_key", "")));
        bool removed = false;
        std::string err;
        if (!node.companionRevokeDevice(selector, removed, err))
            return jsonError(400, err);
        return jsonResponse(200, "{\"ok\":true,\"removed\":" +
                                 std::string(removed ? "true" : "false") +
                                 ",\"companion\":" + node.companionStatusJson() + "}\n");
    }
    if (path == "/api/companion/devices/revoke") {
        const std::string selector = body.getString(
            "fingerprint",
            body.getString("ssh_public_key", body.getString("ssh_key", "")));
        bool removed = false;
        std::string err;
        if (!node.companionRevokeDevice(selector, removed, err))
            return jsonError(400, err);
        return jsonResponse(200, "{\"ok\":true,\"removed\":" +
                                 std::string(removed ? "true" : "false") +
                                 ",\"companion\":" + node.companionStatusJson() + "}\n");
    }

    if (path == "/api/contacts/remove") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_remove_contact(d, pk);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        {
            std::string ferr;
            node.sendFollowRecord(pk_hex, "unfollow", ferr);
        }
        node.removeContactAutoDownload(pk_hex);
        node.refreshKnownContactsCache();
        node.addActivity("contact", "Contact removed: " + pk_hex.substr(0, 8));
        node.syncOwnDevices();
        return jsonOk();
    }

    if (path == "/api/contacts/auto-download") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        const bool enabled = body.getBool("enabled", false);
        if (cfg.companion_enabled && enabled)
            return jsonError(400, "auto-download is disabled in companion mode");
        node.setContactAutoDownload(pk_hex, enabled);
        return jsonOk();
    }

    if (path == "/api/messages/read") {
        const std::string peer_hex = lower(body.getString("peer", body.getString("pk")));
        const uint64_t ts = static_cast<uint64_t>(body.getInt("timestamp", 0));
        if (!node.markMessagesRead(peer_hex, ts))
            return jsonError(400, "peer must be 64 hexadecimal characters");
        NodeSnapshot snap = node.snapshot();
        return jsonOk("\"read_state\":" + readStateJson(snap));
    }

    if (path == "/api/messages") {
        const std::string peer_hex = lower(body.getString("peer", body.getString("pk")));
        uint8_t pk[32];
        if (!parseHex(peer_hex, pk, 32))
            return jsonError(400, "peer must be 64 hexadecimal characters");
        if (node.peerIsBlocked(peer_hex))
            return jsonError(403, "peer is blocked");
        const std::string text = body.getString("text", "");
        std::vector<MediaInput> media_inputs;
        if (!parseMediaInputs(body, media_inputs, parse_error))
            return jsonError(400, parse_error);
        if (text.empty() && media_inputs.empty())
            return jsonError(400, "text or media is required");

        std::vector<MediaRef> refs;
        for (const MediaInput &in : media_inputs) {
            peeria::catalog::ContentFileSource src;
            const std::string safe = sanitizeName(in.name);
            src.path = "media/" + safe;
            src.source_path = in.path;
            src.mime = in.mime;
            src.kind = in.kind;
            std::string response, err;
            if (!node.publishCatalogCollectionLocal(in.name, {src}, response,
                                                    err))
                return jsonError(400, err);
            Value parsed;
            if (!peeria::json::parse(response, parsed) || !parsed.isObject())
                return jsonError(500, "invalid catalog collection response");
            const std::string id = parsed.getString("id", "");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(500, "invalid catalog collection id");
            MediaRef ref;
            ref.collection = id;
            ref.path = src.path;
            ref.name = in.name;
            ref.size = in.size;
            ref.mime = in.mime;
            ref.kind = in.kind;
            refs.push_back(std::move(ref));
        }
        const std::string payload = refs.empty()
            ? text
            : buildMessagePayload(text, refs);
        int send_rc = -1;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            std::string wire = payload;
            if (p2pp_daemon_should_sign_v4(d)) {
                const uint8_t *root_pk = p2pp_daemon_get_identity_pk(d);
                char cert_token[1024] = {0};
                if (!root_pk ||
                    p2pp_daemon_get_device_cert_token(d, cert_token,
                                                      sizeof(cert_token)) != 0) {
                    send_rc = -2;
                    return;
                }
                const std::string root_hex = hexEncode(root_pk, 32);
                wire = buildSignedEnvelopeJson(d, "message", root_hex,
                                               cert_token, payload);
                if (wire.empty()) {
                    send_rc = -2;
                    return;
                }
            }
            send_rc = p2pp_send_message(d, pk, wire.data(), wire.size());
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (send_rc != 0)
            return jsonError(500, "failed to queue message");
        node.recordOutgoingMessage(peer_hex, payload);
        return jsonOk();
    }

    if (path == "/api/workers/deploy" && method == "POST") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        std::string response, err;
        if (!controller->deploy(wbody, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/byo" && method == "POST") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        std::string response, err;
        if (!controller->registerByo(wbody, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/scale" && method == "POST") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        std::string response, err;
        if (!controller->scale(wbody, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/workers/instances/", 0) == 0 && method == "POST") {
        WorkerController *controller = node.workerController();
        if (!controller)
            return jsonError(503, "worker controller unavailable");
        std::string rest = path.substr(std::string("/api/workers/instances/").size());
        const std::string drain_suffix = "/drain";
        const std::string remove_suffix = "/remove";
        std::string id;
        bool is_drain = false, is_remove = false;
        if (rest.size() > drain_suffix.size() &&
            rest.compare(rest.size() - drain_suffix.size(),
                         drain_suffix.size(), drain_suffix) == 0) {
            id = rest.substr(0, rest.size() - drain_suffix.size());
            is_drain = true;
        } else if (rest.size() > remove_suffix.size() &&
                   rest.compare(rest.size() - remove_suffix.size(),
                                remove_suffix.size(), remove_suffix) == 0) {
            id = rest.substr(0, rest.size() - remove_suffix.size());
            is_remove = true;
        }
        if (id.empty() || (!is_drain && !is_remove))
            return jsonError(404, "not found");
        std::string response, err;
        const bool ok = is_drain ? controller->drain(id, response, err)
                                 : controller->remove(id, response, err);
        if (!ok)
            return jsonError(err == "instance not found" ? 404 : 400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers" && method == "POST") {
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        std::string response, err;
        if (!node.enrollWorker(wbody, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/remove" && method == "POST") {
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        const std::string id = wbody.getString("id", "");
        std::string response, err;
        if (!node.removeWorker(id, response, err))
            return jsonError(err == "worker not found" ? 404 : 400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/posts" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog posts");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string text = cbody.getString("text", "");
        const std::string repost_of = cbody.getString("repost_of", "");
        std::vector<peeria::catalog::FeedMediaRef> media;
        if (const Value *mv = cbody.get("media")) {
            if (!mv->isArray())
                return jsonError(400, "media must be an array");
            for (const Value &item : mv->array) {
                if (!item.isObject())
                    return jsonError(400, "media entries must be objects");
                peeria::catalog::FeedMediaRef ref;
                ref.collection = lower(item.getString("collection", ""));
                ref.path = item.getString("path", "");
                ref.name = item.getString("name", "");
                ref.size = static_cast<uint64_t>(item.getInt("size", 0));
                ref.mime = item.getString("mime", "application/octet-stream");
                ref.kind = item.getString("kind", "file");
                if (!peeria::catalog::isHex(ref.collection, 64) ||
                    ref.path.empty() || ref.name.empty())
                    return jsonError(400, "invalid catalog media reference");
                media.push_back(std::move(ref));
            }
        }
        if (text.empty() && media.empty() && repost_of.empty())
            return jsonError(400, "text, media or repost_of is required");
        std::string response, err;
        const std::string comment_policy =
            cbody.getString("comment_policy", "");
        if (!node.publishCatalogPost(text, media, repost_of, response, err,
                                     cbody.getBool("discoverable", false),
                                     comment_policy))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/posts/update" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot update catalog posts");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string post_id = cbody.getString("post_id", "");
        std::vector<std::string> hashtags;
        const bool has_hashtags = cbody.get("hashtags") != nullptr;
        if (const Value *hv = cbody.get("hashtags")) {
            if (!hv->isArray())
                return jsonError(400, "hashtags must be an array");
            for (const Value &item : hv->array) {
                if (!item.isString())
                    return jsonError(400, "hashtag entries must be strings");
                hashtags.push_back(item.string);
            }
        }
        const bool has_discoverable = cbody.get("discoverable") != nullptr;
        const bool discoverable = cbody.getBool("discoverable", false);
        const std::string comment_policy =
            cbody.getString("comment_policy", "");
        std::string response, err;
        if (!node.updateCatalogPost(post_id, has_discoverable, discoverable,
                                    has_hashtags, hashtags, comment_policy,
                                    response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/posts/retract" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot retract catalog posts");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string post_id = cbody.getString("post_id", "");
        const std::string reason = cbody.getString("reason", "");
        std::string response, err;
        if (!node.retractCatalogPost(post_id, reason, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/comments/retract" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot retract catalog comments");
        Value rbody;
        std::string rparse_error;
        if (!parseJsonBody(req, rbody, rparse_error))
            return jsonError(400, rparse_error);
        const std::string post_id = rbody.getString("post_id", "");
        const std::string comment_id = rbody.getString(
            "comment_id", rbody.getString("activity_id", ""));
        const std::string reason = rbody.getString("reason", "");
        const bool delete_attachments =
            rbody.getBool("delete_attachments", true);
        std::string response, err;
        if (!node.retractCatalogComment(post_id, comment_id, reason, response,
                                        err, delete_attachments))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/comments" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog comments");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string post_id = cbody.getString("post_id", "");
        const std::string parent_id = cbody.getString("parent_id", "");
        const std::string text = cbody.getString("text", "");
        if (text.size() > peeria::catalog::kMaxCommentTextBytes)
            return jsonError(400, "comment text is too long");
        std::vector<peeria::catalog::FeedMediaRef> media;
        if (const Value *mv = cbody.get("media")) {
            if (!mv->isArray())
                return jsonError(400, "media must be an array");
            for (const Value &item : mv->array) {
                if (!item.isObject())
                    return jsonError(400, "media entries must be objects");
                peeria::catalog::FeedMediaRef ref;
                ref.collection = lower(item.getString("collection", ""));
                ref.path = item.getString("path", "");
                ref.name = item.getString("name", "");
                ref.size = static_cast<uint64_t>(std::max<long long>(
                    0, item.getInt("size", 0)));
                ref.mime = item.getString("mime", "application/octet-stream");
                ref.kind = item.getString("kind", "file");
                if (!peeria::catalog::isHex(ref.collection, 64) ||
                    ref.path.empty() || ref.name.empty())
                    return jsonError(400, "invalid catalog media reference");
                media.push_back(std::move(ref));
            }
        }
        const bool strip_metadata = cbody.getBool("strip_metadata", true);
        if (const Value *pv = cbody.get("media_paths")) {
            if (!pv->isArray())
                return jsonError(400, "media_paths must be an array");
            struct PendingPath {
                std::string path;
                std::string name;
                std::string mime;
                std::string kind;
                uint64_t size = 0;
                bool internal_source = false;
            };
            struct TempSanitized {
                std::vector<std::string> paths;
                bool keep = false;
                ~TempSanitized()
                {
                    if (keep)
                        return;
                    for (const std::string &p : paths)
                        ::unlink(p.c_str());
                }
            } sanitized;
            std::vector<PendingPath> inputs;
            uint64_t total = 0;
            for (const Value &item : pv->array) {
                std::string path, name;
                if (item.isString()) {
                    path = item.string;
                } else if (item.isObject()) {
                    path = item.getString("path", "");
                    name = item.getString("name", "");
                } else {
                    return jsonError(400, "media_paths entries must be file paths or {path,name} objects");
                }
                if (path.empty())
                    return jsonError(400, "media path must not be empty");
                if (name.empty()) {
                    const size_t slash = path.find_last_of('/');
                    name = slash == std::string::npos ? path : path.substr(slash + 1);
                }
                name = sanitizeName(name);
                std::error_code ec;
                if (!std::filesystem::is_regular_file(path, ec))
                    return jsonError(400, "media file not found on server: " + path);
                uint64_t size =
                    static_cast<uint64_t>(std::filesystem::file_size(path, ec));
                if (ec)
                    return jsonError(400, "cannot read media file: " + path);
                if (size > peeria::catalog::kMaxCommentMediaFileBytes ||
                    size > peeria::catalog::kMaxCommentMediaTotalBytes - total)
                    return jsonError(400, "comment attachments are too large");
                const std::string mime = mediaMime(name);
                const std::string kind = mediaKind(name);
                bool internal_source = false;
                if (strip_metadata &&
                    (mime == "image/jpeg" || mime == "image/jpg" ||
                     mime == "image/png" || mime == "image/webp")) {
                    const std::filesystem::path sanitized_dir =
                        std::filesystem::path(cfg.data_dir) / "sanitized_media";
                    std::error_code dec;
                    std::filesystem::create_directories(sanitized_dir, dec);
                    if (dec)
                        return jsonError(400, "cannot create sanitized media directory");
                    std::string tmpl = (sanitized_dir / "comment-XXXXXX").string();
                    std::vector<char> tmpl_buf(tmpl.begin(), tmpl.end());
                    tmpl_buf.push_back('\0');
                    const int fd = mkstemp(tmpl_buf.data());
                    if (fd < 0)
                        return jsonError(500, "cannot allocate sanitized media file");
                    ::close(fd);
                    const std::string temp_path(tmpl_buf.data());
                    sanitized.paths.push_back(temp_path);
                    std::string strip_error;
                    if (!peeria::catalog::stripImageMetadataFile(
                            path, mime, temp_path, strip_error))
                        return jsonError(400, "cannot strip image metadata from " +
                                                 path + ": " + strip_error);
                    std::error_code sec;
                    const uint64_t stripped_size = static_cast<uint64_t>(
                        std::filesystem::file_size(temp_path, sec));
                    if (sec)
                        return jsonError(500, "cannot inspect sanitized image");
                    if (stripped_size == 0 ||
                        stripped_size > peeria::catalog::kMaxCommentMediaFileBytes ||
                        stripped_size > peeria::catalog::kMaxCommentMediaTotalBytes - total)
                        return jsonError(400, "comment attachments are too large");
                    path = temp_path;
                    size = stripped_size;
                    internal_source = true;
                }
                total += size;
                inputs.push_back({path, name, mime, kind, size, internal_source});
            }
            if (media.size() + inputs.size() >
                peeria::catalog::kMaxCommentMediaRefs)
                return jsonError(400, "too many comment attachments (max 4)");
            if (!inputs.empty()) {
                std::vector<peeria::catalog::ContentFileSource> sources;
                std::set<std::string> usedPaths;
                for (const PendingPath &in : inputs) {
                    const std::string safe = sanitizeName(in.name);
                    std::string colPath = "media/" + safe;
                    int suffix = 2;
                    while (!usedPaths.insert(colPath).second)
                        colPath = "media/" + std::to_string(suffix++) + "-" + safe;
                    peeria::catalog::ContentFileSource src;
                    src.path = colPath;
                    src.source_path = in.path;
                    src.mime = in.mime;
                    src.kind = in.kind;
                    src.allow_internal_data_source = in.internal_source;
                    sources.push_back(std::move(src));
                }
                std::string collection_response, collection_error;
                if (!node.publishCatalogCollectionLocal(
                        sources.size() == 1 ? inputs[0].name
                                            : std::string("Comment attachments"),
                        sources, collection_response, collection_error))
                    return jsonError(400, collection_error);
                sanitized.keep = true;
                Value parsed;
                if (!peeria::json::parse(collection_response, parsed) ||
                    !parsed.isObject())
                    return jsonError(500, "invalid catalog collection response");
                const std::string collection_id = parsed.getString("id", "");
                if (!peeria::catalog::isHex(collection_id, 64))
                    return jsonError(500, "invalid catalog collection id");
                for (size_t i = 0; i < inputs.size() && i < sources.size(); ++i) {
                    peeria::catalog::FeedMediaRef ref;
                    ref.collection = collection_id;
                    ref.path = sources[i].path;
                    ref.name = inputs[i].name;
                    ref.size = inputs[i].size;
                    ref.mime = inputs[i].mime;
                    ref.kind = inputs[i].kind;
                    media.push_back(std::move(ref));
                }
            }
        }
        if (media.size() > peeria::catalog::kMaxCommentMediaRefs)
            return jsonError(400, "too many comment attachments (max 4)");
        std::vector<std::string> media_alt;
        if (const Value *av = cbody.get("media_alt")) {
            if (!av->isArray())
                return jsonError(400, "media_alt must be an array");
            for (const Value &item : av->array) {
                if (!item.isString())
                    return jsonError(400, "media_alt entries must be strings");
                if (item.string.size() >
                    peeria::catalog::kMaxCommentMediaAltBytes)
                    return jsonError(400, "comment attachment alt text is too large");
                media_alt.push_back(item.string);
            }
        }
        if (media_alt.size() > media.size())
            return jsonError(400, "media_alt has more entries than attachments");
        if (text.empty() && media.empty())
            return jsonError(400, "comment text or media is required");
        std::string response, err;
        if (!node.publishCatalogComment(post_id, parent_id, text, media,
                                        response, err, media_alt))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/comments/attachment/fetch" && method == "POST") {
        Value abody;
        std::string aparse_error;
        if (!parseJsonBody(req, abody, aparse_error))
            return jsonError(400, aparse_error);
        const std::string post_id = abody.getString("post_id", "");
        const std::string activity_id = abody.getString("activity_id", "");
        const std::string collection = abody.getString("collection", "");
        const std::string path = abody.getString("path", "");
        std::string response, err;
        if (!node.fetchCommentAttachment(post_id, activity_id, collection, path,
                                         response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/reactions" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog reactions");
        Value rbody;
        std::string rparse_error;
        if (!parseJsonBody(req, rbody, rparse_error))
            return jsonError(400, rparse_error);
        const std::string post_id = rbody.getString("post_id", "");
        const std::string reaction = rbody.getString("reaction", "");
        const bool remove = rbody.getBool("remove", false);
        const std::string scope = rbody.getString("scope", "content");
        std::string response, err;
        if (!node.publishCatalogReaction(post_id, reaction, remove, response,
                                         err, scope))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/profile" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog profiles");
        Value pbody;
        std::string pparse_error;
        if (!parseJsonBody(req, pbody, pparse_error))
            return jsonError(400, pparse_error);
        std::string response, err;
        if (!node.publishCatalogProfile(pbody.getString("name", ""),
                                        response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/collections" && method == "POST") {
        std::string response, err;
        if (!node.importCatalogCollectionRaw(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/catalog/collections/", 0) == 0 && method == "POST") {
        const std::string prefix = "/api/catalog/collections/";
        const std::string rest = path.substr(prefix.size());
        const std::string public_export_remove_suffix =
            "/public-export/remove";
        if (rest.size() > public_export_remove_suffix.size() &&
            rest.compare(rest.size() - public_export_remove_suffix.size(),
                         public_export_remove_suffix.size(),
                         public_export_remove_suffix) == 0) {
            const std::string id = lower(rest.substr(
                0, rest.size() - public_export_remove_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            std::string response, err;
            if (!node.removePublicCollectionExport(id, response, err))
                return jsonError(400, err);
            return jsonResponse(200, response);
        }
        const std::string public_fetch_suffix = "/public-fetch";
        if (rest.size() > public_fetch_suffix.size() &&
            rest.compare(rest.size() - public_fetch_suffix.size(),
                         public_fetch_suffix.size(),
                         public_fetch_suffix) == 0) {
            const std::string id = lower(rest.substr(
                0, rest.size() - public_fetch_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            Value fbody;
            std::string fparse_error;
            if (!parseJsonBody(req, fbody, fparse_error))
                return jsonError(400, fparse_error);
            std::vector<std::string> files;
            if (const Value *fv = fbody.get("files")) {
                if (!fv->isArray())
                    return jsonError(400, "files must be an array of collection paths");
                for (const Value &item : fv->array) {
                    if (!item.isString() || item.string.empty() ||
                        item.string.size() > 1024)
                        return jsonError(400, "files entries must be safe collection paths");
                    files.push_back(item.string);
                }
            }
            const std::string webseed = fbody.getString("webseed", "");
            const std::string torrent_url = fbody.getString("torrent_url", "");
            if (webseed.size() > 1024 || torrent_url.size() > 1024)
                return jsonError(400, "WebSeed/torrent URL is too long");
            std::string response, err;
            if (!node.publicFetchCollectionContent(id, files, webseed,
                                                   torrent_url, response,
                                                   err))
                return jsonError(err == "collection not found" ? 404 : 400,
                                 err);
            return jsonResponse(200, response);
        }
        const std::string public_export_magnet_suffix =
            "/public-export/magnet";
        if (rest.size() > public_export_magnet_suffix.size() &&
            rest.compare(rest.size() - public_export_magnet_suffix.size(),
                         public_export_magnet_suffix.size(),
                         public_export_magnet_suffix) == 0) {
            const std::string id = lower(rest.substr(
                0, rest.size() - public_export_magnet_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            Value mbody;
            std::string mparse_error;
            if (!parseJsonBody(req, mbody, mparse_error))
                return jsonError(400, mparse_error);
            std::vector<std::string> files;
            const Value *fv = mbody.get("files");
            if (!fv || !fv->isArray() || fv->array.empty())
                return jsonError(400, "files must be a non-empty array of collection paths");
            for (const Value &item : fv->array) {
                if (!item.isString() || item.string.empty() ||
                    item.string.size() > 1024)
                    return jsonError(400, "files entries must be safe collection paths");
                files.push_back(item.string);
            }
            std::string response, err;
            if (!node.publicCollectionSelectedMagnetJson(id, files,
                                                         response, err))
                return jsonError(err == "not publicly exported" ||
                                         err == "collection not found"
                                     ? 404
                                     : 400,
                                 err);
            return jsonResponse(200, response);
        }
        const std::string public_export_suffix = "/public-export";
        if (rest.size() > public_export_suffix.size() &&
            rest.compare(rest.size() - public_export_suffix.size(),
                         public_export_suffix.size(),
                         public_export_suffix) == 0) {
            const std::string id = lower(rest.substr(
                0, rest.size() - public_export_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            Value ebody;
            std::string eparse_error;
            if (!parseJsonBody(req, ebody, eparse_error))
                return jsonError(400, eparse_error);
            if (!ebody.getBool("confirm_public", false))
                return jsonError(400,
                    "explicit confirm_public=true is required: public export "
                    "makes the collection available to standard BitTorrent "
                    "clients and WebSeed mirrors");
            const std::string format = lower(ebody.getString("format", "v1"));
            std::string response, err;
            if (!node.createPublicCollectionExportWithFormat(id, format,
                                                             response, err))
                return jsonError(err == "collection not found" ? 404 : 400,
                                 err);
            return jsonResponse(200, response);
        }
        const std::string pin_suffix = "/pin";
        if (rest.size() > pin_suffix.size() &&
            rest.compare(rest.size() - pin_suffix.size(), pin_suffix.size(),
                         pin_suffix) == 0) {
            const std::string id = lower(rest.substr(0, rest.size() - pin_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            bool pinned = true;
            if (!req.body.empty()) {
                Value pbody;
                std::string pparse_error;
                if (!parseJsonBody(req, pbody, pparse_error))
                    return jsonError(400, pparse_error);
                if (pbody.has("pinned"))
                    pinned = pbody.getBool("pinned", true);
                else
                    pinned = !pbody.getBool("remove", false);
            }
            std::string response, err;
            if (!node.setCatalogCollectionPinned(id, pinned, response, err))
                return jsonError(err == "collection not found" ? 404 : 400, err);
            return jsonResponse(200, response);
        }
        const std::string suffix = "/fetch";
        if (rest.size() > suffix.size() &&
            rest.compare(rest.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const std::string id = lower(rest.substr(0, rest.size() - suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            std::vector<std::string> files;
            if (!req.body.empty()) {
                Value fbody;
                std::string fparse_error;
                if (!parseJsonBody(req, fbody, fparse_error))
                    return jsonError(400, fparse_error);
                if (const Value *fv = fbody.get("files")) {
                    if (!fv->isArray())
                        return jsonError(400, "files must be an array");
                    for (const Value &item : fv->array) {
                        if (!item.isString())
                            return jsonError(400, "files entries must be strings");
                        files.push_back(item.string);
                    }
                }
            }
            std::string response, err;
            if (!node.fetchCatalogCollectionContent(id, files, response, err))
                return jsonError(400, err);
            return jsonResponse(200, response);
        }
    }

    if (path == "/api/catalog/collections/folder" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot share collections");
        Value fbody;
        std::string fparse_error;
        if (!parseJsonBody(req, fbody, fparse_error))
            return jsonError(400, fparse_error);
        const std::string folder = fbody.getString("folder", "");
        if (folder.empty())
            return jsonError(400, "folder is required");
        const bool recursive = fbody.getBool("recursive", false);
        const std::string title = fbody.getString("title", "");
        const size_t max_files = static_cast<size_t>(
            std::max<long long>(0, fbody.getInt("max_files", 64)));
        const uint64_t max_bytes = static_cast<uint64_t>(
            std::max<long long>(0, fbody.getInt("max_bytes",
                                                 1024LL * 1024 * 1024)));
        std::string response, err;
        if (!node.publishCatalogCollectionsFromFolder(
                folder, recursive, title, max_files, max_bytes, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/collections/local" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot create collections");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string title = cbody.getString("title", "");
        const Value *files = cbody.get("files");
        if (!files || !files->isArray() || files->array.empty())
            return jsonError(400, "files array is required");
        std::vector<peeria::catalog::ContentFileSource> sources;
        for (const Value &fv : files->array) {
            if (!fv.isObject())
                return jsonError(400, "file entries must be objects");
            const std::string source_path = fv.getString("path", "");
            if (source_path.empty())
                return jsonError(400, "file path is required");
            std::string collection_path = fv.getString("collection_path", "");
            std::string name = fv.getString("name", "");
            if (collection_path.empty()) {
                if (name.empty()) {
                    const size_t slash = source_path.rfind('/');
                    name = slash == std::string::npos
                               ? source_path
                               : source_path.substr(slash + 1);
                }
                collection_path = name;
            }
            if (name.empty()) {
                const size_t slash = collection_path.rfind('/');
                name = slash == std::string::npos
                           ? collection_path
                           : collection_path.substr(slash + 1);
            }
            std::string mime = fv.getString("mime", "");
            std::string kind = fv.getString("kind", "");
            if (mime.empty())
                mime = mediaMime(name);
            if (kind.empty())
                kind = mediaKind(name);
            sources.push_back({collection_path, source_path, mime, kind});
        }
        std::string response, err;
        if (!node.publishCatalogCollectionLocal(title, sources, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/cache/prune") {
        std::string response, err;
        if (!node.pruneCache(response, err))
            return jsonError(503, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/profile") {
        bool ok = true;
        if (body.has("name")) {
            const std::string name = body.getString("name", "");
            ok = node.callSync([&](p2pp_daemon_t *d) {
                p2pp_daemon_set_profile_name(d, name.c_str());
            });
            if (!ok)
                return jsonError(503, "daemon unavailable");
        }
        std::string entry_id;
        if (body.getBool("publish", false)) {
            std::string err;
            if (!node.publishProfile(entry_id, err))
                return jsonError(500, err);
        }
        NodeSnapshot snap = node.snapshot();
        return jsonOk("\"profile_name\":" + quote(snap.profile_name) +
                      ",\"profile_entry_id\":" + quote(snap.profile_entry_id) +
                      ",\"profile_published\":" + (snap.profile_published ? "true" : "false"));
    }

    if (path == "/api/retention/policy" && method == "POST") {
        std::string response, err;
        if (!node.applyRetentionPolicyRequest(req.body, response, err))
            return jsonError(400, err);
        node.addActivity("settings", "Retention policy updated");
        return jsonResponse(200, response);
    }
    if (path == "/api/retention/override" && method == "POST") {
        std::string response, err;
        if (!node.applyRetentionOverrideRequest(req.body, response, err))
            return jsonError(400, err);
        node.addActivity("settings", "Retention override updated");
        return jsonResponse(200, response);
    }
    if (path == "/api/retention/conflicts/clear" && method == "POST") {
        std::string response, err;
        if (!node.clearRetentionConflictsRequest(response, err))
            return jsonError(500, err);
        node.addActivity("settings", "Retention override conflicts dismissed");
        return jsonResponse(200, response);
    }
    if (path == "/api/retention/run" && method == "POST") {
        node.runRetentionMaintenance();
        return jsonResponse(200, node.retentionPlanJson(""));
    }
    if (path == "/api/retention/node" && method == "POST") {
        std::string response, err;
        if (!node.applyRetentionNodeRequest(req.body, response, err))
            return jsonError(400, err);
        node.addActivity("settings", "Retention node role updated");
        return jsonResponse(200, response);
    }
    if (path == "/api/settings") {
        if (cfg.companion_enabled)
            return jsonError(400, "auto-share and backup-all settings are disabled in companion mode");
        bool changed = false;
        if (body.has("link_previews")) {
            std::string lp_err;
            if (!node.setLinkPreviews(body.getBool("link_previews", true), lp_err))
                return jsonError(503, lp_err);
            node.addActivity("settings", std::string("Link previews ") +
                                           (body.getBool("link_previews", true)
                                                ? "enabled" : "disabled"));
            changed = true;
        }
        if (body.has("auto_share_enabled") || body.has("auto_share_folder") ||
            body.has("auto_share_recursive")) {
            const bool has_enabled = body.has("auto_share_enabled");
            const bool has_folder = body.has("auto_share_folder");
            const bool has_recursive = body.has("auto_share_recursive");
            const bool enabled = body.getBool("auto_share_enabled", false);
            const std::string folder = body.getString("auto_share_folder", "");
            const bool recursive = body.getBool("auto_share_recursive", false);
            NodeSnapshot snap = node.snapshot();
            const bool en = has_enabled ? enabled : snap.auto_share_enabled;
            const bool rec = has_recursive ? recursive : snap.auto_share_recursive;
            const std::string f = has_folder ? folder : snap.auto_share_folder;
            std::string auto_err;
            if (!node.setAutoShare(en, f, rec, auto_err))
                return jsonError(400, auto_err);
            node.addActivity("settings", "Auto-share settings updated");
            changed = true;
        }
        if (body.has("backup_all")) {
            if (!node.setBackupAll(body.getBool("backup_all", false)))
                return jsonError(503, "daemon unavailable");
            changed = true;
        }
        if (body.has("auto_rotate_on_compromise")) {
            node.setAutoRotateOnCompromise(
                body.getBool("auto_rotate_on_compromise", false));
            changed = true;
        }
        int pruned = 0;
        if (body.has("cache_quota_mb")) {
            const int quota = static_cast<int>(body.getInt("cache_quota_mb", 0));
            std::string err;
            if (!node.setCacheQuotaMb(quota, err))
                return jsonError(400, err);
            node.addActivity("settings", "Cache quota set to " +
                                             std::to_string(quota) + " MiB");
            if (quota > 0) {
                std::string response, perr;
                if (node.pruneCache(response, perr)) {
                    const size_t pos = response.find("\"removed\":");
                    if (pos != std::string::npos)
                        pruned = std::atoi(response.c_str() + pos + 10);
                }
            }
            changed = true;
        }
        if (!changed)
            return jsonError(400, "no recognised settings fields");
        return jsonOk(std::string("\"cache_pruned\":") + std::to_string(pruned));
    }

    return jsonError(404, "not found");
}
