#ifndef PEERIA_COMMON_COLLECTION_CLEANUP_H
#define PEERIA_COMMON_COLLECTION_CLEANUP_H

#include "catalog_store.h"

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct CollectionCleanupCandidate {
    CollectionMeta meta;
    uint64_t present_bytes = 0;
    uint64_t age_seconds = 0;
};

struct CollectionCleanupPlan {
    std::vector<CollectionCleanupCandidate> candidates;
    uint64_t collection_bytes = 0;
    size_t skipped_referenced = 0;
    size_t skipped_recent = 0;
    size_t skipped_busy = 0;
};

/* Find locally held collections with no references in feed/pending entries,
   live comments, pins or public exports and older than min_age_seconds. The
   optional is_busy callback lets callers exclude collections with pending
   block requests or active streams. */
bool buildCollectionCleanupPlan(
    const CatalogStore &store, uint64_t now, uint64_t min_age_seconds,
    size_t max_collections,
    const std::function<bool(const std::string &)> &is_busy,
    CollectionCleanupPlan &plan, std::string &error);

/* Remove (or with dry_run=true count) regular files under
   <data_dir>/sanitized_media that are not referenced by any remaining
   collection source and are older than min_age_seconds. Collections in
   ignoring_collection_ids are treated as already removed so dry-run previews
   match an applied cleanup. */
bool cleanupOrphanSanitizedFiles(
    const CatalogStore &store, const std::string &data_dir, uint64_t now,
    uint64_t min_age_seconds, bool dry_run,
    const std::set<std::string> &ignoring_collection_ids, size_t max_files,
    uint64_t &file_count, uint64_t &byte_count, std::string &error);

} // namespace catalog
} // namespace peeria

#endif
