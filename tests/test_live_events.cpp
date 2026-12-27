#include "live_events.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "feed.h"
#include "json.h"
#include "peer_policy.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <sodium.h>

extern "C" {
#include "p2pp/identity.h"
}

using namespace peeria;
using namespace peeria::catalog;
using namespace peeria::live;

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

namespace {

const char *kCaps = "control,endorse,message,post,profile,react,sync,live";

void makeKey(unsigned char seed_byte, unsigned char sk[64], std::string &pk_hex)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pk[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pk, sk, seed);
    pk_hex = toHex(pk, sizeof(pk));
}

AuthFields makeAuth(const unsigned char sk[64], uint64_t now)
{
    AuthFields auth;
    std::string err;
    if (!makeAuthFields(sk, sk, "Live Test Device", "primary", kCaps, now,
                        now + 86400 * 30, auth, err))
        return AuthFields();
    return auth;
}

std::string makeFollowEnvelope(const unsigned char sk[64], AuthFields auth,
                               const std::string &follower,
                               const std::string &followee,
                               const std::string &action, uint64_t seq,
                               uint64_t now)
{
    peer::FollowRecord rec;
    rec.action = action;
    rec.follower = follower;
    rec.followee = followee;
    rec.seq = seq;
    rec.issued_at = now;
    std::string err;
    if (!peer::validateFollowRecord(rec, err))
        return std::string();
    const std::string payload = peer::followRecordPayloadJson(rec);
    const std::string kind = peer::followRecordEnvelopeKind(rec);
    std::string signing_bytes;
    if (!envelopeSigningBytes(kind, payload, follower, auth.root_pk,
                              auth.device_pk, auth.device_cert,
                              auth.root_chain, signing_bytes, err))
        return std::string();
    std::string sig_hex;
    if (!signBytesDetached(signing_bytes, sk, sig_hex, err))
        return std::string();
    char *b64 = p2pp_base64url_encode(
        reinterpret_cast<const unsigned char *>(payload.data()), payload.size());
    if (!b64)
        return std::string();
    std::string out = "{\"peeria_envelope\":1,\"kind\":" +
        json::quote(kind) + ",\"author\":" + json::quote(follower) +
        ",\"root_pk\":" + json::quote(auth.root_pk) +
        ",\"device_cert\":" + json::quote(auth.device_cert) +
        ",\"root_chain\":[],\"payload\":" + json::quote(b64) +
        ",\"sig_alg\":\"ed25519\",\"sig\":" + json::quote(sig_hex) + "}";
    std::free(b64);
    return out;
}

struct LookupCtx {
    std::string follower;
    std::string followee;
    peer::FollowRecord latest;
    bool found = false;
};

bool lookupFollow(void *ctx, const std::string &follower,
                  const std::string &followee, peer::FollowRecord &latest,
                  bool &found)
{
    LookupCtx *c = static_cast<LookupCtx *>(ctx);
    if (c && c->found && follower == c->follower && followee == c->followee) {
        latest = c->latest;
        found = true;
        return true;
    }
    found = false;
    return true;
}

void testConfigAndState()
{
    uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    LiveConfig cfg;
    cfg.media = "video";
    cfg.scheduled_at = now + 600;
    cfg.audience.name = "followers+following";
    cfg.chunk_ms = 1500;
    std::string err;
    CHECK(validateLiveConfig(cfg, err), "valid live config accepted");
    const std::string base = "{\"discoverable\":true,\"hashtags\":[\"live\"]}";
    const std::string extra = buildLiveConfigExtra(base, cfg, err);
    CHECK(!extra.empty(), "live config merged into post extra");
    json::Value parsed;
    CHECK(json::parse(extra, parsed) && parsed.isObject() &&
              parsed.has("hashtags") && parsed.has("live"),
          "post extra preserves post metadata and adds live block");
    LiveConfig out;
    bool present = false;
    CHECK(parseLiveConfigExtra(extra, out, present, err) && present,
          "live config parsed from post extra");
    CHECK(out.media == "video" && out.scheduled_at == cfg.scheduled_at &&
              out.audience.name == "followers+following" &&
              out.chunk_ms == 1500 && out.encryption == "none",
          "live config fields round-trip");
    LiveConfig bad = cfg;
    bad.media = "hologram";
    CHECK(!validateLiveConfig(bad, err), "invalid live media rejected");
    bad = cfg;
    bad.encryption = "xchacha";
    CHECK(!validateLiveConfig(bad, err),
          "encrypted live chunks rejected until benchmarked phase");

    const std::string event_id(64, 'a');
    const std::string author(64, 'b');
    LiveConfig live_cfg;
    live_cfg.scheduled_at = now + 60;
    LiveStateRecord r1;
    r1.event_id = event_id;
    r1.author = author;
    r1.state = "scheduled";
    r1.seq = 1;
    r1.issued_at = now;
    CHECK(validateLiveStateRecord(r1, err), "scheduled state record valid");
    LiveStateRecord r2 = r1;
    r2.state = "live";
    r2.seq = 2;
    r2.started_at = now + 61;
    CHECK(validateLiveStateRecord(r2, err), "live state record valid");
    LiveStateRecord r3 = r1;
    r3.state = "ended";
    r3.seq = 3;
    r3.started_at = now + 61;
    r3.ended_at = now + 120;
    r3.replay.present = true;
    r3.replay.collection = std::string(64, 'c');
    r3.replay.path = "replay.webm";
    r3.replay.name = "replay.webm";
    r3.replay.mime = "video/webm";
    r3.replay.kind = "video";
    r3.replay.size = 1234;
    r3.replay.chunk_count = 2;
    r3.chunk_count = 2;
    std::string extra3 = buildLiveStateExtra(r3);
    LiveStateRecord parsed_state;
    bool present_state = false;
    CHECK(parseLiveStateExtra(extra3, parsed_state, present_state, err) &&
              present_state && parsed_state.state == "ended" &&
              parsed_state.replay.present &&
              parsed_state.replay.collection == r3.replay.collection,
          "ended state with replay round-trips");
    LiveEffectiveState effective = mergeLiveState(
        event_id, author, live_cfg, {r3, r2, r1});
    CHECK(effective.configured && effective.state == "ended" &&
              effective.state_seq == 3 && effective.started_at == now + 61 &&
              effective.ended_at == now + 120 && effective.replay.present &&
              !effective.replay_removed,
          "state records merge by monotonic seq and attach replay collection");
    LiveStateRecord r4 = r1;
    r4.state = "replay_removed";
    r4.seq = 4;
    r4.replay_removed = true;
    r4.replay = r3.replay;
    CHECK(validateLiveStateRecord(r4, err),
          "signed replay tombstone carries removed collection id");
    LiveEffectiveState removed = mergeLiveState(
        event_id, author, live_cfg, {r1, r2, r3, r4});
    CHECK(removed.state == "replay_removed" && removed.replay_removed &&
              !removed.replay.present && removed.state_seq == 4,
          "replay tombstone clears effective replay while retaining purge id");
    LiveStateRecord bad_state = r2;
    bad_state.seq = 0;
    CHECK(!validateLiveStateRecord(bad_state, err),
          "state record without seq rejected");
    bad_state = r2;
    bad_state.replay = r3.replay;
    CHECK(!validateLiveStateRecord(bad_state, err),
          "replay ref rejected during live state");
    bad_state = r3;
    bad_state.replay.collection = "short";
    CHECK(!validateLiveStateRecord(bad_state, err),
          "invalid replay collection rejected");
    const std::string effective_json = effectiveLiveStateJson(effective);
    CHECK(effective_json.find("\"replay_removed\":false") != std::string::npos &&
              effective_json.find("\"state\":\"ended\"") != std::string::npos,
          "effective state JSON exposes lifecycle and replay");
}

void testAudience()
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char author_sk[64], viewer_sk[64], other_sk[64];
    std::string author, viewer, other;
    makeKey(0x11, author_sk, author);
    makeKey(0x22, viewer_sk, viewer);
    makeKey(0x33, other_sk, other);
    AuthFields author_auth = makeAuth(author_sk, now);
    AuthFields viewer_auth = makeAuth(viewer_sk, now);
    AuthFields other_auth = makeAuth(other_sk, now);
    std::string err;
    LiveAudience aud;
    CHECK(parseLiveAudienceName("anyone", aud, err), "anyone audience parses");
    CHECK(liveAudienceAllows(aud, author, other, false, {}, now, nullptr,
                             nullptr, err),
          "anyone allows unknown viewers");
    CHECK(parseLiveAudienceName("nobody", aud, err), "nobody audience parses");
    CHECK(liveAudienceAllows(aud, author, author, false, {}, now, nullptr,
                             nullptr, err),
          "author always allowed even for nobody audience");
    CHECK(!liveAudienceAllows(aud, author, other, false, {}, now, nullptr,
                              nullptr, err),
          "nobody denies other viewers");
    CHECK(parseLiveAudienceName("contacts", aud, err), "contacts parses");
    CHECK(liveAudienceAllows(aud, author, viewer, true, {}, now, nullptr,
                             nullptr, err),
          "contacts audience allows contacts");
    CHECK(!liveAudienceAllows(aud, author, viewer, false, {}, now, nullptr,
                              nullptr, err),
          "contacts audience denies non-contacts");

    const std::string viewer_follows_author = makeFollowEnvelope(
        viewer_sk, viewer_auth, viewer, author, "follow", 1, now);
    const std::string author_follows_viewer = makeFollowEnvelope(
        author_sk, author_auth, author, viewer, "follow", 1, now);
    CHECK(!viewer_follows_author.empty() && !author_follows_viewer.empty(),
          "follow proof envelopes signed");

    CHECK(parseLiveAudienceName("followers", aud, err), "followers parses");
    CHECK(liveAudienceAllows(aud, author, viewer, false,
                             {viewer_follows_author}, now, nullptr, nullptr,
                             err),
          "followers audience accepts signed follower proof");
    CHECK(!liveAudienceAllows(aud, author, viewer, false, {}, now, nullptr,
                              nullptr, err),
          "followers audience rejects missing proof");
    LookupCtx revoked;
    revoked.follower = viewer;
    revoked.followee = author;
    revoked.latest.action = "unfollow";
    revoked.latest.seq = 2;
    revoked.found = true;
    CHECK(!liveAudienceAllows(aud, author, viewer, false,
                              {viewer_follows_author}, now, lookupFollow,
                              &revoked, err),
          "revoked follow proof rejected using latest follow state");
    CHECK(parseLiveAudienceName("following", aud, err), "following parses");
    CHECK(liveAudienceAllows(aud, author, viewer, false,
                             {author_follows_viewer}, now, nullptr, nullptr,
                             err),
          "following audience accepts author-follows-viewer proof");
    CHECK(parseLiveAudienceName("followers+following", aud, err),
          "followers+following parses");
    CHECK(liveAudienceAllows(aud, author, viewer, false,
                             {author_follows_viewer}, now, nullptr, nullptr,
                             err),
          "combined audience allows either relation");
    CHECK(parseLiveAudienceName("friends", aud, err), "friends parses");
    CHECK(!liveAudienceAllows(aud, author, viewer, false,
                              {viewer_follows_author}, now, nullptr, nullptr,
                              err),
          "friends audience requires mutual proofs");
    CHECK(liveAudienceAllows(aud, author, viewer, false,
                             {viewer_follows_author, author_follows_viewer},
                             now, nullptr, nullptr, err),
          "friends audience accepts mutual proofs");
    CHECK(!parseLiveAudienceName("aliens", aud, err),
          "unknown live audience rejected");
}

void testChunksAndWire()
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char sk[64];
    std::string pk;
    makeKey(0x44, sk, pk);
    AuthFields auth = makeAuth(sk, now);
    const std::string event_id(64, 'd');
    LiveChunk chunk;
    chunk.event_id = event_id;
    chunk.author = pk;
    chunk.seq = 1;
    chunk.ts = now;
    chunk.prev_hash = std::string(64, '0');
    chunk.mime = "video/webm";
    chunk.data = std::string("\x1a\x45\xdf\xa3hello-live", 14);
    chunk.auth = auth;
    std::string signing_bytes, err;
    CHECK(prepareLiveChunk(chunk, signing_bytes, err),
          "live chunk prepared and hash computed");
    CHECK(chunk.hash.size() == 64, "live chunk hash is 64 hex");
    CHECK(signBytesDetached(signing_bytes, sk, chunk.auth.sig, err),
          "live chunk signed with device key");
    CHECK(verifyLiveChunk(chunk, now, 300, err),
          "signed live chunk verifies");
    LiveChunk tampered = chunk;
    tampered.data[0] ^= 0x01;
    CHECK(!verifyLiveChunk(tampered, now, 300, err),
          "tampered live chunk rejected");
    LiveChunk bad_auth = chunk;
    bad_auth.auth.sig = std::string(128, '0');
    CHECK(!verifyLiveChunk(bad_auth, now, 300, err),
          "forged live chunk signature rejected");
    LiveChunk no_live_cap = chunk;
    AuthFields old_auth;
    CHECK(makeAuthFields(sk, sk, "Old", "primary",
                         "control,endorse,message,post,profile,react,sync",
                         now, now + 86400, old_auth, err),
          "legacy capability cert created");
    no_live_cap.auth = old_auth;
    CHECK(prepareLiveChunk(no_live_cap, signing_bytes, err) &&
              signBytesDetached(signing_bytes, sk, no_live_cap.auth.sig, err) &&
              !verifyLiveChunk(no_live_cap, now, 300, err),
          "live chunk requires live device capability");
    const std::string chunk_json = buildLiveChunkJson(chunk);
    LiveChunk parsed;
    CHECK(parseLiveChunkJson(chunk_json, parsed, err) &&
              parsed.data == chunk.data && parsed.hash == chunk.hash &&
              verifyLiveChunk(parsed, now, 300, err),
          "live chunk JSON round-trips and verifies");

    LiveWireMessage announce;
    announce.type = LiveWireType::Announce;
    announce.event_id = event_id;
    announce.author = pk;
    announce.media = "video";
    announce.audience = "anyone";
    announce.scheduled_at = now + 30;
    announce.live = true;
    announce.active = true;
    announce.proof_envelopes = {makeFollowEnvelope(
        sk, auth, pk, std::string(64, 'e'), "follow", 1, now)};
    std::string wire;
    CHECK(encodeLiveWireMessage(announce, wire, err) && isLiveWireFrame(wire),
          "live announce wire frame encodes with magic prefix");
    LiveWireMessage decoded;
    CHECK(decodeLiveWireMessage(wire, decoded, err) &&
              decoded.type == LiveWireType::Announce &&
              decoded.event_id == event_id && decoded.live &&
              decoded.scheduled_at == announce.scheduled_at &&
              decoded.proof_envelopes.size() == 1,
          "live announce wire frame decodes");
    LiveWireMessage want;
    want.type = LiveWireType::Have;
    want.event_id = event_id;
    want.author = pk;
    want.have_ranges = {{1, 4}, {7, 9}};
    CHECK(encodeLiveWireMessage(want, wire, err) &&
              decodeLiveWireMessage(wire, decoded, err) &&
              decoded.have_ranges.size() == 2 &&
              decoded.have_ranges[1].second == 9,
          "live have ranges round-trip");
    LiveWireMessage chunk_wire;
    chunk_wire.type = LiveWireType::Chunk;
    chunk_wire.event_id = event_id;
    chunk_wire.author = pk;
    chunk_wire.has_chunk = true;
    chunk_wire.chunk = chunk;
    CHECK(encodeLiveWireMessage(chunk_wire, wire, err) &&
              decodeLiveWireMessage(wire, decoded, err) &&
              decoded.has_chunk && decoded.chunk.data == chunk.data &&
              decoded.chunk.hash == chunk.hash,
          "live chunk wire frame round-trips");
    CHECK(!isLiveWireFrame("garbage") &&
              !decodeLiveWireMessage("garbage", decoded, err),
          "non-live frame rejected");
}

void testChunkStore()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("peeria-live-test-" + std::to_string(::getpid()) + "-" +
         std::to_string(std::time(nullptr)));
    std::filesystem::create_directories(root);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char sk[64];
    std::string pk;
    makeKey(0x55, sk, pk);
    AuthFields auth = makeAuth(sk, now);
    const std::string event_id(64, 'f');
    LiveChunkStore store(root.string());
    LiveChunk c1;
    c1.event_id = event_id;
    c1.author = pk;
    c1.seq = 1;
    c1.ts = now;
    c1.prev_hash = std::string(64, '0');
    c1.mime = "video/webm";
    c1.data = "first-chunk-";
    c1.auth = auth;
    std::string signing_bytes, err;
    CHECK(prepareLiveChunk(c1, signing_bytes, err) &&
              signBytesDetached(signing_bytes, sk, c1.auth.sig, err) &&
              store.writeChunk(c1, err),
          "first live chunk stored");
    LiveChunk c2 = c1;
    c2.seq = 2;
    c2.prev_hash = c1.hash;
    c2.data = "second-chunk";
    c2.auth.sig.clear();
    CHECK(prepareLiveChunk(c2, signing_bytes, err) &&
              signBytesDetached(signing_bytes, sk, c2.auth.sig, err) &&
              store.writeChunk(c2, err),
          "hash-chained second live chunk stored");
    CHECK(store.chunkCount(event_id) == 2,
          "chunk store reports contiguous chunk count");
    const std::string out_path = (root / "replay.webm").string();
    uint64_t total = 0;
    CHECK(store.assembleFile(event_id, out_path, total, err) &&
              total == c1.data.size() + c2.data.size(),
          "live chunks assemble into replay file");
    std::ifstream in(out_path, std::ios::binary);
    std::string joined((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
    CHECK(joined == "first-chunk-second-chunk",
          "assembled replay contains chunks in order");
    CHECK(store.totalBytes(event_id) == total && store.purgeEvent(event_id, err),
          "chunk store reports size and purges event data");
    std::filesystem::remove_all(root);
}

void testCatalogStoreIntegration()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() /
        ("peeria-live-store-" + std::to_string(::getpid()) + "-" +
         std::to_string(std::time(nullptr)));
    std::filesystem::create_directories(root);
    CatalogStore store((root / "catalog.db").string());
    CHECK(store.ok(), "catalog store opens for live events");
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char sk[64];
    std::string pk;
    makeKey(0x66, sk, pk);
    AuthFields auth = makeAuth(sk, now);
    std::string err;
    LiveConfig cfg;
    cfg.audience.name = "anyone";
    const std::string extra = buildLiveConfigExtra("", cfg, err);
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = "Live tonight";
    post.extra = extra;
    post.ts = now;
    post.auth = auth;
    CHECK(store.allocateSeq(pk, post.seq, err) && buildFeedEntry(post, sk, err),
          "live announcement post built");
    FeedHead head;
    CHECK(store.head(pk, head, err), "feed head read");
    FeedSegment seg1;
    CHECK(buildFeedSegment(pk, {buildFeedEntryJson(post)},
                           head.head_seq == 0 ? genesisFeedHash() : head.head_segment,
                           now, auth, sk, now, seg1, err) &&
              store.addSegment(seg1, now, err),
          "live announcement added to feed");
    LiveEffectiveState eff;
    CHECK(store.getEntryById(post.id, post, err), "announcement stored");
    LiveStateRecord sched;
    sched.event_id = post.id;
    sched.author = pk;
    sched.state = "scheduled";
    sched.seq = 1;
    sched.issued_at = now;
    sched.scheduled_at = now + 10;
    sched.media = "video";
    sched.audience.name = "anyone";
    sched.has_audience = true;
    FeedEntry state_entry;
    state_entry.kind = "live_state";
    state_entry.author = pk;
    state_entry.ts = now + 1;
    state_entry.extra = buildLiveStateExtra(sched);
    state_entry.auth = auth;
    CHECK(store.allocateSeq(pk, state_entry.seq, err) &&
              buildFeedEntry(state_entry, sk, err),
          "live_state feed entry built");
    CHECK(store.head(pk, head, err), "feed head after announcement");
    FeedSegment seg2;
    CHECK(buildFeedSegment(pk, {buildFeedEntryJson(state_entry)},
                           head.head_segment, now + 1, auth, sk, now + 1, seg2,
                           err) &&
              store.addSegment(seg2, now + 1, err),
          "live_state feed entry stored and indexed");
    LiveStateRecord found_record;
    bool found = false;
    CHECK(store.getLiveStateRecord(post.id, found_record, found, err) &&
              found && found_record.state == "scheduled" &&
              found_record.seq == 1,
          "store returns merged live state record");
    LiveStateRecord live = sched;
    live.state = "live";
    live.seq = 2;
    live.issued_at = now + 2;
    live.started_at = now + 2;
    FeedEntry live_entry;
    live_entry.kind = "live_state";
    live_entry.author = pk;
    live_entry.ts = now + 2;
    live_entry.extra = buildLiveStateExtra(live);
    live_entry.auth = auth;
    CHECK(store.allocateSeq(pk, live_entry.seq, err) &&
              buildFeedEntry(live_entry, sk, err),
          "second live_state feed entry built");
    CHECK(store.head(pk, head, err), "feed head after state 1");
    FeedSegment seg3;
    CHECK(buildFeedSegment(pk, {buildFeedEntryJson(live_entry)},
                           head.head_segment, now + 2, auth, sk, now + 2, seg3,
                           err) &&
              store.addSegment(seg3, now + 2, err),
          "second live_state indexed");
    CHECK(store.getLiveStateRecord(post.id, found_record, found, err) &&
              found && found_record.state == "live" && found_record.seq == 2,
          "latest live state replaces older state");
    LiveConfig parsed_cfg;
    bool present = false;
    CHECK(parseLiveConfigExtra(post.extra, parsed_cfg, present, err) &&
              present && parsed_cfg.audience.name == "anyone",
          "announcement config available from stored post");
    LiveEffectiveState merged = mergeLiveState(
        post.id, post.author, parsed_cfg, {found_record});
    CHECK(merged.state == "live" && merged.started_at == now + 2,
          "stored state merges into effective live state");
    std::string audience_err;
    CHECK(store.liveAudienceAllows(pk, merged.config.audience, std::string(64, '9'),
                                   false, {}, now, audience_err),
          "store audience check allows anyone default");
    std::string bad_err;
    LiveStateRecord bad = live;
    bad.replay_removed = true;
    bad.replay.present = true;
    bad.replay.collection = std::string(64, '1');
    bad.replay.path = "replay.webm";
    bad.replay.name = "replay.webm";
    bad.replay.mime = "video/webm";
    bad.replay.kind = "video";
    bad.state = "live";
    bad.seq = 3;
    FeedEntry bad_entry;
    bad_entry.kind = "live_state";
    bad_entry.author = pk;
    bad_entry.ts = now + 3;
    bad_entry.extra = buildLiveStateExtra(bad);
    bad_entry.auth = auth;
    CHECK(!buildFeedEntry(bad_entry, sk, bad_err),
          "invalid live_state feed entry rejected before signing");
    std::filesystem::remove_all(root);
}

} // namespace

int main()
{
    if (sodium_init() < 0) {
        std::fprintf(stderr, "FAIL: sodium_init\n");
        return 1;
    }
    testConfigAndState();
    testAudience();
    testChunksAndWire();
    testChunkStore();
    testCatalogStoreIntegration();
    if (g_failures) {
        std::fprintf(stderr, "test_live_events: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_live_events: all checks passed\n");
    return 0;
}
