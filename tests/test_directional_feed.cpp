#include "catalog_client.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "json.h"
#include "peer_policy.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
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

namespace {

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

std::string makeFollowEnvelope(const SecretKey &sk, const AuthFields &auth,
                               const std::string &follower,
                               const std::string &followee, uint64_t seq,
                               uint64_t now)
{
    FollowRecord rec;
    rec.action = "follow";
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
    if (!signBytes(sk, signing_bytes, sig_hex))
        return std::string();
    char *b64 = p2pp_base64url_encode(
        reinterpret_cast<const unsigned char *>(payload.data()), payload.size());
    if (!b64)
        return std::string();
    std::string out = "{\"peeria_envelope\":1,\"kind\":" +
        peeria::json::quote(kind) +
        ",\"author\":" + peeria::json::quote(follower) +
        ",\"root_pk\":" + peeria::json::quote(auth.root_pk) +
        ",\"device_cert\":" + peeria::json::quote(auth.device_cert) +
        ",\"root_chain\":[],\"payload\":" + peeria::json::quote(b64) +
        ",\"sig_alg\":\"ed25519\",\"sig\":" + peeria::json::quote(sig_hex) + "}";
    free(b64);
    return out;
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
    SecretKey alice_sk, bob_sk;
    std::string alice_pk, bob_pk;
    makeKeypair(51, alice_sk, alice_pk);
    makeKeypair(52, bob_sk, bob_pk);
    AuthFields alice_auth, bob_auth;
    std::string err;
    CHECK(makeAuthFields(alice_sk.data(), alice_sk.data(), "Alice", "primary",
                         "control,endorse,message,post,profile,react,sync",
                         now, now + 86400, alice_auth, err),
          "alice auth");
    CHECK(makeAuthFields(bob_sk.data(), bob_sk.data(), "Bob", "primary",
                         "control,endorse,message,post,profile,react,sync",
                         now, now + 86400, bob_auth, err),
          "bob auth");

    const std::string root = "/tmp/peeria_directional_feed_test";
    const std::string dir_a = root + "/a";
    const std::string dir_b = root + "/b";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(dir_a);
    std::filesystem::create_directories(dir_b);

    CatalogClient alice(dir_a);
    CatalogClient bob(dir_b);
    CHECK(alice.open(err) && bob.open(err), "catalog clients open");
    CatalogIdentity aid, bid;
    aid.identity_pk = aid.root_pk = aid.device_pk = alice_pk;
    aid.device_cert = alice_auth.device_cert;
    bid.identity_pk = bid.root_pk = bid.device_pk = bob_pk;
    bid.device_cert = bob_auth.device_cert;
    alice.setIdentity(aid);
    bob.setIdentity(bid);

    std::deque<Frame> queue;
    CatalogClientCallbacks acb, bcb;
    acb.sign = [&](const std::string &bytes, std::string &sig) {
        return signBytes(alice_sk, bytes, sig);
    };
    bcb.sign = [&](const std::string &bytes, std::string &sig) {
        return signBytes(bob_sk, bytes, sig);
    };
    acb.send_catalog = [&](const std::string &to, const std::string &wire) {
        queue.push_back({alice_pk, to, true, wire});
        return 0;
    };
    bcb.send_catalog = [&](const std::string &to, const std::string &wire) {
        queue.push_back({bob_pk, to, true, wire});
        return 0;
    };
    acb.send_content = [&](const std::string &to, const std::string &wire) {
        queue.push_back({alice_pk, to, false, wire});
        return 0;
    };
    bcb.send_content = [&](const std::string &to, const std::string &wire) {
        queue.push_back({bob_pk, to, false, wire});
        return 0;
    };
    /* Alice follows Bob (and added him as contact); Bob does not follow Alice. */
    acb.list_contacts = [&]() { return std::vector<std::string>{bob_pk}; };
    bcb.list_contacts = [&]() { return std::vector<std::string>{}; };
    acb.peer_endpoint = [](const std::string &) { return std::string(); };
    bcb.peer_endpoint = [](const std::string &) { return std::string(); };
    acb.connect_contact = [](const std::string &, const std::string &, uint16_t) {
        return false;
    };
    bcb.connect_contact = [](const std::string &, const std::string &, uint16_t) {
        return false;
    };
    alice.setCallbacks(acb);
    bob.setCallbacks(bcb);

    const std::string follow_alice_bob =
        makeFollowEnvelope(alice_sk, alice_auth, alice_pk, bob_pk, 1, now);
    CHECK(!follow_alice_bob.empty(), "follow record envelope built");
    bool changed = false;
    CHECK(bob.store().applyFollowRecordEnvelope(follow_alice_bob, now, changed,
                                                nullptr, err) && changed,
          "bob records alice as follower without adding her as contact");

    auto pump = [&]() {
        int guard = 0;
        while (!queue.empty() && guard++ < 5000) {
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

    FeedEntry a_entry;
    CHECK(alice.publishEntry("post", "alice feed post", {}, "", "",
                             a_entry, err) &&
          alice.flushPending(now, err),
          "alice publishes post");
    pump();
    std::vector<FeedEntry> entries;
    FeedCursor next;
    std::vector<FeedHead> heads;
    CHECK(bob.feedPage(50, FeedCursor(), {}, entries, next, heads, err) &&
          entries.empty(),
          "directional isolation: non-follower bob does not receive alice feed");

    FeedEntry b_entry;
    CHECK(bob.publishEntry("post", "bob feed post", {}, "", "", b_entry, err) &&
          bob.flushPending(now, err),
          "bob publishes post");
    pump();
    auto hasText = [](const std::vector<FeedEntry> &list, const std::string &text) {
        for (const FeedEntry &e : list)
            if (e.text == text)
                return true;
        return false;
    };
    entries.clear();
    CHECK(alice.feedPage(50, FeedCursor(), {}, entries, next, heads, err) &&
          hasText(entries, "bob feed post"),
          "follower alice receives bob feed via follower head announcement");
    entries.clear();
    CHECK(bob.feedPage(50, FeedCursor(), {}, entries, next, heads, err) &&
          hasText(entries, "bob feed post") &&
          !hasText(entries, "alice feed post"),
          "bob keeps own feed but does not subscribe to alice feed");

    FeedEntry a_entry2;
    CHECK(alice.publishEntry("post", "alice second post", {}, "", "",
                             a_entry2, err) &&
          alice.flushPending(now, err),
          "alice publishes another post");
    pump();
    entries.clear();
    CHECK(bob.feedPage(50, FeedCursor(), {}, entries, next, heads, err) &&
          !hasText(entries, "alice second post"),
          "repeated announcements from unfollowed author remain isolated");

    if (g_failures) {
        std::fprintf(stderr, "test_directional_feed: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_directional_feed: all checks passed\n");
    return 0;
}
