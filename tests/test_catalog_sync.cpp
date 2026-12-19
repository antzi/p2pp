#include "catalog_sync.h"
#include "catalog_protocol.h"
#include "collection.h"
#include "feed.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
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

static void removeDb(const std::string &path)
{
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

static CollectionManifest makeManifest(const std::string &author,
                                       const AuthFields &auth,
                                       const unsigned char sk[64],
                                       uint64_t now)
{
    CollectionManifest m;
    m.author = author;
    m.ts = now;
    m.title = "Shared album";
    m.infohash = std::string(40, 'b');
    m.block_size = 1024;
    CollectionFile f;
    f.path = "photos/a.jpg";
    f.name = "a.jpg";
    f.size = 2048;
    f.mime = "image/jpeg";
    f.kind = "image";
    m.files = {f};
    m.auth = auth;
    std::string err;
    layoutCollectionFiles(m, err);
    buildCollectionManifest(m, sk, now, err);
    return m;
}

static FeedEntry makePost(const std::string &author, const AuthFields &auth,
                          const unsigned char sk[64], uint64_t seq,
                          uint64_t ts, const std::string &text,
                          const std::string &collection_id)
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
        m.size = 2048;
        m.mime = "image/jpeg";
        m.kind = "image";
        e.media.push_back(m);
    }
    std::string err;
    if (!buildFeedEntry(e, sk, err))
        std::fprintf(stderr, "build entry error: %s\n", err.c_str());
    return e;
}

static bool addSegment(CatalogStore &store, const std::string &author,
                       const AuthFields &auth, const unsigned char sk[64],
                       const std::vector<FeedEntry> &entries,
                       const std::string &prev_hash, uint64_t now,
                       FeedSegment *out_segment, std::string &err)
{
    std::vector<std::string> raws;
    for (const FeedEntry &e : entries)
        raws.push_back(buildFeedEntryJson(e));
    FeedSegment seg;
    if (!buildFeedSegment(author, raws, prev_hash, now, auth, sk, now, seg,
                          err))
        return false;
    if (!store.addSegment(seg, now, err))
        return false;
    if (out_segment)
        *out_segment = std::move(seg);
    return true;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char alice_sk[64], bob_sk[64];
    std::string alice_pk, bob_pk;
    makeKeypair(11, alice_sk, alice_pk);
    makeKeypair(12, bob_sk, bob_pk);
    AuthFields alice_auth, bob_auth;
    std::string err;
    CHECK(makeAuthFields(alice_sk, alice_sk, "Alice", "primary",
                         "control,post,profile,react", now, now + 86400,
                         alice_auth, err),
          "alice auth");
    CHECK(makeAuthFields(bob_sk, bob_sk, "Bob", "primary",
                         "control,post,profile,react", now, now + 86400,
                         bob_auth, err),
          "bob auth");

    const std::string path_a = "test_catalog_sync_a.sqlite";
    const std::string path_b = "test_catalog_sync_b.sqlite";
    removeDb(path_a);
    removeDb(path_b);

    CatalogStore store_a(path_a);
    CatalogStore store_b(path_b);
    CHECK(store_a.ok() && store_b.ok(), "stores open");

    CollectionManifest manifest = makeManifest(alice_pk, alice_auth, alice_sk,
                                                now);
    CHECK(store_a.addCollection(manifest, now, err), "alice collection stored");

    std::vector<FeedEntry> first_batch;
    for (uint64_t seq = 1; seq <= 3; ++seq) {
        uint64_t allocated = 0;
        CHECK(store_a.allocateSeq(alice_pk, allocated, err) && allocated == seq,
              "allocate first batch seq");
        first_batch.push_back(makePost(
            alice_pk, alice_auth, alice_sk, seq, 1000 + seq,
            "post " + std::to_string(seq),
            seq == 2 ? manifest.id : ""));
    }
    FeedSegment seg1;
    CHECK(addSegment(store_a, alice_pk, alice_auth, alice_sk, first_batch,
                     genesisFeedHash(), now, &seg1, err),
          "alice segment 1 added");

    std::vector<FeedEntry> second_batch;
    for (uint64_t seq = 4; seq <= 5; ++seq) {
        uint64_t allocated = 0;
        CHECK(store_a.allocateSeq(alice_pk, allocated, err) && allocated == seq,
              "allocate second batch seq");
        second_batch.push_back(makePost(
            alice_pk, alice_auth, alice_sk, seq, 1000 + seq,
            "post " + std::to_string(seq), ""));
    }
    FeedSegment seg2;
    CHECK(addSegment(store_a, alice_pk, alice_auth, alice_sk, second_batch,
                     seg1.id, now, &seg2, err),
          "alice segment 2 added");

    /* Wire frame validation. */
    {
        std::string encoded;
        CatalogSyncMessage hello;
        hello.type = CatalogSyncType::Hello;
        FeedHead h;
        h.author = alice_pk;
        h.head_seq = 5;
        h.head_segment = seg2.id;
        hello.heads.push_back(h);
        CHECK(encodeCatalogSyncMessage(hello, encoded, err),
              "hello encoded");
        CatalogSyncMessage decoded;
        CHECK(decodeCatalogSyncMessage(encoded, decoded, err) &&
                  decoded.type == CatalogSyncType::Hello &&
                  decoded.heads.size() == 1 &&
                  decoded.heads[0].head_seq == 5,
              "hello decoded");

        CatalogSyncMessage bad_type;
        bad_type.type = static_cast<CatalogSyncType>(999);
        CHECK(!encodeCatalogSyncMessage(bad_type, encoded, err),
              "unknown type encode rejected");
        CHECK(!decodeCatalogSyncMessage("not-bencode", decoded, err),
              "garbage frame rejected");
        std::string truncated = encoded.substr(0, encoded.size() / 2);
        CHECK(!decodeCatalogSyncMessage(truncated, decoded, err),
              "truncated frame rejected");
        CatalogSyncMessage want;
        want.type = CatalogSyncType::WantSegments;
        want.author = alice_pk;
        want.after_seq = 0;
        want.limit = 0;
        CHECK(!encodeCatalogSyncMessage(want, encoded, err),
              "zero segment limit rejected");
        CatalogSyncMessage want_coll;
        want_coll.type = CatalogSyncType::WantCollections;
        want_coll.ids = {"not-a-collection"};
        CHECK(!encodeCatalogSyncMessage(want_coll, encoded, err),
              "bad collection id rejected");
    }

    /* Pull exchange: empty Bob learns Alice's feed, segments and collection. */
    CatalogSyncSession session_a(store_a);
    CatalogSyncSession session_b(store_b);
    {
        struct Queued {
            int target; /* 0 = A, 1 = B */
            CatalogSyncMessage msg;
        };
        std::deque<Queued> queue;
        CatalogSyncMessage hello_a, hello_b;
        CHECK(session_a.makeHello(hello_a, err), "alice hello built");
        CHECK(session_b.makeHello(hello_b, err), "bob hello built");
        CHECK(hello_a.heads.size() == 1 && hello_a.heads[0].head_seq == 5,
              "alice hello contains head");
        CHECK(hello_b.heads.empty(), "bob hello initially empty");
        queue.push_back({1, hello_a});
        queue.push_back({0, hello_b});

        int steps = 0;
        while (!queue.empty() && steps < 100) {
            Queued q = std::move(queue.front());
            queue.pop_front();
            std::string wire;
            if (!encodeCatalogSyncMessage(q.msg, wire, err)) {
                CHECK(false, "sync reply encodes");
                break;
            }
            CatalogSyncMessage decoded;
            if (!decodeCatalogSyncMessage(wire, decoded, err)) {
                CHECK(false, "sync reply decodes");
                break;
            }
            CatalogSyncSession &sess = q.target == 0 ? session_a : session_b;
            std::vector<CatalogSyncMessage> replies;
            if (!sess.handleMessage(decoded, now, replies, err)) {
                std::fprintf(stderr, "sync handler error: %s\n", err.c_str());
                CHECK(false, "sync handler succeeds");
                break;
            }
            for (CatalogSyncMessage &r : replies)
                queue.push_back({q.target == 0 ? 1 : 0, std::move(r)});
            ++steps;
        }
        CHECK(queue.empty(), "sync exchange terminates");
        CHECK(steps > 0 && steps < 100, "sync exchange completes");
    }

    {
        FeedHead head_a, head_b;
        CHECK(store_a.head(alice_pk, head_a, err) && head_a.head_seq == 5,
              "alice head intact");
        CHECK(store_b.head(alice_pk, head_b, err) && head_b.head_seq == 5 &&
                  head_b.head_segment == seg2.id,
              "bob synced alice head");
        std::vector<FeedEntry> entries;
        CHECK(store_b.entriesAfter(alice_pk, 0, 10, entries, err) &&
                  entries.size() == 5 && entries[2].seq == 3 &&
                  entries[2].text == "post 3" && entries[1].media.size() == 1,
              "bob synced entries");
        CollectionManifest got;
        CHECK(store_b.getCollection(manifest.id, got, err) &&
                  got.id == manifest.id && got.files.size() == 1,
              "bob synced collection manifest");
    }

    /* Head update pulls the next segment. */
    {
        uint64_t allocated = 0;
        CHECK(store_a.allocateSeq(alice_pk, allocated, err) && allocated == 6,
              "allocate seq 6");
        FeedEntry e6 = makePost(alice_pk, alice_auth, alice_sk, 6, 1006,
                                "post 6", "");
        FeedSegment seg3;
        CHECK(addSegment(store_a, alice_pk, alice_auth, alice_sk, {e6},
                         seg2.id, now, &seg3, err),
              "alice segment 3 added");
        FeedHead new_head;
        CHECK(store_a.head(alice_pk, new_head, err), "alice new head");
        CatalogSyncMessage update = CatalogSyncSession::makeHeadUpdate(new_head);
        std::vector<CatalogSyncMessage> replies;
        CHECK(session_b.handleMessage(update, now, replies, err) &&
                  replies.size() == 1 &&
                  replies[0].type == CatalogSyncType::WantSegments &&
                  replies[0].after_seq == 5,
              "head update requests tail segment");
        std::vector<CatalogSyncMessage> seg_reply;
        CHECK(session_a.handleMessage(replies[0], now, seg_reply, err) &&
                  seg_reply.size() == 1 && seg_reply[0].items.size() == 1,
              "alice serves tail segment");
        CHECK(session_b.handleMessage(seg_reply[0], now, replies, err),
              "bob imports tail segment");
        FeedHead bob_head;
        CHECK(store_b.head(alice_pk, bob_head, err) && bob_head.head_seq == 6,
              "bob head advanced to 6");
    }

    /* Tampered segment inside a valid frame is rejected. */
    {
        std::string raw;
        CHECK(store_a.getSegmentRaw(seg1.id, raw, err),
              "load segment raw");
        const size_t pos = raw.find("post 1");
        CHECK(pos != std::string::npos, "find entry text");
        if (pos != std::string::npos) {
            raw.replace(pos, 6, "post X");
            CatalogSyncMessage bad;
            bad.type = CatalogSyncType::Segments;
            bad.author = alice_pk;
            bad.items.push_back(raw);
            std::vector<CatalogSyncMessage> replies;
            std::string herr;
            CHECK(!session_b.handleMessage(bad, now, replies, herr),
                  "tampered segment import rejected by sync session");
        }
    }

    removeDb(path_a);
    removeDb(path_b);

    if (g_failures == 0)
        std::printf("test_catalog_sync: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
