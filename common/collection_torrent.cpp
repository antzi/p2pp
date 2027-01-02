#include "collection_torrent.h"
#include "catalog_protocol.h"

extern "C" {
#include "p2pp/merkle.h"
#include "p2pp/sha1.h"
}

#include <sodium.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <vector>

namespace peeria {
namespace catalog {

namespace {

using Hash32 = std::array<uint8_t, 32>;

void appendInt(std::string &out, uint64_t value)
{
    out += "i";
    out += std::to_string(value);
    out += "e";
}

void appendString(std::string &out, const std::string &value)
{
    out += std::to_string(value.size());
    out += ":";
    out += value;
}

void appendBinary(std::string &out, const uint8_t *data, size_t len)
{
    out += std::to_string(len);
    out += ":";
    out.append(reinterpret_cast<const char *>(data), len);
}

void appendKey(std::string &out, const char *key)
{
    appendString(out, key);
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

bool validWebseedUrl(const std::string &url, std::string &error)
{
    if (url.empty() || url.size() > 1024) {
        error = "WebSeed URL is empty or too long";
        return false;
    }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        error = "WebSeed URL must use http or https";
        return false;
    }
    if (url.back() != '/') {
        error = "multi-file WebSeed URL must end with '/'";
        return false;
    }
    for (unsigned char c : url) {
        if (c <= 0x20 || c == 0x7f) {
            error = "WebSeed URL contains invalid characters";
            return false;
        }
    }
    return true;
}

std::string normalizeFormat(const std::string &format, std::string &error)
{
    std::string f = format;
    std::transform(f.begin(), f.end(), f.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    if (f.empty())
        f = "v1";
    if (f != "v1" && f != "v2" && f != "hybrid") {
        error = "public export format must be v1, v2 or hybrid";
        return std::string();
    }
    return f;
}

void sha256Bytes(const void *data, size_t len, uint8_t out[32])
{
    crypto_hash_sha256(out,
                       static_cast<const unsigned char *>(data ? data : ""),
                       static_cast<unsigned long long>(len));
}

void hashPair(const Hash32 &left, const Hash32 &right, Hash32 &out)
{
    uint8_t pair[64];
    std::memcpy(pair, left.data(), 32);
    std::memcpy(pair + 32, right.data(), 32);
    sha256Bytes(pair, sizeof(pair), out.data());
}

/* Verifies every collection block against the signed manifest exactly once
   and serves arbitrary byte ranges from the logical concatenated layout. */
class VerifiedBlockReader {
public:
    VerifiedBlockReader(const CollectionManifest &manifest,
                        const CollectionContent &content,
                        const PublicCollectionBlockReader &read_block)
        : m_manifest(manifest), m_content(content), m_read(read_block),
          m_verified(content.block_hashes.size(), false)
    {
    }

    bool loadBlock(uint64_t block, std::string &error)
    {
        if (block == m_cached_block)
            return true;
        if (block >= m_content.block_hashes.size()) {
            error = "collection block index out of range";
            return false;
        }
        if (!m_read) {
            error = "collection block reader is missing";
            return false;
        }
        std::vector<uint8_t> data;
        std::string read_error;
        if (!m_read(block, data, read_error)) {
            error = read_error.empty()
                        ? "cannot read collection block " + std::to_string(block)
                        : read_error;
            return false;
        }
        const uint64_t offset = block * m_manifest.block_size;
        const uint64_t remaining = m_manifest.total_size - offset;
        const uint64_t expected_len =
            std::min<uint64_t>(m_manifest.block_size, remaining);
        if (data.size() != expected_len) {
            error = "collection block length mismatch at block " +
                    std::to_string(block);
            return false;
        }
        uint8_t leaf[32];
        if (p2pp_merkle_hash_block(data.data(), data.size(), leaf) != 0) {
            error = "failed to hash collection block " + std::to_string(block);
            return false;
        }
        uint8_t expected_leaf[32];
        if (!fromHex(m_content.block_hashes[static_cast<size_t>(block)],
                     expected_leaf, 32) ||
            std::memcmp(leaf, expected_leaf, 32) != 0) {
            error = "collection block failed signed manifest verification at " +
                    std::to_string(block);
            return false;
        }
        m_cached_block = block;
        m_cache = std::move(data);
        m_verified[static_cast<size_t>(block)] = true;
        return true;
    }

    const std::vector<uint8_t> &blockData() const { return m_cache; }
    uint64_t cachedBlock() const { return m_cached_block; }

    bool forEachRange(uint64_t offset, uint64_t len,
                      const std::function<bool(const uint8_t *, size_t)> &cb,
                      std::string &error)
    {
        if (offset > m_manifest.total_size ||
            len > m_manifest.total_size - offset) {
            error = "collection read range out of bounds";
            return false;
        }
        uint64_t pos = offset;
        uint64_t remaining = len;
        while (remaining > 0) {
            const uint64_t block = pos / m_manifest.block_size;
            if (!loadBlock(block, error))
                return false;
            const uint64_t block_offset = pos % m_manifest.block_size;
            const size_t avail =
                static_cast<size_t>(m_cache.size() - block_offset);
            const size_t take = static_cast<size_t>(
                std::min<uint64_t>(remaining, avail));
            if (!cb(m_cache.data() + block_offset, take)) {
                error = "collection range consumer failed";
                return false;
            }
            pos += take;
            remaining -= take;
        }
        return true;
    }

    bool readRange(uint64_t offset, uint64_t len, std::vector<uint8_t> &out,
                   std::string &error)
    {
        out.clear();
        out.reserve(static_cast<size_t>(len));
        return forEachRange(offset, len,
                            [&](const uint8_t *data, size_t n) {
                                out.insert(out.end(), data, data + n);
                                return true;
                            },
                            error);
    }

    bool allVerified() const
    {
        return std::find(m_verified.begin(), m_verified.end(), false) ==
               m_verified.end();
    }

private:
    const CollectionManifest &m_manifest;
    const CollectionContent &m_content;
    const PublicCollectionBlockReader &m_read;
    std::vector<bool> m_verified;
    uint64_t m_cached_block = std::numeric_limits<uint64_t>::max();
    std::vector<uint8_t> m_cache;
};

struct FileTreeInfo {
    uint64_t length = 0;
    Hash32 root{};
    std::string piece_layer;
};

struct FileTreeNode {
    bool is_file = false;
    uint64_t length = 0;
    Hash32 root{};
    std::map<std::string, std::unique_ptr<FileTreeNode>> children;
};

bool insertFileTreePath(FileTreeNode &root, const std::string &path,
                        uint64_t length, const Hash32 &root_hash,
                        std::string &error)
{
    FileTreeNode *node = &root;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const std::string part =
            path.substr(start, slash == std::string::npos
                                   ? std::string::npos
                                   : slash - start);
        if (part.empty() || part == "." || part == "..") {
            error = "collection path is unsafe for v2 file tree";
            return false;
        }
        if (node->is_file) {
            error = "collection path collides with file in v2 file tree";
            return false;
        }
        auto &child = node->children[part];
        if (!child)
            child = std::make_unique<FileTreeNode>();
        if (slash == std::string::npos) {
            if (!child->children.empty()) {
                error = "collection path collides with directory in v2 file tree";
                return false;
            }
            child->is_file = true;
            child->length = length;
            child->root = root_hash;
            return true;
        }
        node = child.get();
        start = slash + 1;
    }
    error = "empty collection path in v2 file tree";
    return false;
}

void encodeFileTreeDir(const FileTreeNode &node, std::string &out)
{
    out += 'd';
    for (const auto &kv : node.children) {
        appendString(out, kv.first);
        const FileTreeNode &child = *kv.second;
        if (child.is_file) {
            out += 'd';
            appendKey(out, "");
            out += 'd';
            appendKey(out, "length");
            appendInt(out, child.length);
            appendKey(out, "pieces root");
            appendBinary(out, child.root.data(), 32);
            out += 'e';
            out += 'e';
        } else {
            encodeFileTreeDir(child, out);
        }
    }
    out += 'e';
}

/* Compute a BEP-52 per-file Merkle tree from streaming 16 KiB leaves.
   Leaves after the end are zero hashes; the tree is padded to a power of two.
   piece_layer receives the layer (if requested) covering piece_length bytes,
   with purely balancing hashes beyond the file omitted. */
bool computeBep52FileInfo(
    const CollectionManifest &manifest, const CollectionFile &file,
    VerifiedBlockReader &reader, uint64_t piece_length,
    FileTreeInfo &out, std::string &error)
{
    constexpr uint64_t kLeafSize = 16ULL * 1024ULL;
    const uint64_t raw_leaves = (file.size + kLeafSize - 1) / kLeafSize;
    if (raw_leaves == 0) {
        error = "empty file cannot be hashed for v2";
        return false;
    }
    uint64_t padded = 1;
    while (padded < raw_leaves) {
        if (padded > (std::numeric_limits<uint64_t>::max() >> 1)) {
            error = "file is too large for v2 Merkle tree";
            return false;
        }
        padded <<= 1;
    }
    if (padded > (std::numeric_limits<size_t>::max() / sizeof(Hash32))) {
        error = "file is too large for v2 Merkle tree";
        return false;
    }
    std::vector<Hash32> current(static_cast<size_t>(padded));
    /* zero-initialised, matching BEP-52's zero leaf hashes beyond EOF */
    uint64_t pos = 0;
    uint64_t leaf_index = 0;
    std::vector<uint8_t> leaf_data;
    while (pos < file.size) {
        const size_t take = static_cast<size_t>(
            std::min<uint64_t>(kLeafSize, file.size - pos));
        if (!reader.readRange(file.offset + pos, take, leaf_data, error))
            return false;
        if (leaf_data.size() != take) {
            error = "short file read while hashing v2 leaves";
            return false;
        }
        sha256Bytes(leaf_data.data(), leaf_data.size(),
                    current[static_cast<size_t>(leaf_index)].data());
        pos += take;
        ++leaf_index;
    }

    /* number of layers from leaves up to a hash covering piece_length */
    uint64_t piece_factor = piece_length / kLeafSize;
    uint64_t layer_index = 0;
    while (piece_factor > 1) {
        piece_factor >>= 1;
        ++layer_index;
    }
    const uint64_t expected_piece_hashes =
        (file.size + piece_length - 1) / piece_length;
    std::string piece_layer;
    uint64_t level = 0;
    while (current.size() > 1) {
        if (file.size > piece_length && level == layer_index) {
            const size_t count = static_cast<size_t>(std::min<uint64_t>(
                expected_piece_hashes, current.size()));
            piece_layer.resize(count * 32);
            std::memcpy(piece_layer.data(), current.data(), count * 32);
        }
        std::vector<Hash32> next(current.size() / 2);
        for (size_t i = 0; i < next.size(); ++i)
            hashPair(current[i * 2], current[i * 2 + 1], next[i]);
        current.swap(next);
        ++level;
    }
    if (file.size > piece_length && level == layer_index) {
        /* Single-node tree cannot be > piece_length, but keep logic explicit. */
        if (current.size() > 0) {
            piece_layer.resize(32);
            std::memcpy(piece_layer.data(), current[0].data(), 32);
        }
    }
    if (file.size > piece_length && piece_layer.empty()) {
        error = "failed to compute v2 piece layer";
        return false;
    }
    out.length = file.size;
    out.root = current[0];
    out.piece_layer = std::move(piece_layer);
    return true;
}

bool buildWebseededTorrentOuter(const std::string &info,
                                const std::string &webseed_url,
                                const std::string &comment,
                                const std::string *piece_layers,
                                std::string &out, std::string &error)
{
    (void)error;
    out.clear();
    out.reserve(info.size() + webseed_url.size() + comment.size() +
                (piece_layers ? piece_layers->size() : 0) + 256);
    out += 'd';
    appendKey(out, "comment");
    appendString(out, comment);
    appendKey(out, "created by");
    appendString(out, "Peeria Node");
    appendKey(out, "info");
    out += info;
    if (piece_layers) {
        appendKey(out, "piece layers");
        out += *piece_layers;
    }
    appendKey(out, "url-list");
    out += 'l';
    appendString(out, webseed_url);
    out += 'e';
    out += 'e';
    return true;
}

std::string buildMagnetFor(const PublicCollectionTorrent &torrent,
                           const std::string &torrent_name,
                           const std::string &webseed_url)
{
    std::string magnet = "magnet:?";
    if (!torrent.infohash_v1.empty())
        magnet += "xt=urn:btih:" + torrent.infohash_v1;
    if (!torrent.infohash_v2.empty()) {
        if (magnet.size() > 7 && magnet.back() != '?')
            magnet += "&";
        magnet += "xt=urn:btmh:1220" + torrent.infohash_v2;
    }
    magnet += "&dn=" + percentEncode(torrent_name);
    magnet += "&ws=" + percentEncode(webseed_url);
    return magnet;
}

} // namespace

std::string publicCollectionTorrentName(const CollectionManifest &manifest)
{
    if (!isHex(manifest.id, 64))
        return std::string();
    std::string id = manifest.id;
    std::transform(id.begin(), id.end(), id.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return "peeria-" + id.substr(0, 16);
}

bool buildPublicCollectionTorrent(
    const CollectionManifest &manifest,
    const CollectionContent &content,
    const std::string &webseed_url,
    const PublicCollectionBlockReader &read_block,
    PublicCollectionTorrent &out,
    std::string &error)
{
    return buildPublicCollectionTorrentWithFormat(
        manifest, content, webseed_url, read_block, "v1", out, error);
}

bool buildPublicCollectionTorrentWithFormat(
    const CollectionManifest &manifest,
    const CollectionContent &content,
    const std::string &webseed_url,
    const PublicCollectionBlockReader &read_block,
    const std::string &format_in,
    PublicCollectionTorrent &out,
    std::string &error)
{
    error.clear();
    out = PublicCollectionTorrent();
    if (!verifyCollectionContent(content, error))
        return false;
    if (content.manifest.id != manifest.id ||
        content.manifest.infohash != manifest.infohash ||
        content.manifest.total_size != manifest.total_size ||
        content.manifest.block_size != manifest.block_size ||
        content.manifest.author != manifest.author) {
        error = "collection content does not match signed manifest";
        return false;
    }
    const uint64_t piece_length = manifest.block_size;
    if (piece_length < kMinPublicTorrentPieceLength ||
        piece_length > kMaxPublicTorrentPieceLength ||
        (piece_length & (piece_length - 1)) != 0) {
        error = "collection block_size is not a standard BitTorrent piece length";
        return false;
    }
    if (!validWebseedUrl(webseed_url, error))
        return false;
    if (!read_block) {
        error = "collection block reader is missing";
        return false;
    }
    const std::string torrent_name = publicCollectionTorrentName(manifest);
    if (torrent_name.empty()) {
        error = "collection id is invalid";
        return false;
    }
    const uint64_t block_count = content.block_hashes.size();
    if (block_count == 0 ||
        block_count != (manifest.total_size + piece_length - 1) / piece_length) {
        error = "collection block count does not match manifest";
        return false;
    }
    const std::string format = normalizeFormat(format_in, error);
    if (format.empty())
        return false;

    VerifiedBlockReader reader(manifest, content, read_block);

    if (format == "v1") {
        std::string pieces;
        pieces.reserve(static_cast<size_t>(block_count) * 20);
        for (uint64_t block = 0; block < block_count; ++block) {
            if (!reader.loadBlock(block, error))
                return false;
            uint8_t sha1[20];
            p2pp_sha1(reader.blockData().data(), reader.blockData().size(),
                      sha1);
            pieces.append(reinterpret_cast<const char *>(sha1), 20);
        }
        if (!reader.allVerified()) {
            error = "not all collection blocks were verified";
            return false;
        }

        /* Canonical BEP-3 info dictionary; keys byte-sorted. */
        std::string info;
        info.reserve(pieces.size() + 256 + manifest.files.size() * 128);
        info += 'd';
        appendKey(info, "files");
        info += 'l';
        for (const CollectionFile &f : manifest.files) {
            info += 'd';
            appendKey(info, "length");
            appendInt(info, f.size);
            appendKey(info, "path");
            info += 'l';
            size_t start = 0;
            while (start <= f.path.size()) {
                const size_t slash = f.path.find('/', start);
                const std::string part =
                    f.path.substr(start, slash == std::string::npos
                                             ? std::string::npos
                                             : slash - start);
                if (part.empty() || part == "." || part == "..") {
                    error = "collection path is unsafe for torrent mapping";
                    return false;
                }
                appendString(info, part);
                if (slash == std::string::npos)
                    break;
                start = slash + 1;
            }
            info += 'e';
            info += 'e';
        }
        info += 'e';
        appendKey(info, "name");
        appendString(info, torrent_name);
        appendKey(info, "piece length");
        appendInt(info, piece_length);
        appendKey(info, "pieces");
        appendString(info, pieces);
        info += 'e';

        uint8_t info_hash[20];
        p2pp_sha1(reinterpret_cast<const unsigned char *>(info.data()),
                  info.size(), info_hash);
        out.format = "v1";
        out.infohash = toHex(info_hash, 20);
        out.infohash_v1 = out.infohash;
        out.torrent_name = torrent_name;
        out.webseeds.push_back(webseed_url);
        out.piece_length = piece_length;
        out.piece_count = block_count;
        const std::string comment =
            "Peeria public collection " + manifest.id +
            " (signed manifest; SHA-256 Merkle root " + manifest.infohash + ")";
        if (!buildWebseededTorrentOuter(info, webseed_url, comment, nullptr,
                                        out.torrent_bytes, error))
            return false;
        out.magnet = buildMagnetFor(out, torrent_name, webseed_url);
        return true;
    }

    /* v2 or hybrid: align files to piece boundaries and build BEP-52 file
       tree/piece layers. */
    FileTreeNode tree_root;
    std::map<std::string, std::string> piece_layers; /* raw root -> layer bytes */
    std::string v1_pieces;
    std::string v1_files;
    uint64_t v1_piece_count = 0;
    uint64_t v2_piece_count = 0;

    for (const CollectionFile &f : manifest.files) {
        FileTreeInfo finfo;
        if (!computeBep52FileInfo(manifest, f, reader, piece_length, finfo,
                                  error))
            return false;
        if (!insertFileTreePath(tree_root, f.path, f.size, finfo.root, error))
            return false;
        std::string raw_root(reinterpret_cast<const char *>(finfo.root.data()),
                             32);
        if (!finfo.piece_layer.empty()) {
            auto existing = piece_layers.find(raw_root);
            if (existing != piece_layers.end() &&
                existing->second != finfo.piece_layer) {
                error = "duplicate file root has conflicting piece layers";
                return false;
            }
            piece_layers[raw_root] = finfo.piece_layer;
        }
        const uint64_t file_pieces = (f.size + piece_length - 1) / piece_length;
        v2_piece_count += file_pieces;

        if (format != "hybrid")
            continue;

        /* Hybrid v1 piece hashes: each file's tail is zero-padded to a full
           piece via a BEP-47 padding file so the next file starts aligned. */
        v1_files += 'd';
        appendKey(v1_files, "length");
        appendInt(v1_files, f.size);
        appendKey(v1_files, "path");
        v1_files += 'l';
        {
            size_t start = 0;
            while (start <= f.path.size()) {
                const size_t slash = f.path.find('/', start);
                const std::string part =
                    f.path.substr(start, slash == std::string::npos
                                             ? std::string::npos
                                             : slash - start);
                if (part.empty() || part == "." || part == "..") {
                    error = "collection path is unsafe for hybrid torrent";
                    return false;
                }
                appendString(v1_files, part);
                if (slash == std::string::npos)
                    break;
                start = slash + 1;
            }
        }
        v1_files += 'e';
        v1_files += 'e';

        static const uint8_t zeroes[8192] = {0};
        for (uint64_t offset = 0; offset < f.size; offset += piece_length) {
            const uint64_t actual_len =
                std::min<uint64_t>(piece_length, f.size - offset);
            p2pp_sha1_ctx sha;
            p2pp_sha1_init(&sha);
            bool sha_ok = reader.forEachRange(
                f.offset + offset, actual_len,
                [&](const uint8_t *data, size_t n) {
                    p2pp_sha1_update(&sha, data, n);
                    return true;
                },
                error);
            if (!sha_ok)
                return false;
            uint64_t pad = piece_length - actual_len;
            while (pad > 0) {
                const size_t take = static_cast<size_t>(
                    std::min<uint64_t>(pad, sizeof(zeroes)));
                p2pp_sha1_update(&sha, zeroes, take);
                pad -= take;
            }
            uint8_t hash[20];
            p2pp_sha1_final(&sha, hash);
            v1_pieces.append(reinterpret_cast<const char *>(hash), 20);
            ++v1_piece_count;
        }
        const uint64_t pad_len =
            (piece_length - (f.size % piece_length)) % piece_length;
        if (pad_len > 0) {
            v1_files += 'd';
            appendKey(v1_files, "attr");
            appendString(v1_files, "p");
            appendKey(v1_files, "length");
            appendInt(v1_files, pad_len);
            appendKey(v1_files, "path");
            v1_files += 'l';
            appendString(v1_files, ".pad");
            appendString(v1_files, std::to_string(pad_len));
            v1_files += 'e';
            v1_files += 'e';
        }
    }
    if (!reader.allVerified()) {
        error = "not all collection blocks were verified";
        return false;
    }

    std::string file_tree;
    encodeFileTreeDir(tree_root, file_tree);
    std::string piece_layers_benc;
    piece_layers_benc += 'd';
    for (const auto &kv : piece_layers) {
        appendString(piece_layers_benc, kv.first);
        appendString(piece_layers_benc, kv.second);
    }
    piece_layers_benc += 'e';

    std::string info;
    if (format == "hybrid") {
        info += 'd';
        appendKey(info, "file tree");
        info += file_tree;
        appendKey(info, "files");
        info += 'l';
        info += v1_files;
        info += 'e';
        appendKey(info, "meta version");
        appendInt(info, 2);
        appendKey(info, "name");
        appendString(info, torrent_name);
        appendKey(info, "piece length");
        appendInt(info, piece_length);
        appendKey(info, "pieces");
        appendString(info, v1_pieces);
        info += 'e';
    } else {
        info += 'd';
        appendKey(info, "file tree");
        info += file_tree;
        appendKey(info, "meta version");
        appendInt(info, 2);
        appendKey(info, "name");
        appendString(info, torrent_name);
        appendKey(info, "piece length");
        appendInt(info, piece_length);
        info += 'e';
    }

    uint8_t v2_hash[32];
    sha256Bytes(info.data(), info.size(), v2_hash);
    std::string v2_hex = toHex(v2_hash, 32);
    out.format = format;
    out.infohash_v2 = v2_hex;
    if (format == "hybrid") {
        uint8_t v1_hash[20];
        p2pp_sha1(reinterpret_cast<const unsigned char *>(info.data()),
                  info.size(), v1_hash);
        out.infohash_v1 = toHex(v1_hash, 20);
        out.infohash = out.infohash_v1;
        out.piece_count = v1_piece_count;
    } else {
        out.infohash = out.infohash_v2;
        out.piece_count = v2_piece_count;
    }
    out.torrent_name = torrent_name;
    out.webseeds.push_back(webseed_url);
    out.piece_length = piece_length;
    const std::string comment =
        "Peeria public collection " + manifest.id +
        " (signed manifest; SHA-256 Merkle root " + manifest.infohash + ")";
    if (!buildWebseededTorrentOuter(info, webseed_url, comment,
                                    &piece_layers_benc, out.torrent_bytes,
                                    error))
        return false;
    out.magnet = buildMagnetFor(out, torrent_name, webseed_url);
    return true;
}

bool buildSelectedFileMagnet(
    const CollectionManifest &manifest,
    const PublicCollectionTorrent &torrent,
    const std::vector<std::string> &files,
    std::string &magnet_out,
    std::vector<uint64_t> &indices_out,
    std::string &error)
{
    error.clear();
    magnet_out.clear();
    indices_out.clear();
    if (torrent.format != "v1" && torrent.format != "hybrid") {
        error = "selected-file magnets require a v1 or hybrid public export";
        return false;
    }
    if (files.empty()) {
        error = "selected-file magnet requires at least one file";
        return false;
    }
    if (torrent.piece_length == 0) {
        error = "torrent mapping is missing";
        return false;
    }
    std::map<std::string, uint64_t> file_indices;
    uint64_t index = 0;
    for (const CollectionFile &f : manifest.files) {
        file_indices[f.path] = index;
        ++index;
        if (torrent.format == "hybrid" &&
            (f.size % torrent.piece_length) != 0)
            ++index; /* BEP-47 padding file occupies an index */
    }
    std::set<uint64_t> selected;
    for (const std::string &requested : files) {
        auto it = file_indices.find(requested);
        if (it == file_indices.end()) {
            error = "selected file is not part of the collection: " + requested;
            return false;
        }
        selected.insert(it->second);
    }
    std::vector<uint64_t> sorted(selected.begin(), selected.end());
    std::string so;
    for (size_t i = 0; i < sorted.size();) {
        size_t j = i;
        while (j + 1 < sorted.size() && sorted[j + 1] == sorted[j] + 1)
            ++j;
        if (!so.empty())
            so += ",";
        if (j == i) {
            so += std::to_string(sorted[i]);
        } else {
            so += std::to_string(sorted[i]) + "-" +
                  std::to_string(sorted[j]);
        }
        i = j + 1;
    }
    if (torrent.magnet.empty()) {
        error = "torrent magnet is missing";
        return false;
    }
    magnet_out = torrent.magnet + "&so=" + so;
    indices_out = std::move(sorted);
    return true;
}

} // namespace catalog
} // namespace peeria
