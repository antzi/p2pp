#ifndef PEERIA_COMMON_CONTENT_SYNC_H
#define PEERIA_COMMON_CONTENT_SYNC_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

constexpr size_t kContentChunkSize = 128 * 1024;
constexpr size_t kMaxContentFrameBytes = 512 * 1024;
constexpr uint64_t kMaxContentBlockBytes = 64ULL * 1024ULL * 1024ULL;

enum class ContentMessageType {
    WantBlock,
    BlockChunk,
    BlockUnavailable,
};

struct ContentMessage {
    int version = 1;
    ContentMessageType type = ContentMessageType::WantBlock;
    std::string collection;
    uint64_t block = 0;
    uint64_t offset = 0;
    uint64_t total_len = 0;
    std::string data;
};

const char *contentMessageTypeName(ContentMessageType type);
bool contentMessageTypeFromName(const std::string &name,
                                ContentMessageType &out);

bool encodeContentMessage(const ContentMessage &message, std::string &out,
                          std::string &error);
bool decodeContentMessage(const std::string &raw, ContentMessage &out,
                          std::string &error);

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
