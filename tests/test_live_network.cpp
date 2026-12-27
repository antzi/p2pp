#include "catalog_client.h"
#include "catalog_protocol.h"
#include "live_events.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

#include <sodium.h>

using namespace peeria::catalog;
using namespace peeria::live;

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

namespace {

const char *kCaps = "control,endorse,message,post,profile,react,sync,live";
using SecretKey = std::array<unsigned char, 64>;

void makeKeypair(unsigned char seed_byte, SecretKey &sk, std::string &pk_hex)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pk[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pk, sk.data(), seed);
    pk_hex = toHex(pk, sizeof(pk));
}

bool signBytes(const SecretKey &sk, const std::string &bytes,
               std::string &sig_hex)
{
    unsigned char sig[crypto_sign_BYTES];
    if (crypto_sign_detached(
            sig, nullptr,
            reinterpret_cast<const unsigned char *>(bytes.data()),
            static_cast<unsigned long long>(bytes.size()), sk.data()) != 0)
        return false;
    sig_hex = toHex(sig, sizeof(sig));
    return true;
}

struct Frame {
    std::string from;
    std::string to;
    bool catalog;
    std::string wire;
};

} // namespace

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    SecretKey alice_root_sk, alice_dev_sk, bob_root_sk, bob_dev_sk;
    std::string alice_pk, alice_dev_pk, bob_pk, bob_dev_pk;
    makeKeypair(31, alice_root_sk, alice_pk);
    makeKeypair(32, alice_dev_sk, alice_dev_pk);
    makeKeypair(33, bob_root_sk, bob_pk);
    makeKeypair(34, bob_dev_sk, bob_dev_pk);
    AuthFields alice_auth, bob_auth;
    std::string err;
    CHECK(makeAuthFields(alice_root_sk.data(), alice_dev_sk.data(), "Alice",
                         "primary", kCaps, now, now + 86400, alice_auth, err),
          "alice live auth fields");
    CHECK(makeAuthFields(bob_root_sk.data(), bob_dev_sk.data(), "Bob",
                         "primary", kCaps, now, now + 86400, bob_auth, err),
          "bob live auth fields");

    const std::string root =
        (std::filesystem::temp_directory_path() /
         ("peeria-live-net-" + std::to_string(::getpid()))).string();
    const std::string dir_a = root + "/alice";
    const std::string dir_b = root + "/bob";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(dir_a);
    std::filesystem::create_directories(dir_b);

    CatalogClient alice(dir_a);
    CatalogClient bob(dir_b);
    CHECK(alice.open(err), "alice catalog opens");
    CHECK(bob.open(err), "bob catalog opens");
    CatalogIdentity aid;
    aid.identity_pk = alice_pk;
    aid.root_pk = alice_pk;
    aid.device_pk = alice_dev_pk;
    aid.device_cert = alice_auth.device_cert;
    aid.root_chain = alice_auth.root_chain;
    alice.setIdentity(aid);
    CatalogIdentity bid;
    bid.identity_pk = bob_pk;
    bid.root_pk = bob_pk;
    bid.device_pk = bob_dev_pk;
    bid.device_cert = bob_auth.device_cert;
    bid.root_chain = bob_auth.root_chain;
    bob.setIdentity(bid);

    std::deque<Frame> queue;
    int bob_chunks = 0;
    std::vector<std::string> bob_states;
    CatalogClientCallbacks acb, bcb;
    acb.sign = [&](const std::string &bytes, std::string &sig) {
        return signBytes(alice_dev_sk, bytes, sig);
    };
    bcb.sign = [&](const std::string &bytes, std::string &sig) {
        return signBytes(bob_dev_sk, bytes, sig);
    };
    acb.send_catalog = [&](const std::string &to, const std::string &wire) {
        if (to != alice_pk)
            queue.push_back({alice_pk, to, true, wire});
        return 0;
    };
    bcb.send_catalog = [&](const std::string &to, const std::string &wire) {
        if (to != bob_pk)
            queue.push_back({bob_pk, to, true, wire});
        return 0;
    };
    acb.send_content = [&](const std::string &to, const std::string &wire) {
        if (to != alice_pk)
            queue.push_back({alice_pk, to, false, wire});
        return 0;
    };
    bcb.send_content = [&](const std::string &to, const std::string &wire) {
        if (to != bob_pk)
            queue.push_back({bob_pk, to, false, wire});
        return 0;
    };
    acb.list_contacts = [&]() { return std::vector<std::string>{bob_pk}; };
    bcb.list_contacts = [&]() { return std::vector<std::string>{alice_pk}; };
    acb.is_contact = [&](const std::string &pk) { return pk == bob_pk; };
    bcb.is_contact = [&](const std::string &pk) { return pk == alice_pk; };
    acb.allow_live_seeding = [](const std::string &, const std::string &) {
        return true;
    };
    bcb.allow_live_seeding = [](const std::string &, const std::string &) {
        return true;
    };
    bcb.on_live_chunk = [&](const std::string &, uint64_t) { ++bob_chunks; };
    bcb.on_live_state = [&](const std::string &, const std::string &state) {
        bob_states.push_back(state);
    };
    alice.setCallbacks(acb);
    bob.setCallbacks(bcb);

    auto pump = [&]() {
        int guard = 0;
        while (!queue.empty() && guard++ < 10000) {
            Frame f = queue.front();
            queue.pop_front();
            if (f.to == alice_pk) {
                if (f.catalog)
                    alice.handleCatalogMessage(f.from, f.wire, now);
                else
                    alice.handleContentMessage(f.from, f.wire, now);
            } else if (f.to == bob_pk) {
                if (f.catalog)
                    bob.handleCatalogMessage(f.from, f.wire, now);
                else
                    bob.handleContentMessage(f.from, f.wire, now);
            }
        }
    };

    LiveConfig cfg;
    cfg.media = "video";
    cfg.audience.name = "anyone";
    FeedEntry announce;
    CHECK(alice.publishLiveAnnouncement("Alice live test", cfg, announce, err),
          "announcement post queued");
    LiveStateRecord live;
    live.event_id = announce.id;
    live.author = alice_pk;
    live.state = "live";
    live.seq = 1;
    live.issued_at = now;
    live.started_at = now;
    live.media = "video";
    live.audience.name = "anyone";
    live.has_audience = true;
    FeedEntry state_entry;
    CHECK(alice.publishLiveState(announce.id, live, state_entry, err),
          "live state queued");
    CHECK(alice.flushPending(now, err), "alice flushes live announcement/state");
    pump();
    LiveEffectiveState bob_eff;
    CHECK(bob.getLiveEffectiveState(announce.id, bob_eff, err) &&
              bob_eff.configured && bob_eff.state == "live",
          "bob synced signed live announcement and state via feed");
    /* Bob's imported announcement triggers a seed Join to Alice; deliver it
     * and the Empty Have reply so Alice marks Bob interested. */
    pump();

    LiveChunk c1, c2;
    CHECK(alice.publishLiveChunk(announce.id, "chunk-one-payload",
                                 "video/webm", false, c1, err),
          "alice publishes first live chunk");
    pump();
    CHECK(bob_chunks == 1, "bob received first live chunk through swarm join");
    CHECK(bob.publishLiveChunk(announce.id, "x", "video/webm", false, c2,
                               err) == false,
          "non-author cannot publish live chunks");
    CHECK(alice.publishLiveChunk(announce.id, "chunk-two-payload",
                                 "video/webm", false, c2, err),
          "alice publishes second live chunk");
    pump();
    CHECK(bob_chunks == 2 && c2.seq == 2 && c2.prev_hash == c1.hash,
          "second live chunk is hash-chained and relayed");
    {
        peeria::live::LiveChunkStore bob_store(dir_b);
        std::string payload1, payload2;
        CHECK(bob_store.chunkCount(announce.id) == 2,
              "bob seeded two live chunks in background");
        CHECK(bob_store.readChunkPayload(announce.id, 1, payload1, err) &&
                  payload1 == "chunk-one-payload" &&
                  bob_store.readChunkPayload(announce.id, 2, payload2, err) &&
                  payload2 == "chunk-two-payload",
              "bob live chunk payloads match chain order");
    }

    /* Access control: nobody audience denies Bob's seeded Join. */
    LiveConfig nobody_cfg;
    nobody_cfg.audience.name = "nobody";
    FeedEntry secret_announce;
    CHECK(alice.publishLiveAnnouncement("Secret live", nobody_cfg,
                                        secret_announce, err),
          "restricted live announcement queued");
    LiveStateRecord secret_live = live;
    secret_live.event_id = secret_announce.id;
    secret_live.audience.name = "nobody";
    CHECK(alice.publishLiveState(secret_announce.id, secret_live, state_entry,
                                 err),
          "restricted live state queued");
    CHECK(alice.flushPending(now, err), "restricted live event flushed");
    pump();
    pump();
    CHECK(bob.isLiveEventDenied(secret_announce.id),
          "restricted live audience denies non-author seed/view join");

    /* Replay finalization + signed tombstone purges Bob's local copy. */
    const std::string replay_src = root + "/replay.webm";
    {
        std::ofstream out(replay_src, std::ios::binary | std::ios::trunc);
        out << "recorded-live-replay-bytes";
    }
    CollectionManifest replay_manifest;
    CHECK(alice.publishLocalCollection(
              "Alice live replay",
              {{"replay.webm", replay_src, "video/webm", "video"}},
              now, replay_manifest, err),
          "replay collection published");
    LiveStateRecord ended;
    ended.event_id = announce.id;
    ended.author = alice_pk;
    ended.state = "ended";
    ended.seq = 2;
    ended.issued_at = now + 1;
    ended.started_at = now;
    ended.ended_at = now + 1;
    ended.media = "video";
    ended.audience.name = "anyone";
    ended.has_audience = true;
    ended.chunk_count = 2;
    ended.final_chunk_hash = c2.hash;
    ended.replay.present = true;
    ended.replay.collection = replay_manifest.id;
    ended.replay.path = "replay.webm";
    ended.replay.name = "replay.webm";
    ended.replay.size = 27;
    ended.replay.mime = "video/webm";
    ended.replay.kind = "video";
    ended.replay.chunk_count = 2;
    ended.replay.final_chunk_hash = c2.hash;
    CHECK(alice.publishLiveState(announce.id, ended, state_entry, err),
          "ended state with replay reference queued");
    CHECK(alice.flushPending(now + 1, err), "ended state flushed");
    pump();
    LiveEffectiveState ended_eff;
    CHECK(bob.getLiveEffectiveState(announce.id, ended_eff, err) &&
              ended_eff.state == "ended" &&
              ended_eff.replay.present &&
              ended_eff.replay.collection == replay_manifest.id,
          "bob observes ended state and replay collection reference");
    /* Bob fetches the replay collection through normal catalog content sync. */
    CatalogFetchResult fetch;
    bob.requestCollection(alice_pk, replay_manifest.id);
    pump();
    CatalogCollectionStatus bst;
    CHECK(bob.collectionStatus(replay_manifest.id, bst, err) &&
              bst.blocks_known,
          "bob synced replay collection manifest");
    CHECK(bob.fetchCollection(replay_manifest.id, {}, now + 1, fetch, err),
          "bob fetches replay collection");
    pump();
    CHECK(bob.collectionStatus(replay_manifest.id, bst, err) &&
              bst.blocks_present == bst.block_count,
          "bob holds complete replay copy");

    LiveStateRecord removed;
    removed.event_id = announce.id;
    removed.author = alice_pk;
    removed.state = "replay_removed";
    removed.seq = 3;
    removed.issued_at = now + 2;
    removed.started_at = now;
    removed.ended_at = now + 1;
    removed.media = "video";
    removed.audience.name = "anyone";
    removed.has_audience = true;
    removed.replay_removed = true;
    removed.replay = ended.replay;
    CHECK(alice.publishLiveState(announce.id, removed, state_entry, err),
          "replay removal tombstone queued");
    CHECK(alice.flushPending(now + 2, err), "tombstone flushed");
    pump();
    LiveEffectiveState removed_eff;
    CHECK(bob.getLiveEffectiveState(announce.id, removed_eff, err) &&
              removed_eff.state == "replay_removed" &&
              removed_eff.replay_removed && !removed_eff.replay.present,
          "bob merges signed replay tombstone");
    bool collection_exists = true;
    CHECK(bob.store().hasCollection(replay_manifest.id, collection_exists, err) &&
              !collection_exists,
          "signed tombstone purged replay collection metadata on peer");
    {
        peeria::live::LiveChunkStore bob_store(dir_b);
        CHECK(bob_store.chunkCount(announce.id) == 0,
              "signed tombstone purged seeded live chunks on peer");
    }
    bool saw_removed_state = false;
    for (const std::string &s : bob_states)
        if (s == "replay_removed")
            saw_removed_state = true;
    CHECK(saw_removed_state, "live_state callback notified replay tombstone");

    std::filesystem::remove_all(root, ec);
    if (g_failures) {
        std::fprintf(stderr, "test_live_network: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_live_network: all checks passed\n");
    return 0;
}
