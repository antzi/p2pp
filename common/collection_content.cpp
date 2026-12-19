#include "collection_content.h"
#include "catalog_protocol.h"
#include "json.h"

extern "C" {
#include "p2pp/merkle.h"
}

#include <algorithm>
#include <set>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <fcntl.h>
#include <unistd.h>

namespace peeria {
namespace catalog {

namespace {

uint64_t fileSize(const std::string &path, bool &ok)
{
    std::error_code ec;
    const auto st = std::filesystem::status(path, ec);
    if (ec || !std::filesystem::is_regular_file(st)) {
        ok = false;
        return 0;
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        ok = false;
        return 0;
    }
    ok = true;
    return static_cast<uint64_t>(size);
}

std::string baseName(const std::string &path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace

uint64_t chooseCollectionBlockSize(uint64_t total_size, uint64_t max_blocks)
{
    if (max_blocks == 0)
        max_blocks = 8192;
    static const uint64_t ladder[] = {
        256ULL * 1024,  512ULL * 1024,  1024ULL * 1024,
        2ULL * 1024 * 1024, 4ULL * 1024 * 1024, 8ULL * 1024 * 1024,
        16ULL * 1024 * 1024
    };
    if (total_size == 0)
        return ladder[0];
    for (uint64_t bs : ladder) {
        const uint64_t blocks = (total_size + bs - 1) / bs;
        if (blocks <= max_blocks)
            return bs;
    }
    return ladder[sizeof(ladder) / sizeof(ladder[0]) - 1];
}

bool buildCollectionContent(CollectionContent &out,
                            const std::vector<ContentFileSource> &sources,
                            uint64_t block_size,
                            std::string &error)
{
    error.clear();
    if (sources.empty()) {
        error = "collection content has no source files";
        return false;
    }
    if (sources.size() > 100000) {
        error = "collection has too many source files";
        return false;
    }
    CollectionManifest &manifest = out.manifest;
    if (!isHex(manifest.author, 64) || manifest.ts == 0) {
        error = "manifest author/timestamp must be set before content layout";
        return false;
    }
    std::vector<ContentFileSource> sorted = sources;
    std::sort(sorted.begin(), sorted.end(),
              [](const ContentFileSource &a, const ContentFileSource &b) {
                  return a.path < b.path;
              });
    std::vector<uint64_t> source_sizes;
    uint64_t total = 0;
    manifest.files.clear();
    for (const ContentFileSource &src : sorted) {
        if (!isSafeCollectionPath(src.path)) {
            error = "unsafe collection path: " + src.path;
            return false;
        }
        bool ok = false;
        uint64_t size = fileSize(src.source_path, ok);
        if (!ok || size == 0) {
            error = "source file is missing, not regular or empty: " +
                    src.source_path;
            return false;
        }
        if (total > UINT64_MAX - size) {
            error = "collection content size overflow";
            return false;
        }
        total += size;
        source_sizes.push_back(size);
        CollectionFile f;
        f.path = src.path;
        f.name = baseName(src.path);
        f.size = size;
        f.mime = src.mime.empty() ? "application/octet-stream" : src.mime;
        f.kind = src.kind.empty() ? "file" : src.kind;
        manifest.files.push_back(std::move(f));
    }
    if (block_size == 0)
        block_size = chooseCollectionBlockSize(total);
    manifest.block_size = block_size;
    if (!layoutCollectionFiles(manifest, error))
        return false;
    if (manifest.files.size() != sorted.size()) {
        error = "collection file layout mismatch";
        return false;
    }
    const uint64_t block_count =
        (manifest.total_size + block_size - 1) / block_size;
    if (block_count == 0 || block_count > 1000000) {
        error = "collection block count is invalid";
        return false;
    }

    std::vector<uint8_t> leaf_bytes;
    leaf_bytes.reserve(static_cast<size_t>(block_count) * 32);
    out.block_hashes.clear();
    out.block_hashes.reserve(static_cast<size_t>(block_count));

    std::vector<uint8_t> block;
    block.reserve(static_cast<size_t>(block_size));
    auto flush_block = [&]() -> bool {
        if (block.empty())
            return true;
        uint8_t hash[32];
        if (p2pp_merkle_hash_block(block.data(), block.size(), hash) != 0) {
            error = "failed to hash collection block";
            return false;
        }
        leaf_bytes.insert(leaf_bytes.end(), hash, hash + 32);
        out.block_hashes.push_back(toHex(hash, 32));
        block.clear();
        return true;
    };

    for (size_t i = 0; i < sorted.size(); ++i) {
        std::ifstream in(sorted[i].source_path, std::ios::binary);
        if (!in) {
            error = "cannot open source file: " + sorted[i].source_path;
            return false;
        }
        uint64_t remaining = source_sizes[i];
        std::vector<char> buf(64 * 1024);
        while (remaining > 0) {
            const size_t want = static_cast<size_t>(
                std::min<uint64_t>(remaining, buf.size()));
            in.read(buf.data(), static_cast<std::streamsize>(want));
            if (!in || static_cast<size_t>(in.gcount()) != want) {
                error = "short read from source file: " + sorted[i].source_path;
                return false;
            }
            remaining -= want;
            size_t offset = 0;
            while (offset < want) {
                const size_t space = static_cast<size_t>(block_size) - block.size();
                const size_t take = std::min(space, want - offset);
                block.insert(block.end(), buf.data() + offset,
                             buf.data() + offset + take);
                offset += take;
                if (block.size() == block_size) {
                    if (!flush_block())
                        return false;
                }
            }
        }
    }
    if (!block.empty() && !flush_block())
        return false;
    if (out.block_hashes.size() != block_count) {
        error = "collection block count mismatch";
        return false;
    }
    uint8_t root[32];
    if (p2pp_merkle_root(leaf_bytes.data(), block_count, root) != 0) {
        error = "failed to compute collection Merkle root";
        return false;
    }
    manifest.infohash = toHex(root, 32);
    out.block_hashes.reserve(static_cast<size_t>(block_count));
    return true;
}

bool verifyCollectionContent(const CollectionContent &content,
                             std::string &error)
{
    error.clear();
    const CollectionManifest &manifest = content.manifest;
    if (!validateCollectionFiles(manifest, error))
        return false;
    if (manifest.block_size == 0) {
        error = "collection block_size is zero";
        return false;
    }
    const uint64_t expected_blocks =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    if (content.block_hashes.size() != expected_blocks) {
        error = "collection block hash count does not match manifest";
        return false;
    }
    if (!isHex(manifest.infohash, 64)) {
        error = "collection infohash must be a 32-byte Merkle root";
        return false;
    }
    uint8_t root[32];
    if (!fromHex(manifest.infohash, root, 32)) {
        error = "invalid collection root hex";
        return false;
    }
    std::vector<uint8_t> leaves(static_cast<size_t>(expected_blocks) * 32);
    for (size_t i = 0; i < content.block_hashes.size(); ++i) {
        if (!isHex(content.block_hashes[i], 64) ||
            !fromHex(content.block_hashes[i], leaves.data() + i * 32, 32)) {
            error = "invalid block hash in collection content";
            return false;
        }
    }
    uint8_t computed[32];
    if (p2pp_merkle_root(leaves.data(), expected_blocks, computed) != 0 ||
        std::memcmp(computed, root, 32) != 0) {
        error = "collection block hashes do not match Merkle root";
        return false;
    }
    return true;
}

bool verifyCollectionBlock(const CollectionContent &content,
                           uint64_t block_index,
                           const uint8_t *data,
                           size_t len,
                           std::string &error)
{
    error.clear();
    if (!data && len > 0) {
        error = "missing block data";
        return false;
    }
    if (!verifyCollectionContent(content, error))
        return false;
    if (block_index >= content.block_hashes.size()) {
        error = "block index out of range";
        return false;
    }
    const CollectionManifest &manifest = content.manifest;
    const uint64_t offset = block_index * manifest.block_size;
    const uint64_t remaining = manifest.total_size - offset;
    const size_t expected_len = static_cast<size_t>(
        std::min<uint64_t>(manifest.block_size, remaining));
    if (len != expected_len) {
        error = "block length mismatch";
        return false;
    }
    uint8_t leaf[32];
    if (p2pp_merkle_hash_block(data, len, leaf) != 0) {
        error = "failed to hash block";
        return false;
    }
    const size_t n = content.block_hashes.size();
    std::vector<uint8_t> leaves(n * 32);
    for (size_t i = 0; i < n; ++i)
        if (!fromHex(content.block_hashes[i], leaves.data() + i * 32, 32)) {
            error = "invalid leaf hash";
            return false;
        }
    uint8_t proof[64 * 32];
    size_t proof_count = 0;
    if (p2pp_merkle_proof(leaves.data(), n, static_cast<size_t>(block_index),
                          proof, 64, &proof_count) != 0) {
        error = "failed to build block proof";
        return false;
    }
    uint8_t expected_leaf[32];
    if (!fromHex(content.block_hashes[static_cast<size_t>(block_index)],
                 expected_leaf, 32) ||
        std::memcmp(expected_leaf, leaf, 32) != 0) {
        error = "block hash does not match collection index";
        return false;
    }
    uint8_t root[32];
    if (!fromHex(manifest.infohash, root, 32) ||
        p2pp_merkle_verify(root, leaf, static_cast<size_t>(block_index), n,
                           proof, proof_count) != 0) {
        error = "block Merkle proof does not match collection root";
        return false;
    }
    return true;
}

bool readCollectionBlock(const CollectionManifest &manifest,
                         const std::map<std::string, std::string> &actual_paths,
                         uint64_t block_index, std::vector<uint8_t> &out,
                         std::string &error)
{
    error.clear();
    out.clear();
    if (manifest.block_size == 0 || manifest.total_size == 0) {
        error = "collection has invalid layout";
        return false;
    }
    const uint64_t block_count =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    if (block_index >= block_count) {
        error = "block index out of range";
        return false;
    }
    const uint64_t start = block_index * manifest.block_size;
    const uint64_t expected_len = std::min<uint64_t>(
        manifest.block_size, manifest.total_size - start);
    out.reserve(static_cast<size_t>(expected_len));
    uint64_t cursor = start;
    const uint64_t end = start + expected_len;
    for (const CollectionFile &f : manifest.files) {
        if (cursor >= end)
            break;
        const uint64_t file_start = f.offset;
        const uint64_t file_end = f.offset + f.size;
        if (file_end <= cursor)
            continue;
        if (file_start >= end)
            break;
        auto it = actual_paths.find(f.path);
        if (it == actual_paths.end() || it->second.empty()) {
            error = "missing local path for collection file " + f.path;
            return false;
        }
        const uint64_t read_start = std::max(cursor, file_start);
        const uint64_t read_end = std::min(end, file_end);
        const uint64_t len = read_end - read_start;
        std::ifstream in(it->second, std::ios::binary);
        if (!in) {
            error = "cannot open collection source file: " + it->second;
            return false;
        }
        in.seekg(static_cast<std::streamoff>(read_start - file_start));
        if (!in) {
            error = "cannot seek collection source file";
            return false;
        }
        std::vector<char> buf(static_cast<size_t>(len));
        in.read(buf.data(), static_cast<std::streamsize>(len));
        if (!in || static_cast<uint64_t>(in.gcount()) != len) {
            error = "short read from collection source file";
            return false;
        }
        out.insert(out.end(), buf.begin(), buf.end());
        cursor = read_end;
    }
    if (out.size() != expected_len) {
        error = "collection block read size mismatch";
        return false;
    }
    return true;
}

bool writeCollectionBlock(const CollectionManifest &manifest,
                          const std::string &root_dir, uint64_t block_index,
                          const uint8_t *data, size_t len, std::string &error)
{
    error.clear();
    if (!data && len > 0) {
        error = "missing block data";
        return false;
    }
    if (manifest.block_size == 0 || manifest.total_size == 0) {
        error = "collection has invalid layout";
        return false;
    }
    const uint64_t block_count =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    if (block_index >= block_count) {
        error = "block index out of range";
        return false;
    }
    const uint64_t start = block_index * manifest.block_size;
    const uint64_t expected_len = std::min<uint64_t>(
        manifest.block_size, manifest.total_size - start);
    if (len != expected_len) {
        error = "block length mismatch";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::path(root_dir);
    std::filesystem::create_directories(root, ec);
    if (ec) {
        error = "cannot create collection root: " + ec.message();
        return false;
    }
    uint64_t cursor = start;
    size_t written = 0;
    const uint64_t end = start + len;
    for (const CollectionFile &f : manifest.files) {
        if (cursor >= end)
            break;
        const uint64_t file_start = f.offset;
        const uint64_t file_end = f.offset + f.size;
        if (file_end <= cursor)
            continue;
        if (file_start >= end)
            break;
        if (!isSafeCollectionPath(f.path)) {
            error = "unsafe collection file path";
            return false;
        }
        const std::filesystem::path target = root / f.path;
        std::filesystem::path parent = target.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                error = "cannot create collection directory: " + ec.message();
                return false;
            }
        }
        const uint64_t write_start = std::max(cursor, file_start);
        const uint64_t write_end = std::min(end, file_end);
        const uint64_t chunk_len = write_end - write_start;
        const int fd = ::open(target.c_str(), O_CREAT | O_RDWR, 0644);
        if (fd < 0) {
            error = "cannot open collection target file: " + target.string();
            return false;
        }
        if (::ftruncate(fd, static_cast<off_t>(f.size)) != 0) {
            ::close(fd);
            error = "cannot size collection target file";
            return false;
        }
        const ssize_t n = ::pwrite(
            fd, data + written, static_cast<size_t>(chunk_len),
            static_cast<off_t>(write_start - file_start));
        ::close(fd);
        if (n < 0 || static_cast<uint64_t>(n) != chunk_len) {
            error = "cannot write collection block";
            return false;
        }
        written += static_cast<size_t>(chunk_len);
        cursor = write_end;
    }
    if (written != len) {
        error = "collection block write size mismatch";
        return false;
    }
    return true;
}

bool collectionBlocksForFiles(const CollectionManifest &manifest,
                              const std::vector<std::string> &files,
                              std::vector<uint64_t> &out_blocks,
                              std::string &error)
{
    error.clear();
    out_blocks.clear();
    std::set<uint64_t> blocks;
    auto add_file = [&](const CollectionFile &f) {
        for (uint64_t b = f.block_start; b <= f.block_end; ++b)
            blocks.insert(b);
    };
    if (files.empty()) {
        for (const CollectionFile &f : manifest.files)
            add_file(f);
    } else {
        for (const std::string &wanted : files) {
            const CollectionFile *found = nullptr;
            for (const CollectionFile &f : manifest.files) {
                if (f.path == wanted) {
                    found = &f;
                    break;
                }
            }
            if (!found) {
                error = "collection file not found: " + wanted;
                return false;
            }
            add_file(*found);
        }
    }
    out_blocks.assign(blocks.begin(), blocks.end());
    return true;
}

std::string buildCollectionBlockHashesJson(const CollectionContent &content)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"collection_blocks\",\"collection\":"
        << json::quote(content.manifest.id) << ",\"blocks\":[";
    for (size_t i = 0; i < content.block_hashes.size(); ++i) {
        if (i) out << ",";
        out << json::quote(content.block_hashes[i]);
    }
    out << "]}\n";
    return out.str();
}

bool parseCollectionBlockHashesJson(const std::string &raw,
                                    std::string &collection_id,
                                    std::vector<std::string> &out,
                                    std::string &error)
{
    error.clear();
    out.clear();
    collection_id.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject() ||
        root.getInt("v", 0) != 1 ||
        root.getString("type", "") != "collection_blocks") {
        error = "invalid collection block-hash JSON";
        return false;
    }
    collection_id = root.getString("collection", "");
    if (!isHex(collection_id, 64)) {
        error = "collection block-hash JSON has invalid collection id";
        return false;
    }
    const json::Value *blocks = root.get("blocks");
    if (!blocks || !blocks->isArray()) {
        error = "collection block list missing";
        return false;
    }
    for (const json::Value &v : blocks->array) {
        if (!v.isString() || !isHex(v.string, 64)) {
            error = "invalid collection block hash";
            return false;
        }
        out.push_back(v.string);
    }
    return true;
}

bool parseCollectionBlockHashesJson(const std::string &raw,
                                    std::vector<std::string> &out,
                                    std::string &error)
{
    std::string ignored;
    return parseCollectionBlockHashesJson(raw, ignored, out, error);
}

} // namespace catalog
} // namespace peeria
