#include "peer_policy.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "catalog_sync.h"
#include "feed.h"
#include "hashtags.h"
#include "json.h"
#include "post_activity.h"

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
using namespace peeria::peer;

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

static void makeKey(unsigned char seed_byte, unsigned char sk[64], std::string &pk_hex)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pk[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pk, sk, seed);
    pk_hex = toHex(pk, sizeof(pk));
}

static AuthFields makeAuth(const unsigned char sk[64], uint64_t now,
                           const std::string &caps = "control,endorse,message,post,profile,react,sync")
{
    AuthFields auth;
    std::string err;
    if (!makeAuthFields(sk, sk, "Test Device", "primary", caps, now,
                        now + 86400 * 30, auth, err))
        return AuthFields();
    return auth;
}

static std::string makeFollowEnvelope(const unsigned char sk[64], AuthFields auth,
                                      const std::string &follower,
                                      const std::string &followee,
                                      const std::string &action, uint64_t seq,
                                      uint64_t now)
{
    FollowRecord rec;
    rec.action = action;
    rec.follower = follower;
    rec.followee = followee;
    rec.seq = seq;
    rec.issued_at = now;
    std::string err;
    if (!validateFollowRecord(rec, err))
        return std::string();
    const std::string payload = followRecordPayloadJson(rec);
    const std::string kind = followRecordEnvelopeKind(rec);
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
    std::string out = "{\"peeria_envelope\":1,\"kind\":" + peeria::json::quote(kind) +
        ",\"author\":" + peeria::json::quote(follower) +
        ",\"root_pk\":" + peeria::json::quote(auth.root_pk) +
        ",\"device_cert\":" + peeria::json::quote(auth.device_cert) +
        ",\"root_chain\":[],\"payload\":" + peeria::json::quote(b64) +
        ",\"sig_alg\":\"ed25519\",\"sig\":" + peeria::json::quote(sig_hex) + "}";
    free(b64);
    return out;
}

static bool addSignedPost(CatalogStore &store, const unsigned char sk[64],
                          AuthFields auth, const std::string &pk,
                          const std::string &text, const std::string &extra,
                          uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = text;
    post.extra = extra;
    post.auth = auth;
    uint64_t seq = 0;
    std::string err;
    if (!store.allocateSeq(pk, seq, err))
        return false;
    post.seq = seq;
    post.ts = now;
    if (!buildFeedEntry(post, sk, err))
        return false;
    FeedHead head;
    if (!store.head(pk, head, err))
        return false;
    std::string prev = head.head_seq == 0 ? genesisFeedHash() : head.head_segment;
    const std::string raw = buildFeedEntryJson(post);
    FeedSegment seg;
    if (!buildFeedSegment(pk, {raw}, prev, now, auth, sk, now, seg, err))
        return false;
    if (!store.addSegment(seg, now, err))
        return false;
    out = post;
    return true;
}

static bool addSignedComment(CatalogStore &store, const unsigned char sk[64],
                             AuthFields auth, const std::string &pk,
                             const std::string &post_id,
                             const std::string &text,
                             const std::vector<std::string> &proofs,
                             uint64_t now, PostActivity &out)
{
    PostActivity a;
    a.kind = "comment";
    a.post_id = post_id;
    a.author = pk;
    a.text = text;
    a.ts = now;
    a.auth = auth;
    std::string err;
    std::string extra = "{\"post_id\":" + peeria::json::quote(post_id) +
                        ",\"parent_id\":\"\"}";
    if (!proofs.empty()) {
        extra = mergeCommentProofsExtra(extra, proofs, err);
        if (extra.empty())
            return false;
    }
    a.extra = extra;
    if (!buildPostActivity(a, sk, err))
        return false;
    bool inserted = false;
    if (!store.addPostActivity(buildPostActivityJson(a), now, nullptr,
                               inserted, err))
        return false;
    out = a;
    return true;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));

    // Audience algebra
    {
        AudiencePolicy p = policyFriends();
        p.followers = true;
        std::string err;
        CHECK(!p.valid(err), "friends + followers rejected");
        CHECK(parseAudiencePolicyName("followers+following", p, err) &&
              p.followers && p.following && !p.friends,
              "union preset parses");
        RelationState st;
        st.follower = true;
        CHECK(audienceAllows(p, st), "followers+following union allows follower");
        st.follower = false;
        st.following = true;
        CHECK(audienceAllows(p, st), "union allows following");
        st.following = false;
        CHECK(!audienceAllows(p, st), "union rejects unrelated peer");
        AudiencePolicy f = policyFriends();
        st.follower = st.following = true;
        st.friend_ = false;
        CHECK(audienceAllows(f, st), "friends requires mutual");
        st.follower = false;
        CHECK(!audienceAllows(f, st), "friends rejects one-way");
        AudiencePolicy msg = defaultMessagePolicy();
        CHECK(audiencePolicyName(msg) == "following", "default message policy is Following");
        CHECK(audiencePolicyName(defaultCommentPolicy()) == "anyone",
              "default comment policy is Anyone");

        ModerationHooks hooks;
        const std::string hidden = std::string(64, 'c');
        const std::string banned = std::string(64, 'd');
        const std::string mod = std::string(64, 'e');
        const std::string json = "{\"hidden_activity_ids\":[\"" + hidden +
            "\"],\"banned_authors\":[\"" + banned +
            "\"],\"delegated_moderators\":[\"" + mod + "\"]}";
        std::string merr;
        CHECK(parseModerationHooksJson(json, hooks, merr) && hooks.active(),
              "moderation hooks parse hidden/banned/delegated sets");
        CHECK(!moderationAllowsComment(hooks, hidden, std::string(64, 'a')) &&
              !moderationAllowsComment(hooks, std::string(64, 'b'), banned) &&
              moderationAllowsComment(hooks, std::string(64, 'b'),
                                      std::string(64, 'a')),
              "moderation overlay hides banned/hidden comments only");
        CHECK(isDelegatedModerator(hooks, mod) &&
              !isDelegatedModerator(hooks, banned),
              "delegated moderator hook lookup");
        ModerationHooks round;
        CHECK(parseModerationHooksJson(moderationHooksToJson(hooks), round, merr) &&
              round.hidden_activity_ids.count(hidden) &&
              round.banned_authors.count(banned) &&
              round.delegated_moderators.count(mod),
              "moderation hooks serialize roundtrip");
    }

    unsigned char op_sk[64], alice_sk[64], bob_sk[64], carol_sk[64];
    std::string op_pk, alice_pk, bob_pk, carol_pk;
    makeKey(11, op_sk, op_pk);
    makeKey(22, alice_sk, alice_pk);
    makeKey(33, bob_sk, bob_pk);
    makeKey(44, carol_sk, carol_pk);
    AuthFields op_auth = makeAuth(op_sk, now);
    AuthFields alice_auth = makeAuth(alice_sk, now);
    AuthFields bob_auth = makeAuth(bob_sk, now);

    const std::string db_path = "/tmp/peeria_peer_policy_test.db";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    CatalogStore store(db_path);
    CHECK(store.ok(), "store opens");

    // Alice follows OP; Bob follows OP; OP follows Bob.
    const std::string alice_follow_op =
        makeFollowEnvelope(alice_sk, alice_auth, alice_pk, op_pk, "follow", 1, now);
    const std::string bob_follow_op =
        makeFollowEnvelope(bob_sk, bob_auth, bob_pk, op_pk, "follow", 1, now);
    const std::string op_follow_bob =
        makeFollowEnvelope(op_sk, op_auth, op_pk, bob_pk, "follow", 1, now);
    CHECK(!alice_follow_op.empty() && !bob_follow_op.empty() && !op_follow_bob.empty(),
          "follow envelopes signed");

    // Followers-only post.
    FeedEntry followers_post;
    std::string err;
    std::string followers_extra = mergePostMetadataExtra(
        "", {"peeria"}, true, true, err, "followers");
    CHECK(addSignedPost(store, op_sk, op_auth, op_pk, "Followers #peeria",
                        followers_extra, now, followers_post),
          "followers-only post published");

    PostActivity c;
    CHECK(!addSignedComment(store, bob_sk, bob_auth, bob_pk, followers_post.id,
                            "Bob not allowed", {}, now + 1, c),
          "followers policy rejects comment without proof");
    CHECK(addSignedComment(store, alice_sk, alice_auth, alice_pk,
                           followers_post.id, "Alice allowed",
                           {alice_follow_op}, now + 2, c),
          "followers policy accepts signed follow proof");
    CHECK(addSignedComment(store, op_sk, op_auth, op_pk, followers_post.id,
                           "OP always allowed", {}, now + 3, c),
          "OP always allowed to comment");

    std::vector<StoredPostActivity> list;
    CHECK(store.listPostActivity(followers_post.id, 100, list, err) &&
          list.size() == 2, "disallowed comment not listed, allowed comments shown");

    // Revocation: Alice unfollows OP with higher sequence; old proof and old comment filtered.
    const std::string alice_unfollow_op =
        makeFollowEnvelope(alice_sk, alice_auth, alice_pk, op_pk, "unfollow", 2, now + 4);
    CHECK(!alice_unfollow_op.empty(), "unfollow envelope signed");
    bool changed = false;
    CHECK(store.applyFollowRecordEnvelope(alice_unfollow_op, now + 5, changed, nullptr, err) &&
          changed, "unfollow record applied");
    changed = false;
    CHECK(!store.applyFollowRecordEnvelope(alice_follow_op, now + 5, changed, nullptr, err) &&
          err.find("stale") != std::string::npos,
          "older follow proof cannot override revocation");
    CHECK(store.listPostActivity(followers_post.id, 100, list, err) &&
          list.size() == 1, "revoked follower comment hidden after unfollow");
    CHECK(!addSignedComment(store, alice_sk, alice_auth, alice_pk,
                            followers_post.id, "Stale proof", {alice_follow_op},
                            now + 6, c),
          "stale follow proof rejected after unfollow");

    // Following policy (OP follows Bob): requires OP->Bob proof.
    FeedEntry following_post;
    std::string following_extra = mergePostMetadataExtra(
        "", {}, false, false, err, "following");
    CHECK(addSignedPost(store, op_sk, op_auth, op_pk, "Following", following_extra,
                        now + 7, following_post),
          "following post published");
    CHECK(addSignedComment(store, bob_sk, bob_auth, bob_pk, following_post.id,
                           "Needs proof", {}, now + 8, c) == false,
          "following policy rejects comment without OP proof");
    CHECK(addSignedComment(store, bob_sk, bob_auth, bob_pk, following_post.id,
                           "Bob allowed", {op_follow_bob}, now + 9, c),
          "following policy accepts OP-signed follow proof");

    // Friends policy requires both records.
    FeedEntry friends_post;
    std::string friends_extra = mergePostMetadataExtra(
        "", {}, false, false, err, "friends");
    CHECK(addSignedPost(store, op_sk, op_auth, op_pk, "Friends", friends_extra,
                        now + 10, friends_post),
          "friends post published");
    CHECK(!addSignedComment(store, bob_sk, bob_auth, bob_pk, friends_post.id,
                            "Not friend yet", {op_follow_bob}, now + 11, c),
          "friends policy requires both directions");
    const std::string bob_follow_op2 =
        makeFollowEnvelope(bob_sk, bob_auth, bob_pk, op_pk, "follow", 2, now + 12);
    CHECK(addSignedComment(store, bob_sk, bob_auth, bob_pk, friends_post.id,
                           "Friends now", {bob_follow_op2, op_follow_bob},
                           now + 13, c),
          "friends policy accepts mutual proofs");

    // Nobody policy rejects non-OP but allows OP.
    FeedEntry nobody_post;
    std::string nobody_extra = mergePostMetadataExtra(
        "", {}, false, false, err, "nobody");
    CHECK(addSignedPost(store, op_sk, op_auth, op_pk, "Nobody", nobody_extra,
                        now + 14, nobody_post), "nobody post published");
    CHECK(!addSignedComment(store, bob_sk, bob_auth, bob_pk, nobody_post.id,
                            "Blocked", {}, now + 15, c),
          "nobody policy rejects comments");
    CHECK(addSignedComment(store, op_sk, op_auth, op_pk, nobody_post.id,
                           "OP still comments", {}, now + 16, c),
          "nobody policy allows OP");

    // Channel cache + catalog sync WantChannel / WantEntry.
    for (const std::string &tag : {"peeria", "p2p"}) {
        (void)tag;
    }
    FeedEntry channel_post;
    std::string channel_extra = mergePostMetadataExtra(
        "", peeria::hashtags::extractCanonical("Hello #Peeria #p2p", 32),
        true, true, err, "anyone");
    CHECK(addSignedPost(store, alice_sk, alice_auth, alice_pk,
                        "Hello #Peeria #p2p", channel_extra, now + 20,
                        channel_post),
          "discoverable channel post stored");

    CatalogSyncSession session(store);
    CatalogSyncMessage want;
    want.type = CatalogSyncType::WantChannel;
    want.channel_tag = "P2P";
    want.limit = 10;
    std::vector<CatalogSyncMessage> replies;
    std::vector<FeedEntry> imported;
    CHECK(session.handleMessage(want, now + 21, replies, err, &imported, nullptr) &&
          replies.size() == 1 && replies[0].type == CatalogSyncType::ChannelPosts &&
          replies[0].items.size() == 1 && replies[0].more == false,
          "WantChannel returns discoverable peer post");
    if (replies.size() != 1)
        return 1;

    const std::string db2_path = "/tmp/peeria_peer_policy_test2.db";
    std::remove(db2_path.c_str());
    std::remove((db2_path + "-wal").c_str());
    std::remove((db2_path + "-shm").c_str());
    CatalogStore store2(db2_path);
    CatalogSyncSession session2(store2);
    CatalogSyncMessage channel_reply = replies[0];
    replies.clear();
    CHECK(session2.handleMessage(channel_reply, now + 22, replies, err, &imported, nullptr),
          "ChannelPosts imports verified entry into cache");
    std::vector<FeedEntry> chan;
    FeedCursor next;
    bool more = false;
    CHECK(store2.entriesByHashtag("peeria", true, 10, FeedCursor(), chan, next, more, err) &&
          chan.size() == 1 && chan[0].id == channel_post.id,
          "peer channel posts queryable from client cache");
    FeedEntry fetched;
    CHECK(store2.getEntryById(channel_post.id, fetched, err) &&
          fetched.id == channel_post.id, "channel cached entry resolves by id");

    CatalogSyncMessage want_entry;
    want_entry.type = CatalogSyncType::WantEntry;
    want_entry.entry_id = channel_post.id;
    replies.clear();
    CHECK(session.handleMessage(want_entry, now + 23, replies, err) &&
          replies.size() == 1 && replies[0].type == CatalogSyncType::Entry &&
          replies[0].items.size() == 1, "WantEntry returns signed entry");

    // Non-discoverable post ingestion rejected.
    FeedEntry private_post;
    std::string private_extra = mergePostMetadataExtra(
        "", {"private"}, true, false, err, "anyone");
    CHECK(addSignedPost(store, alice_sk, alice_auth, alice_pk,
                        "Private #private", private_extra, now + 24,
                        private_post), "non-discoverable post stored");
    const std::string private_raw = buildFeedEntryJson(private_post);
    bool inserted = false;
    CHECK(!store2.addChannelEntry(private_post, private_raw, "relay", true,
                                  now + 25, inserted, err),
          "relay rejects non-discoverable post");

    // Message policy: Nobody + requests always possible unless blocked.
    {
        AudiencePolicy nobody = policyNobody();
        RelationState follower_state;
        follower_state.follower = true;
        CHECK(!directMessageAllowed(nobody, follower_state, false, false),
              "Nobody disallows direct messages");
        CHECK(directMessageAllowed(nobody, follower_state, true, false),
              "allowlist overrides Nobody");
        CHECK(!directMessageAllowed(nobody, follower_state, true, true),
              "block prevents direct messages");
    }

    if (g_failures) {
        std::fprintf(stderr, "test_peer_policies: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_peer_policies: all checks passed\n");
    return 0;
}
