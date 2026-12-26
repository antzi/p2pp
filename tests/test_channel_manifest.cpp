#include "channel_manifest.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "catalog_sync.h"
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
    makeAuthFields(sk, sk, "Manifest Device", "primary",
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

static std::string signManifest(unsigned char sk[64], AuthFields auth,
                                const ChannelManifest &m)
{
    return makeEnvelope(sk, auth, kManifestEnvelopeKind,
                        manifestPayloadJson(m));
}

static bool addPost(CatalogStore &store, unsigned char sk[64], AuthFields auth,
                    const std::string &pk, uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = "Channel curated news";
    post.extra = "{\"hashtags\":[\"peeria\"],\"discoverable\":true,"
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

static std::string signAction(unsigned char sk[64], AuthFields auth,
                              const ChannelAction &action)
{
    return makeEnvelope(sk, auth, kActionEnvelopeKind,
                        actionPayloadJson(action));
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char op_sk[64], alice_sk[64], mod_sk[64], bob_sk[64];
    std::string op_pk, alice_pk, mod_pk, bob_pk;
    makeKey(81, op_sk, op_pk);
    makeKey(82, alice_sk, alice_pk);
    makeKey(83, mod_sk, mod_pk);
    makeKey(84, bob_sk, bob_pk);
    std::string err;
    AuthFields op_auth = makeAuth(op_sk, now, err);
    AuthFields alice_auth = makeAuth(alice_sk, now, err);
    AuthFields bob_auth = makeAuth(bob_sk, now, err);
    CHECK(!op_auth.device_cert.empty() && !alice_auth.device_cert.empty() &&
              !bob_auth.device_cert.empty(),
          "channel manifest test auth fields");

    ChannelManifest m;
    m.owner = op_pk;
    m.tag = "#Peeria";
    m.title = "Peeria News";
    m.description = "Curated Peeria updates";
    m.rules = "Be kind; no spam";
    m.moderators = {mod_pk, mod_pk, op_pk, "invalid"};
    m.seq = 1;
    m.issued_at = now + 5;
    const std::string raw = signManifest(op_sk, op_auth, m);
    ChannelManifest parsed;
    CHECK(!raw.empty() &&
              verifyManifestEnvelope(raw, now + 5, 300, parsed, err) &&
              parsed.tag == "peeria" && parsed.owner == op_pk &&
              parsed.title == "Peeria News" &&
              parsed.moderators.size() == 1 &&
              parsed.moderators[0] == mod_pk,
          "signed channel manifest verifies and canonicalizes tag/moderators");
    CHECK(manifestModeratorAuthorized(parsed, op_pk) &&
              manifestModeratorAuthorized(parsed, mod_pk) &&
              !manifestModeratorAuthorized(parsed, alice_pk),
          "manifest owner and listed moderators authorized");

    ChannelManifest forged_owner = m;
    forged_owner.owner = op_pk;
    const std::string forged_raw = signManifest(alice_sk, alice_auth, forged_owner);
    CHECK(!verifyManifestEnvelope(forged_raw, now + 6, 300, parsed, err) &&
              err.find("owner") != std::string::npos,
          "manifest signed by non-owner rejected");

    const std::string db_path = "/tmp/peeria_channel_manifest_test.db";
    const std::string dest_path = "/tmp/peeria_channel_manifest_dest.db";
    for (const std::string &p : {db_path, dest_path}) {
        std::remove(p.c_str());
        std::remove((p + "-wal").c_str());
        std::remove((p + "-shm").c_str());
    }
    CatalogStore store(db_path);
    CatalogStore dest(dest_path);
    CHECK(store.ok() && dest.ok(), "channel manifest test stores open");
    bool changed = false;
    CHECK(store.applyChannelManifestEnvelope(raw, now + 5, changed, nullptr,
                                             err) &&
              changed,
          "channel manifest stored");
    ChannelManifest fetched;
    bool exists = false;
    CHECK(store.getChannelManifest("#peeria", op_pk, fetched, exists, err) &&
              exists && fetched.title == "Peeria News" &&
              fetched.description == "Curated Peeria updates" &&
              fetched.moderators.size() == 1,
          "channel manifest fetched by tag/owner");
    std::vector<StoredChannelManifest> listed;
    CHECK(store.listChannelManifests("peeria", "", 10, listed, err) &&
              listed.size() == 1 && listed[0].raw == raw &&
              listed[0].manifest.owner == op_pk,
          "channel manifest listed for tag");
    changed = false;
    CHECK(store.applyChannelManifestEnvelope(raw, now + 5, changed, nullptr,
                                             err) &&
              !changed,
          "duplicate channel manifest idempotent");

    ChannelManifest stale = m;
    stale.seq = 1;
    stale.title = "Stale title";
    const std::string stale_raw = signManifest(op_sk, op_auth, stale);
    CHECK(!store.applyChannelManifestEnvelope(stale_raw, now + 6, changed,
                                              nullptr, err) &&
              err.find("conflicting") != std::string::npos,
          "conflicting same-sequence manifest rejected");

    ChannelManifest update = m;
    update.seq = 2;
    update.issued_at = now + 10;
    update.title = "Peeria News Updated";
    update.moderators = {alice_pk};
    const std::string update_raw = signManifest(op_sk, op_auth, update);
    CHECK(store.applyChannelManifestEnvelope(update_raw, now + 10, changed,
                                             nullptr, err) &&
              changed,
          "updated channel manifest accepted");
    CHECK(store.getChannelManifest("peeria", op_pk, fetched, exists, err) &&
              exists && fetched.title == "Peeria News Updated" &&
              fetched.seq == 2 && fetched.moderators.size() == 1 &&
              fetched.moderators[0] == alice_pk,
          "updated manifest replaces metadata and moderators");
    ChannelManifest old = m;
    old.seq = 1;
    old.title = "Old title";
    const std::string old_raw = signManifest(op_sk, op_auth, old);
    CHECK(!store.applyChannelManifestEnvelope(old_raw, now + 11, changed,
                                              nullptr, err) &&
              err.find("stale") != std::string::npos,
          "stale manifest rejected");

    CatalogSyncSession src(store);
    CatalogSyncSession dst(dest);
    CatalogSyncMessage want;
    want.type = CatalogSyncType::WantChannelManifest;
    want.channel_tag = "peeria";
    want.manifest_owner = op_pk;
    std::vector<CatalogSyncMessage> replies;
    CHECK(src.handleMessage(want, now + 12, replies, err) &&
              replies.size() == 1 &&
              replies[0].type == CatalogSyncType::ChannelManifests &&
              replies[0].channel_tag == "peeria" &&
              replies[0].manifest_owner == op_pk &&
              replies[0].items.size() == 1,
          "want_channel_manifest returns signed manifests");
    std::string wire;
    CHECK(encodeCatalogSyncMessage(replies[0], wire, err),
          "channel manifest sync encodes");
    CatalogSyncMessage decoded;
    CHECK(decodeCatalogSyncMessage(wire, decoded, err) &&
              decoded.type == CatalogSyncType::ChannelManifests &&
              decoded.channel_tag == "peeria" &&
              decoded.manifest_owner == op_pk,
          "channel manifest sync roundtrips");
    std::vector<CatalogSyncMessage> apply_replies;
    CHECK(dst.handleMessage(decoded, now + 12, apply_replies, err),
          "channel manifest sync applied on destination");
    CHECK(dest.getChannelManifest("peeria", op_pk, fetched, exists, err) &&
              exists && fetched.title == "Peeria News Updated" &&
              fetched.seq == 2,
          "destination stores synced channel manifest");

    CatalogSyncMessage mismatch = replies[0];
    mismatch.channel_tag = "other";
    CHECK(dst.handleMessage(mismatch, now + 13, apply_replies, err),
          "mismatched-tag manifest response ignored without failure");
    CHECK(!dest.getChannelManifest("other", op_pk, fetched, exists, err) ||
              !exists,
          "mismatched-tag manifest not stored");

    // Channel-scoped post hiding/banning with owner and delegated moderator.
    FeedEntry alice_post, bob_post, dest_alice_post, dest_bob_post;
    CHECK(addPost(store, alice_sk, alice_auth, alice_pk, now + 14,
                  alice_post) &&
              addPost(store, bob_sk, bob_auth, bob_pk, now + 15, bob_post) &&
              addPost(dest, alice_sk, alice_auth, alice_pk, now + 14,
                      dest_alice_post) &&
              addPost(dest, bob_sk, bob_auth, bob_pk, now + 15, dest_bob_post),
          "channel action test posts published");
    std::vector<FeedEntry> channel_entries;
    FeedCursor ch_next;
    bool ch_more = false;
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, ch_next, ch_more, err) &&
              channel_entries.size() == 2,
          "channel lists both authors before actions");

    ChannelAction hide;
    hide.action = "hide_post";
    hide.channel_tag = "peeria";
    hide.owner = op_pk;
    hide.actor = alice_pk;
    hide.post_id = bob_post.id;
    hide.manifest = update_raw;
    hide.issued_at = now + 20;
    hide.seq = 1;
    const std::string hide_raw = signAction(alice_sk, alice_auth, hide);
    ChannelAction parsed_action;
    ChannelManifest proof;
    CHECK(!hide_raw.empty() &&
              verifyActionEnvelope(hide_raw, now + 20, 300, parsed_action,
                                   &proof, err) &&
              parsed_action.action == "hide_post" &&
              proof.moderators.size() == 1 && proof.moderators[0] == alice_pk,
          "delegated channel hide action verifies with manifest proof");
    changed = false;
    CHECK(store.applyChannelActionEnvelope(hide_raw, now + 20, changed,
                                            nullptr, err) &&
              changed,
          "delegated channel hide_post stored");
    channel_entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, ch_next, ch_more, err) &&
              channel_entries.size() == 1 &&
              channel_entries[0].id == alice_post.id,
          "hidden post excluded from channel query");

    ChannelAction unhide;
    unhide.action = "unhide_post";
    unhide.channel_tag = "peeria";
    unhide.owner = op_pk;
    unhide.actor = op_pk;
    unhide.post_id = bob_post.id;
    unhide.issued_at = now + 21;
    unhide.seq = 2;
    const std::string unhide_raw = signAction(op_sk, op_auth, unhide);
    CHECK(store.applyChannelActionEnvelope(unhide_raw, now + 21, changed,
                                            nullptr, err),
          "owner unhide_post stored");
    channel_entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, ch_next, ch_more, err) &&
              channel_entries.size() == 2,
          "unhidden post returns to channel query");

    ChannelAction ban;
    ban.action = "ban_author";
    ban.channel_tag = "peeria";
    ban.owner = op_pk;
    ban.actor = alice_pk;
    ban.target_author = bob_pk;
    ban.manifest = update_raw;
    ban.issued_at = now + 22;
    ban.seq = 3;
    const std::string ban_raw = signAction(alice_sk, alice_auth, ban);
    CHECK(store.applyChannelActionEnvelope(ban_raw, now + 22, changed,
                                            nullptr, err),
          "delegated channel ban_author stored");
    channel_entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, ch_next, ch_more, err) &&
              channel_entries.size() == 1 &&
              channel_entries[0].id == alice_post.id,
          "channel-banned author posts excluded from channel query");
    ChannelAction unban;
    unban.action = "unban_author";
    unban.channel_tag = "peeria";
    unban.owner = op_pk;
    unban.actor = op_pk;
    unban.target_author = bob_pk;
    unban.issued_at = now + 23;
    unban.seq = 4;
    const std::string unban_raw = signAction(op_sk, op_auth, unban);
    CHECK(store.applyChannelActionEnvelope(unban_raw, now + 23, changed,
                                            nullptr, err),
          "owner unban_author stored");
    channel_entries.clear();
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, ch_next, ch_more, err) &&
              channel_entries.size() == 2,
          "unbanned author posts return to channel query");

    ChannelAction unauthorized = hide;
    unauthorized.actor = bob_pk;
    unauthorized.manifest = update_raw;
    const std::string unauthorized_raw = signAction(bob_sk, bob_auth,
                                                    unauthorized);
    CHECK(!verifyActionEnvelope(unauthorized_raw, now + 24, 300,
                                parsed_action, &proof, err),
          "channel action by unlisted actor rejected");
    ChannelAction no_proof = hide;
    no_proof.manifest.clear();
    const std::string no_proof_raw = signAction(alice_sk, alice_auth, no_proof);
    CHECK(!verifyActionEnvelope(no_proof_raw, now + 24, 300, parsed_action,
                                &proof, err),
          "delegated channel action without manifest proof rejected");

    ChannelManifest removed = update;
    removed.seq = 3;
    removed.issued_at = now + 25;
    removed.title = "Peeria News v3";
    removed.moderators.clear();
    const std::string removed_raw = signManifest(op_sk, op_auth, removed);
    CHECK(store.applyChannelManifestEnvelope(removed_raw, now + 25, changed,
                                             nullptr, err),
          "moderator removal manifest stored");
    ChannelAction revoked = ban;
    revoked.seq = 5;
    revoked.issued_at = now + 26;
    revoked.manifest = update_raw;
    const std::string revoked_raw = signAction(alice_sk, alice_auth, revoked);
    CHECK(!store.applyChannelActionEnvelope(revoked_raw, now + 26, changed,
                                            nullptr, err) &&
              err.find("authorized") != std::string::npos,
          "action from moderator removed by newer manifest rejected");

    // Catalog-sync roundtrip for channel actions.
    CatalogSyncMessage want_actions;
    want_actions.type = CatalogSyncType::WantChannelActions;
    want_actions.channel_tag = "peeria";
    want_actions.manifest_owner = op_pk;
    std::vector<CatalogSyncMessage> action_replies;
    CHECK(src.handleMessage(want_actions, now + 27, action_replies, err) &&
              action_replies.size() == 1 &&
              action_replies[0].type == CatalogSyncType::ChannelActions &&
              action_replies[0].items.size() >= 4,
          "want_channel_actions returns action records");
    std::string action_wire;
    CHECK(encodeCatalogSyncMessage(action_replies[0], action_wire, err),
          "channel actions sync encodes");
    CatalogSyncMessage decoded_actions;
    CHECK(decodeCatalogSyncMessage(action_wire, decoded_actions, err) &&
              decoded_actions.type == CatalogSyncType::ChannelActions &&
              decoded_actions.channel_tag == "peeria",
          "channel actions sync roundtrips");
    std::vector<CatalogSyncMessage> action_apply_replies;
    CHECK(dst.handleMessage(decoded_actions, now + 27, action_apply_replies,
                            err),
          "channel actions sync applied on destination");
    std::vector<StoredChannelAction> dest_actions;
    CHECK(dest.listChannelActions("peeria", op_pk, 50, dest_actions, err) &&
              dest_actions.size() == action_replies[0].items.size(),
          "destination stores synced channel actions");

    if (g_failures) {
        std::fprintf(stderr, "test_channel_manifest: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_channel_manifest: all checks passed\n");
    return 0;
}
