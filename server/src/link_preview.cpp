#include "server_link_preview.h"
#include "link_preview.h"

#include "json.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <netdb.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <curl/curl.h>

namespace links = peeria::links;

namespace {

constexpr size_t kMetadataMaxBytes = 512 * 1024;
constexpr size_t kImageMaxBytes = 4 * 1024 * 1024;
constexpr long long kCacheTtlSeconds = 24 * 3600;
constexpr int kMaxRedirects = 4;

long long nowUnix()
{
    return static_cast<long long>(std::time(nullptr));
}

bool resolveHostSafe(const std::string &host, std::string &error,
                     bool allowPrivate,
                     std::vector<std::string> *resolved = nullptr)
{
    if (resolved) resolved->clear();
    if (!allowPrivate && links::isBlockedHostname(host, &error))
        return false;
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0 || !res) {
        error = "DNS lookup failed for " + host;
        return false;
    }
    bool ok = true;
    std::vector<std::string> v4;
    std::vector<std::string> v6;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        char buf[INET6_ADDRSTRLEN] = {0};
        const void *addr = nullptr;
        if (ai->ai_family == AF_INET)
            addr = &reinterpret_cast<struct sockaddr_in *>(ai->ai_addr)->sin_addr;
        else if (ai->ai_family == AF_INET6)
            addr = &reinterpret_cast<struct sockaddr_in6 *>(ai->ai_addr)->sin6_addr;
        if (!addr) continue;
        if (!inet_ntop(ai->ai_family, addr, buf, sizeof(buf)))
            continue;
        std::string reason;
        if (!allowPrivate && links::isBlockedAddress(buf, &reason)) {
            error = reason.empty() ? "private/local address is not fetched" : reason;
            ok = false;
            break;
        }
        if (ai->ai_family == AF_INET)
            v4.push_back(buf);
        else
            v6.push_back(buf);
    }
    freeaddrinfo(res);
    if (ok && resolved) {
        resolved->insert(resolved->end(), v4.begin(), v4.end());
        resolved->insert(resolved->end(), v6.begin(), v6.end());
    }
    return ok;
}

std::string makeResolvePin(const std::string &host, int port,
                           const std::string &address)
{
    struct in_addr v4;
    struct in6_addr v6;
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1 ||
        inet_pton(AF_INET6, host.c_str(), &v6) == 1)
        return std::string();
    std::string addr = address;
    if (addr.find(':') != std::string::npos)
        addr = "[" + addr + "]";
    return host + ":" + std::to_string(port) + ":" + addr;
}

struct CurlResponse {
    long status = 0;
    std::string contentType;
    std::string finalUrl;
    std::string location;
    std::string body;
    std::string error;
    bool tooLarge = false;
};

struct WriteCtx {
    CurlResponse *resp = nullptr;
    size_t maxBytes = 0;
};

size_t bodyWriteCb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *ctx = static_cast<WriteCtx *>(userdata);
    const size_t total = size * nmemb;
    if (ctx->resp->body.size() + total > ctx->maxBytes) {
        ctx->resp->tooLarge = true;
        return 0; /* abort transfer */
    }
    ctx->resp->body.append(ptr, total);
    return total;
}

size_t headerCb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *resp = static_cast<CurlResponse *>(userdata);
    const size_t total = size * nmemb;
    std::string line(ptr, total);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = line.substr(0, colon);
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (key == "location") {
            std::string val = line.substr(colon + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
            while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) val.pop_back();
            resp->location = val;
        }
    }
    return total;
}

bool curlFetchOnce(const std::string &url, size_t maxBytes, bool wantJson,
                   CurlResponse &resp, const std::string &resolve_pin)
{
    resp = CurlResponse();
    CURL *curl = curl_easy_init();
    if (!curl) {
        resp.error = "curl initialization failed";
        return false;
    }
    WriteCtx ctx;
    ctx.resp = &resp;
    ctx.maxBytes = maxBytes;
    char errbuf[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    struct curl_slist *resolve = nullptr;
    if (!resolve_pin.empty()) {
        resolve = curl_slist_append(resolve, resolve_pin.c_str());
        curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve);
    }
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Peeria/0.1 link-preview");
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, bodyWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headerCb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
    struct curl_slist *hdrs = nullptr;
    hdrs = curl_slist_append(hdrs, wantJson ? "Accept: application/json,text/json,*/*;q=0.5"
                                             : "Accept: text/html,application/xhtml+xml,*/*;q=0.5");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        if (resp.tooLarge)
            resp.error = "response too large";
        else
            resp.error = errbuf[0] ? errbuf : curl_easy_strerror(rc);
        curl_slist_free_all(hdrs);
        if (resolve)
            curl_slist_free_all(resolve);
        curl_easy_cleanup(curl);
        return false;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
    char *ct = nullptr;
    if (curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &ct) == CURLE_OK && ct)
        resp.contentType = ct;
    curl_slist_free_all(hdrs);
    if (resolve)
        curl_slist_free_all(resolve);
    curl_easy_cleanup(curl);
    return true;
}

bool urlAllowed(const std::string &url, bool allowPrivate, std::string &reason)
{
    if (allowPrivate) {
        links::UrlParts parts;
        return links::parseUrl(url, parts, &reason);
    }
    return links::isSafeHttpUrl(url, &reason);
}

bool fetchUrlSafe(const std::string &url, size_t maxBytes, bool wantJson,
                  bool allowPrivate,
                  std::string &body, std::string &contentType,
                  std::string &finalUrl, std::string &error)
{
    std::string current = url;
    for (int redirects = 0; redirects <= kMaxRedirects; ++redirects) {
        std::string reason;
        if (!urlAllowed(current, allowPrivate, reason)) {
            error = reason;
            return false;
        }
        links::UrlParts parts;
        if (!links::parseUrl(current, parts, &reason)) {
            error = reason;
            return false;
        }
        std::vector<std::string> resolved;
        if (!resolveHostSafe(parts.host, error, allowPrivate, &resolved))
            return false;
        std::string resolve_pin;
        if (!resolved.empty()) {
            const int port = parts.port > 0
                                 ? parts.port
                                 : (parts.scheme == "https" ? 443 : 80);
            resolve_pin = makeResolvePin(parts.host, port, resolved.front());
        }
        CurlResponse resp;
        if (!curlFetchOnce(current, maxBytes, wantJson, resp, resolve_pin)) {
            error = resp.error;
            return false;
        }
        if (resp.status >= 300 && resp.status < 400 && !resp.location.empty()) {
            if (redirects == kMaxRedirects) {
                error = "too many redirects";
                return false;
            }
            current = links::resolveUrl(current, resp.location);
            continue;
        }
        if (resp.status < 200 || resp.status >= 300) {
            error = "HTTP " + std::to_string(resp.status);
            return false;
        }
        body = std::move(resp.body);
        contentType = resp.contentType;
        finalUrl = current;
        return true;
    }
    error = "too many redirects";
    return false;
}

bool looksLikeImage(const std::string &data)
{
    const unsigned char *d = reinterpret_cast<const unsigned char *>(data.data());
    if (data.size() < 12) return false;
    if (d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return true;
    if (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return true;
    if (std::memcmp(d, "GIF8", 4) == 0) return true;
    if (std::memcmp(d, "RIFF", 4) == 0 && std::memcmp(d + 8, "WEBP", 4) == 0) return true;
    if (d[0] == 'B' && d[1] == 'M') return true;
    return false;
}

std::string jsonPreview(const links::LinkPreviewData &d, const std::string &state,
                        const std::string &error, const std::string &imageEndpoint,
                        const std::string &imageMime, long long fetchedAt)
{
    std::ostringstream out;
    out << "{\"url\":" << peeria::json::quote(d.url)
        << ",\"resolved_url\":" << peeria::json::quote(d.resolved_url)
        << ",\"host\":" << peeria::json::quote(d.host)
        << ",\"site_name\":" << peeria::json::quote(d.site_name)
        << ",\"title\":" << peeria::json::quote(d.title)
        << ",\"description\":" << peeria::json::quote(d.description)
        << ",\"image_url\":" << peeria::json::quote(imageEndpoint)
        << ",\"image_mime\":" << peeria::json::quote(imageMime)
        << ",\"platform\":" << peeria::json::quote(d.platform)
        << ",\"platform_label\":" << peeria::json::quote(d.platform_label)
        << ",\"video_id\":" << peeria::json::quote(d.video_id)
        << ",\"embed_url\":" << peeria::json::quote(d.embed_url)
        << ",\"author_name\":" << peeria::json::quote(d.author_name)
        << ",\"author_url\":" << peeria::json::quote(d.author_url)
        << ",\"provider_url\":" << peeria::json::quote(d.provider_url)
        << ",\"oembed_type\":" << peeria::json::quote(d.oembed_type)
        << ",\"cache_age\":" << d.cache_age
        << ",\"media_kind\":" << peeria::json::quote(d.media_kind)
        << ",\"direct_media\":" << (d.direct_media ? "true" : "false")
        << ",\"social\":" << (d.social ? "true" : "false")
        << ",\"state\":" << peeria::json::quote(state)
        << ",\"error\":" << peeria::json::quote(error)
        << ",\"fetched_at\":" << fetchedAt << "}";
    return out.str();
}

std::string findExecutableInPath(const std::string &name)
{
    const char *path_env = std::getenv("PATH");
    std::string path = path_env ? path_env : "/usr/local/bin:/usr/bin:/bin";
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) continue;
        const std::string candidate = dir + "/" + name;
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate;
    }
    return std::string();
}

} // namespace

LinkPreviewService::LinkPreviewService(const std::string &dataDir, bool enabled)
    : m_dataDir(dataDir), m_enabled(enabled)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
    const char *allow = std::getenv("PEERIA_ALLOW_PRIVATE_PREVIEWS");
    m_allowPrivate = allow && std::string(allow) == "1";
    std::error_code ec;
    std::filesystem::create_directories(cacheDir(), ec);
}

bool LinkPreviewService::enabled() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_enabled;
}

void LinkPreviewService::setEnabled(bool enabled)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_enabled = enabled;
}

std::string LinkPreviewService::cacheDir() const
{
    return m_dataDir + "/link_previews";
}

std::string LinkPreviewService::jsonPath(const std::string &key) const
{
    return cacheDir() + "/" + key + ".json";
}

std::string LinkPreviewService::imagePath(const std::string &key) const
{
    return cacheDir() + "/" + key + ".img";
}

bool LinkPreviewService::loadCached(const std::string &key, std::string &json) const
{
    std::ifstream f(jsonPath(key), std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    const std::string raw = ss.str();
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) return false;
    const long long fetched = root.getInt("fetched_at", 0);
    const long long now = nowUnix();
    if (fetched <= 0 || now - fetched > kCacheTtlSeconds || fetched > now + 300)
        return false;
    json = raw;
    return true;
}

void LinkPreviewService::saveCached(const std::string &key, const std::string &json) const
{
    std::error_code ec;
    std::filesystem::create_directories(cacheDir(), ec);
    const std::string tmp = jsonPath(key) + ".tmp." + std::to_string(getpid());
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f << json;
    f.close();
    rename(tmp.c_str(), jsonPath(key).c_str());
}

std::string LinkPreviewService::fetchAndBuildJson(const std::string &url,
                                                  std::string &error)
{
    links::LinkPreviewData data;
    links::LinkPlatform platform;
    bool platformKnown = links::detectVideoPlatform(url, platform);
    const std::string key = links::urlCacheKey(url);
    if (key.empty()) {
        error = "invalid URL";
        return std::string();
    }
    if (platformKnown && platform.direct_media) {
        data.url = url;
        data.resolved_url = url;
        links::UrlParts parts;
        if (links::parseUrl(url, parts, nullptr)) data.host = parts.host;
        data.site_name = data.host;
        data.platform = platform.id;
        data.platform_label = platform.label;
        data.video_id = platform.video_id;
        data.media_kind = platform.media_kind;
        data.direct_media = true;
        return jsonPreview(data, "ready", "", "", "", nowUnix());
    }

    if (platformKnown && platform.resolve_redirect) {
        std::string probeBody, probeCt, probeFinal, probeErr;
        if (fetchUrlSafe(url, kMetadataMaxBytes, false, m_allowPrivate,
                         probeBody, probeCt, probeFinal, probeErr)) {
            links::LinkPlatform resolved;
            if (links::detectVideoPlatform(probeFinal, resolved) &&
                !resolved.resolve_redirect) {
                platform = resolved;
                platformKnown = true;
            }
        }
    }

    auto parseAndGetImage = [&](links::LinkPreviewData &meta) -> bool {
        std::string imageBytes;
        std::string imageMime;
        std::string imageReason;
        if (!meta.image_url.empty() &&
            urlAllowed(meta.image_url, m_allowPrivate, imageReason)) {
            std::string imgBody, imgCt, imgFinal, imgErr;
            if (fetchUrlSafe(meta.image_url, kImageMaxBytes, false, m_allowPrivate,
                             imgBody, imgCt, imgFinal, imgErr) &&
                !imgBody.empty() &&
                (imgCt.rfind("image/", 0) == 0 || looksLikeImage(imgBody))) {
                if (imgCt.rfind("image/", 0) != 0)
                    imgCt = "image/jpeg";
                else {
                    size_t semi = imgCt.find(';');
                    if (semi != std::string::npos) imgCt = imgCt.substr(0, semi);
                }
                imageBytes = std::move(imgBody);
                imageMime = imgCt;
            }
        }
        std::string endpoint;
        if (!imageBytes.empty()) {
            std::ofstream img(imagePath(key), std::ios::binary | std::ios::trunc);
            if (img) {
                img.write(imageBytes.data(), static_cast<std::streamsize>(imageBytes.size()));
                img.close();
                endpoint = "/api/link-preview/image/" + key;
            }
        }
        return !endpoint.empty();
    };

    bool got = false;
    if (platformKnown && !platform.api_url.empty()) {
        std::string body, ct, finalUrl, err;
        if (fetchUrlSafe(platform.api_url, kMetadataMaxBytes, true, m_allowPrivate,
                         body, ct, finalUrl, err) &&
            links::parsePeerTubeJson(url, body, data)) {
            got = true;
        }
    } else if (platformKnown && !platform.oembed_url.empty()) {
        std::string body, ct, finalUrl, err;
        const std::string parseBase = platform.canonical_url.empty()
            ? url : platform.canonical_url;
        links::LinkPreviewData parsed;
        if (fetchUrlSafe(platform.oembed_url, kMetadataMaxBytes, true, m_allowPrivate,
                         body, ct, finalUrl, err) &&
            links::parseOEmbedJson(parseBase, body, parsed)) {
            parsed.url = url;
            parsed.resolved_url = parseBase;
            links::applyPlatform(parsed, platform);
            if (parsed.image_url.empty() && !platform.thumbnail_url.empty())
                parsed.image_url = platform.thumbnail_url;
            data = parsed;
            got = true;
        }
    }
    if (!got) {
        std::string body, ct, finalUrl, err;
        if (!fetchUrlSafe(url, kMetadataMaxBytes, false, m_allowPrivate,
                          body, ct, finalUrl, err)) {
            error = err.empty() ? "failed to fetch page" : err;
            return std::string();
        }
        links::parseHtmlPreview(finalUrl, body, data);
        if (data.host.empty()) {
            links::UrlParts parts;
            if (links::parseUrl(finalUrl, parts, nullptr)) data.host = parts.host;
        }
        if (platformKnown)
            links::applyPlatform(data, platform);
        if (platformKnown) {
            if (data.image_url.empty() && !platform.thumbnail_url.empty())
                data.image_url = platform.thumbnail_url;
            if (data.title.empty() && data.description.empty() &&
                data.image_url.empty()) {
                data.title = !platform.label.empty() ? platform.label : data.host;
            }
            if (data.social && data.title.empty())
                data.title = platform.label;
        } else if (data.title.empty() && data.description.empty() &&
                   data.image_url.empty()) {
            data.title = data.host;
        }
    }
    const bool hasImage = parseAndGetImage(data);
    std::string endpoint = hasImage ? ("/api/link-preview/image/" + key) : "";
    std::string mime = "image/jpeg";
    if (hasImage) {
        std::ifstream img(imagePath(key), std::ios::binary);
        if (img) {
            std::string head(12, '\0');
            img.read(&head[0], 12);
            head.resize(static_cast<size_t>(img.gcount()));
            if (looksLikeImage(head)) {
                if (head.size() >= 4 && static_cast<unsigned char>(head[0]) == 0x89)
                    mime = "image/png";
                else if (head.size() >= 4 && head.compare(0, 4, "GIF8") == 0)
                    mime = "image/gif";
                else if (head.size() >= 12 && head.compare(8, 4, "WEBP") == 0)
                    mime = "image/webp";
            }
        }
    }
    std::string imageMime = hasImage ? mime : "";
    const std::string result = jsonPreview(data, "ready", "", endpoint, imageMime, nowUnix());
    saveCached(key, result);
    return result;
}

std::string LinkPreviewService::previewJson(const std::string &url, bool fetch,
                                            std::string &error, bool force)
{
    error.clear();
    const std::string clean = url;
    std::string reason;
    if (!urlAllowed(clean, m_allowPrivate, reason)) {
        error = reason.empty() ? "invalid URL" : reason;
        return std::string();
    }
    const std::string key = links::urlCacheKey(clean);
    if (key.empty()) {
        error = "invalid URL";
        return std::string();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::string cached;
        if (loadCached(key, cached))
            return cached;
        if (!m_enabled && !force) {
            links::LinkPreviewData tmp;
            tmp.url = clean;
            links::UrlParts parts;
            if (links::parseUrl(clean, parts, nullptr)) tmp.host = parts.host;
            return jsonPreview(tmp, "disabled", "", "", "", nowUnix());
        }
    }
    if (!fetch) {
        links::LinkPreviewData tmp;
        tmp.url = clean;
        links::UrlParts parts;
        if (links::parseUrl(clean, parts, nullptr)) tmp.host = parts.host;
        return jsonPreview(tmp, "idle", "", "", "", 0);
    }
    std::string fetched = fetchAndBuildJson(clean, error);
    return fetched;
}

bool LinkPreviewService::imageFile(const std::string &key, std::string &path,
                                   std::string &mime,
                                   std::string &error) const
{
    error.clear();
    if (key.size() != 64 ||
        !std::all_of(key.begin(), key.end(), [](unsigned char c) {
            return std::isxdigit(c) != 0;
        })) {
        error = "invalid preview key";
        return false;
    }
    const std::string p = imagePath(key);
    if (!std::filesystem::is_regular_file(p)) {
        error = "preview image not found";
        return false;
    }
    std::string json;
    if (loadCached(key, json)) {
        peeria::json::Value root;
        if (peeria::json::parse(json, root) && root.isObject())
            mime = root.getString("image_mime", "image/jpeg");
    }
    if (mime.empty()) mime = "image/jpeg";
    path = p;
    return true;
}

bool LinkPreviewService::resolveVideoStream(const std::string &url,
                                            std::string &streamUrl,
                                            std::string &mediaKind,
                                            std::string &title,
                                            std::string &error)
{
    error.clear();
    std::string reason;
    if (!links::isSafeHttpUrl(url, &reason)) {
        error = reason.empty() ? "invalid URL" : reason;
        return false;
    }
    links::LinkPlatform platform;
    if (links::detectVideoPlatform(url, platform) && platform.direct_media) {
        streamUrl = url;
        mediaKind = platform.media_kind.empty() ? "video" : platform.media_kind;
        title = platform.label;
        return true;
    }
    std::string ytdlp = std::getenv("PEERIA_YTDLP_BIN")
        ? std::getenv("PEERIA_YTDLP_BIN") : "";
    if (ytdlp.empty()) ytdlp = findExecutableInPath("yt-dlp");
    if (ytdlp.empty() || access(ytdlp.c_str(), X_OK) != 0) {
        error = "yt-dlp is not installed";
        return false;
    }
    int outPipe[2];
    if (pipe(outPipe) != 0) {
        error = "cannot create pipe";
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(outPipe[0]); close(outPipe[1]);
        error = "cannot fork yt-dlp";
        return false;
    }
    if (pid == 0) {
        close(outPipe[0]);
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(outPipe[1], STDERR_FILENO);
        close(outPipe[1]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); close(devnull); }
        std::vector<char *> args;
        args.push_back(const_cast<char *>(ytdlp.c_str()));
        static const char *fixed[] = {
            "--no-playlist", "--no-warnings", "--no-progress", "-g", "-f",
            "best[ext=mp4][vcodec!=none][acodec!=none]/best[acodec!=none][vcodec!=none]/best"
        };
        for (const char *a : fixed) args.push_back(const_cast<char *>(a));
        args.push_back(const_cast<char *>(url.c_str()));
        args.push_back(nullptr);
        execv(ytdlp.c_str(), args.data());
        _exit(127);
    }
    close(outPipe[1]);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    std::string output;
    int status = 0;
    bool exited = false;
    while (!exited) {
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            status = st;
            exited = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            close(outPipe[0]);
            error = "yt-dlp timed out";
            return false;
        }
        struct pollfd pfd;
        pfd.fd = outPipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 50);
        if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
            char buf[4096];
            ssize_t n = read(outPipe[0], buf, sizeof(buf));
            if (n > 0 && output.size() < 64 * 1024)
                output.append(buf, static_cast<size_t>(n));
            else if (n == 0) {
                /* EOF; wait for child in next loop iteration */
                while (!exited) {
                    pid_t r2 = waitpid(pid, &status, WNOHANG);
                    if (r2 == pid) { exited = true; break; }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        kill(pid, SIGKILL);
                        waitpid(pid, &status, 0);
                        exited = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                break;
            }
        }
    }
    close(outPipe[0]);
    if (!exited || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = output.empty() ? "yt-dlp failed" : output.substr(0, 200);
        return false;
    }
    std::istringstream ls(output);
    std::string line;
    while (std::getline(ls, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' ||
                                 line.back() == '\t')) line.pop_back();
        if (line.rfind("http://", 0) == 0 || line.rfind("https://", 0) == 0) {
            streamUrl = line;
            mediaKind = "video";
            title = platform.label;
            return true;
        }
    }
    error = "yt-dlp returned no playable stream URL";
    return false;
}
