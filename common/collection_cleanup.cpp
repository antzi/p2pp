#include "collection_cleanup.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <system_error>

namespace peeria {
namespace catalog {

namespace {

bool pathWithin(const std::filesystem::path &path,
                const std::filesystem::path &root)
{
    auto it = root.begin();
    auto pit = path.begin();
    for (; it != root.end(); ++it, ++pit) {
        if (it->empty())
            continue;
        if (pit == path.end() || *pit != *it)
            return false;
    }
    return true;
}

} // namespace

bool buildCollectionCleanupPlan(
    const CatalogStore &store, uint64_t now, uint64_t min_age_seconds,
    size_t max_collections,
    const std::function<bool(const std::string &)> &is_busy,
    CollectionCleanupPlan &plan, std::string &error)
{
    error.clear();
    plan = CollectionCleanupPlan();
    if (max_collections == 0)
        max_collections = 256;
    if (max_collections > 4096)
        max_collections = 4096;
    std::vector<CollectionMeta> metas;
    if (!store.listAllCollections(max_collections, metas, error))
        return false;
    for (const CollectionMeta &meta : metas) {
        if (is_busy && is_busy(meta.id)) {
            ++plan.skipped_busy;
            continue;
        }
        CollectionReferences refs;
        if (!store.getCollectionReferences(meta.id, refs, error))
            return false;
        if (refs.referenced()) {
            ++plan.skipped_referenced;
            continue;
        }
        const uint64_t created = meta.received_at != 0 ? meta.received_at
                                                       : meta.ts;
        const uint64_t age = now > created ? now - created : 0;
        if (age < min_age_seconds) {
            ++plan.skipped_recent;
            continue;
        }
        uint64_t bytes = 0;
        if (!store.collectionPresentBytes(meta.id, bytes, error))
            return false;
        CollectionCleanupCandidate candidate;
        candidate.meta = meta;
        candidate.present_bytes = bytes;
        candidate.age_seconds = age;
        plan.collection_bytes += bytes;
        plan.candidates.push_back(std::move(candidate));
    }
    return true;
}

bool cleanupOrphanSanitizedFiles(
    const CatalogStore &store, const std::string &data_dir, uint64_t now,
    uint64_t min_age_seconds, bool dry_run,
    const std::set<std::string> &ignoring_collection_ids, size_t max_files,
    uint64_t &file_count, uint64_t &byte_count, std::string &error)
{
    error.clear();
    file_count = 0;
    byte_count = 0;
    if (data_dir.empty())
        return true;
    if (max_files == 0)
        max_files = 4096;
    std::error_code ec;
    const std::filesystem::path root_path =
        std::filesystem::path(data_dir) / "sanitized_media";
    const std::filesystem::path root =
        std::filesystem::weakly_canonical(root_path, ec);
    if (ec)
        return true;
    if (!std::filesystem::is_directory(root, ec) || ec) {
        ec.clear();
        return true;
    }

    std::set<std::string> referenced;
    std::vector<CollectionMeta> metas;
    if (!store.listAllCollections(4096, metas, error))
        return false;
    for (const CollectionMeta &meta : metas) {
        if (ignoring_collection_ids.count(meta.id))
            continue;
        std::map<std::string, std::string> sources;
        if (!store.getCollectionSources(meta.id, sources, error))
            return false;
        for (const auto &kv : sources) {
            if (kv.second.empty())
                continue;
            std::error_code sec;
            const std::filesystem::path src =
                std::filesystem::weakly_canonical(kv.second, sec);
            if (sec)
                continue;
            if (!pathWithin(src, root))
                continue;
            referenced.insert(src.string());
        }
    }

    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    std::filesystem::recursive_directory_iterator end;
    if (ec) {
        error = "cannot scan sanitized media directory: " + ec.message();
        return false;
    }
    while (it != end && file_count < max_files) {
        const std::filesystem::directory_entry entry = *it;
        it.increment(ec);
        if (ec) {
            ec.clear();
            continue;
        }
        std::error_code sec;
        const std::filesystem::file_status status = entry.symlink_status(sec);
        if (sec || !std::filesystem::is_regular_file(status))
            continue;
        const std::filesystem::path path =
            std::filesystem::weakly_canonical(entry.path(), sec);
        if (sec || !pathWithin(path, root))
            continue;
        if (referenced.count(path.string()))
            continue;
        const auto sys_now = std::chrono::system_clock::now();
        const auto file_now =
            std::filesystem::file_time_type::clock::now();
        const auto mtime_file = std::filesystem::last_write_time(entry.path(),
                                                                 sec);
        if (sec)
            continue;
        const auto mtime_sys =
            sys_now +
            std::chrono::duration_cast<std::chrono::system_clock::duration>(
                mtime_file - file_now);
        const int64_t mtime = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(
                mtime_sys.time_since_epoch())
                .count());
        uint64_t age = 0;
        if (mtime > 0 && now > static_cast<uint64_t>(mtime))
            age = now - static_cast<uint64_t>(mtime);
        if (age < min_age_seconds)
            continue;
        const uint64_t size = static_cast<uint64_t>(
            std::filesystem::file_size(entry.path(), sec));
        if (sec)
            continue;
        if (!dry_run) {
            std::filesystem::remove(entry.path(), sec);
            if (sec)
                continue;
        }
        ++file_count;
        byte_count += size;
    }
    return true;
}

} // namespace catalog
} // namespace peeria
