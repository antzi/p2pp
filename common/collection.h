#ifndef PEERIA_COMMON_COLLECTION_H
#define PEERIA_COMMON_COLLECTION_H

#include "catalog_protocol.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct CollectionFile {
    std::string path;
    std::string name;
    uint64_t size = 0;
    std::string mime;
    std::string kind;
    uint64_t offset = 0;
    uint64_t block_start = 0;
    uint64_t block_end = 0;
};

struct CollectionManifest {
    int version = 1;
    std::string id;
    std::string author;
    uint64_t ts = 0;
    std::string title;
    std::string infohash;
    uint64_t block_size = 0;
    uint64_t total_size = 0;
    std::vector<CollectionFile> files;
    AuthFields auth;
};

/* Relative, normalized collection path validation. */
bool isSafeCollectionPath(const std::string &path);

/* Validate manifest/host-supplied MIME text (no CR/LF/control characters). */
bool isValidMimeString(const std::string &mime);

/* Return a fixed, allowlisted Content-Type for inline rendering of collection
   files. Anything that could execute active content (HTML, SVG, JS, PDF,...)
   becomes application/octet-stream so it must be downloaded instead. */
std::string safeInlineContentType(const std::string &mime);

bool validateCollectionFiles(const CollectionManifest &manifest,
                             std::string &error);

/* Compute file offsets/blocks from paths, sizes and block_size. */
bool layoutCollectionFiles(CollectionManifest &manifest, std::string &error);

std::string collectionPayload(const CollectionManifest &manifest);
std::string computeCollectionId(const CollectionManifest &manifest);

bool prepareCollectionManifest(CollectionManifest &manifest,
                               std::string &signing_bytes,
                               std::string &error);
bool buildCollectionManifest(CollectionManifest &manifest,
                             const uint8_t signing_sk[64],
                             uint64_t now,
                             std::string &error);

std::string buildCollectionJson(const CollectionManifest &manifest);
bool parseCollectionJson(const std::string &raw,
                         CollectionManifest &out,
                         std::string &error);

bool verifyCollectionManifest(const CollectionManifest &manifest,
                              uint64_t now,
                              uint64_t skew_seconds,
                              const char *required_capability,
                              std::string &error);

/* Default capability required to publish a collection. */
const char *collectionPublishCapability();

} // namespace catalog
} // namespace peeria

#endif
