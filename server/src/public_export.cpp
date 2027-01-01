#include "node.h"

#include "collection_torrent.h"
#include "json.h"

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
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern "C" {
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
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

std::string publicExportMetadataJson(const std::string &id,
                                     const cat::CollectionManifest &manifest,
                                     const cat::CollectionPublicExport &exp,
                                     const ServerConfig &cfg)
{
    const std::string torrent_name = cat::publicCollectionTorrentName(manifest);
    const uint64_t piece_count =
        manifest.block_size > 0
            ? (manifest.total_size + manifest.block_size - 1) /
                  manifest.block_size
            : 0;
    const std::string torrent_url =
        publicExportTorrentUrl(id, exp.webseed_url, cfg.public_url);
    const std::string magnet =
        "magnet:?xt=urn:btih:" + exp.infohash +
        "&dn=" + percentEncode(torrent_name) +
        "&ws=" + percentEncode(exp.webseed_url);
    const std::string warning =
        "Public export: standard BitTorrent and WebSeed clients can copy, seed "
        "and mirror this collection. Removing the export stops this Node from "
        "serving it but cannot recall copies already downloaded by others.";
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(id)
        << ",\"collection_id\":" << quote(id)
        << ",\"public_exported\":true"
        << ",\"infohash\":" << quote(exp.infohash)
        << ",\"torrent_name\":" << quote(torrent_name)
        << ",\"torrent_url\":" << quote(torrent_url)
        << ",\"webseed_url\":" << quote(exp.webseed_url)
        << ",\"webseeds\":[" << quote(exp.webseed_url) << "]"
        << ",\"magnet\":" << quote(magnet)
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
    cat::FeedHead head;
    std::string head_error;
    if (!m_catalog->head(manifest.author, head, head_error) ||
        head.head_seq == 0) {
        error = "public export requires a discoverable signed post by the "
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
        if (!m_catalog->entriesAfter(author, after, 200, entries,
                                     read_error))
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
            if (!m_catalog->effectivePostMetadata(entry.id, meta, retracted,
                                                  meta_error))
                continue;
            if (!retracted && meta.has_discoverable && meta.discoverable) {
                eligible = true;
                break;
            }
        }
    }
    if (!eligible) {
        error = "public export requires a discoverable signed post by the "
                "collection author referencing this collection";
        return false;
    }
    return true;
}

bool Node::createPublicCollectionExport(const std::string &raw_id,
                                        std::string &response_json,
                                        std::string &error)
{
    error.clear();
    const std::string id = lowerCopy(raw_id);
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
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
    std::map<std::string, std::string> paths;
    bool local_sources = false;
    if (!collectionActualPaths(*m_catalog, id, manifest, m_cfg.data_dir,
                               paths, local_sources, error))
        return false;
    const std::string webseed_url =
        m_cfg.public_url + "/webseed/" + id + "/";
    cat::PublicCollectionTorrent torrent;
    const auto reader = [&](uint64_t block, std::vector<uint8_t> &out,
                            std::string &read_error) {
        return cat::readCollectionBlock(manifest, paths, block, out,
                                        read_error);
    };
    if (!cat::buildPublicCollectionTorrent(manifest, content, webseed_url,
                                           reader, torrent, error))
        return false;
    const std::string cache_path = publicExportTorrentPath(m_cfg, id);
    std::string write_error;
    if (!writePrivateFileAtomic(cache_path, torrent.torrent_bytes,
                                write_error)) {
        error = write_error;
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (!m_catalog->setCollectionPublicExport(id, torrent.infohash,
                                              webseed_url, now, error)) {
        std::error_code ec;
        std::filesystem::remove(cache_path, ec);
        return false;
    }
    cat::CollectionPublicExport exp;
    exp.collection_id = id;
    exp.infohash = torrent.infohash;
    exp.webseed_url = webseed_url;
    exp.exported_at = now;
    response_json = publicExportMetadataJson(id, manifest, exp, m_cfg);
    addActivity("catalog", "Exported public torrent for collection " +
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
    std::map<std::string, std::string> paths;
    bool local_sources = false;
    if (!collectionActualPaths(*m_catalog, id, manifest, m_cfg.data_dir,
                               paths, local_sources, error))
        return false;
    cat::PublicCollectionTorrent torrent;
    const auto reader = [&](uint64_t block, std::vector<uint8_t> &out,
                            std::string &read_error) {
        return cat::readCollectionBlock(manifest, paths, block, out,
                                        read_error);
    };
    if (!cat::buildPublicCollectionTorrent(manifest, content, exp.webseed_url,
                                           reader, torrent, error))
        return false;
    if (torrent.infohash != exp.infohash) {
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
