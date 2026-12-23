#ifndef PEERIA_COMMON_CATALOG_STORE_H
#define PEERIA_COMMON_CATALOG_STORE_H

#include "collection.h"
#include "feed.h"
#include "post_activity.h"

#include <cstdint>
#include <mutex>
#include <map>
#include <string>
#include <vector>

struct sqlite3;

namespace peeria {
namespace catalog {

struct FeedHead {
    std::string author;
    uint64_t head_seq = 0;
    std::string head_segment;
    uint64_t next_seq = 0;
    uint64_t updated_at = 0;
};

struct SegmentMeta {
    std::string id;
    std::string author;
    uint64_t first_seq = 0;
    uint64_t last_seq = 0;
    std::string prev_hash;
    uint64_t created_at = 0;
    uint64_t size = 0;
    uint64_t received_at = 0;
};

struct CollectionMeta {
    std::string id;
    std::string author;
    std::string infohash;
    std::string title;
    uint64_t ts = 0;
    uint64_t block_size = 0;
    uint64_t total_size = 0;
    size_t file_count = 0;
    uint64_t received_at = 0;
};

struct FeedCursor {
    bool valid = false;
    uint64_t ts = 0;
    std::string id;
};

struct PendingEntry {
    FeedEntry entry;
    std::string raw;
    uint64_t created_at = 0;
};

struct StoredPostActivity {
    PostActivity activity;
    std::string raw;
};

/* Persistent SQLite catalog: append-only feed segments/entries and immutable
   signed collection manifests. Independent of the active transfer table. */
class CatalogStore {
public:
    explicit CatalogStore(const std::string &path);
    ~CatalogStore();

    CatalogStore(const CatalogStore &) = delete;
    CatalogStore &operator=(const CatalogStore &) = delete;

    bool ok() const { return m_db != nullptr && m_init_ok; }
    const std::string &error() const { return m_error; }

    /* Reserve the next author-local feed sequence number. */
    bool allocateSeq(const std::string &author, uint64_t &out_seq,
                     std::string &error);

    bool head(const std::string &author, FeedHead &out, std::string &error) const;
    bool listFeeds(size_t limit, std::vector<FeedHead> &out,
                   std::string &error) const;

    /* Verify and append a contiguous signed feed segment + its entries. */
    bool addSegment(const FeedSegment &segment, uint64_t now,
                    std::string &error);
    bool importSegmentRaw(const std::string &raw, uint64_t now,
                          FeedSegment *parsed, std::string &error);

    bool getSegmentRaw(const std::string &id, std::string &raw,
                       std::string &error) const;
    bool getSegmentMeta(const std::string &id, SegmentMeta &out,
                        std::string &error) const;
    bool listSegments(const std::string &author,
                      std::vector<SegmentMeta> &out, std::string &error) const;

    bool getEntry(const std::string &author, uint64_t seq, FeedEntry &out,
                  std::string &error) const;
    bool getEntryById(const std::string &id, FeedEntry &out,
                      std::string &error) const;
    bool latestEntryOfKind(const std::string &author, const std::string &kind,
                           FeedEntry &out, std::string &error) const;
    bool entriesAfter(const std::string &author, uint64_t after_seq,
                      size_t limit, std::vector<FeedEntry> &out,
                      std::string &error) const;

    /* Locally signed entries waiting to be sealed into a feed segment. */
    bool addPendingEntry(const FeedEntry &entry, const std::string &raw,
                         uint64_t now, std::string &error);
    bool listPendingEntries(const std::string &author,
                            std::vector<PendingEntry> &out,
                            std::string &error) const;
    bool removePendingEntriesThrough(const std::string &author,
                                     uint64_t seq, std::string &error);

    /* Newest-first paginated feed across selected authors. */
    bool pageFeed(const std::vector<std::string> &authors, size_t limit,
                  const FeedCursor &before, std::vector<FeedEntry> &out,
                  FeedCursor &next, std::string &error) const;
    bool pageFeedKind(const std::string &kind, size_t limit,
                      const FeedCursor &before, std::vector<FeedEntry> &out,
                      FeedCursor &next, std::string &error) const;

    /* Signed post-swarm activity records (comments/reactions/assessments). */
    bool addPostActivity(const std::string &raw, uint64_t now,
                         PostActivity *parsed, bool &inserted,
                         std::string &error);
    bool getPostActivityRaw(const std::string &id, std::string &raw,
                            std::string &error) const;
    bool listPostActivity(const std::string &post_id, size_t limit,
                          std::vector<StoredPostActivity> &out,
                          std::string &error) const;
    bool recordPostActivityPeer(const std::string &post_id,
                                const std::string &peer_pk, uint64_t now,
                                std::string &error);
    bool listPostActivityPeers(const std::string &post_id,
                               std::vector<std::string> &peers,
                               std::string &error) const;

    /* Verify and store an immutable collection manifest. */
    bool addCollection(const CollectionManifest &manifest, uint64_t now,
                       std::string &error);
    bool importCollectionRaw(const std::string &raw, uint64_t now,
                             CollectionManifest *parsed, std::string &error);
    bool getCollectionRaw(const std::string &id, std::string &raw,
                          std::string &error) const;
    bool hasCollection(const std::string &id, bool &exists,
                       std::string &error) const;
    bool getCollection(const std::string &id, CollectionManifest &out,
                       std::string &error) const;
    bool listCollections(const std::string &author, size_t limit,
                         std::vector<CollectionMeta> &out,
                         std::string &error) const;
    bool listAllCollections(size_t limit, std::vector<CollectionMeta> &out,
                            std::string &error) const;
    bool collectionFiles(const std::string &id,
                         std::vector<CollectionFile> &out,
                         std::string &error) const;
    bool setCollectionBlockHashes(const std::string &id,
                                  const std::string &raw,
                                  uint64_t now, std::string &error);
    bool getCollectionBlockHashesRaw(const std::string &id, std::string &raw,
                                     std::string &error) const;
    bool getCollectionBlockHashes(const std::string &id,
                                  std::vector<std::string> &out,
                                  std::string &error) const;
    bool hasCollectionBlockHashes(const std::string &id, bool &exists,
                                  std::string &error) const;
    bool setCollectionSources(const std::string &id,
                              const std::map<std::string, std::string> &sources,
                              std::string &error);
    bool getCollectionSources(const std::string &id,
                              std::map<std::string, std::string> &out,
                              std::string &error) const;
    bool markBlockPresent(const std::string &id, uint64_t block_index,
                          std::string &error);
    bool blockPresent(const std::string &id, uint64_t block_index,
                      bool &present, std::string &error) const;
    bool countPresentBlocks(const std::string &id, uint64_t &count,
                            std::string &error) const;
    bool listPresentBlocks(const std::string &id,
                           std::vector<uint64_t> &blocks,
                           std::string &error) const;
    bool listCollectionsWithPresentBlocks(size_t limit,
                                          std::vector<std::string> &ids,
                                          std::string &error) const;
    bool clearPresentBlocks(const std::string &id, std::string &error);
    bool setCollectionPinned(const std::string &id, bool pinned,
                             uint64_t now, std::string &error);
    bool isCollectionPinned(const std::string &id, bool &pinned,
                            std::string &error) const;
    bool listPinnedCollections(std::vector<std::string> &ids,
                               std::string &error) const;
    bool countCollections(uint64_t &count, std::string &error) const;
    bool listDownloadedCollectionsWithBlocks(
        std::vector<std::pair<std::string, uint64_t>> &out,
        std::string &error) const;

private:
    bool exec(const char *sql, std::string &error);
    bool initSchema();

    sqlite3 *m_db = nullptr;
    bool m_init_ok = false;
    std::string m_error;
    mutable std::mutex m_mutex;
};

} // namespace catalog
} // namespace peeria

#endif
