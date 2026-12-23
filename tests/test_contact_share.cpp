#include "catalog_sync.h"
#include "catalog_protocol.h"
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

static FeedEntry makeEntry(const std::string &kind, const std::string &author,
                           const AuthFields &auth, const unsigned char sk[64],
                           uint64_t seq, uint64_t ts,
                           const std::string &extra)
{
    FeedEntry e;
    e.kind = kind;
    e.author = author;
    e.seq = seq;
    e.ts = ts;
    e.extra = extra;
    e.auth = auth;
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
    unsigned char alice_sk[64], bob_sk[64], carol_sk[64];
    std::string alice_pk, bob_pk, carol_pk;
    makeKeypair(21, alice_sk, alice_pk);
    makeKeypair(22, bob_sk, bob_pk);
    makeKeypair(23, carol_sk, carol_pk);
    AuthFields alice_auth, bob_auth, carol_auth;
    std::string err;
    CHECK(makeAuthFields(alice_sk, alice_sk, "Alice", "primary",
                         "control,post,profile,react", now, now + 86400,
                         alice_auth, err),
          "alice auth");
    CHECK(makeAuthFields(bob_sk, bob_sk, "Bob", "primary",
                         "control,post,profile,react", now, now + 86400,
                         bob_auth, err),
          "bob auth");
    CHECK(makeAuthFields(carol_sk, carol_sk, "Carol", "primary",
                         "control,post,profile,react", now, now + 86400,
                         carol_auth, err),
          "carol auth");

    /* Contact-share extra parsing/validation. */
    {
        ContactShareInfo info;
        info.subject = bob_pk;
        info.referenced_author = bob_pk;
        info.profile_entry_id = std::string(64, 'a');
        info.note = "met at the workshop";
        info.via = std::string(64, 'b');
        info.device_directory = "{\"v\":1,\"identity_pk\":\"" + bob_pk + "\"}";
        const std::string extra = buildContactShareExtra(info);
        ContactShareInfo parsed;
        CHECK(parseContactShareExtra(extra, parsed, err) &&
                  parsed.subject == bob_pk &&
                  parsed.referenced_author == bob_pk &&
                  parsed.profile_entry_id == info.profile_entry_id &&
                  parsed.note == info.note && parsed.via == info.via &&
                  parsed.device_directory == info.device_directory,
              "contact_share extra round-trips");

        ContactShareInfo defaults;
        defaults.subject = bob_pk;
        const std::string default_extra = buildContactShareExtra(defaults);
        CHECK(parseContactShareExtra(default_extra, parsed, err) &&
                  parsed.referenced_author == bob_pk &&
                  parsed.profile_entry_id.empty() && parsed.note.empty() &&
                  parsed.via.empty(),
              "contact_share defaults referenced_author to subject");

        CHECK(!parseContactShareExtra("{}", parsed, err),
              "contact_share rejects missing subject");
        ContactShareInfo mismatch;
        mismatch.subject = bob_pk;
        mismatch.referenced_author = carol_pk;
        CHECK(!parseContactShareExtra(buildContactShareExtra(mismatch), parsed,
                                      err),
              "contact_share rejects mismatched referenced_author");
        ContactShareInfo bad_note;
        bad_note.subject = bob_pk;
        bad_note.note = std::string(600, 'x');
        CHECK(!parseContactShareExtra(buildContactShareExtra(bad_note), parsed,
                                      err),
              "contact_share rejects oversized note");
        ContactShareInfo bad_via;
        bad_via.subject = bob_pk;
        bad_via.via = "not-hex";
        CHECK(!parseContactShareExtra(buildContactShareExtra(bad_via), parsed,
                                      err),
              "contact_share rejects invalid via id");

        FeedEntry bad_entry;
        bad_entry.kind = "contact_share";
        bad_entry.author = alice_pk;
        bad_entry.seq = 1;
        bad_entry.ts = 1000;
        bad_entry.extra = "{\"subject\":\"bad\"}";
        bad_entry.auth = alice_auth;
        std::string signing_bytes;
        CHECK(!prepareFeedEntry(bad_entry, signing_bytes, err),
              "feed entry validation rejects malformed contact_share");

        const std::string payload =
            buildContactSharePayload(info, 1234567890ULL, "{\"profile\":true}");
        ContactShareInfo payload_info;
        uint64_t issued_at = 0;
        std::string profile_raw;
        CHECK(parseContactSharePayload(payload, payload_info, issued_at,
                                       profile_raw, err) &&
                  payload_info.subject == bob_pk &&
                  payload_info.profile_entry_id == info.profile_entry_id &&
                  payload_info.note == info.note &&
                  payload_info.via == info.via &&
                  payload_info.device_directory == info.device_directory &&
                  issued_at == 1234567890ULL &&
                  profile_raw == "{\"profile\":true}",
              "direct contact-share payload round-trips");
        CHECK(!parseContactSharePayload("{\"peeria_contact_share\":2}",
                                        payload_info, issued_at, profile_raw,
                                        err),
              "direct contact-share payload rejects unknown version");
        ContactShareInfo bad_payload_info;
        bad_payload_info.subject = bob_pk;
        bad_payload_info.referenced_author = carol_pk;
        CHECK(!parseContactSharePayload(
                  buildContactSharePayload(bad_payload_info, 1, ""),
                  payload_info, issued_at, profile_raw, err),
              "direct contact-share payload rejects mismatched author");

        std::string name;
        CHECK(parseProfileEntryName("{\"name\":\"Bob\"}", name, err) &&
                  name == "Bob",
              "profile entry name parsed");
        CHECK(!parseProfileEntryName("{}", name, err),
              "profile entry missing name rejected");
    }

    const std::string path_alice = "test_contact_share_alice.sqlite";
    const std::string path_bob = "test_contact_share_bob.sqlite";
    const std::string path_carol = "test_contact_share_carol.sqlite";
    removeDb(path_alice);
    removeDb(path_bob);
    removeDb(path_carol);

    CatalogStore store_alice(path_alice);
    CatalogStore store_bob(path_bob);
    CatalogStore store_carol(path_carol);
    CHECK(store_alice.ok() && store_bob.ok() && store_carol.ok(),
          "stores open");

    /* Bob publishes a signed profile entry; Carol has synced it. */
    uint64_t bob_seq = 0;
    CHECK(store_bob.allocateSeq(bob_pk, bob_seq, err) && bob_seq == 1,
          "bob profile seq allocated");
    FeedEntry bob_profile = makeEntry(
        "profile", bob_pk, bob_auth, bob_sk, 1, 2001,
        "{\"name\":\"Bob Builder\"}");
    FeedSegment bob_seg;
    CHECK(addSegment(store_bob, bob_pk, bob_auth, bob_sk, {bob_profile},
                     genesisFeedHash(), now, &bob_seg, err),
          "bob profile segment added");
    CHECK(store_carol.addSegment(bob_seg, now, err),
          "carol cached bob profile segment");

    /* Carol shares Bob's signed profile entry with contacts. */
    uint64_t carol_seq = 0;
    CHECK(store_carol.allocateSeq(carol_pk, carol_seq, err) && carol_seq == 1,
          "carol share seq allocated");
    ContactShareInfo share_info;
    share_info.subject = bob_pk;
    share_info.profile_entry_id = bob_profile.id;
    share_info.note = "Bob from the workshop";
    FeedEntry carol_share = makeEntry(
        "contact_share", carol_pk, carol_auth, carol_sk, 1, 2002,
        buildContactShareExtra(share_info));
    FeedSegment carol_seg;
    CHECK(addSegment(store_carol, carol_pk, carol_auth, carol_sk,
                     {carol_share}, genesisFeedHash(), now, &carol_seg, err),
          "carol contact_share segment added");

    /* Alice syncs Carol's feed and resolves Bob's profile from Carol. */
    CatalogSyncSession session_alice(store_alice);
    CatalogSyncSession session_carol(store_carol);
    struct Queued {
        bool to_carol;
        CatalogSyncMessage msg;
    };
    std::deque<Queued> queue;
    CatalogSyncMessage hello_carol;
    CHECK(session_carol.makeHello(hello_carol, err), "carol hello built");
    CHECK(hello_carol.heads.size() == 2,
          "carol hello advertises her share and cached bob feed");
    queue.push_back({false, hello_carol});
    int steps = 0;
    bool saw_want_bob = false;
    while (!queue.empty() && steps < 100) {
        Queued q = std::move(queue.front());
        queue.pop_front();
        CatalogSyncSession &sess = q.to_carol ? session_carol : session_alice;
        std::string wire;
        if (!encodeCatalogSyncMessage(q.msg, wire, err)) {
            CHECK(false, "sync message encodes");
            break;
        }
        CatalogSyncMessage decoded;
        if (!decodeCatalogSyncMessage(wire, decoded, err)) {
            CHECK(false, "sync message decodes");
            break;
        }
        std::vector<CatalogSyncMessage> replies;
        if (!sess.handleMessage(decoded, now, replies, err)) {
            std::fprintf(stderr, "sync handler error: %s\n", err.c_str());
            CHECK(false, "sync handler succeeds");
            break;
        }
        for (CatalogSyncMessage &r : replies) {
            if (!q.to_carol && r.type == CatalogSyncType::WantSegments &&
                r.author == bob_pk)
                saw_want_bob = true;
            queue.push_back({!q.to_carol, std::move(r)});
        }
        ++steps;
    }
    CHECK(queue.empty() && steps > 0 && steps < 100,
          "contact-share sync exchange terminates");
    CHECK(saw_want_bob,
          "recipient requests subject feed from sharer on missing profile entry");
    FeedEntry alice_share;
    CHECK(store_alice.getEntryById(carol_share.id, alice_share, err) &&
              alice_share.kind == "contact_share" &&
              alice_share.author == carol_pk,
          "alice stored carol's signed contact_share entry");
    FeedEntry alice_profile;
    CHECK(store_alice.getEntryById(bob_profile.id, alice_profile, err) &&
              alice_profile.author == bob_pk && alice_profile.kind == "profile",
          "alice resolved bob's signed profile entry from carol");
    FeedEntry latest_profile;
    CHECK(store_alice.latestEntryOfKind(bob_pk, "profile", latest_profile,
                                        err) &&
              latest_profile.id == bob_profile.id,
          "latest profile lookup finds subject entry");
    std::vector<FeedEntry> shares;
    FeedCursor next;
    CHECK(store_alice.pageFeedKind("contact_share", 10, FeedCursor(), shares,
                                   next, err) &&
              shares.size() == 1 && shares[0].id == carol_share.id,
          "contact_share entries listed by kind");

    /* Alice explicitly re-shares Bob, preserving Bob's signed profile entry. */
    uint64_t alice_seq = 0;
    CHECK(store_alice.allocateSeq(alice_pk, alice_seq, err) && alice_seq == 1,
          "alice re-share seq allocated");
    ContactShareInfo reshare_info;
    reshare_info.subject = bob_pk;
    reshare_info.profile_entry_id = latest_profile.id;
    reshare_info.via = carol_share.id;
    FeedEntry alice_reshare = makeEntry(
        "contact_share", alice_pk, alice_auth, alice_sk, 1, 2003,
        buildContactShareExtra(reshare_info));
    ContactShareInfo parsed_reshare;
    CHECK(parseContactShareExtra(alice_reshare.extra, parsed_reshare, err) &&
              parsed_reshare.subject == bob_pk &&
              parsed_reshare.profile_entry_id == bob_profile.id &&
              parsed_reshare.via == carol_share.id,
          "re-share references original profile entry and provenance");
    CHECK(alice_reshare.author == alice_pk && bob_profile.author == bob_pk,
          "re-share does not re-sign or alter the subject's profile");

    removeDb(path_alice);
    removeDb(path_bob);
    removeDb(path_carol);

    if (g_failures == 0)
        std::printf("test_contact_share: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
