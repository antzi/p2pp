#include "node.h"

#include "collection_torrent.h"
#include "json.h"
#include "link_preview.h"
#include "content_sync.h"

#include <arpa/inet.h>
#include <netdb.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include <curl/curl.h>

extern "C" {
#include "p2pp/bencode.h"
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
namespace links = peeria::links;
using peeria::json::quote;

namespace {

std::string lowerCopy(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return value;
}

bool loadVerifiedCollection(cat::CatalogStore &store, const std::string &id,
                            cat::CollectionManifest &manifest,
                            cat::CollectionContent &content,
                            std::string &error)
{
    error.clear();
    if (!store.getCollection(id, manifest, error))
        return false;
    std::vector<std::string> hashes;
    if (!store.getCollectionBlockHashes(id, hashes, error))
        return false;
    content.manifest = manifest;
    content.block_hashes = std::move(hashes);
    if (!cat::verifyCollectionContent(content, error))
        return false;
    return true;
}

bool collectionActualPaths(cat::CatalogStore &store, const std::string &id,
                           const cat::CollectionManifest &manifest,
                           const std::string &data_dir,
                           std::map<std::string, std::string> &paths,
                           bool &using_local_sources, std::string &error)
{
    paths.clear();
    using_local_sources = false;
    std::map<std::string, std::string> sources;
    if (!store.getCollectionSources(id, sources, error))
        return false;
    if (!sources.empty()) {
        if (sources.size() != manifest.files.size()) {
            error = "collection source map is incomplete";
            return false;
        }
        for (const cat::CollectionFile &f : manifest.files) {
            auto it = sources.find(f.path);
            if (it == sources.end()) {
                error = "collection source map missing " + f.path;
                return false;
            }
            paths[f.path] = it->second;
        }
        using_local_sources = true;
        return true;
    }
    const std::string root =
        (std::filesystem::path(data_dir) / "collections" / id).string();
    for (const cat::CollectionFile &f : manifest.files)
        paths[f.path] = (std::filesystem::path(root) / f.path).string();
    return true;
}

bool allBlocksPresent(cat::CatalogStore &store, const std::string &id,
                      uint64_t block_count, std::string &error)
{
    std::vector<uint64_t> blocks;
    if (!store.listPresentBlocks(id, blocks, error))
        return false;
    if (blocks.size() != block_count)
        return false;
    for (uint64_t b = 0; b < block_count; ++b) {
        if (blocks[static_cast<size_t>(b)] != b)
            return false;
    }
    return true;
}

bool writePrivateFileAtomic(const std::string &path, const std::string &data,
                            std::string &error)
{
    error.clear();
    std::error_code ec;
    const std::filesystem::path target(path);
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            error = "cannot create public export directory: " + ec.message();
            return false;
        }
    }
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        error = "cannot create public torrent file";
        return false;
    }
    size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::write(fd, data.data() + offset,
                                  data.size() - offset);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            ::unlink(tmp.c_str());
            error = "cannot write public torrent file";
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    if (::close(fd) != 0) {
        ::unlink(tmp.c_str());
        error = "cannot close public torrent file";
        return false;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        error = "cannot install public torrent file";
        return false;
    }
    return true;
}

bool readSmallFile(const std::string &path, std::string &out)
{
    out.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    if (!in.good() && !in.eof())
        return false;
    out = ss.str();
    return !out.empty();
}

std::string publicExportTorrentPath(const ServerConfig &cfg,
                                    const std::string &id)
{
    return (std::filesystem::path(cfg.data_dir) / "public_exports" /
            (id + ".torrent"))
        .string();
}

std::string percentEncode(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string publicExportTorrentUrl(const std::string &id,
                                   const std::string &webseed_url,
                                   const std::string &public_url)
{
    const std::string suffix = "/webseed/" + id + "/";
    if (webseed_url.size() > suffix.size() &&
        webseed_url.compare(webseed_url.size() - suffix.size(), suffix.size(),
                            suffix) == 0) {
        return webseed_url.substr(0, webseed_url.size() - suffix.size()) +
               "/public/collections/" + id + ".torrent";
    }
    if (!public_url.empty())
        return public_url + "/public/collections/" + id + ".torrent";
    return "/public/collections/" + id + ".torrent";
}

bool buildTorrentFromStore(cat::CatalogStore &store, const ServerConfig &cfg,
                           const std::string &id,
                           const cat::CollectionManifest &manifest,
                           const cat::CollectionContent &content,
                           const std::string &webseed_url,
                           const std::string &format,
                           cat::PublicCollectionTorrent &torrent,
                           std::string &error)
{
    std::map<std::string, std::string> paths;
    bool local_sources = false;
    if (!collectionActualPaths(store, id, manifest, cfg.data_dir, paths,
                               local_sources, error))
        return false;
    const auto reader = [&](uint64_t block, std::vector<uint8_t> &out,
                            std::string &read_error) {
        return cat::readCollectionBlock(manifest, paths, block, out,
                                        read_error);
    };
    return cat::buildPublicCollectionTorrentWithFormat(
        manifest, content, webseed_url, reader, format, torrent, error);
}

bool collectionHasPublicDiscoverablePost(cat::CatalogStore &store,
                                         const cat::CollectionManifest &manifest,
                                         const std::string &id,
                                         std::string &error)
{
    cat::FeedHead head;
    std::string head_error;
    if (!store.head(manifest.author, head, head_error) ||
        head.head_seq == 0) {
        error = "public content requires a discoverable signed post by the "
                "collection author referencing this collection";
        return false;
    }
    const std::string author = lowerCopy(manifest.author);
    uint64_t after = 0;
    size_t scanned = 0;
    bool eligible = false;
    while (!eligible && scanned < 20000) {
        std::vector<cat::FeedEntry> entries;
        std::string read_error;
        if (!store.entriesAfter(author, after, 200, entries, read_error))
            break;
        if (entries.empty())
            break;
        for (const cat::FeedEntry &entry : entries) {
            after = entry.seq;
            ++scanned;
            if (entry.kind != "post")
                continue;
            bool references = false;
            for (const cat::FeedMediaRef &ref : entry.media) {
                if (lowerCopy(ref.collection) == id) {
                    references = true;
                    break;
                }
            }
            if (!references)
                continue;
            cat::PostMetadata meta;
            bool retracted = false;
            std::string meta_error;
            if (!store.effectivePostMetadata(entry.id, meta, retracted,
                                             meta_error))
                continue;
            if (!retracted && meta.has_discoverable && meta.discoverable) {
                eligible = true;
                break;
            }
        }
    }
    if (!eligible) {
        error = "public content requires a discoverable signed post by the "
                "collection author referencing this collection";
        return false;
    }
    return true;
}

std::string percentEncodePath(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~' || c == '/') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string publicFallbackResolvePin(const std::string &host, int port,
                                     const std::string &address)
{
    std::string addr = address;
    if (addr.find(':') != std::string::npos)
        addr = "[" + addr + "]";
    return host + ":" + std::to_string(port) + ":" + addr;
}

bool resolvePublicFallbackHost(const std::string &host, bool allow_private,
                               std::string &pin_address, std::string &error)
{
    pin_address.clear();
    struct in_addr v4;
    struct in6_addr v6;
    std::string literal = host;
    if (literal.size() >= 2 && literal.front() == '[' &&
        literal.back() == ']')
        literal = literal.substr(1, literal.size() - 2);
    if (inet_pton(AF_INET, literal.c_str(), &v4) == 1 ||
        inet_pton(AF_INET6, literal.c_str(), &v6) == 1) {
        if (!allow_private) {
            std::string reason;
            if (links::isBlockedAddress(literal, &reason)) {
                error = reason.empty()
                            ? "private/local address is not fetched for public fallback"
                            : reason;
                return false;
            }
        }
        return true; /* literal IP needs no CURLOPT_RESOLVE pin */
    }
    if (!allow_private) {
        std::string reason;
        if (links::isBlockedHostname(host, &reason)) {
            error = reason.empty() ? "blocked hostname" : reason;
            return false;
        }
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) {
        error = "DNS lookup failed for " + host;
        return false;
    }
    std::string chosen4, chosen6;
    bool ok = true;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        char buf[INET6_ADDRSTRLEN] = {0};
        const void *addr = nullptr;
        if (ai->ai_family == AF_INET)
            addr = &reinterpret_cast<struct sockaddr_in *>(ai->ai_addr)->sin_addr;
        else if (ai->ai_family == AF_INET6)
            addr = &reinterpret_cast<struct sockaddr_in6 *>(ai->ai_addr)->sin6_addr;
        if (!addr || !inet_ntop(ai->ai_family, addr, buf, sizeof(buf)))
            continue;
        if (!allow_private) {
            std::string reason;
            if (links::isBlockedAddress(buf, &reason)) {
                error = reason.empty()
                            ? "private/local address is not fetched for public fallback"
                            : reason;
                ok = false;
                break;
            }
        }
        if (ai->ai_family == AF_INET && chosen4.empty())
            chosen4 = buf;
        else if (ai->ai_family == AF_INET6 && chosen6.empty())
            chosen6 = buf;
    }
    freeaddrinfo(res);
    if (!ok)
        return false;
    pin_address = chosen4.empty() ? chosen6 : chosen4;
    if (pin_address.empty()) {
        error = "no usable address for " + host;
        return false;
    }
    return true;
}

struct PublicFetchCurlCtx {
    std::string body;
    std::string location;
    size_t max_bytes = 0;
    bool too_large = false;
};

size_t publicFetchWriteCb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    auto *ctx = static_cast<PublicFetchCurlCtx *>(ud);
    const size_t total = size * nmemb;
    if (ctx->body.size() + total > ctx->max_bytes) {
        ctx->too_large = true;
        return 0;
    }
    ctx->body.append(ptr, total);
    return total;
}

size_t publicFetchHeaderCb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    auto *ctx = static_cast<PublicFetchCurlCtx *>(ud);
    std::string line(ptr, size * nmemb);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = lowerCopy(line.substr(0, colon));
        if (key == "location") {
            std::string val = line.substr(colon + 1);
            while (!val.empty() &&
                   (val.front() == ' ' || val.front() == '	'))
                val.erase(val.begin());
            while (!val.empty() &&
                   (val.back() == '\r' || val.back() == '\n' ||
                    val.back() == ' '))
                val.pop_back();
            ctx->location = val;
        }
    }
    return size * nmemb;
}

bool publicFetchOnce(const std::string &url, bool has_range,
                     uint64_t range_start, uint64_t range_end,
                     size_t max_bytes, bool allow_private,
                     PublicFetchCurlCtx &resp, long &status,
                     std::string &error)
{
    resp = PublicFetchCurlCtx();
    resp.max_bytes = max_bytes;
    status = 0;
    std::string reason;
    links::UrlParts parts;
    if (allow_private) {
        if (!links::parseUrl(url, parts, &reason)) {
            error = reason.empty() ? "invalid URL" : reason;
            return false;
        }
    } else {
        if (!links::isSafeHttpUrl(url, &reason)) {
            error = reason.empty() ? "unsafe URL" : reason;
            return false;
        }
        if (!links::parseUrl(url, parts, &reason)) {
            error = reason.empty() ? "invalid URL" : reason;
            return false;
        }
    }
    std::string pin;
    if (!resolvePublicFallbackHost(parts.host, allow_private, pin, error))
        return false;
    std::string resolve_line;
    if (!pin.empty()) {
        const int port = parts.port > 0
                             ? parts.port
                             : (parts.scheme == "https" ? 443 : 80);
        resolve_line = publicFallbackResolvePin(parts.host, port, pin);
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        error = "curl initialization failed";
        return false;
    }
    struct curl_slist *resolve = nullptr;
    if (!resolve_line.empty()) {
        resolve = curl_slist_append(resolve, resolve_line.c_str());
        curl_easy_setopt(curl, CURLOPT_RESOLVE, resolve);
    }
    struct curl_slist *hdrs = nullptr;
    hdrs = curl_slist_append(hdrs, "Accept: */*");
    if (has_range) {
        const std::string range = "Range: bytes=" +
                                  std::to_string(range_start) + "-" +
                                  std::to_string(range_end);
        hdrs = curl_slist_append(hdrs, range.c_str());
    }
    char errbuf[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Peeria/0.1 public-fallback");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, publicFetchWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, publicFetchHeaderCb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
    const CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(hdrs);
    if (resolve)
        curl_slist_free_all(resolve);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        error = resp.too_large
                    ? "response exceeded expected size"
                    : (errbuf[0] ? errbuf : curl_easy_strerror(rc));
        return false;
    }
    return true;
}

bool fetchPublicUrl(const std::string &initial_url, bool has_range,
                    uint64_t range_start, uint64_t range_end, size_t max_bytes,
                    bool allow_private, std::string &body, std::string &error)
{
    std::string current = initial_url;
    for (int redirects = 0; redirects <= 3; ++redirects) {
        PublicFetchCurlCtx resp;
        long status = 0;
        if (!publicFetchOnce(current, has_range, range_start, range_end,
                             max_bytes, allow_private, resp, status, error))
            return false;
        if (status >= 300 && status < 400 && !resp.location.empty()) {
            if (redirects == 3) {
                error = "too many redirects";
                return false;
            }
            current = links::resolveUrl(current, resp.location);
            continue;
        }
        if (status != 200 && status != 206) {
            error = "HTTP " + std::to_string(status);
            return false;
        }
        body = std::move(resp.body);
        return true;
    }
    error = "too many redirects";
    return false;
}

void ensurePublicFetchCurlInit()
{
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string publicExportMetadataJson(const std::string &id,
                                     const cat::CollectionManifest &manifest,
                                     const cat::CollectionPublicExport &exp,
                                     const ServerConfig &cfg)
{
    const std::string torrent_name = cat::publicCollectionTorrentName(manifest);
    const std::string format = exp.format.empty() ? "v1" : exp.format;
    uint64_t piece_count = 0;
    if (manifest.block_size > 0) {
        if (format == "v1") {
            piece_count = (manifest.total_size + manifest.block_size - 1) /
                          manifest.block_size;
        } else {
            for (const cat::CollectionFile &f : manifest.files)
                piece_count +=
                    (f.size + manifest.block_size - 1) / manifest.block_size;
        }
    }
    const std::string torrent_url =
        publicExportTorrentUrl(id, exp.webseed_url, cfg.public_url);
    const std::string dn = "&dn=" + percentEncode(torrent_name) +
                           "&ws=" + percentEncode(exp.webseed_url);
    const std::string magnet_v1 =
        exp.infohash_v1.empty()
            ? std::string()
            : "magnet:?xt=urn:btih:" + exp.infohash_v1 + dn;
    const std::string magnet_v2 =
        exp.infohash_v2.empty()
            ? std::string()
            : "magnet:?xt=urn:btmh:1220" + exp.infohash_v2 + dn;
    const std::string magnet_hybrid =
        (exp.infohash_v1.empty() || exp.infohash_v2.empty())
            ? std::string()
            : "magnet:?xt=urn:btih:" + exp.infohash_v1 +
                  "&xt=urn:btmh:1220" + exp.infohash_v2 + dn;
    const std::string magnet = format == "v2"
        ? (magnet_v2.empty() ? magnet_v1 : magnet_v2)
        : (format == "hybrid"
               ? (magnet_hybrid.empty() ? magnet_v1 : magnet_hybrid)
               : (magnet_v1.empty() ? magnet_v2 : magnet_v1));
    const std::string warning =
        "Public export: standard BitTorrent and WebSeed clients can copy, seed "
        "and mirror this collection. Removing the export stops this Node from "
        "serving it but cannot recall copies already downloaded by others.";
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(id)
        << ",\"collection_id\":" << quote(id)
        << ",\"public_exported\":true"
        << ",\"format\":" << quote(format)
        << ",\"infohash\":" << quote(exp.infohash)
        << ",\"infohash_v1\":" << quote(exp.infohash_v1)
        << ",\"infohash_v2\":" << quote(exp.infohash_v2)
        << ",\"torrent_name\":" << quote(torrent_name)
        << ",\"torrent_url\":" << quote(torrent_url)
        << ",\"webseed_url\":" << quote(exp.webseed_url)
        << ",\"webseeds\":[" << quote(exp.webseed_url) << "]"
        << ",\"magnet\":" << quote(magnet)
        << ",\"magnet_v1\":" << quote(magnet_v1)
        << ",\"magnet_v2\":" << quote(magnet_v2)
        << ",\"magnet_hybrid\":" << quote(magnet_hybrid)
        << ",\"selected_file_magnets_supported\":"
        << (format == "v1" || format == "hybrid" ? "true" : "false")
        << ",\"exported_at\":" << exp.exported_at
        << ",\"piece_length\":" << manifest.block_size
        << ",\"piece_count\":" << piece_count
        << ",\"total_size\":" << manifest.total_size
        << ",\"manifest_infohash\":" << quote(manifest.infohash)
        << ",\"warning\":" << quote(warning) << "}\n";
    return out.str();
}

} // namespace

bool Node::isCollectionPublicExported(const std::string &id) const
{
    if (!m_catalog || !cat::isHex(id, 64))
        return false;
    cat::CollectionPublicExport exp;
    bool exists = false;
    std::string error;
    if (!m_catalog->getCollectionPublicExport(lowerCopy(id), exp, exists,
                                              error))
        return false;
    return exists;
}

bool Node::collectionPublicExportEligible(const std::string &raw_id,
                                          std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    const uint64_t piece_length = manifest.block_size;
    if (piece_length < cat::kMinPublicTorrentPieceLength ||
        piece_length > cat::kMaxPublicTorrentPieceLength ||
        (piece_length & (piece_length - 1)) != 0) {
        error = "collection block_size is not a standard BitTorrent piece length";
        return false;
    }
    std::map<std::string, std::string> sources;
    std::string source_error;
    if (!m_catalog->getCollectionSources(id, sources, source_error)) {
        error = source_error.empty() ? "cannot inspect collection sources"
                                     : source_error;
        return false;
    }
    if (sources.empty()) {
        if (!allBlocksPresent(*m_catalog, id, content.block_hashes.size(),
                              error)) {
            error = "collection content is not complete on this node";
            return false;
        }
    } else {
        if (sources.size() != manifest.files.size()) {
            error = "collection source map is incomplete";
            return false;
        }
        for (const cat::CollectionFile &f : manifest.files) {
            auto it = sources.find(f.path);
            if (it == sources.end() || it->second.empty()) {
                error = "collection source map missing " + f.path;
                return false;
            }
            std::error_code ec;
            if (!std::filesystem::is_regular_file(it->second, ec) || ec) {
                error = "collection source file is missing: " + f.path;
                return false;
            }
            const uint64_t size =
                static_cast<uint64_t>(std::filesystem::file_size(it->second,
                                                                  ec));
            if (ec || size != f.size) {
                error = "collection source file size mismatch: " + f.path;
                return false;
            }
        }
    }

    /* Public export requires an explicit public audience: at least one signed
       discoverable post by the collection author that references it. This
       intentionally excludes message/comment attachments, non-discoverable
       feed posts, audience-restricted live replays and arbitrary cached
       collections. */
    if (!collectionHasPublicDiscoverablePost(*m_catalog, manifest, id, error))
        return false;
    return true;
}

bool Node::createPublicCollectionExport(const std::string &raw_id,
                                        std::string &response_json,
                                        std::string &error)
{
    return createPublicCollectionExportWithFormat(raw_id, "v1", response_json,
                                                  error);
}

bool Node::createPublicCollectionExportWithFormat(
    const std::string &raw_id, const std::string &raw_format,
    std::string &response_json, std::string &error)
{
    error.clear();
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    std::string format = lowerCopy(raw_format);
    if (format.empty())
        format = "v1";
    if (format != "v1" && format != "v2" && format != "hybrid") {
        error = "public export format must be v1, v2 or hybrid";
        return false;
    }
    if (m_cfg.public_url.empty()) {
        error = "public_url is not configured (--public-url) before creating a "
                "public export";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_public_export_mutex);
    if (!collectionPublicExportEligible(id, error))
        return false;
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    const std::string webseed_url =
        m_cfg.public_url + "/webseed/" + id + "/";
    cat::PublicCollectionTorrent torrent;
    if (!buildTorrentFromStore(*m_catalog, m_cfg, id, manifest, content,
                               webseed_url, format, torrent, error))
        return false;
    const std::string cache_path = publicExportTorrentPath(m_cfg, id);
    std::string write_error;
    if (!writePrivateFileAtomic(cache_path, torrent.torrent_bytes,
                                write_error)) {
        error = write_error;
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (!m_catalog->setCollectionPublicExportEx(
            id, torrent.infohash, webseed_url, format, torrent.infohash_v1,
            torrent.infohash_v2, now, error)) {
        std::error_code ec;
        std::filesystem::remove(cache_path, ec);
        return false;
    }
    cat::CollectionPublicExport exp;
    exp.collection_id = id;
    exp.infohash = torrent.infohash;
    exp.webseed_url = webseed_url;
    exp.exported_at = now;
    exp.format = format;
    exp.infohash_v1 = torrent.infohash_v1;
    exp.infohash_v2 = torrent.infohash_v2;
    response_json = publicExportMetadataJson(id, manifest, exp, m_cfg);
    addActivity("catalog", "Exported public " + format +
                               " torrent for collection " +
                               id.substr(0, 12));
    return true;
}

bool Node::collectionPublicExportJson(const std::string &raw_id,
                                      std::string &response_json,
                                      std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    cat::CollectionPublicExport exp;
    bool exists = false;
    if (!m_catalog->getCollectionPublicExport(id, exp, exists, error))
        return false;
    if (!exists) {
        error = "not publicly exported";
        return false;
    }
    cat::CollectionManifest manifest;
    if (!m_catalog->getCollection(id, manifest, error))
        return false;
    response_json = publicExportMetadataJson(id, manifest, exp, m_cfg);
    return true;
}

bool Node::removePublicCollectionExport(const std::string &raw_id,
                                        std::string &response_json,
                                        std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_public_export_mutex);
    bool removed = false;
    if (!m_catalog->removeCollectionPublicExport(id, removed, error))
        return false;
    std::error_code ec;
    std::filesystem::remove(publicExportTorrentPath(m_cfg, id), ec);
    response_json = "{\"ok\":true,\"id\":" + quote(id) +
                    ",\"removed\":" + (removed ? "true" : "false") +
                    ",\"warning\":" +
                    quote("Public export stopped on this Node. Copies already "
                          "downloaded by legacy BitTorrent/WebSeed clients "
                          "cannot be recalled.") +
                    "}\n";
    if (removed)
        addActivity("catalog", "Stopped public torrent export for collection " +
                                   id.substr(0, 12));
    return true;
}

bool Node::getPublicCollectionTorrent(const std::string &raw_id,
                                      std::string &torrent_bytes,
                                      std::string &error)
{
    error.clear();
    torrent_bytes.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_public_export_mutex);
    cat::CollectionPublicExport exp;
    bool exists = false;
    if (!m_catalog->getCollectionPublicExport(id, exp, exists, error))
        return false;
    if (!exists) {
        error = "not publicly exported";
        return false;
    }
    const std::string cache_path = publicExportTorrentPath(m_cfg, id);
    if (readSmallFile(cache_path, torrent_bytes))
        return true;
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    const std::string format = exp.format.empty() ? "v1" : exp.format;
    cat::PublicCollectionTorrent torrent;
    if (!buildTorrentFromStore(*m_catalog, m_cfg, id, manifest, content,
                               exp.webseed_url, format, torrent, error))
        return false;
    const bool hashes_match =
        torrent.infohash == exp.infohash &&
        (exp.infohash_v1.empty() || torrent.infohash_v1 == exp.infohash_v1) &&
        (exp.infohash_v2.empty() || torrent.infohash_v2 == exp.infohash_v2);
    if (!hashes_match) {
        error = "stored public export infohash does not match collection mapping";
        return false;
    }
    std::string write_error;
    if (!writePrivateFileAtomic(cache_path, torrent.torrent_bytes,
                                write_error)) {
        error = write_error;
        return false;
    }
    torrent_bytes = std::move(torrent.torrent_bytes);
    return true;
}

bool Node::publicCollectionSelectedMagnetJson(
    const std::string &raw_id, const std::vector<std::string> &files,
    std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_public_export_mutex);
    cat::CollectionPublicExport exp;
    bool exists = false;
    if (!m_catalog->getCollectionPublicExport(id, exp, exists, error))
        return false;
    if (!exists) {
        error = "not publicly exported";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    const std::string format = exp.format.empty() ? "v1" : exp.format;
    cat::PublicCollectionTorrent torrent;
    if (!buildTorrentFromStore(*m_catalog, m_cfg, id, manifest, content,
                               exp.webseed_url, format, torrent, error))
        return false;
    if (torrent.infohash != exp.infohash ||
        (!exp.infohash_v1.empty() &&
         torrent.infohash_v1 != exp.infohash_v1) ||
        (!exp.infohash_v2.empty() &&
         torrent.infohash_v2 != exp.infohash_v2)) {
        error = "stored public export infohash does not match collection mapping";
        return false;
    }
    std::string magnet;
    std::vector<uint64_t> indices;
    if (!cat::buildSelectedFileMagnet(manifest, torrent, files, magnet,
                                      indices, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collection_id\":" << quote(id)
        << ",\"format\":" << quote(format)
        << ",\"magnet\":" << quote(magnet)
        << ",\"indices\":[";
    for (size_t i = 0; i < indices.size(); ++i) {
        if (i) out << ",";
        out << indices[i];
    }
    out << "],\"files\":[";
    for (size_t i = 0; i < files.size(); ++i) {
        if (i) out << ",";
        out << quote(files[i]);
    }
    out << "],\"warning\":" << quote(
        "Selected-file magnet only guides client file selection; the whole "
        "public collection remains available to legacy BitTorrent/WebSeed "
        "clients.") << "}\n";
    response_json = out.str();
    return true;
}

bool Node::publicFetchCollectionContent(
    const std::string &raw_id, const std::vector<std::string> &files,
    const std::string &webseed, const std::string &torrent_url,
    std::string &response_json, std::string &error)
{
    error.clear();
    response_json.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    if (!collectionHasPublicDiscoverablePost(*m_catalog, manifest, id, error))
        return false;

    std::vector<uint64_t> wanted;
    if (!cat::collectionBlocksForFiles(manifest, files, wanted, error))
        return false;
    std::vector<uint64_t> missing;
    for (uint64_t block : wanted) {
        bool present = false;
        if (!m_catalog->blockPresent(id, block, present, error))
            return false;
        if (!present)
            missing.push_back(block);
    }
    if (missing.size() > 2048) {
        error = "too many missing blocks requested in one public fetch";
        return false;
    }

    ensurePublicFetchCurlInit();
    const bool allow_private = m_cfg.allow_private_relays;
    const std::string torrent_name = cat::publicCollectionTorrentName(manifest);
    if (torrent_name.empty()) {
        error = "collection id is invalid";
        return false;
    }
    std::string source_webseed = webseed;
    std::string source_torrent_url = torrent_url;
    if (source_webseed.empty() && !source_torrent_url.empty()) {
        std::string torrent_bytes;
        if (!fetchPublicUrl(source_torrent_url, false, 0, 0, 4 * 1024 * 1024,
                             allow_private, torrent_bytes, error)) {
            error = "cannot fetch legacy torrent metadata: " + error;
            return false;
        }
        bencode_t *root = bencode_decode(
            reinterpret_cast<const char *>(torrent_bytes.data()),
            torrent_bytes.size(), nullptr);
        if (!root || root->type != BENCODE_DICT) {
            if (root)
                bencode_free(root);
            error = "legacy torrent metadata is invalid bencode";
            return false;
        }
        const bencode_t *ul = bencode_dict_get(root, "url-list");
        std::string found;
        if (ul && ul->type == BENCODE_STRING) {
            found.assign(ul->u.string.data, ul->u.string.len);
        } else if (ul && ul->type == BENCODE_LIST) {
            for (size_t i = 0; i < ul->u.list.count; ++i) {
                const bencode_t *item = ul->u.list.items[i];
                if (item && item->type == BENCODE_STRING) {
                    found.assign(item->u.string.data, item->u.string.len);
                    break;
                }
            }
        }
        bencode_free(root);
        if (found.empty()) {
            error = "legacy torrent metadata has no http(s) WebSeed";
            return false;
        }
        source_webseed = found;
    }
    if (source_webseed.empty()) {
        cat::CollectionPublicExport exp;
        bool exists = false;
        if (!m_catalog->getCollectionPublicExport(id, exp, exists, error))
            return false;
        if (!exists) {
            error = "public fetch requires webseed, torrent_url or a local public export";
            return false;
        }
        source_webseed = exp.webseed_url;
    }
    if (source_webseed.size() > 1024 || source_webseed.back() != '/') {
        error = "WebSeed URL must be an http(s) multi-file root ending in '/'";
        return false;
    }
    {
        links::UrlParts parts;
        std::string reason;
        const bool allowed = allow_private
            ? links::parseUrl(source_webseed, parts, &reason)
            : links::isSafeHttpUrl(source_webseed, &reason);
        if (!allowed || (parts.scheme != "http" && parts.scheme != "https")) {
            error = reason.empty() ? "invalid WebSeed URL" : reason;
            return false;
        }
    }

    uint64_t fetched = 0;
    for (uint64_t block : missing) {
        if (block >= content.block_hashes.size()) {
            error = "collection block index out of range";
            return false;
        }
        const uint64_t block_offset = block * manifest.block_size;
        const uint64_t expected_len = std::min<uint64_t>(
            manifest.block_size, manifest.total_size - block_offset);
        if (expected_len == 0 ||
            expected_len > cat::kMaxContentBlockBytes) {
            error = "collection block size exceeds public fetch limit";
            return false;
        }
        const uint64_t block_end = block_offset + expected_len;
        std::vector<uint8_t> block_data(static_cast<size_t>(expected_len), 0);
        for (const cat::CollectionFile &f : manifest.files) {
            const uint64_t f_start = f.offset;
            const uint64_t f_end = f.offset + f.size;
            const uint64_t overlap_start = std::max(block_offset, f_start);
            const uint64_t overlap_end = std::min(block_end, f_end);
            if (overlap_end <= overlap_start)
                continue;
            const uint64_t rel_start = overlap_start - f_start;
            const uint64_t rel_end = overlap_end - f_start - 1;
            const size_t want_len =
                static_cast<size_t>(overlap_end - overlap_start);
            std::string file_url =
                source_webseed + percentEncodePath(torrent_name) + "/" +
                percentEncodePath(f.path);
            std::string body;
            std::string fetch_error;
            if (!fetchPublicUrl(file_url, true, rel_start, rel_end, want_len,
                                allow_private, body, fetch_error)) {
                error = "public fallback fetch failed for " + f.path + ": " +
                        fetch_error;
                return false;
            }
            if (body.size() != want_len) {
                error = "public fallback WebSeed returned wrong range length for " +
                        f.path;
                return false;
            }
            std::memcpy(block_data.data() + (overlap_start - block_offset),
                        body.data(), want_len);
        }
        if (!cat::verifyCollectionBlock(content, block, block_data.data(),
                                        block_data.size(), error)) {
            error = "public fallback block failed signed manifest verification: " +
                    error;
            return false;
        }
        if (!storeCatalogBlockBytes(id, block, block_data, error))
            return false;
        ++fetched;
    }

    uint64_t present_total = 0;
    if (!m_catalog->countPresentBlocks(id, present_total, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collection_id\":" << quote(id)
        << ",\"format\":" << quote("legacy-public-webseed")
        << ",\"requested_blocks\":" << missing.size()
        << ",\"fetched_blocks\":" << fetched
        << ",\"blocks_present\":" << present_total
        << ",\"block_count\":" << content.block_hashes.size()
        << ",\"webseed_url\":" << quote(source_webseed)
        << ",\"torrent_url\":" << quote(source_torrent_url)
        << ",\"verified\":true"
        << ",\"warning\":" << quote(
            "Public fallback fetch uses legacy BitTorrent/WebSeed bandwidth "
            "only for publicly discoverable collections. Every received block "
            "is verified against the signed collection manifest before storage.")
        << "}\n";
    if (fetched > 0) {
        addActivity("catalog",
                    "Fetched " + std::to_string(fetched) +
                        " public fallback block(s) for " +
                        id.substr(0, 12));
    }
    response_json = out.str();
    return true;
}

bool Node::publicCollectionWebseedFileInfo(
    const std::string &raw_id, const std::string &torrent_name,
    const std::string &path, cat::CollectionFile &out_file,
    std::string &local_path, std::string &mime, uint64_t &size,
    bool &complete, std::string &error)
{
    error.clear();
    complete = false;
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    cat::CollectionPublicExport exp;
    bool exists = false;
    if (!m_catalog->getCollectionPublicExport(id, exp, exists, error))
        return false;
    if (!exists) {
        error = "not publicly exported";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadVerifiedCollection(*m_catalog, id, manifest, content, error))
        return false;
    if (torrent_name.empty() ||
        torrent_name != cat::publicCollectionTorrentName(manifest)) {
        error = "torrent name does not match public collection export";
        return false;
    }
    if (!catalogCollectionStreamInfo(id, path, out_file, local_path, mime,
                                     size, complete, error))
        return false;
    if (!complete) {
        error = "collection file is not complete";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(local_path, ec) || ec) {
        error = "collection file is missing on disk";
        return false;
    }
    const uint64_t actual_size =
        static_cast<uint64_t>(std::filesystem::file_size(local_path, ec));
    if (ec || actual_size != size) {
        error = "collection file size does not match manifest";
        return false;
    }
    return true;
}
