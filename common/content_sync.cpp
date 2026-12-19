#include "content_sync.h"
#include "catalog_protocol.h"

extern "C" {
#include "p2pp/bencode.h"
}

namespace peeria {
namespace catalog {

namespace {

bencode_t *makeString(const std::string &s)
{
    return bencode_new_string(s.data(), s.size());
}

bool getString(const bencode_t *dict, const char *key, std::string &out)
{
    size_t len = 0;
    const char *s = bencode_dict_get_string(dict, key, &len);
    if (!s)
        return false;
    out.assign(s, len);
    return true;
}

bool getInt(const bencode_t *dict, const char *key, int64_t &out)
{
    const bencode_t *v = bencode_dict_get(dict, key);
    if (!v || v->type != BENCODE_INT)
        return false;
    out = v->u.integer;
    return true;
}

} // namespace

const char *contentMessageTypeName(ContentMessageType type)
{
    switch (type) {
    case ContentMessageType::WantBlock: return "want_block";
    case ContentMessageType::BlockChunk: return "block_chunk";
    case ContentMessageType::BlockUnavailable: return "block_unavailable";
    case ContentMessageType::HaveBlocks: return "have_blocks";
    }
    return "unknown";
}

bool contentMessageTypeFromName(const std::string &name, ContentMessageType &out)
{
    if (name == "want_block") out = ContentMessageType::WantBlock;
    else if (name == "block_chunk") out = ContentMessageType::BlockChunk;
    else if (name == "block_unavailable")
        out = ContentMessageType::BlockUnavailable;
    else if (name == "have_blocks")
        out = ContentMessageType::HaveBlocks;
    else return false;
    return true;
}

bool encodeContentMessage(const ContentMessage &message, std::string &out,
                          std::string &error)
{
    error.clear();
    out.clear();
    if (message.version != 1) {
        error = "unsupported content protocol version";
        return false;
    }
    if (!isHex(message.collection, 64)) {
        error = "content collection id must be 64 hex";
        return false;
    }
    bencode_t *root = bencode_new_dict();
    if (!root) {
        error = "out of memory encoding content message";
        return false;
    }
    bencode_dict_insert(root, "v", bencode_new_int(1));
    bencode_dict_insert(root, "type",
                        makeString(contentMessageTypeName(message.type)));
    bencode_dict_insert(root, "collection", makeString(message.collection));
    bencode_dict_insert(root, "block",
                        bencode_new_int(static_cast<int64_t>(message.block)));
    switch (message.type) {
    case ContentMessageType::WantBlock:
    case ContentMessageType::BlockUnavailable:
        break;
    case ContentMessageType::HaveBlocks:
        if (message.ranges.empty() ||
            message.ranges.size() > kMaxHaveRanges) {
            bencode_free(root);
            error = "invalid have_blocks ranges";
            return false;
        }
        {
            bencode_t *ranges = bencode_new_list();
            uint64_t previous_end = 0;
            bool first = true;
            for (const auto &range : message.ranges) {
                if (range.first > range.second ||
                    range.second >= kMaxContentBlockIndex ||
                    (!first && range.first <= previous_end)) {
                    bencode_free(ranges);
                    bencode_free(root);
                    error = "invalid have_blocks range values";
                    return false;
                }
                first = false;
                previous_end = range.second;
                bencode_t *pair = bencode_new_list();
                bencode_list_append(pair, bencode_new_int(
                    static_cast<int64_t>(range.first)));
                bencode_list_append(pair, bencode_new_int(
                    static_cast<int64_t>(range.second)));
                bencode_list_append(ranges, pair);
            }
            bencode_dict_insert(root, "ranges", ranges);
        }
        break;
    case ContentMessageType::BlockChunk:
        if (message.total_len == 0 ||
            message.total_len > kMaxContentBlockBytes ||
            message.offset > message.total_len ||
            message.data.size() > kContentChunkSize ||
            message.data.size() > message.total_len - message.offset) {
            bencode_free(root);
            error = "invalid block chunk in content message";
            return false;
        }
        bencode_dict_insert(root, "offset",
                            bencode_new_int(static_cast<int64_t>(message.offset)));
        bencode_dict_insert(root, "total_len",
                            bencode_new_int(static_cast<int64_t>(message.total_len)));
        bencode_dict_insert(root, "data", makeString(message.data));
        break;
    default:
        bencode_free(root);
        error = "unknown content message type";
        return false;
    }
    size_t len = 0;
    char *encoded = bencode_encode(root, &len);
    bencode_free(root);
    if (!encoded) {
        error = "failed to encode content message";
        return false;
    }
    if (len > kMaxContentFrameBytes) {
        bencode_encode_free(encoded);
        error = "content frame exceeds size limit";
        return false;
    }
    out.assign(encoded, len);
    bencode_encode_free(encoded);
    return true;
}

bool decodeContentMessage(const std::string &raw, ContentMessage &out,
                          std::string &error)
{
    error.clear();
    if (raw.empty() || raw.size() > kMaxContentFrameBytes) {
        error = "content frame is empty or too large";
        return false;
    }
    size_t consumed = 0;
    bencode_t *root = bencode_decode(raw.data(), raw.size(), &consumed);
    if (!root || root->type != BENCODE_DICT || consumed != raw.size()) {
        if (root)
            bencode_free(root);
        error = "invalid content bencode frame";
        return false;
    }
    ContentMessage msg;
    int64_t version = 0, block = 0;
    std::string type_name;
    if (!getInt(root, "v", version) || version != 1 ||
        !getString(root, "type", type_name) ||
        !contentMessageTypeFromName(type_name, msg.type) ||
        !getString(root, "collection", msg.collection) ||
        !isHex(msg.collection, 64) ||
        !getInt(root, "block", block) || block < 0) {
        bencode_free(root);
        error = "malformed content message";
        return false;
    }
    msg.block = static_cast<uint64_t>(block);
    if (msg.type == ContentMessageType::BlockChunk) {
        int64_t offset = 0, total_len = 0;
        if (!getInt(root, "offset", offset) || offset < 0 ||
            !getInt(root, "total_len", total_len) || total_len <= 0 ||
            static_cast<uint64_t>(total_len) > kMaxContentBlockBytes ||
            static_cast<uint64_t>(offset) > static_cast<uint64_t>(total_len) ||
            !getString(root, "data", msg.data) ||
            msg.data.size() > kContentChunkSize ||
            msg.data.size() >
                static_cast<uint64_t>(total_len) - static_cast<uint64_t>(offset)) {
            bencode_free(root);
            error = "malformed block chunk";
            return false;
        }
        msg.offset = static_cast<uint64_t>(offset);
        msg.total_len = static_cast<uint64_t>(total_len);
    } else if (msg.type == ContentMessageType::HaveBlocks) {
        const bencode_t *ranges = bencode_dict_get(root, "ranges");
        if (!ranges || ranges->type != BENCODE_LIST || ranges->u.list.count == 0 ||
            ranges->u.list.count > kMaxHaveRanges) {
            bencode_free(root);
            error = "malformed have_blocks ranges";
            return false;
        }
        uint64_t previous_end = 0;
        bool first = true;
        for (size_t i = 0; i < ranges->u.list.count; ++i) {
            const bencode_t *pair = ranges->u.list.items[i];
            if (!pair || pair->type != BENCODE_LIST ||
                pair->u.list.count != 2) {
                bencode_free(root);
                error = "malformed have_blocks range entry";
                return false;
            }
            const bencode_t *a = pair->u.list.items[0];
            const bencode_t *b = pair->u.list.items[1];
            if (!a || !b || a->type != BENCODE_INT || b->type != BENCODE_INT ||
                a->u.integer < 0 || b->u.integer < a->u.integer ||
                static_cast<uint64_t>(b->u.integer) >= kMaxContentBlockIndex ||
                (!first &&
                 static_cast<uint64_t>(a->u.integer) <= previous_end)) {
                bencode_free(root);
                error = "invalid have_blocks range values";
                return false;
            }
            first = false;
            previous_end = static_cast<uint64_t>(b->u.integer);
            msg.ranges.emplace_back(static_cast<uint64_t>(a->u.integer),
                                    static_cast<uint64_t>(b->u.integer));
        }
    }
    bencode_free(root);
    out = std::move(msg);
    return true;
}

std::vector<std::pair<uint64_t, uint64_t>> compressBlockRanges(
    const std::vector<uint64_t> &sorted_blocks)
{
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    for (uint64_t block : sorted_blocks) {
        if (ranges.empty() || block > ranges.back().second + 1)
            ranges.emplace_back(block, block);
        else if (block > ranges.back().second)
            ranges.back().second = block;
    }
    return ranges;
}

bool contentRangesContain(
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges, uint64_t block)
{
    for (const auto &r : ranges) {
        if (block < r.first)
            return false;
        if (block <= r.second)
            return true;
    }
    return false;
}

bool BlockAssembly::addChunk(uint64_t offset, uint64_t total,
                             const std::string &chunk, bool &complete,
                             std::string &error)
{
    error.clear();
    complete = false;
    if (total == 0 || total > kMaxContentBlockBytes) {
        error = "invalid block total length";
        return false;
    }
    if (!started) {
        started = true;
        total_len = total;
        data.reserve(static_cast<size_t>(total));
    } else if (total != total_len) {
        error = "block total length changed";
        return false;
    }
    if (offset != data.size()) {
        error = "block chunk is out of order";
        return false;
    }
    if (chunk.size() > total_len - data.size()) {
        error = "block chunk exceeds total length";
        return false;
    }
    data.insert(data.end(), reinterpret_cast<const uint8_t *>(chunk.data()),
                reinterpret_cast<const uint8_t *>(chunk.data()) + chunk.size());
    complete = data.size() == total_len;
    return true;
}

} // namespace catalog
} // namespace peeria
