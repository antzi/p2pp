#include "moderation.h"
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
using namespace peeria::moderation;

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
    makeAuthFields(sk, sk, "Moderation Device", "primary",
                   "control,endorse,message,post,profile,react,sync", now,
                   now + 86400 * 30, auth, err);
    return auth;
}

static std::string makeEnvelope(const unsigned char sk[64], const AuthFields &auth,
                                const std::string &kind, const std::string &payload,
                                uint64_t now)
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
    (void)now;
    return out;
}

static bool addPost(CatalogStore &store, unsigned char sk[64], AuthFields auth,
                    const std::string &pk, const std::string &text,
                    uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.text = text;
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

static bool addComment(CatalogStore &store, unsigned char sk[64], AuthFields auth,
                       const std::string &pk, const std::string &post_id,
                       const std::string &text, uint64_t now, PostActivity &out)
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
    bool inserted = false;
    if (!store.addPostActivity(buildPostActivityJson(a), now, nullptr, inserted,
                               err))
        return false;
    out = a;
    return true;
}

static std::string signGrant(unsigned char sk[64], AuthFields auth,
                             const ModerationGrant &grant)
{
    return makeEnvelope(sk, auth, kGrantEnvelopeKind,
                        moderationGrantPayloadJson(grant), grant.issued_at);
}

static std::string signAction(unsigned char sk[64], AuthFields auth,
                              const std::string &action, const std::string &author,
                              const std::string &actor, const std::string &post_id,
                              const std::string &activity_id,
                              const std::string &target_author,
                              const std::string &delegation,
                              uint64_t issued_at, uint64_t seq)
{
    ModerationAction a;
    a.action = action;
    a.author = author;
    a.actor = actor;
    a.post_id = post_id;
    a.activity_id = activity_id;
    a.target_author = target_author;
    a.delegation = delegation;
    a.issued_at = issued_at;
    a.seq = seq;
    return makeEnvelope(sk, auth, kActionEnvelopeKind,
                        moderationActionPayloadJson(a), issued_at);
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char op_sk[64], alice_sk[64], mod_sk[64];
    std::string op_pk, alice_pk, mod_pk;
    makeKey(61, op_sk, op_pk);
    makeKey(62, alice_sk, alice_pk);
    makeKey(63, mod_sk, mod_pk);
    std::string err;
    AuthFields op_auth = makeAuth(op_sk, now, err);
    AuthFields alice_auth = makeAuth(alice_sk, now, err);
    AuthFields mod_auth = makeAuth(mod_sk, now, err);
    CHECK(!op_auth.device_cert.empty() && !alice_auth.device_cert.empty() &&
              !mod_auth.device_cert.empty(),
          "moderation test auth fields");

    const std::string db_path = "/tmp/peeria_moderation_test.db";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    CatalogStore store(db_path);
    CHECK(store.ok(), "moderation test store opens");

    FeedEntry post;
    CHECK(addPost(store, op_sk, op_auth, op_pk, "Moderated post", now, post),
          "post published");
    FeedEntry post2;
    CHECK(addPost(store, op_sk, op_auth, op_pk, "Second post", now + 1, post2),
          "second post published");

    PostActivity alice_comment;
    PostActivity mod_comment;
    CHECK(addComment(store, alice_sk, alice_auth, alice_pk, post.id,
                     "Alice comment", now + 2, alice_comment),
          "alice comment accepted");
    CHECK(addComment(store, mod_sk, mod_auth, mod_pk, post.id, "Mod comment",
                     now + 3, mod_comment),
          "moderator comment accepted");

    std::vector<StoredPostActivity> list;
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 2,
          "all comments visible before moderation");

    // Direct OP hide/unhide.
    const std::string hide_alice = signAction(
        op_sk, op_auth, "hide_comment", op_pk, op_pk, post.id,
        alice_comment.id, "", "", now + 4, 1);
    bool changed = false;
    CHECK(store.applyModerationRecordEnvelope(hide_alice, now + 4, changed,
                                              err) && changed,
          "OP hide_comment stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1 &&
              list[0].activity.id == mod_comment.id,
          "hidden comment excluded from listing");
    const std::string unhide_alice = signAction(
        op_sk, op_auth, "unhide_comment", op_pk, op_pk, post.id,
        alice_comment.id, "", "", now + 5, 2);
    CHECK(store.applyModerationRecordEnvelope(unhide_alice, now + 5, changed,
                                              err),
          "OP unhide_comment stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 2,
          "unhidden comment visible again");

    // Post-scoped ban/unban by OP.
    const std::string ban_alice = signAction(
        op_sk, op_auth, "ban_author", op_pk, op_pk, post.id, "",
        alice_pk, "", now + 6, 3);
    CHECK(store.applyModerationRecordEnvelope(ban_alice, now + 6, changed, err),
          "post-scoped ban_author stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1,
          "banned author comments hidden");
    const std::string unban_alice = signAction(
        op_sk, op_auth, "unban_author", op_pk, op_pk, post.id, "",
        alice_pk, "", now + 7, 4);
    CHECK(store.applyModerationRecordEnvelope(unban_alice, now + 7, changed, err),
          "post-scoped unban_author stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 2,
          "unbanned author comments visible again");

    // Global author ban applies to all posts by the OP.
    const std::string global_ban = signAction(
        op_sk, op_auth, "ban_author", op_pk, op_pk, "", "", alice_pk, "",
        now + 8, 5);
    CHECK(store.applyModerationRecordEnvelope(global_ban, now + 8, changed, err),
          "global ban_author stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1,
          "global ban hides author across posts");
    std::vector<std::string> records;
    CHECK(store.listModerationRecordsForPost(post.id, 100, records, err) &&
              !records.empty(),
          "moderation records listed for post sync");
    const std::string global_unban = signAction(
        op_sk, op_auth, "unban_author", op_pk, op_pk, "", "", alice_pk, "",
        now + 9, 6);
    CHECK(store.applyModerationRecordEnvelope(global_unban, now + 9, changed, err),
          "global unban_author stored");

    // Delegation: post-scoped grant to mod.
    ModerationGrant grant;
    grant.delegator = op_pk;
    grant.moderator = mod_pk;
    grant.scope = "post";
    grant.post_id = post.id;
    grant.issued_at = now + 10;
    grant.expires_at = now + 3600;
    grant.seq = 1;
    grant.id = computeModerationGrantId(grant);
    const std::string grant_raw = signGrant(op_sk, op_auth, grant);
    ModerationGrant verified_grant;
    CHECK(!grant_raw.empty() &&
              verifyModerationGrantEnvelope(grant_raw, now + 10, 300,
                                            verified_grant, err) &&
              verified_grant.id == grant.id,
          "signed moderation grant verifies");
    CHECK(store.applyModerationRecordEnvelope(grant_raw, now + 10, changed, err),
          "moderation grant stored");
    std::vector<CatalogStore::ModerationGrantStatus> grant_status;
    CHECK(store.listModerationGrantsForPost(post.id, grant_status, err) &&
              grant_status.size() == 1 && !grant_status[0].revoked &&
              grant_status[0].grant.id == grant.id,
          "active moderation grant listed for post detail");
    records.clear();
    CHECK(store.listModerationRecordsForPost(post.id, 100, records, err) &&
              std::find(records.begin(), records.end(), grant_raw) != records.end(),
          "moderation grant included in post catalog sync records");

    // Delegated action without proof rejected.
    const std::string mod_no_proof = signAction(
        mod_sk, mod_auth, "hide_comment", op_pk, mod_pk, post.id,
        mod_comment.id, "", "", now + 11, 1);
    CHECK(!store.applyModerationRecordEnvelope(mod_no_proof, now + 11, changed,
                                               err),
          "delegated action without grant proof rejected");

    // Delegated action on granted post accepted.
    const std::string mod_hide = signAction(
        mod_sk, mod_auth, "hide_comment", op_pk, mod_pk, post.id,
        mod_comment.id, "", grant_raw, now + 12, 2);
    ModerationAction parsed_action;
    ModerationGrant parsed_delegation;
    CHECK(verifyModerationActionEnvelope(mod_hide, now + 12, 300,
                                         parsed_action, &parsed_delegation,
                                         err) &&
              parsed_delegation.id == grant.id &&
              parsed_action.action == "hide_comment",
          "delegated moderation action verifies with grant");
    CHECK(store.applyModerationRecordEnvelope(mod_hide, now + 12, changed, err),
          "delegated hide_comment accepted");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1,
          "delegated moderation hides comment");

    // Wrong post scope rejected.
    const std::string mod_wrong_post = signAction(
        mod_sk, mod_auth, "hide_comment", op_pk, mod_pk, post2.id,
        mod_comment.id, "", grant_raw, now + 13, 3);
    CHECK(!store.applyModerationRecordEnvelope(mod_wrong_post, now + 13, changed,
                                               err),
          "delegated action on a different post rejected");

    // Expired grant rejected.
    ModerationGrant expired = grant;
    expired.expires_at = now - 1;
    expired.id = computeModerationGrantId(expired);
    const std::string expired_raw = signGrant(op_sk, op_auth, expired);
    CHECK(!verifyModerationGrantEnvelope(expired_raw, now, 300, verified_grant,
                                         err),
          "expired moderation grant rejected");

    // Revoke grant and reject further delegated actions.
    ModerationRevoke revoke;
    revoke.grant_id = grant.id;
    revoke.delegator = op_pk;
    revoke.issued_at = now + 20;
    revoke.seq = 1;
    const std::string revoke_raw = makeEnvelope(
        op_sk, op_auth, kRevokeEnvelopeKind,
        moderationRevokePayloadJson(revoke), now + 20);
    ModerationRevoke parsed_revoke;
    CHECK(verifyModerationRevokeEnvelope(revoke_raw, now + 20, 300,
                                         parsed_revoke, err) &&
              parsed_revoke.grant_id == grant.id,
          "moderation grant revoke verifies");
    CHECK(store.applyModerationRecordEnvelope(revoke_raw, now + 20, changed, err),
          "moderation grant revoke stored");
    grant_status.clear();
    CHECK(store.listModerationGrantsForPost(post.id, grant_status, err) &&
              grant_status.size() == 1 && grant_status[0].revoked,
          "revoked moderation grant marked in post grant listing");
    peeria::moderation::ModerationGrant fetched_grant;
    CHECK(store.getModerationGrant(grant.id, fetched_grant, err) &&
              fetched_grant.post_id == post.id &&
              fetched_grant.moderator == mod_pk,
          "moderation grant fetched by id for revocation broadcast");
    const std::string mod_after_revoke = signAction(
        mod_sk, mod_auth, "unhide_comment", op_pk, mod_pk, post.id,
        mod_comment.id, "", grant_raw, now + 21, 4);
    CHECK(!store.applyModerationRecordEnvelope(mod_after_revoke, now + 21,
                                               changed, err) &&
              err.find("revoked") != std::string::npos,
          "revoked moderation grant cannot authorize new actions");

    // Signed user-level ban list records and moderation action listing.
    peeria::moderation::UserBanRecord ban;
    ban.owner = op_pk;
    ban.target = alice_pk;
    ban.action = "ban";
    ban.scope = "all";
    ban.issued_at = now + 30;
    ban.seq = 1;
    ban.id = peeria::moderation::computeUserBanId(ban);
    const std::string ban_raw = makeEnvelope(
        op_sk, op_auth, kUserBanEnvelopeKind,
        peeria::moderation::userBanPayloadJson(ban), now + 30);
    peeria::moderation::UserBanRecord parsed_ban;
    CHECK(verifyUserBanEnvelope(ban_raw, now + 30, 300, parsed_ban, err) &&
              parsed_ban.id == ban.id && parsed_ban.scope == "all",
          "signed user ban record verifies");
    // Only Alice's comment is present before the ban (moderator comment is hidden).
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1 &&
              list[0].activity.author == alice_pk,
          "alice comment visible before user ban");
    CHECK(store.applyModerationRecordEnvelope(ban_raw, now + 30, changed, err),
          "signed user ban stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.empty(),
          "signed user ban hides author comments");
    peeria::moderation::UserBanRecord unban;
    unban.owner = op_pk;
    unban.target = alice_pk;
    unban.action = "unban";
    unban.scope = "all";
    unban.issued_at = now + 32;
    unban.seq = 2;
    unban.id = peeria::moderation::computeUserBanId(unban);
    const std::string unban_raw = makeEnvelope(
        op_sk, op_auth, kUserBanEnvelopeKind,
        peeria::moderation::userBanPayloadJson(unban), now + 32);
    CHECK(store.applyModerationRecordEnvelope(unban_raw, now + 32, changed, err),
          "signed user unban stored");
    CHECK(store.listPostActivity(post.id, 100, list, err) && list.size() == 1,
          "signed user unban restores comments");
    std::vector<peeria::moderation::ModerationAction> action_list;
    CHECK(store.listModerationActionsForPost(post.id, 100, action_list, err) &&
              action_list.size() >= 4,
          "moderation action history listed for post detail");
    std::vector<std::string> ban_records;
    CHECK(store.listUserBanRecords(op_pk, 100, ban_records, err) &&
              ban_records.size() == 2,
          "user ban records listed for sync/API");
    peeria::moderation::UserBanRecord invalid_ban;
    invalid_ban.owner = op_pk;
    invalid_ban.target = op_pk;
    invalid_ban.action = "ban";
    invalid_ban.issued_at = now + 33;
    invalid_ban.seq = 3;
    CHECK(!parseUserBanPayload(
              peeria::moderation::userBanPayloadJson(invalid_ban), parsed_ban,
              err),
          "user ban targeting self rejected");

    // Catalog-sync transport for signed user-level ban records.
    const std::string sync_db_path = "/tmp/peeria_moderation_sync_test.db";
    std::remove(sync_db_path.c_str());
    std::remove((sync_db_path + "-wal").c_str());
    std::remove((sync_db_path + "-shm").c_str());
    CatalogStore dest_store(sync_db_path);
    CHECK(dest_store.ok(), "user ban sync destination store opens");
    CatalogSyncSession src_session(store);
    CatalogSyncSession dst_session(dest_store);
    CatalogSyncMessage want_bans;
    want_bans.type = CatalogSyncType::WantUserBans;
    want_bans.ban_owner = op_pk;
    std::string want_wire;
    CHECK(encodeCatalogSyncMessage(want_bans, want_wire, err),
          "want_user_bans encodes");
    CatalogSyncMessage decoded_want;
    CHECK(decodeCatalogSyncMessage(want_wire, decoded_want, err) &&
              decoded_want.type == CatalogSyncType::WantUserBans &&
              decoded_want.ban_owner == op_pk,
          "want_user_bans roundtrips");
    std::vector<CatalogSyncMessage> ban_replies;
    CHECK(src_session.handleMessage(want_bans, now + 40, ban_replies, err) &&
              ban_replies.size() == 1 &&
              ban_replies[0].type == CatalogSyncType::UserBans &&
              ban_replies[0].ban_owner == op_pk &&
              ban_replies[0].items.size() == 2,
          "want_user_bans returns signed owner ban records");
    std::string reply_wire;
    CHECK(encodeCatalogSyncMessage(ban_replies[0], reply_wire, err),
          "user_bans response encodes");
    CatalogSyncMessage decoded_reply;
    CHECK(decodeCatalogSyncMessage(reply_wire, decoded_reply, err) &&
              decoded_reply.type == CatalogSyncType::UserBans &&
              decoded_reply.items.size() == 2,
          "user_bans response roundtrips");
    std::vector<CatalogSyncMessage> apply_replies;
    CHECK(dst_session.handleMessage(decoded_reply, now + 40, apply_replies,
                                    err),
          "user_bans response applied");
    std::vector<std::string> synced_records;
    CHECK(dest_store.listUserBanRecords(op_pk, 100, synced_records, err) &&
              synced_records.size() == 2,
          "signed user bans transported to destination store");
    CatalogSyncMessage mismatched = ban_replies[0];
    mismatched.ban_owner = alice_pk;
    CHECK(dst_session.handleMessage(mismatched, now + 41, apply_replies, err),
          "mismatched owner response ignored without failure");
    std::vector<std::string> alice_records;
    CHECK(dest_store.listUserBanRecords(alice_pk, 100, alice_records, err) &&
              alice_records.empty(),
          "mismatched owner ban records not stored");
    bool dest_changed = false;
    CHECK(dest_store.applyModerationRecordEnvelope(mod_hide, now + 40,
                                                   dest_changed, err),
          "delegated action with embedded grant accepted on destination");
    std::vector<CatalogStore::ModerationGrantStatus> dest_grants;
    CHECK(dest_store.listModerationGrantsForPost(post.id, dest_grants, err) &&
              dest_grants.size() == 1 && !dest_grants[0].revoked &&
              dest_grants[0].grant.id == grant.id,
          "embedded delegation grant persisted on destination device");

    // Unified moderation audit across actions, grants, revokes and user bans.
    std::vector<ModerationAuditEntry> audit;
    CHECK(store.listModerationAudit(200, "", "", "", "", audit, err) &&
              audit.size() >= 7,
          "moderation audit lists all record kinds");
    bool has_action = false, has_grant = false, has_revoke = false,
         has_ban = false;
    for (const ModerationAuditEntry &e : audit) {
        if (e.kind == "action") has_action = true;
        if (e.kind == "grant") has_grant = true;
        if (e.kind == "revoke") has_revoke = true;
        if (e.kind == "user_ban") has_ban = true;
    }
    CHECK(has_action && has_grant && has_revoke && has_ban,
          "moderation audit includes action/grant/revoke/user ban records");
    audit.clear();
    CHECK(store.listModerationAudit(200, "hide_comment", "", "", "", audit,
                                    err) &&
              !audit.empty(),
          "moderation audit filters by action");
    for (const ModerationAuditEntry &e : audit)
        CHECK(e.action == "hide_comment", "audit action filter exact");
    audit.clear();
    CHECK(store.listModerationAudit(200, "", "", post.id, "", audit, err) &&
              !audit.empty(),
          "moderation audit filters by post id");
    for (const ModerationAuditEntry &e : audit)
        CHECK(e.post_id == post.id, "audit post filter exact");
    CHECK(!store.listModerationAudit(200, "", "", "bad", "", audit, err) &&
              err.find("post_id") != std::string::npos,
          "moderation audit validates post id filter");

    if (g_failures) {
        std::fprintf(stderr, "test_moderation: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_moderation: all checks passed\n");
    return 0;
}
