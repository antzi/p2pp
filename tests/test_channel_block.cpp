#include "channel_block.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "feed.h"
#include "json.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <sodium.h>

extern "C" {
#include "p2pp/identity.h"
}

using namespace peeria::catalog;
using namespace peeria::channel;

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

static void makeKey(unsigned char seed_byte, unsigned char sk[64], std::string &pk)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pub[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pub, sk, seed);
    pk = toHex(pub, sizeof(pub));
}

static AuthFields makeAuth(const unsigned char sk[64], uint64_t now, std::string &err)
{
    AuthFields auth;
    makeAuthFields(sk, sk, "Channel Block Device", "primary",
                   "control,endorse,message,post,profile,react,sync", now,
                   now + 86400 * 30, auth, err);
    return auth;
}

static std::string makeEnvelope(const unsigned char sk[64], const AuthFields &auth,
                                const std::string &kind, const std::string &payload)
{
    std::string signing_bytes;
    std::string err;
    if (!envelopeSigningBytes(kind, payload, auth.root_pk, auth.root_pk,
                              auth.device_pk, auth.device_cert,
                              auth.root_chain, signing_bytes, err))
        return std::string();
    std::string sig;
    if (!signBytesDetached(signing_bytes, sk, sig, err))
        return std::string();
    char *b64 = p2pp_base64url_encode(
        reinterpret_cast<const unsigned char *>(payload.data()), payload.size());
    if (!b64)
        return std::string();
    std::string out = "{\"peeria_envelope\":1,\"kind\":" + peeria::json::quote(kind) +
        ",\"author\":" + peeria::json::quote(auth.root_pk) +
        ",\"root_pk\":" + peeria::json::quote(auth.root_pk) +
        ",\"device_cert\":" + peeria::json::quote(auth.device_cert) +
        ",\"root_chain\":[],\"payload\":" + peeria::json::quote(b64) +
        ",\"sig_alg\":\"ed25519\",\"sig\":" + peeria::json::quote(sig) + "}";
    free(b64);
    return out;
}

static std::string signBlock(unsigned char sk[64], AuthFields auth,
                             const ChannelBlockRecord &record)
{
    return makeEnvelope(sk, auth, kBlockEnvelopeKind, blockPayloadJson(record));
}

static bool addPost(CatalogStore &store, unsigned char sk[64], AuthFields auth,
                    const std::string &pk, const std::string &text,
                    const std::string &tags, uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = text;
    post.extra = "{\"hashtags\":[" + tags + "],\"discoverable\":true,"
                 "\"comment_policy\":\"anyone\"}";
    post.auth = auth;
    std::string err;
    uint64_t seq = 0;
    if (!store.allocateSeq(pk, seq, err))
        return false;
    post.seq = seq;
    post.ts = now;
    if (!buildFeedEntry(post, sk, err))
        return false;
    FeedHead head;
    if (!store.head(pk, head, err))
        return false;
    const std::string prev = head.head_seq == 0 ? genesisFeedHash() : head.head_segment;
    FeedSegment seg;
    if (!buildFeedSegment(pk, {buildFeedEntryJson(post)}, prev, now, auth, sk,
                          now, seg, err) ||
        !store.addSegment(seg, now, err))
        return false;
    out = post;
    return true;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char owner_sk[64], alice_sk[64], bob_sk[64];
    std::string owner_pk, alice_pk, bob_pk;
    makeKey(91, owner_sk, owner_pk);
    makeKey(92, alice_sk, alice_pk);
    makeKey(93, bob_sk, bob_pk);
    std::string err;
    AuthFields owner_auth = makeAuth(owner_sk, now, err);
    AuthFields alice_auth = makeAuth(alice_sk, now, err);
    AuthFields bob_auth = makeAuth(bob_sk, now, err);
    CHECK(!owner_auth.device_cert.empty() && !alice_auth.device_cert.empty(),
          "channel block test auth fields");

    ChannelBlockRecord block_tag;
    block_tag.owner = owner_pk;
    block_tag.action = "block";
    block_tag.target_type = "tag";
    block_tag.target = "#Peeria";
    block_tag.seq = 1;
    block_tag.issued_at = now + 5;
    const std::string block_tag_raw = signBlock(owner_sk, owner_auth, block_tag);
    ChannelBlockRecord parsed;
    CHECK(!block_tag_raw.empty() &&
              verifyBlockEnvelope(block_tag_raw, now + 5, 300, parsed, err) &&
              parsed.owner == owner_pk && parsed.action == "block" &&
              parsed.target_type == "tag" && parsed.target == "peeria",
          "signed channel tag block verifies and canonicalizes tag");

    ChannelBlockRecord forged = block_tag;
    forged.owner = owner_pk;
    const std::string forged_raw = signBlock(alice_sk, alice_auth, forged);
    CHECK(!verifyBlockEnvelope(forged_raw, now + 6, 300, parsed, err) &&
              err.find("owner") != std::string::npos,
          "channel block signed by non-owner rejected");

    ChannelBlockRecord self_block;
    self_block.owner = owner_pk;
    self_block.action = "block";
    self_block.target_type = "author";
    self_block.target = owner_pk;
    self_block.seq = 1;
    self_block.issued_at = now + 7;
    const std::string self_raw = signBlock(owner_sk, owner_auth, self_block);
    CHECK(!verifyBlockEnvelope(self_raw, now + 7, 300, parsed, err),
          "channel block cannot target self");

    const std::string db_path = "/tmp/peeria_channel_block_test.db";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    CatalogStore store(db_path);
    CHECK(store.ok(), "channel block test store opens");
    FeedEntry owner_post, alice_post, bob_post;
    CHECK(addPost(store, owner_sk, owner_auth, owner_pk, "Owner post",
                  "\"peeria\",\"common\"", now + 10, owner_post) &&
              addPost(store, alice_sk, alice_auth, alice_pk, "Alice post",
                      "\"peeria\",\"aliceonly\"", now + 11, alice_post) &&
              addPost(store, bob_sk, bob_auth, bob_pk, "Bob post",
                      "\"peeria\",\"bobonly\"", now + 12, bob_post),
          "channel block test posts published");

    std::vector<FeedEntry> entries;
    FeedCursor next;
    bool more = false;
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, owner_pk) &&
              entries.size() == 3,
          "unblocked owner sees all channel posts");

    bool changed = false;
    CHECK(store.applyChannelBlockEnvelope(block_tag_raw, now + 5, changed,
                                          nullptr, err) &&
              changed,
          "channel tag block stored");
    ChannelBlockRecord fetched;
    bool exists = false;
    CHECK(store.getChannelBlock(owner_pk, "tag", "peeria", fetched, exists,
                                err) &&
              exists && fetched.action == "block" && fetched.seq == 1,
          "channel block fetched by owner/target");
    std::vector<StoredChannelBlock> blocks;
    CHECK(store.listChannelBlocks(owner_pk, 100, blocks, err) &&
              blocks.size() == 1 && blocks[0].raw == block_tag_raw,
          "channel blocks listed for own-device sync");

    entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, owner_pk) &&
              entries.empty(),
          "tag block hides channel posts for owner");
    entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, alice_pk) &&
              entries.size() == 3,
          "owner's tag block does not affect another viewer");
    std::vector<HashtagCount> tags;
    CHECK(store.listHashtags(50, true, tags, err, owner_pk), "tag list loads");
    CHECK(std::none_of(tags.begin(), tags.end(),
                       [](const HashtagCount &t) { return t.tag == "peeria"; }),
          "tag block hides tag from owner's channel list");
    tags.clear();
    CHECK(store.listHashtags(50, true, tags, err, alice_pk) &&
              std::any_of(tags.begin(), tags.end(),
                          [](const HashtagCount &t) { return t.tag == "peeria"; }),
          "tag block does not hide tag for other viewer");

    ChannelBlockRecord unblock_tag = block_tag;
    unblock_tag.action = "unblock";
    unblock_tag.seq = 2;
    unblock_tag.issued_at = now + 20;
    const std::string unblock_raw = signBlock(owner_sk, owner_auth, unblock_tag);
    CHECK(store.applyChannelBlockEnvelope(unblock_raw, now + 20, changed,
                                          nullptr, err),
          "channel tag unblock stored");
    entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, owner_pk) &&
              entries.size() == 3,
          "tag unblock restores channel posts");

    ChannelBlockRecord block_alice;
    block_alice.owner = owner_pk;
    block_alice.action = "block";
    block_alice.target_type = "author";
    block_alice.target = alice_pk;
    block_alice.seq = 3;
    block_alice.issued_at = now + 21;
    const std::string block_author_raw = signBlock(owner_sk, owner_auth,
                                                   block_alice);
    CHECK(store.applyChannelBlockEnvelope(block_author_raw, now + 21, changed,
                                          nullptr, err),
          "channel author block stored");
    entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, owner_pk) &&
              entries.size() == 2,
          "author block hides that author's channel posts");
    for (const FeedEntry &e : entries)
        CHECK(e.author != alice_pk, "blocked author absent from channel query");
    tags.clear();
    CHECK(store.listHashtags(50, false, tags, err, owner_pk) &&
              std::none_of(tags.begin(), tags.end(),
                           [](const HashtagCount &t) { return t.tag == "aliceonly"; }),
          "author block removes author-only tags from owner tag list");

    ChannelBlockRecord stale = block_alice;
    stale.seq = 2;
    stale.action = "unblock";
    stale.issued_at = now + 22;
    const std::string stale_raw = signBlock(owner_sk, owner_auth, stale);
    CHECK(!store.applyChannelBlockEnvelope(stale_raw, now + 22, changed,
                                           nullptr, err) &&
              err.find("stale") != std::string::npos,
          "stale channel block rejected");
    ChannelBlockRecord conflict = block_alice;
    conflict.seq = 3;
    conflict.action = "unblock";
    conflict.issued_at = now + 23;
    const std::string conflict_raw = signBlock(owner_sk, owner_auth, conflict);
    CHECK(!store.applyChannelBlockEnvelope(conflict_raw, now + 23, changed,
                                           nullptr, err) &&
              err.find("conflicting") != std::string::npos,
          "conflicting same-sequence channel block rejected");

    ChannelBlockRecord unblock_alice = block_alice;
    unblock_alice.action = "unblock";
    unblock_alice.seq = 4;
    unblock_alice.issued_at = now + 24;
    const std::string unblock_author_raw = signBlock(owner_sk, owner_auth,
                                                     unblock_alice);
    CHECK(store.applyChannelBlockEnvelope(unblock_author_raw, now + 24, changed,
                                          nullptr, err),
          "channel author unblock stored");
    entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(), entries,
                                 next, more, err, owner_pk) &&
              entries.size() == 3,
          "author unblock restores channel posts");

    std::vector<ModerationAuditEntry> audit;
    CHECK(store.listModerationAudit(100, "", "", "", "", audit, err) &&
              std::any_of(audit.begin(), audit.end(),
                          [](const ModerationAuditEntry &e) {
                              return e.kind == "channel_block" &&
                                     e.action == "unblock";
                          }),
          "moderation audit includes channel block records");

    if (g_failures) {
        std::fprintf(stderr, "test_channel_block: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_channel_block: all checks passed\n");
    return 0;
}
