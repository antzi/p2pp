#include "catalog_sync.h"
#include "collection.h"
#include "collection_content.h"
#include "content_sync.h"
#include "feed.h"
#include "media_sanitize.h"
#include "post_activity.h"
#include "worker_directory.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <sodium.h>

using namespace peeria::catalog;

namespace {

struct Rng {
    uint64_t state = 0x9e3779b97f4a7c15ULL;
    uint64_t next()
    {
        uint64_t x = state;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        state = x;
        return x;
    }
    uint32_t below(uint32_t n) { return n ? static_cast<uint32_t>(next() % n) : 0; }
};

int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

std::string hexId(char fill)
{
    static const char hex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = hex[(static_cast<unsigned char>(fill) + i) & 0x0f];
    return out;
}

std::string randomBytes(Rng &rng, size_t max_len)
{
    const size_t len = rng.below(static_cast<uint32_t>(max_len + 1));
    std::string out;
    out.resize(len);
    for (size_t i = 0; i < len; ++i)
        out[i] = static_cast<char>(rng.next() & 0xff);
    return out;
}

std::string randomJsonish(Rng &rng, size_t max_len)
{
    static const char alphabet[] =
        "{}[]\",:0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_\\/ -";
    const size_t len = rng.below(static_cast<uint32_t>(max_len + 1));
    std::string out;
    out.resize(len);
    const size_t n = sizeof(alphabet) - 1;
    for (size_t i = 0; i < len; ++i)
        out[i] = alphabet[rng.below(static_cast<uint32_t>(n))];
    return out;
}

void mutate(Rng &rng, std::string &data, size_t max_len)
{
    const uint32_t ops = 1 + rng.below(5);
    for (uint32_t op_i = 0; op_i < ops; ++op_i) {
        const uint32_t op = rng.below(6);
        if (op == 0 && !data.empty()) {
            data[rng.below(static_cast<uint32_t>(data.size()))] ^=
                static_cast<char>(1u << rng.below(8));
        } else if (op == 1 && !data.empty()) {
            const uint32_t start = rng.below(static_cast<uint32_t>(data.size()));
            const uint32_t count = 1 + rng.below(
                static_cast<uint32_t>(data.size() - start));
            data.erase(start, count);
        } else if (op == 2 && data.size() < max_len) {
            const uint32_t pos = data.empty()
                ? 0 : rng.below(static_cast<uint32_t>(data.size() + 1));
            const uint32_t add = 1 + rng.below(8);
            std::string chunk;
            chunk.resize(add);
            for (uint32_t i = 0; i < add; ++i)
                chunk[i] = static_cast<char>(rng.next() & 0xff);
            data.insert(pos, chunk);
        } else if (op == 3 && data.size() > 1) {
            data.resize(rng.below(static_cast<uint32_t>(data.size())));
        } else if (op == 4 && !data.empty() && data.size() < max_len) {
            const size_t start = rng.below(static_cast<uint32_t>(data.size()));
            const size_t count = std::min<size_t>(
                data.size() - start, 1 + rng.below(16));
            data.insert(rng.below(static_cast<uint32_t>(data.size() + 1)),
                        data.substr(start, count));
        } else if (!data.empty()) {
            data[rng.below(static_cast<uint32_t>(data.size()))] =
                static_cast<char>('\"');
        }
        if (data.size() > max_len)
            data.resize(max_len);
    }
}

void collectFrameSeeds(std::vector<std::string> &seeds, Rng &rng)
{
    std::string err;
    const std::string cid = hexId(11);
    {
        ContentMessage m;
        m.type = ContentMessageType::WantBlock;
        m.collection = cid;
        m.block = 7;
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::BlockChunk;
        m.collection = cid;
        m.block = 2;
        m.offset = 0;
        m.total_len = 32;
        m.data = randomBytes(rng, 32);
        if (m.data.size() != 32) m.data.assign(32, 'x');
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::BlockUnavailable;
        m.collection = cid;
        m.block = 9;
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::HaveBlocks;
        m.collection = cid;
        m.ranges = {{0, 1}, {5, 8}};
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::DropBlocks;
        m.collection = cid;
        m.ranges = {{0, 1}, {5, 8}};
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::WantProviders;
        m.collection = cid;
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        ContentMessage m;
        m.type = ContentMessageType::Providers;
        m.collection = cid;
        ContentProvider p;
        p.pk = hexId(21);
        p.endpoint = "127.0.0.1:6881";
        p.ranges = {{0, 3}};
        m.providers.push_back(p);
        std::string wire;
        if (encodeContentMessage(m, wire, err)) seeds.push_back(wire);
    }

    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::Hello;
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::HeadUpdate;
        FeedHead h;
        h.author = hexId(31);
        h.head_seq = 5;
        h.head_segment = hexId(41);
        m.heads.push_back(h);
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::WantSegments;
        m.author = hexId(51);
        m.after_seq = 2;
        m.limit = 8;
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::Segments;
        m.author = hexId(51);
        m.more = true;
        m.items = {std::string("{}\n"), std::string("garbage"), std::string()};
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::WantCollections;
        m.ids = {hexId(61)};
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::Collections;
        m.items = {std::string("{}"), std::string("not a manifest")};
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::WantCollectionBlocks;
        m.ids = {hexId(61)};
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
    {
        CatalogSyncMessage m;
        m.type = CatalogSyncType::CollectionBlocks;
        m.items = {std::string("{}")};
        std::string wire;
        if (encodeCatalogSyncMessage(m, wire, err)) seeds.push_back(wire);
    }
}

void fuzzFrames(Rng &rng, const std::vector<std::string> &seeds)
{
    for (int i = 0; i < 4000; ++i) {
        std::string raw;
        if (!seeds.empty() && (i % 3 != 0)) {
            raw = seeds[rng.below(static_cast<uint32_t>(seeds.size()))];
            mutate(rng, raw, 4096);
        } else {
            raw = randomBytes(rng, 1024);
        }
        CatalogSyncMessage sync_msg;
        std::string err;
        decodeCatalogSyncMessage(raw, sync_msg, err);
        ContentMessage content_msg;
        decodeContentMessage(raw, content_msg, err);
    }
    /* Decoders must reject oversized frames without allocating unbounded data. */
    std::string huge(2 * 1024 * 1024, 'x');
    CatalogSyncMessage sync_msg;
    ContentMessage content_msg;
    std::string err;
    CHECK(!decodeCatalogSyncMessage(huge, sync_msg, err),
          "oversized catalog frame rejected");
    CHECK(!decodeContentMessage(huge, content_msg, err),
          "oversized content frame rejected");
}

void fuzzJson(Rng &rng)
{
    static const std::vector<std::string> seeds = {
        "{}",
        "[]",
        "{\"v\":1,\"type\":\"collection\"}",
        "{\"v\":1,\"type\":\"feed_entry\"}",
        "{\"v\":1,\"type\":\"feed_segment\"}",
        "{\"v\":1,\"type\":\"worker_directory\"}",
        "{\"collection_id\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"block_hashes\":[]}",
        "{\"files\":[],\"title\":\"\\u0000\",\"nested\":{\"a\":[1,2,3,4,5]}}",
    };
    for (int i = 0; i < 6000; ++i) {
        std::string raw;
        if (i % 2 == 0) {
            raw = seeds[rng.below(static_cast<uint32_t>(seeds.size()))];
            mutate(rng, raw, 1024);
        } else {
            raw = randomJsonish(rng, 512);
        }
        std::string err;
        CollectionManifest manifest;
        parseCollectionJson(raw, manifest, err);
        FeedEntry entry;
        parseFeedEntryJson(raw, entry, err);
        FeedSegment segment;
        parseFeedSegmentJson(raw, segment, err);
        std::vector<std::string> hashes;
        std::string collection_id;
        parseCollectionBlockHashesJson(raw, hashes, err);
        parseCollectionBlockHashesJson(raw, collection_id, hashes, err);
        WorkerDirectory directory;
        parseWorkerDirectoryJson(raw, directory, err);
        CollectionContent content;
        content.manifest.block_size = 1024;
        content.manifest.total_size = 4096;
        content.block_hashes.assign(4, hexId(1));
        verifyCollectionContent(content, err);
    }
}

void fuzzBlockAssembly(Rng &rng)
{
    for (int i = 0; i < 3000; ++i) {
        BlockAssembly assembly;
        const uint64_t total = 1 + rng.below(4096);
        uint64_t offset = 0;
        std::string expected;
        int chunks = 1 + static_cast<int>(rng.below(8));
        bool saw_complete = false;
        for (int c = 0; c < chunks && offset < total; ++c) {
            uint64_t remaining = total - offset;
            uint64_t len = 1 + rng.below(
                static_cast<uint32_t>(std::min<uint64_t>(remaining, 512)));
            if (c == chunks - 1) len = remaining;
            std::string chunk(static_cast<size_t>(len),
                              static_cast<char>((i + c) & 0x7f));
            expected += chunk;
            bool complete = false;
            std::string err;
            bool ok = assembly.addChunk(offset, total, chunk, complete, err);
            CHECK(ok, "in-order assembly chunk accepted");
            offset += len;
            saw_complete = complete;
        }
        CHECK(saw_complete == (offset == total),
              "assembly completion reflects full byte coverage");
        if (offset == total) {
            CHECK(assembly.complete() &&
                      std::string(assembly.data.begin(), assembly.data.end()) ==
                          expected,
                  "assembly preserves exact chunk bytes");
        }
    }
    BlockAssembly assembly;
    bool complete = false;
    std::string err;
    CHECK(!assembly.addChunk(0, 0, "x", complete, err),
          "zero-length block total rejected");
    CHECK(assembly.addChunk(0, 100, std::string(10, 'a'), complete, err),
          "first partial chunk accepted");
    CHECK(!complete, "partial assembly is not complete");
    CHECK(!assembly.addChunk(5, 100, std::string(10, 'b'), complete, err),
          "out-of-order assembly chunk rejected");
    CHECK(!assembly.addChunk(0, kMaxContentBlockBytes + 1, "x", complete, err),
          "oversized block total rejected");
}

void checkPathValidation()
{
    const std::vector<std::string> good = {
        "media/a.bin", "a/b/c.txt", "file", "dash-name_1.jpg",
    };
    const std::vector<std::string> bad = {
        "", "/abs", "../escape", "a/../b", "a/./b", "a//b", "a/",
        "a\\b", std::string("a\0b", 3), std::string(2000, 'a'),
    };
    for (const std::string &p : good)
        CHECK(isSafeCollectionPath(p), "safe collection path accepted");
    for (const std::string &p : bad)
        CHECK(!isSafeCollectionPath(p), "unsafe collection path rejected");
    std::string huge(512 * 1024, 'a');
    std::string err;
    CollectionManifest m;
    CHECK(!parseCollectionJson(huge, m, err),
          "oversized collection JSON rejected");
}

void fuzzPostActivityAndMedia(Rng &rng)
{
    const std::string mimes[] = {"image/jpeg", "image/png", "image/webp",
                                 "image/gif", "application/octet-stream"};
    for (int i = 0; i < 3000; ++i) {
        const std::string raw = randomJsonish(rng, 768);
        std::string err;
        PostActivity activity;
        parsePostActivityJson(raw, activity, err);
        std::vector<std::string> alt;
        parseCommentMediaAlt(raw, alt, err);
        std::string target_id, reason;
        parseCommentRetractExtra(raw, target_id, reason, err);
    }
    for (int i = 0; i < 4000; ++i) {
        const size_t len = rng.below(256);
        std::vector<uint8_t> data(len);
        for (size_t j = 0; j < len; ++j)
            data[j] = static_cast<uint8_t>(rng.next() & 0xff);
        if (i % 3 == 0 && len >= 4) {
            data[0] = 0xFF;
            data[1] = 0xD8;
            data[2] = 0xFF;
            data[3] = static_cast<uint8_t>(0xE0 + rng.below(16));
        } else if (i % 3 == 1 && len >= 8) {
            static const uint8_t png_magic[8] = {0x89, 'P', 'N', 'G',
                                                 0x0d, 0x0a, 0x1a, 0x0a};
            std::memcpy(data.data(), png_magic, 8);
        } else if (len >= 12) {
            std::memcpy(data.data(), "RIFF", 4);
            std::memcpy(data.data() + 8, "WEBP", 4);
        }
        std::vector<uint8_t> output;
        std::string err;
        const std::string &mime = mimes[rng.below(
            static_cast<uint32_t>(sizeof(mimes) / sizeof(mimes[0])))];
        stripImageMetadata(data, mime, output, err);
    }
}

} // namespace

int main()
{
    if (sodium_init() < 0)
        return 1;
    Rng rng;
    std::vector<std::string> frame_seeds;
    collectFrameSeeds(frame_seeds, rng);
    CHECK(frame_seeds.size() >= 10, "fuzz corpus seeds encoded");
    fuzzFrames(rng, frame_seeds);
    fuzzJson(rng);
    fuzzBlockAssembly(rng);
    fuzzPostActivityAndMedia(rng);
    checkPathValidation();
    if (failures > 0) {
        std::fprintf(stderr, "test_catalog_fuzz: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_catalog_fuzz: all checks passed (%zu seeds)\n",
                frame_seeds.size());
    return 0;
}
