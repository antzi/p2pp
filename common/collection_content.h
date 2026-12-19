#ifndef PEERIA_COMMON_COLLECTION_CONTENT_H
#define PEERIA_COMMON_COLLECTION_CONTENT_H

#include "collection.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct ContentFileSource {
    std::string path;        /* relative path inside the collection */
    std::string source_path; /* local file on disk */
    std::string mime;
    std::string kind;
};

struct CollectionContent {
    CollectionManifest manifest;
    std::vector<std::string> block_hashes; /* 64-hex SHA-256 leaf per block */
};

/* Smallest block size from a standard ladder keeping the block count bounded. */
uint64_t chooseCollectionBlockSize(uint64_t total_size,
                                   uint64_t max_blocks = 8192);

/* Stat source files, lay out files, hash fixed-size concatenated blocks and
   compute the Merkle root into manifest.infohash. The caller supplies
   manifest.author, manifest.ts, title and auth, then signs with
   buildCollectionManifest(). */
bool buildCollectionContent(CollectionContent &out,
                            const std::vector<ContentFileSource> &sources,
                            uint64_t block_size,
                            std::string &error);

/* Validate file layout/block count and verify leaf hashes against the Merkle
   root in manifest.infohash. */
bool verifyCollectionContent(const CollectionContent &content,
                             std::string &error);

/* Verify one block's bytes against its leaf hash and the signed Merkle root. */
bool verifyCollectionBlock(const CollectionContent &content,
                           uint64_t block_index,
                           const uint8_t *data,
                           size_t len,
                           std::string &error);

std::string buildCollectionBlockHashesJson(
    const CollectionContent &content);
bool parseCollectionBlockHashesJson(const std::string &raw,
                                    std::vector<std::string> &out,
                                    std::string &error);

} // namespace catalog
} // namespace peeria

#endif
