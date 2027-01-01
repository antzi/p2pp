#include "collection_torrent.h"
#include "catalog_protocol.h"

extern "C" {
#include "p2pp/merkle.h"
}

#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>

namespace peeria {
namespace catalog {

namespace {

bool sha1Bytes(const void *data, size_t len, uint8_t out[20])
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx)
        return false;
    unsigned int out_len = 0;
    const bool ok =
        EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr) == 1 &&
        EVP_DigestUpdate(ctx, data ? data : "", len) == 1 &&
        EVP_DigestFinal_ex(ctx, out, &out_len) == 1 &&
        out_len == 20;
    EVP_MD_CTX_free(ctx);
    return ok;
}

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
    const uint64_t piece_count = content.block_hashes.size();
    if (piece_count == 0 ||
        piece_count != (manifest.total_size + piece_length - 1) / piece_length) {
        error = "collection block count does not match manifest";
        return false;
    }

    std::string pieces;
    pieces.reserve(static_cast<size_t>(piece_count) * 20);
    for (uint64_t block = 0; block < piece_count; ++block) {
        const uint64_t offset = block * piece_length;
        const uint64_t expected_len = std::min<uint64_t>(
            piece_length, manifest.total_size - offset);
        std::vector<uint8_t> data;
        std::string read_error;
        if (!read_block(block, data, read_error)) {
            error = read_error.empty()
                        ? "cannot read collection block " + std::to_string(block)
                        : read_error;
            return false;
        }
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
        if (!fromHex(content.block_hashes[static_cast<size_t>(block)],
                     expected_leaf, 32) ||
            std::memcmp(leaf, expected_leaf, 32) != 0) {
            error = "collection block failed signed manifest verification at " +
                    std::to_string(block);
            return false;
        }
        uint8_t sha1[20];
        if (!sha1Bytes(data.data(), data.size(), sha1)) {
            error = "failed to compute SHA-1 for collection piece " +
                    std::to_string(block);
            return false;
        }
        pieces.append(reinterpret_cast<const char *>(sha1), 20);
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
    if (!sha1Bytes(info.data(), info.size(), info_hash)) {
        error = "failed to compute torrent infohash";
        return false;
    }
    out.infohash = toHex(info_hash, 20);

    const std::string comment =
        "Peeria public collection " + manifest.id +
        " (signed manifest; SHA-256 Merkle root " + manifest.infohash + ")";
    std::string outer;
    outer.reserve(info.size() + webseed_url.size() + comment.size() + 128);
    outer += 'd';
    appendKey(outer, "comment");
    appendString(outer, comment);
    appendKey(outer, "created by");
    appendString(outer, "Peeria Node");
    appendKey(outer, "info");
    outer += info;
    appendKey(outer, "url-list");
    outer += 'l';
    appendString(outer, webseed_url);
    outer += 'e';
    outer += 'e';

    out.torrent_name = torrent_name;
    out.webseeds.push_back(webseed_url);
    out.torrent_bytes = std::move(outer);
    out.piece_length = piece_length;
    out.piece_count = piece_count;
    out.magnet = "magnet:?xt=urn:btih:" + out.infohash +
                 "&dn=" + percentEncode(torrent_name) +
                 "&ws=" + percentEncode(webseed_url);
    return true;
}

} // namespace catalog
} // namespace peeria
