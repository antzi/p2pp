#include "post_update.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "catalog_sync.h"
#include "feed.h"
#include "json.h"
#include "post_activity.h"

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
using namespace peeria::post;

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
    makeAuthFields(sk, sk, "Overlay Device", "primary",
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

static bool addPost(CatalogStore &store, unsigned char sk[64], AuthFields auth,
                    const std::string &pk, const std::string &text,
                    const std::string &extra, uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = text;
    post.extra = extra;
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

static bool buildCommentRaw(unsigned char sk[64], AuthFields auth,
                            const std::string &pk, const std::string &post_id,
                            const std::string &text, uint64_t now,
                            std::string &raw)
{
    PostActivity a;
    a.kind = "comment";
    a.post_id = post_id;
    a.author = pk;
    a.text = text;
    a.ts = now;
    a.auth = auth;
    a.extra = "{\"post_id\":" + peeria::json::quote(post_id) +
              ",\"parent_id\":\"\"}";
    std::string err;
    if (!buildPostActivity(a, sk, err))
        return false;
    raw = buildPostActivityJson(a);
    return true;
}

static std::string signOverlay(unsigned char sk[64], AuthFields auth,
                               const PostOverlayRecord &record)
{
    return makeEnvelope(sk, auth, postOverlayEnvelopeKind(record.action),
                        postOverlayPayloadJson(record));
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char op_sk[64], alice_sk[64];
    std::string op_pk, alice_pk;
    makeKey(71, op_sk, op_pk);
    makeKey(72, alice_sk, alice_pk);
    std::string err;
    AuthFields op_auth = makeAuth(op_sk, now, err);
    AuthFields alice_auth = makeAuth(alice_sk, now, err);
    CHECK(!op_auth.device_cert.empty() && !alice_auth.device_cert.empty(),
          "post overlay test auth fields");

    const std::string db_path = "/tmp/peeria_post_overlay_test.db";
    const std::string dest_path = "/tmp/peeria_post_overlay_dest.db";
    for (const std::string &p : {db_path, dest_path}) {
        std::remove(p.c_str());
        std::remove((p + "-wal").c_str());
        std::remove((p + "-shm").c_str());
    }
    CatalogStore store(db_path);
    CatalogStore dest(dest_path);
    CHECK(store.ok() && dest.ok(), "post overlay test stores open");

    const std::string extra =
        "{\"hashtags\":[\"oldtag\"],\"discoverable\":false,"
        "\"comment_policy\":\"anyone\"}";
    FeedEntry post, dest_post;
    CHECK(addPost(store, op_sk, op_auth, op_pk, "Overlay target body", extra,
                  now, post),
          "post published");
    CHECK(addPost(dest, op_sk, op_auth, op_pk, "Overlay target body", extra,
                  now, dest_post) &&
              dest_post.id == post.id,
          "matching post exists on destination");
    std::vector<HashtagCount> tags;
    CHECK(store.listHashtags(50, true, tags, err) && tags.empty(),
          "non-discoverable post absent from discoverable tags");
    CHECK(store.listHashtags(50, false, tags, err) && tags.size() == 1 &&
              tags[0].tag == "oldtag",
          "non-discoverable post indexed under signed tag");

    PostOverlayRecord update;
    update.action = "update";
    update.post_id = post.id;
    update.author = op_pk;
    update.seq = 1;
    update.issued_at = now + 5;
    update.hashtags = {"newtag", "Peeria"};
    update.discoverable = true;
    update.has_comment_policy = true;
    update.comment_policy = peeria::peer::policyFriends();
    const std::string update_raw = signOverlay(op_sk, op_auth, update);
    PostOverlayRecord parsed;
    CHECK(!update_raw.empty() &&
              verifyPostOverlayEnvelope(update_raw, now + 5, 300, parsed, err) &&
              parsed.action == "update" &&
              parsed.hashtags.size() == 2 && parsed.hashtags[0] == "newtag" &&
              parsed.hashtags[1] == "peeria",
          "signed post update envelope verifies");
    bool changed = false;
    CHECK(store.applyPostOverlayEnvelope(update_raw, now + 5, changed, nullptr,
                                         err) &&
              changed,
          "post update overlay applied");
    PostMetadata meta;
    bool retracted = false;
    CHECK(store.effectivePostMetadata(post.id, meta, retracted, err) &&
              !retracted && meta.hashtags.size() == 2 &&
              meta.hashtags[0] == "newtag" && meta.has_discoverable &&
              meta.discoverable && meta.has_comment_policy &&
              peeria::peer::audiencePolicyName(meta.comment_policy) == "friends",
          "effective post metadata reflects update");
    std::vector<SearchResult> hits;
    CHECK(store.searchEntries("newtag", 20, hits, err) && hits.size() == 1 &&
              hits[0].id == post.id,
          "updated hashtag searchable");
    hits.clear();
    CHECK(store.searchEntries("oldtag", 20, hits, err) && hits.empty(),
          "removed hashtag no longer searchable");
    tags.clear();
    CHECK(store.listHashtags(50, true, tags, err) && tags.size() == 2,
          "updated discoverable post appears in channel tags");
    CHECK(std::any_of(tags.begin(), tags.end(),
                      [](const HashtagCount &t) { return t.tag == "newtag"; }) &&
              std::none_of(tags.begin(), tags.end(),
                           [](const HashtagCount &t) { return t.tag == "oldtag"; }),
          "channel tag list reflects update");
    std::vector<FeedEntry> by_tag;
    FeedCursor next;
    bool more = false;
    CHECK(store.entriesByHashtag("newtag", true, 20, FeedCursor(), by_tag, next,
                                 more, err) &&
              by_tag.size() == 1 && by_tag[0].id == post.id,
          "updated tag channel query returns post");
    by_tag.clear();
    CHECK(store.entriesByHashtag("oldtag", true, 20, FeedCursor(), by_tag, next,
                                 more, err) &&
              by_tag.empty(),
          "old tag channel query excludes post");

    std::string comment_raw;
    bool inserted = false;
    CHECK(buildCommentRaw(alice_sk, alice_auth, alice_pk, post.id,
                          "disallowed comment", now + 6, comment_raw),
          "comment built");
    CHECK(!store.addPostActivity(comment_raw, now + 6, nullptr, inserted, err),
          "updated comment policy enforced immediately");

    PostOverlayRecord forged = update;
    forged.author = alice_pk;
    forged.seq = 2;
    forged.hashtags = {"forged"};
    const std::string forged_raw = signOverlay(alice_sk, alice_auth, forged);
    CHECK(!store.applyPostOverlayEnvelope(forged_raw, now + 7, changed, nullptr,
                                          err),
          "overlay by non-author rejected");

    PostOverlayRecord stale = update;
    stale.discoverable = false;
    stale.hashtags = {"stale"};
    const std::string stale_raw = signOverlay(op_sk, op_auth, stale);
    CHECK(!store.applyPostOverlayEnvelope(stale_raw, now + 8, changed, nullptr,
                                          err),
          "conflicting same-sequence overlay rejected");

    // Catalog sync roundtrip for the update overlay.
    CatalogSyncSession src_session(store);
    CatalogSyncSession dst_session(dest);
    CatalogSyncMessage want;
    want.type = CatalogSyncType::WantPostOverlay;
    want.post_id = post.id;
    std::vector<CatalogSyncMessage> replies;
    CHECK(src_session.handleMessage(want, now + 5, replies, err) &&
              replies.size() == 1 &&
              replies[0].type == CatalogSyncType::PostOverlay &&
              replies[0].post_id == post.id && replies[0].items.size() == 1,
          "want_post_overlay returns signed update record");
    std::string wire;
    CHECK(encodeCatalogSyncMessage(replies[0], wire, err), "overlay sync encodes");
    CatalogSyncMessage decoded;
    CHECK(decodeCatalogSyncMessage(wire, decoded, err) &&
              decoded.type == CatalogSyncType::PostOverlay &&
              decoded.post_id == post.id,
          "overlay sync roundtrips");
    std::vector<CatalogSyncMessage> apply_replies;
    CHECK(dst_session.handleMessage(decoded, now + 5, apply_replies, err),
          "overlay sync applied on destination");
    PostMetadata dest_meta;
    bool dest_retracted = false;
    CHECK(dest.effectivePostMetadata(post.id, dest_meta, dest_retracted, err) &&
              !dest_retracted && dest_meta.discoverable &&
              dest_meta.hashtags.size() == 2 && dest_meta.hashtags[0] == "newtag",
          "destination reflects synced update metadata");

    PostOverlayRecord retract;
    retract.action = "retract";
    retract.post_id = post.id;
    retract.author = op_pk;
    retract.seq = 2;
    retract.issued_at = now + 10;
    retract.reason = "cleanup";
    const std::string retract_raw = signOverlay(op_sk, op_auth, retract);
    CHECK(!retract_raw.empty() &&
              verifyPostOverlayEnvelope(retract_raw, now + 10, 300, parsed,
                                        err) &&
              parsed.action == "retract" && parsed.reason == "cleanup",
          "signed retraction verifies");
    CHECK(store.applyPostOverlayEnvelope(retract_raw, now + 10, changed, nullptr,
                                         err),
          "retraction applied");
    CHECK(store.isPostRetracted(post.id, retracted, err) && retracted,
          "post reported retracted");
    std::vector<FeedEntry> feed;
    FeedCursor feed_next;
    CHECK(store.pageFeed({op_pk}, 20, FeedCursor(), feed, feed_next, err) &&
              feed.empty(),
          "retracted post excluded from feed");
    hits.clear();
    CHECK(store.searchEntries("newtag", 20, hits, err) && hits.empty(),
          "retracted post excluded from search");
    tags.clear();
    CHECK(store.listHashtags(50, true, tags, err) && tags.empty(),
          "retracted post excluded from channel tags");
    by_tag.clear();
    CHECK(store.entriesByHashtag("newtag", true, 20, FeedCursor(), by_tag, next,
                                 more, err) &&
              by_tag.empty(),
          "retracted post excluded from channel query");
    CHECK(!store.addPostActivity(comment_raw, now + 11, nullptr, inserted, err) &&
              err.find("retracted") != std::string::npos,
          "comments on retracted post rejected");

    PostOverlayRecord after_retract = update;
    after_retract.seq = 3;
    after_retract.hashtags = {"after"};
    const std::string after_raw = signOverlay(op_sk, op_auth, after_retract);
    CHECK(!store.applyPostOverlayEnvelope(after_raw, now + 12, changed, nullptr,
                                          err) &&
              err.find("retracted") != std::string::npos,
          "retraction is terminal for later updates");

    PostOverlayRecord old_retract = retract;
    old_retract.seq = 1;
    old_retract.reason = "stale";
    const std::string old_retract_raw = signOverlay(op_sk, op_auth, old_retract);
    CHECK(!store.applyPostOverlayEnvelope(old_retract_raw, now + 13, changed,
                                          nullptr, err) &&
              err.find("stale") != std::string::npos,
          "stale retraction rejected");

    CatalogSyncMessage retract_msg;
    retract_msg.type = CatalogSyncType::PostOverlay;
    retract_msg.post_id = post.id;
    retract_msg.items.push_back(retract_raw);
    CHECK(dst_session.handleMessage(retract_msg, now + 10, apply_replies, err),
          "retraction sync applied on destination");
    CHECK(dest.isPostRetracted(post.id, dest_retracted, err) && dest_retracted,
          "destination post retracted");

    if (g_failures) {
        std::fprintf(stderr, "test_post_overlay: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_post_overlay: all checks passed\n");
    return 0;
}
