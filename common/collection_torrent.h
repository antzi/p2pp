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
    std::string format; /* "v1", "v2" or "hybrid" */
    std::string torrent_name;
    std::string infohash; /* primary infohash: v1 when present, else v2 */
    std::string infohash_v1; /* 40-char SHA-1 hex when v1 or hybrid */
    std::string infohash_v2; /* 64-char SHA-256 hex when v2 or hybrid */
    std::string magnet;
    std::vector<std::string> webseeds;
    std::string torrent_bytes;
    uint64_t piece_length = 0;
    uint64_t piece_count = 0;
};

/* Deterministic torrent info.name derived from the immutable collection id. */
std::string publicCollectionTorrentName(const CollectionManifest &manifest);

/* Read and decode one collection block. The callback is expected to return
   block bytes only when the local files are complete; the builders separately
   check the block length and SHA-256 leaf against the signed collection
   content. */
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

/* Build a v1, v2 (BEP-52) or hybrid (BEP-52 + BEP-47 padding) public
   collection torrent. Hybrid and v2 align every file to a piece boundary,
   build per-file SHA-256 Merkle trees with 16 KiB leaves, include `piece
   layers` for files larger than one piece, and embed both infohashes in the
   magnet link for hybrid torrents. The signed collection manifest remains
   authoritative: every collection block is verified before hashing. */
bool buildPublicCollectionTorrentWithFormat(
    const CollectionManifest &manifest,
    const CollectionContent &content,
    const std::string &webseed_url,
    const PublicCollectionBlockReader &read_block,
    const std::string &format,
    PublicCollectionTorrent &out,
    std::string &error);

/* Add a BEP-53 `so=` select-only index list for the requested manifest file
   paths. Supported for v1 and hybrid torrents (where real file indices are
   known). */
bool buildSelectedFileMagnet(
    const CollectionManifest &manifest,
    const PublicCollectionTorrent &torrent,
    const std::vector<std::string> &files,
    std::string &magnet_out,
    std::vector<uint64_t> &indices_out,
    std::string &error);

} // namespace catalog
} // namespace peeria

#endif
