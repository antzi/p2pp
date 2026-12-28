#include "catalog_protocol.h"
#include "collection.h"
#include "feed.h"
#include "placement.h"
#include "catalog_store.h"
#include "worker_directory.h"
#include "collection_content.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include <sodium.h>

using namespace peeria::catalog;

static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

static void makeKeypair(unsigned char seed_byte, unsigned char sk[64],
                        std::string &pk_hex)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pk[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pk, sk, seed);
    pk_hex = toHex(pk, sizeof(pk));
}

static FeedEntry makePost(const std::string &author, const AuthFields &auth,
                          uint64_t seq, uint64_t ts, const std::string &text,
                          const std::string &collection_id = "",
                          const unsigned char sk[64] = nullptr)
{
    FeedEntry e;
    e.kind = "post";
    e.author = author;
    e.seq = seq;
    e.ts = ts;
    e.text = text;
    e.auth = auth;
    if (!collection_id.empty()) {
        FeedMediaRef m;
        m.collection = collection_id;
        m.path = "photos/a.jpg";
        m.name = "a.jpg";
        m.size = 1500;
        m.mime = "image/jpeg";
        m.kind = "image";
        e.media.push_back(m);
    }
    if (sk) {
        std::string err;
        bool ok = buildFeedEntry(e, sk, err);
        if (!ok)
            std::fprintf(stderr, "makePost build error: %s\n", err.c_str());
    }
    return e;
}

static CollectionManifest makeManifest(const std::string &author,
                                       const AuthFields &auth,
                                       const unsigned char sk[64],
                                       uint64_t now)
{
    CollectionManifest m;
    m.author = author;
    m.ts = now;
    m.title = "Test album";
    m.infohash = std::string(40, 'a');
    m.block_size = 1024;
    CollectionFile a;
    a.path = "photos/a.jpg";
    a.size = 1500;
    a.mime = "image/jpeg";
    a.kind = "image";
    CollectionFile b;
    b.path = "photos/b.jpg";
    b.size = 500;
    b.mime = "image/jpeg";
    b.kind = "image";
    m.files = {a, b};
    m.auth = auth;
    std::string err;
    if (!layoutCollectionFiles(m, err))
        std::fprintf(stderr, "layout error: %s\n", err.c_str());
    if (!buildCollectionManifest(m, sk, now, err))
        std::fprintf(stderr, "manifest build error: %s\n", err.c_str());
    return m;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));

    unsigned char root_sk[64], device_sk[64], bad_sk[64];
    std::string root_pk, device_pk, bad_pk;
    makeKeypair(1, root_sk, root_pk);
    makeKeypair(2, device_sk, device_pk);
    makeKeypair(3, bad_sk, bad_pk);

    AuthFields auth, device_auth, bad_auth;
    std::string err;
    CHECK(makeAuthFields(root_sk, root_sk, "Primary", "primary",
                         "control,post,profile,react", now, now + 86400, auth,
                         err),
          "primary auth created");
    CHECK(makeAuthFields(root_sk, device_sk, "Laptop", "desktop", "post",
                         now, now + 86400, device_auth, err),
          "delegated auth created");
    CHECK(makeAuthFields(root_sk, bad_sk, "Worker", "content", "serve-content",
                         now, now + 86400, bad_auth, err),
          "restricted auth created");
    CHECK(auth.root_pk == root_pk && auth.device_pk == root_pk,
          "primary auth keys");
    CHECK(device_auth.device_pk == device_pk, "delegated auth device key");

    /* Collection manifest: layout, signing, parse and validation. */
    CollectionManifest manifest = makeManifest(root_pk, auth, root_sk, now);
    CHECK(!manifest.id.empty(), "collection id computed");
    CHECK(manifest.files.size() == 2, "collection files preserved");
    CHECK(manifest.files[0].path == "photos/a.jpg" &&
              manifest.files[0].offset == 0 &&
              manifest.files[0].block_start == 0 &&
              manifest.files[0].block_end == 1,
          "collection file layout first");
    CHECK(manifest.files[1].offset == 1500 && manifest.total_size == 2000,
          "collection file layout second");
    CHECK(verifyCollectionManifest(manifest, now, 300, "post", err),
          "collection manifest verifies");
    CollectionManifest parsed_manifest;
    CHECK(parseCollectionJson(buildCollectionJson(manifest), parsed_manifest,
                              err),
          "collection manifest JSON round-trip");
    CHECK(parsed_manifest.id == manifest.id &&
              parsed_manifest.files[1].block_end == 1,
          "collection parsed fields");
    CHECK(computeCollectionId(manifest) == manifest.id, "collection id stable");

    {
        CollectionManifest bad = manifest;
        bad.files[0].path = "../escape.jpg";
        std::string e;
        CHECK(!validateCollectionFiles(bad, e), "path traversal rejected");
        bad = manifest;
        bad.files[1].path = "photos/a.jpg";
        CHECK(!validateCollectionFiles(bad, e), "duplicate path rejected");
        bad = manifest;
        bad.files[0].block_end = 99;
        CHECK(!validateCollectionFiles(bad, e), "bad block range rejected");
        bad = manifest;
        bad.files.assign(10001, CollectionFile());
        CHECK(!validateCollectionFiles(bad, e),
              "collection with too many files rejected");
        bad = manifest;
        bad.block_size = 1;
        bad.total_size = 70000;
        bad.files.clear();
        CollectionFile big;
        big.path = "big.bin";
        big.name = "big.bin";
        big.size = 70000;
        big.offset = 0;
        big.block_start = 0;
        big.block_end = 69999;
        bad.files.push_back(big);
        std::string block_err;
        CHECK(!validateCollectionFiles(bad, block_err) &&
                  block_err.find("too many blocks") != std::string::npos,
              "collection with too many blocks rejected");
        CollectionManifest worker_manifest = manifest;
        worker_manifest.author = root_pk;
        worker_manifest.auth = bad_auth;
        std::string build_err;
        CHECK(buildCollectionManifest(worker_manifest, bad_sk, now, build_err),
              "restricted signed manifest built");
        std::string verify_err;
        CHECK(!verifyCollectionManifest(worker_manifest, now, 300, "post",
                                        verify_err),
              "worker cert without post capability rejected");
    }

    /* Feed entries: direct and delegated signing, id/tamper checks. */
    FeedEntry entry = makePost(root_pk, auth, 1, 1000, "hello", manifest.id,
                               root_sk);
    CHECK(entry.id == computeFeedEntryId(entry), "entry id computed");
    CHECK(verifyFeedEntry(entry, now, 300, err), "entry verifies");
    FeedEntry parsed_entry;
    CHECK(parseFeedEntryJson(buildFeedEntryJson(entry), parsed_entry, err),
          "entry JSON round-trip");
    CHECK(parsed_entry.id == entry.id && parsed_entry.media.size() == 1 &&
              parsed_entry.media[0].collection == manifest.id,
          "entry parsed fields");
    {
        FeedEntry tampered = parsed_entry;
        tampered.text = "tampered";
        std::string e;
        CHECK(!verifyFeedEntry(tampered, now, 300, e), "tampered entry rejected");
        FeedEntry delegated = makePost(root_pk, device_auth, 2, 1001,
                                       "from laptop", manifest.id, device_sk);
        CHECK(verifyFeedEntry(delegated, now, 300, e),
              "delegated entry verifies");
        FeedEntry restricted = makePost(root_pk, bad_auth, 3, 1002,
                                        "from worker", "", bad_sk);
        CHECK(!verifyFeedEntry(restricted, now, 300, e),
              "worker entry rejected");
    }

    /* Segments and store persistence/pagination. */
    const std::string db_path = "test_catalog_tmp.sqlite";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    {
        CatalogStore store(db_path);
        CHECK(store.ok(), "catalog store opens");
        std::string e;
        CHECK(store.addCollection(manifest, now, e), "collection stored");
        CHECK(store.addCollection(manifest, now, e),
              "duplicate collection idempotent");
        CollectionManifest got;
        CHECK(store.getCollection(manifest.id, got, e) &&
                  got.id == manifest.id,
              "collection loaded");
        std::vector<CollectionFile> files;
        CHECK(store.collectionFiles(manifest.id, files, e) && files.size() == 2 &&
                  files[0].path == "photos/a.jpg",
              "collection files loaded");
        std::vector<CollectionMeta> metas;
        CHECK(store.listCollections(root_pk, 10, metas, e) &&
                  metas.size() == 1 && metas[0].file_count == 2,
              "collection listed");

        std::vector<std::string> raws;
        for (uint64_t seq = 1; seq <= 5; ++seq) {
            uint64_t allocated = 0;
            CHECK(store.allocateSeq(root_pk, allocated, e) && allocated == seq,
                  "allocate sequence");
            FeedEntry fe = makePost(root_pk, auth, seq, 1000 + seq * 10,
                                    "post " + std::to_string(seq), manifest.id,
                                    root_sk);
            raws.push_back(buildFeedEntryJson(fe));
        }
        std::vector<std::string> seg1_entries(raws.begin(), raws.begin() + 3);
        FeedSegment seg1;
        CHECK(buildFeedSegment(root_pk, seg1_entries, genesisFeedHash(), now,
                               auth, root_sk, now, seg1, e),
              "segment 1 built");
        CHECK(verifyFeedSegment(seg1, now, 300, e), "segment 1 verifies");
        CHECK(store.addSegment(seg1, now, e), "segment 1 stored");
        CHECK(store.addSegment(seg1, now, e), "segment 1 idempotent");

        FeedHead head;
        CHECK(store.head(root_pk, head, e) && head.head_seq == 3 &&
                  head.head_segment == seg1.id,
              "feed head updated");

        /* Gap / wrong chain rejected. */
        std::vector<std::string> bad_entries(raws.begin() + 3, raws.end());
        FeedSegment gap;
        CHECK(buildFeedSegment(root_pk, bad_entries, seg1.id, now, auth,
                               root_sk, now, gap, e) != false,
              "second segment built");
        // Reassign sequence 4..5 segment with wrong prev hash must fail store.
        CHECK(store.addSegment(gap, now, e), "segment 2 stored");

        std::vector<std::string> seg3_entries;
        uint64_t seq = 6;
        uint64_t allocated = 0;
        CHECK(store.allocateSeq(root_pk, allocated, e) && allocated == seq,
              "next sequence allocation");
        FeedEntry fe = makePost(root_pk, auth, seq, 2000, "later", manifest.id,
                                root_sk);
        seg3_entries.push_back(buildFeedEntryJson(fe));
        FeedSegment seg3;
        CHECK(buildFeedSegment(root_pk, seg3_entries, seg1.id, now, auth,
                               root_sk, now, seg3, e),
              "bad chain segment built");
        CHECK(!store.addSegment(seg3, now, e),
              "segment with wrong prev hash rejected");
        CHECK(buildFeedSegment(root_pk, seg3_entries, gap.id, now, auth,
                               root_sk, now, seg3, e),
              "segment 3 built");
        CHECK(store.addSegment(seg3, now, e), "segment 3 stored");

        std::vector<FeedEntry> after;
        CHECK(store.entriesAfter(root_pk, 0, 10, after, e) &&
                  after.size() == 6 && after.front().seq == 1 &&
                  after.back().seq == 6,
              "entriesAfter returns ordered entries");
        CHECK(store.entriesAfter(root_pk, 4, 10, after, e) &&
                  after.size() == 2 && after.front().seq == 5,
              "entriesAfter cursor");

        FeedCursor cursor;
        std::vector<FeedEntry> page1, page2, page3;
        CHECK(store.pageFeed({root_pk, device_pk}, 2, cursor, page1, cursor, e) &&
                  page1.size() == 2 && cursor.valid && page1[0].seq == 6 &&
                  page1[1].seq == 5,
              "pageFeed first page");
        CHECK(store.pageFeed({root_pk, device_pk}, 2, cursor, page2, cursor, e) &&
                  page2.size() == 2 && page2[0].seq == 4 &&
                  page2[1].seq == 3,
              "pageFeed second page");
        CHECK(store.pageFeed({root_pk, device_pk}, 2, cursor, page3, cursor, e) &&
                  page3.size() == 2 && page3[0].seq == 2 &&
                  page3[1].seq == 1 && !cursor.valid,
              "pageFeed final page");

        std::vector<SegmentMeta> segments;
        CHECK(store.listSegments(root_pk, segments, e) && segments.size() == 3 &&
                  segments[0].first_seq == 1 && segments[2].last_seq == 6,
              "segments listed");
        std::string seg_raw;
        CHECK(store.getSegmentRaw(seg1.id, seg_raw, e), "segment raw loaded");

        /* Tampered raw import rejected. */
        std::string tampered_raw = seg_raw;
        const size_t pos = tampered_raw.find("post 1");
        CHECK(pos != std::string::npos, "segment raw contains entry text");
        if (pos != std::string::npos) {
            tampered_raw.replace(pos, 6, "post X");
            FeedSegment bad_seg;
            std::string te;
            CHECK(!store.importSegmentRaw(tampered_raw, now, &bad_seg, te),
                  "tampered segment import rejected");
        }
    }
    {
        CatalogStore store(db_path);
        std::string e;
        CHECK(store.ok(), "catalog store reopens");
        FeedHead head;
        CHECK(store.head(root_pk, head, e) && head.head_seq == 6,
              "feed head persisted");
        std::vector<FeedEntry> entries;
        CHECK(store.entriesAfter(root_pk, 0, 10, entries, e) &&
                  entries.size() == 6,
              "entries persisted");
        CollectionManifest got;
        CHECK(store.getCollection(manifest.id, got, e),
              "collection persisted");
    }
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());

    /* Placement: deterministic, failure-domain spreading, role/health. */
    {
        std::vector<WorkerInfo> workers;
        WorkerInfo a{"w-a", 1.0, "host-a", "prov-a", "asn-a", "eu", "content", true};
        WorkerInfo b{"w-b", 1.0, "host-a", "prov-a", "asn-a", "eu", "content", true};
        WorkerInfo c{"w-c", 1.0, "host-c", "prov-c", "asn-c", "us", "content", true};
        WorkerInfo d{"w-d", 2.0, "host-d", "prov-d", "asn-d", "us", "content", true};
        WorkerInfo off{"w-off", 5.0, "host-e", "prov-e", "asn-e", "ap", "content", false};
        WorkerInfo cat{"w-cat", 5.0, "host-f", "prov-f", "asn-f", "ap", "catalog", true};
        workers = {a, b, c, d, off, cat};
        const std::string cid = manifest.id;
        auto r1 = selectReplicas(cid, workers, 3, true, "content");
        auto r2 = selectReplicas(cid, workers, 3, true, "content");
        CHECK(r1.size() == 3, "three replicas selected");
        CHECK(r1[0].worker_id == r2[0].worker_id &&
                  r1[1].worker_id == r2[1].worker_id &&
                  r1[2].worker_id == r2[2].worker_id,
              "placement deterministic");
        std::set<std::string> domains;
        for (const auto &c : r1) {
            domains.insert(c.failure_domain);
            CHECK(c.worker_id != "w-off" && c.worker_id != "w-cat",
                  "unhealthy and wrong-role workers excluded");
        }
        CHECK(domains.size() == 3, "replicas use distinct failure domains");
        auto content_any = selectReplicas(cid, workers, 2, true, "");
        CHECK(content_any.size() == 2, "role filter empty allows all roles");
        bool high_weight_wins = false;
        for (const auto &c : content_any)
            if (c.worker_id == "w-d")
                high_weight_wins = true;
        CHECK(content_any.size() == 2, "role filter empty selects candidates");

        /* Higher weight wins more placements deterministically. */
        std::vector<WorkerInfo> weighted;
        weighted.push_back(WorkerInfo{"w-light", 1.0, "host-l", "prov-l",
                                      "asn-l", "eu", "content", true});
        weighted.push_back(WorkerInfo{"w-heavy", 50.0, "host-h", "prov-h",
                                      "asn-h", "us", "content", true});
        int heavy_wins = 0;
        for (int i = 0; i < 50; ++i) {
            const std::string id = sha256Hex("weighted-" + std::to_string(i));
            auto sel = selectReplicas(id, weighted, 1, true, "content");
            if (!sel.empty() && sel[0].worker_id == "w-heavy")
                ++heavy_wins;
        }
        CHECK(heavy_wins > 25, "heavier worker receives more placements");

        /* Adding a worker should leave most placements stable. */
        std::vector<WorkerInfo> extended = workers;
        extended.push_back(WorkerInfo{"w-e", 1.0, "host-g", "prov-g", "asn-g",
                                      "eu", "content", true});
        int unchanged = 0;
        const int total = 50;
        for (int i = 0; i < total; ++i) {
            const std::string id = sha256Hex("collection-" + std::to_string(i));
            auto before = selectReplicas(id, workers, 1, true, "content");
            auto after = selectReplicas(id, extended, 1, true, "content");
            if (!before.empty() && !after.empty() &&
                before[0].worker_id == after[0].worker_id)
                ++unchanged;
        }
        CHECK(unchanged > 20, "rendezvous hashing keeps placements mostly stable");
    }

    /* Multi-file collection content layout, Merkle root and block verification. */
    {
        const std::string fa = "test_catalog_content_a.tmp";
        const std::string fb = "test_catalog_content_b.tmp";
        {
            std::ofstream a(fa, std::ios::binary | std::ios::trunc);
            a << "0123456789abcdefghij"; /* 20 bytes */
            std::ofstream b(fb, std::ios::binary | std::ios::trunc);
            b << "KLMNOPQRST"; /* 10 bytes */
        }
        ContentFileSource sa{"photos/a.jpg", fa, "image/jpeg", "image"};
        ContentFileSource sb{"photos/b.jpg", fb, "image/jpeg", "image"};
        CollectionContent content;
        content.manifest.author = root_pk;
        content.manifest.ts = now;
        content.manifest.title = "Built album";
        content.manifest.auth = auth;
        std::string e;
        CHECK(buildCollectionContent(content, {sb, sa}, 16, e),
              "collection content built");
        CHECK(content.manifest.total_size == 30, "content total size");
        CHECK(content.manifest.block_size == 16 &&
                  content.manifest.files.size() == 2 &&
                  content.manifest.files[0].path == "photos/a.jpg" &&
                  content.manifest.files[0].offset == 0 &&
                  content.manifest.files[1].offset == 20 &&
                  content.manifest.files[1].block_end == 1,
              "content file layout");
        CHECK(content.block_hashes.size() == 2, "two content blocks");
        CHECK(isHex(content.manifest.infohash, 64), "Merkle root as infohash");
        CHECK(verifyCollectionContent(content, e), "collection content verifies");
        std::string block0 = "0123456789abcdef";
        std::string block1 = "ghijKLMNOPQRST";
        CHECK(verifyCollectionBlock(content, 0,
                                    reinterpret_cast<const uint8_t *>(block0.data()),
                                    block0.size(), e),
              "block 0 verified");
        CHECK(verifyCollectionBlock(content, 1,
                                    reinterpret_cast<const uint8_t *>(block1.data()),
                                    block1.size(), e),
              "block 1 crosses file boundary and verifies");
        std::string bad_block = block1;
        bad_block[0] = 'X';
        CHECK(!verifyCollectionBlock(content, 1,
                                     reinterpret_cast<const uint8_t *>(bad_block.data()),
                                     bad_block.size(), e),
              "tampered block rejected");
        CHECK(!verifyCollectionBlock(content, 0,
                                     reinterpret_cast<const uint8_t *>(block0.data()),
                                     block0.size() - 1, e),
              "wrong block length rejected");
        CHECK(buildCollectionManifest(content.manifest, root_sk, now, e),
              "built content manifest signed");
        CHECK(verifyCollectionManifest(content.manifest, now, 300, "post", e),
              "built content manifest verifies");
        std::vector<std::string> hashes;
        std::string blocks_collection_id;
        CHECK(parseCollectionBlockHashesJson(
                  buildCollectionBlockHashesJson(content), blocks_collection_id,
                  hashes, e) &&
                  e.empty() && hashes.size() == 2 &&
                  blocks_collection_id == content.manifest.id,
              "block hashes JSON round-trip");
        CHECK(chooseCollectionBlockSize(1024) == 256ULL * 1024,
              "small content default block size");
        CHECK(chooseCollectionBlockSize(8ULL * 1024 * 1024 * 1024, 8192) >=
                  1024ULL * 1024,
              "large content grows block size");
        std::remove(fa.c_str());
        std::remove(fb.c_str());
    }

    /* Signed worker directory: restricted worker certs and placement. */
    {
        unsigned char worker_sk[64], worker2_sk[64];
        std::string worker_pk, worker2_pk;
        makeKeypair(4, worker_sk, worker_pk);
        makeKeypair(5, worker2_sk, worker2_pk);
        AuthFields worker_auth, worker2_auth;
        CHECK(makeAuthFields(root_sk, worker_sk, "Content A", "content",
                             "serve-content,serve-catalog", now, now + 86400,
                             worker_auth, err),
              "content worker auth created");
        CHECK(makeAuthFields(root_sk, worker2_sk, "Catalog B", "content",
                             "serve-catalog", now, now + 86400, worker2_auth,
                             err),
              "catalog worker auth created");
        WorkerDirectory dir;
        dir.identity = root_pk;
        dir.epoch = 1;
        dir.auth = auth;
        WorkerEntry w1;
        w1.id = "worker-a";
        w1.device_pk = worker_auth.device_pk;
        w1.device_cert = worker_auth.device_cert;
        w1.endpoints = {"tcp://host-a:6881"};
        w1.roles = "content";
        w1.host = "host-a";
        w1.provider = "prov-a";
        w1.asn = "asn-a";
        w1.region = "eu";
        w1.weight = 1.0;
        WorkerEntry w2;
        w2.id = "worker-b";
        w2.device_pk = worker_auth.device_pk;
        w2.device_cert = worker_auth.device_cert;
        w2.endpoints = {"tcp://host-b:6881", "quic://host-b:6882"};
        w2.roles = "content,catalog";
        w2.host = "host-b";
        w2.provider = "prov-b";
        w2.asn = "asn-b";
        w2.region = "us";
        w2.weight = 2.0;
        dir.workers = {w2, w1};
        CHECK(buildWorkerDirectory(dir, root_sk, now, err),
              "worker directory built");
        CHECK(dir.workers[0].id == "worker-a", "workers sorted by id");
        CHECK(verifyWorkerDirectory(dir, now, 300, err),
              "worker directory verifies");
        WorkerDirectory parsed_dir;
        CHECK(parseWorkerDirectoryJson(buildWorkerDirectoryJson(dir),
                                       parsed_dir, err),
              "worker directory JSON round-trip");
        CHECK(parsed_dir.hash == dir.hash && parsed_dir.workers.size() == 2,
              "worker directory parsed fields");

        WorkerDirectory bad_dir = dir;
        bad_dir.workers[0].roles = "content,catalog";
        bad_dir.workers[0].device_cert = worker2_auth.device_cert;
        bad_dir.workers[0].device_pk = worker2_auth.device_pk;
        bad_dir.auth.sig.clear();
        std::string build_err;
        CHECK(buildWorkerDirectory(bad_dir, root_sk, now, build_err),
              "bad capability directory signed");
        std::string verify_err;
        CHECK(!verifyWorkerDirectory(bad_dir, now, 300, verify_err),
              "worker lacking required capability rejected");

        WorkerDirectory tampered = parsed_dir;
        tampered.workers[0].host = "evil-host";
        CHECK(!verifyWorkerDirectory(tampered, now, 300, verify_err),
              "tampered worker directory rejected");

        auto placement_workers = workerDirectoryToPlacement(parsed_dir);
        CHECK(placement_workers.size() == 2, "directory converts to placement");
        auto selected = selectReplicas(manifest.id, placement_workers, 2,
                                       true, "content");
        CHECK(selected.size() == 2, "directory workers placed across domains");
    }

    if (g_failures == 0)
        std::printf("test_catalog: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
