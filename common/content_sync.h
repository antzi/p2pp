#ifndef PEERIA_COMMON_CONTENT_SYNC_H
#define PEERIA_COMMON_CONTENT_SYNC_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace peeria {
namespace catalog {

constexpr size_t kContentChunkSize = 128 * 1024;
constexpr size_t kMaxContentFrameBytes = 512 * 1024;
constexpr uint64_t kMaxContentBlockBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxContentBlockIndex = 10000000ULL;
constexpr size_t kMaxHaveRanges = 1024;

enum class ContentMessageType {
    WantBlock,
    BlockChunk,
    BlockUnavailable,
    HaveBlocks,
    DropBlocks,
    WantProviders,
    Providers,
};

struct ContentProvider {
    std::string pk;       /* provider identity, 64 hex */
    std::string endpoint; /* optional "host:port" hint */
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
};

struct ContentMessage {
    int version = 1;
    ContentMessageType type = ContentMessageType::WantBlock;
    std::string collection;
    uint64_t block = 0;
    uint64_t offset = 0;
    uint64_t total_len = 0;
    std::string data;

    /* HaveBlocks / DropBlocks: inclusive block ranges, sorted and disjoint.
       DropBlocks announces that the sender no longer holds/serves these
       blocks (the content-protocol equivalent of BEP-54 don't-have). */
    std::vector<std::pair<uint64_t, uint64_t>> ranges;

    /* Providers: provider hints for a collection. */
    std::vector<ContentProvider> providers;
};

const char *contentMessageTypeName(ContentMessageType type);
bool contentMessageTypeFromName(const std::string &name,
                                ContentMessageType &out);

bool encodeContentMessage(const ContentMessage &message, std::string &out,
                          std::string &error);
bool decodeContentMessage(const std::string &raw, ContentMessage &out,
                          std::string &error);

/* Compress sorted block indices into inclusive ranges; helpers for HaveBlocks. */
std::vector<std::pair<uint64_t, uint64_t>> compressBlockRanges(
    const std::vector<uint64_t> &sorted_blocks);
bool contentRangesContain(
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges, uint64_t block);
bool contentRangesOverlap(
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
    uint64_t start, uint64_t end);
/* Subtract dropped inclusive ranges from existing sorted/disjoint ranges. */
std::vector<std::pair<uint64_t, uint64_t>> subtractBlockRanges(
    const std::vector<std::pair<uint64_t, uint64_t>> &existing,
    const std::vector<std::pair<uint64_t, uint64_t>> &dropped);

/* Assemble an incoming block from sequential chunks. */
struct BlockAssembly {
    std::string collection;
    uint64_t block = 0;
    uint64_t total_len = 0;
    std::vector<uint8_t> data;
    bool started = false;

    bool addChunk(uint64_t offset, uint64_t total, const std::string &chunk,
                  bool &complete, std::string &error);
    bool complete() const { return started && data.size() == total_len; }
};

} // namespace catalog
} // namespace peeria

#endif
