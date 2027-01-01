#ifndef PEERIA_COMMON_COLLECTION_TORRENT_H
#define PEERIA_COMMON_COLLECTION_TORRENT_H

#include "collection_content.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

constexpr uint64_t kMinPublicTorrentPieceLength = 16ULL * 1024ULL;
constexpr uint64_t kMaxPublicTorrentPieceLength = 16ULL * 1024ULL * 1024ULL;

struct PublicCollectionTorrent {
    std::string torrent_name;
    std::string infohash; /* 40-char SHA-1 hex of canonical info dict */
    std::string magnet;
    std::vector<std::string> webseeds;
    std::string torrent_bytes;
    uint64_t piece_length = 0;
    uint64_t piece_count = 0;
};

/* Deterministic torrent info.name derived from the immutable collection id. */
std::string publicCollectionTorrentName(const CollectionManifest &manifest);

/* Read and decode one collection block. The callback is expected to return
   block bytes only when the local files are complete; buildPublicCollectionTorrent
   separately checks the block length and SHA-256 leaf against the signed
   collection content. */
using PublicCollectionBlockReader =
    std::function<bool(uint64_t block_index, std::vector<uint8_t> &out,
                       std::string &error)>;

/* Deterministically map a signed collection manifest to a standard
   BitTorrent v1 multi-file torrent with BEP-19 WebSeed metadata.

   info.piece length is manifest.block_size (must be a power of two in
   [16 KiB, 16 MiB]); each piece is one verified collection block, so
   info.pieces is the concatenated SHA-1 of each collection block in manifest
   file order. The webseed_url must be an http(s) multi-file root ending in
   '/' (clients append the torrent name and relative file path). */
bool buildPublicCollectionTorrent(
    const CollectionManifest &manifest,
    const CollectionContent &content,
    const std::string &webseed_url,
    const PublicCollectionBlockReader &read_block,
    PublicCollectionTorrent &out,
    std::string &error);

} // namespace catalog
} // namespace peeria

#endif
