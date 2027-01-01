#include "content_sync.h"
#include "collection_content.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sodium.h>

using namespace peeria::catalog;

static int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

static std::string makeCollectionId(unsigned char fill)
{
    std::string id(64, '0');
    for (size_t i = 0; i < id.size(); ++i)
        id[i] = "0123456789abcdef"[(fill + i) & 0x0f];
    return id;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const std::string cid = makeCollectionId(3);
    std::string err;

    ContentMessage want;
    want.type = ContentMessageType::WantBlock;
    want.collection = cid;
    want.block = 7;
    std::string wire;
    CHECK(encodeContentMessage(want, wire, err), "want_block encodes");
    ContentMessage decoded;
    CHECK(decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::WantBlock &&
              decoded.collection == cid && decoded.block == 7,
          "want_block round-trip");

    ContentMessage unavailable;
    unavailable.type = ContentMessageType::BlockUnavailable;
    unavailable.collection = cid;
    unavailable.block = 3;
    CHECK(encodeContentMessage(unavailable, wire, err) &&
              decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::BlockUnavailable &&
              decoded.block == 3,
          "block_unavailable round-trip");

    ContentMessage chunk;
    chunk.type = ContentMessageType::BlockChunk;
    chunk.collection = cid;
    chunk.block = 1;
    chunk.offset = 1024;
    chunk.total_len = 4096;
    chunk.data = std::string(1024, '\xab');
    CHECK(encodeContentMessage(chunk, wire, err), "block_chunk encodes");
    CHECK(decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::BlockChunk &&
              decoded.offset == 1024 && decoded.total_len == 4096 &&
              decoded.data == chunk.data,
          "block_chunk round-trip");

    ContentMessage bad = chunk;
    bad.collection = "short";
    CHECK(!encodeContentMessage(bad, wire, err), "bad collection rejected");
    bad = chunk;
    bad.data = std::string(kContentChunkSize + 1, 'x');
    CHECK(!encodeContentMessage(bad, wire, err), "oversized chunk rejected");
    bad = chunk;
    bad.total_len = 0;
    CHECK(!encodeContentMessage(bad, wire, err), "zero total rejected");
    CHECK(!decodeContentMessage("garbage", decoded, err),
          "garbage frame rejected");
    CHECK(!decodeContentMessage(wire.substr(0, wire.size() / 2), decoded, err),
          "truncated frame rejected");

    ContentMessage have;
    have.type = ContentMessageType::HaveBlocks;
    have.collection = cid;
    have.ranges = compressBlockRanges({1, 2, 3, 7});
    CHECK(have.ranges.size() == 2 && have.ranges[0].first == 1 &&
              have.ranges[0].second == 3 && have.ranges[1].first == 7 &&
              contentRangesContain(have.ranges, 2) &&
              !contentRangesContain(have.ranges, 4),
          "block ranges compress and query");
    CHECK(encodeContentMessage(have, wire, err) &&
              decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::HaveBlocks &&
              decoded.ranges == have.ranges,
          "have_blocks round-trip");
    ContentMessage bad_ranges = have;
    bad_ranges.ranges = {{3, 2}};
    CHECK(!encodeContentMessage(bad_ranges, wire, err),
          "reversed have_blocks range rejected");

    ContentMessage drop;
    drop.type = ContentMessageType::DropBlocks;
    drop.collection = cid;
    drop.ranges = compressBlockRanges({1, 2, 3, 7});
    CHECK(encodeContentMessage(drop, wire, err) &&
              decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::DropBlocks &&
              decoded.ranges == drop.ranges,
          "drop_blocks round-trip");
    ContentMessage bad_drop = drop;
    bad_drop.ranges.clear();
    CHECK(!encodeContentMessage(bad_drop, wire, err),
          "empty drop_blocks range rejected");
    CHECK(contentRangesOverlap({{2, 4}, {8, 9}}, 4, 5) &&
              contentRangesOverlap({{2, 4}, {8, 9}}, 9, 9) &&
              !contentRangesOverlap({{2, 4}, {8, 9}}, 5, 7),
          "range overlap checks");
    const auto subtracted = subtractBlockRanges({{0, 9}}, {{2, 3}, {7, 8}, {20, 30}});
    const std::vector<std::pair<uint64_t, uint64_t>> expected_sub = {
        {0, 1}, {4, 6}, {9, 9}};
    CHECK(subtracted == expected_sub,
          "subtractBlockRanges removes dropped ranges");
    const auto all_removed = subtractBlockRanges({{0, 1}, {5, 5}}, {{0, 9}});
    CHECK(all_removed.empty(), "subtractBlockRanges can remove all blocks");
    const auto unchanged = subtractBlockRanges({{0, 3}}, {{5, 6}});
    const std::vector<std::pair<uint64_t, uint64_t>> expected_same = {{0, 3}};
    CHECK(unchanged == expected_same,
          "subtractBlockRanges leaves non-overlapping ranges unchanged");

    ContentMessage want_providers;
    want_providers.type = ContentMessageType::WantProviders;
    want_providers.collection = cid;
    CHECK(encodeContentMessage(want_providers, wire, err) &&
              decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::WantProviders &&
              decoded.collection == cid,
          "want_providers round-trip");
    ContentProvider provider;
    provider.pk = makeCollectionId(7);
    provider.endpoint = "127.0.0.1:6881";
    provider.ranges = {{0, 2}, {4, 4}};
    ContentMessage providers;
    providers.type = ContentMessageType::Providers;
    providers.collection = cid;
    providers.providers.push_back(provider);
    CHECK(encodeContentMessage(providers, wire, err), "providers encodes");
    CHECK(decodeContentMessage(wire, decoded, err) &&
              decoded.type == ContentMessageType::Providers &&
              decoded.providers.size() == 1 &&
              decoded.providers[0].pk == provider.pk &&
              decoded.providers[0].endpoint == provider.endpoint &&
              decoded.providers[0].ranges == provider.ranges,
          "providers round-trip");
    ContentMessage bad_provider = providers;
    bad_provider.providers[0].pk = "short";
    CHECK(!encodeContentMessage(bad_provider, wire, err),
          "invalid provider pk rejected");

    /* Sequential block assembly. */
    BlockAssembly assembly;
    bool complete = false;
    CHECK(assembly.addChunk(0, 2048, std::string(1024, 'a'), complete, err) &&
              !complete,
          "first chunk accepted incomplete");
    CHECK(!complete, "partial assembly not complete");
    CHECK(!assembly.addChunk(2048, 2048, std::string(1024, 'b'), complete, err),
          "out of order chunk rejected");
    CHECK(assembly.addChunk(1024, 2048, std::string(1024, 'b'), complete, err) &&
              complete,
          "final chunk completes assembly");
    CHECK(assembly.complete() && assembly.data.size() == 2048 &&
              assembly.data[0] == 'a' && assembly.data[2047] == 'b',
          "assembled block data");

    /* Cross-file block write and readback. */
    const std::string fa = "test_content_sync_a.tmp";
    const std::string fb = "test_content_sync_b.tmp";
    {
        std::ofstream a(fa, std::ios::binary | std::ios::trunc);
        a << "0123456789"; /* 10 bytes */
        std::ofstream b(fb, std::ios::binary | std::ios::trunc);
        b << "ABCDEFGH"; /* 8 bytes */
    }
    CollectionContent content;
    content.manifest.author = std::string(64, 'a');
    content.manifest.ts = 123;
    content.manifest.auth.root_pk = std::string(64, 'a');
    content.manifest.auth.device_pk = std::string(64, 'a');
    content.manifest.auth.device_cert = "cert";
    std::vector<ContentFileSource> sources{
        {"a.txt", fa, "text/plain", "text"},
        {"b.txt", fb, "text/plain", "text"},
    };
    CHECK(buildCollectionContent(content, sources, 8, err),
          "content built for cross-file blocks");
    CHECK(content.block_hashes.size() == 3, "three blocks for 18 bytes");
    std::map<std::string, std::string> actual{{"a.txt", fa}, {"b.txt", fb}};
    std::vector<uint8_t> block0, block1, block2;
    CHECK(readCollectionBlock(content.manifest, actual, 0, block0, err) &&
              std::string(block0.begin(), block0.end()) == "01234567",
          "read block 0");
    CHECK(readCollectionBlock(content.manifest, actual, 1, block1, err) &&
              std::string(block1.begin(), block1.end()) == "89ABCDEF",
          "read cross-file block 1");
    CHECK(readCollectionBlock(content.manifest, actual, 2, block2, err) &&
              std::string(block2.begin(), block2.end()) == "GH",
          "read final short block");

    const std::string root = "test_content_sync_out";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    CHECK(writeCollectionBlock(content.manifest, root, 1, block1.data(),
                               block1.size(), err),
          "write cross-file block");
    std::ifstream out_a(root + "/a.txt", std::ios::binary);
    std::ifstream out_b(root + "/b.txt", std::ios::binary);
    std::string got_a((std::istreambuf_iterator<char>(out_a)),
                      std::istreambuf_iterator<char>());
    std::string got_b((std::istreambuf_iterator<char>(out_b)),
                      std::istreambuf_iterator<char>());
    CHECK(got_a.size() == 10 && got_b.size() == 8, "files sized from manifest");
    CHECK(got_a.substr(8) == "89" && got_b.substr(0, 6) == "ABCDEF",
          "cross-file block written into correct offsets");
    CHECK(writeCollectionBlock(content.manifest, root, 0, block0.data(),
                               block0.size(), err) &&
              writeCollectionBlock(content.manifest, root, 2, block2.data(),
                                   block2.size(), err),
          "remaining blocks written");
    std::vector<uint8_t> roundtrip;
    std::map<std::string, std::string> actual_out{
        {"a.txt", root + "/a.txt"}, {"b.txt", root + "/b.txt"}};
    CHECK(readCollectionBlock(content.manifest, actual_out, 1, roundtrip, err) &&
              roundtrip == block1,
          "written files read back to block 1");
    CHECK(!writeCollectionBlock(content.manifest, root, 3, block0.data(),
                                block0.size(), err),
          "out-of-range block write rejected");
    std::vector<uint64_t> selected;
    CHECK(collectionBlocksForFiles(content.manifest, {"b.txt"}, selected, err) &&
              selected == std::vector<uint64_t>({1, 2}),
          "blocks for selected file");
    CHECK(!collectionBlocksForFiles(content.manifest, {"missing"}, selected, err),
          "missing file rejected");

    std::filesystem::remove_all(root, ec);
    std::remove(fa.c_str());
    std::remove(fb.c_str());

    if (failures == 0)
        std::printf("test_content_sync: all checks passed\n");
    return failures ? 1 : 0;
}
