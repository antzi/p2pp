#include "catalog_protocol.h"
#include "catalog_store.h"
#include "catalog_sync.h"
#include "feed.h"
#include "json.h"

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
    makeAuthFields(sk, sk, "Push Device", "primary",
                   "control,endorse,message,post,profile,react,sync", now,
                   now + 86400 * 30, auth, err);
    return auth;
}

static bool buildPost(unsigned char sk[64], AuthFields auth,
                      const std::string &pk, const std::string &text,
                      const std::string &extra, uint64_t now, FeedEntry &out)
{
    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.auth = auth;
    post.seq = 1;
    post.ts = now;
    post.text = text;
    post.extra = extra;
    std::string err;
    if (!buildFeedEntry(post, sk, err))
        return false;
    out = post;
    return true;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    unsigned char author_sk[64];
    std::string author_pk;
    makeKey(101, author_sk, author_pk);
    std::string err;
    AuthFields author_auth = makeAuth(author_sk, now, err);
    CHECK(!author_auth.device_cert.empty(), "channel push test auth fields");

    const std::string db_path = "/tmp/peeria_channel_push_test.db";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    CatalogStore store(db_path);
    CHECK(store.ok(), "channel push test store opens");
    std::string peer = std::string(64, 'a');
    CHECK(store.addChannelPushSubscriber("#Peeria", peer, now, err) &&
              store.addChannelPushSubscriber("peeria", peer, now + 1, err),
          "channel push subscriber added and idempotent");
    std::vector<std::string> subs;
    CHECK(store.listChannelPushSubscribers("peeria", subs, err) &&
              subs.size() == 1 && subs[0] == peer,
          "channel push subscriber listed");
    CHECK(!store.addChannelPushSubscriber("bad tag", peer, now, err),
          "invalid push tag rejected");
    CHECK(!store.addChannelPushSubscriber("peeria", "bad", now, err),
          "invalid push peer rejected");

    CatalogSyncMessage want_push;
    want_push.type = CatalogSyncType::WantChannelPush;
    want_push.channel_tag = "#Peeria";
    std::string wire;
    CHECK(encodeCatalogSyncMessage(want_push, wire, err),
          "want_channel_push encodes");
    CatalogSyncMessage decoded;
    CHECK(decodeCatalogSyncMessage(wire, decoded, err) &&
              decoded.type == CatalogSyncType::WantChannelPush &&
              decoded.channel_tag == "peeria",
          "want_channel_push roundtrips");
    CatalogSyncMessage cancel_push;
    cancel_push.type = CatalogSyncType::CancelChannelPush;
    cancel_push.channel_tag = "peeria";
    CHECK(encodeCatalogSyncMessage(cancel_push, wire, err),
          "cancel_channel_push encodes");
    CHECK(decodeCatalogSyncMessage(wire, decoded, err) &&
              decoded.type == CatalogSyncType::CancelChannelPush &&
              decoded.channel_tag == "peeria",
          "cancel_channel_push roundtrips");

    FeedEntry post;
    CHECK(buildPost(author_sk, author_auth, author_pk, "Push news",
                    "{\"hashtags\":[\"peeria\"],\"discoverable\":true,"
                    "\"comment_policy\":\"anyone\"}",
                    now + 5, post),
          "discoverable push post built");
    const std::string raw = buildFeedEntryJson(post);
    CatalogSyncMessage update;
    update.type = CatalogSyncType::ChannelUpdate;
    update.channel_tag = "peeria";
    update.items.push_back(raw);
    CHECK(encodeCatalogSyncMessage(update, wire, err),
          "channel_update encodes");
    CatalogSyncMessage decoded_update;
    CHECK(decodeCatalogSyncMessage(wire, decoded_update, err) &&
              decoded_update.type == CatalogSyncType::ChannelUpdate &&
              decoded_update.channel_tag == "peeria" &&
              decoded_update.items.size() == 1,
          "channel_update roundtrips");

    CatalogSyncSession session(store);
    std::vector<CatalogSyncMessage> replies;
    std::vector<FeedEntry> imported;
    CHECK(session.handleMessage(update, now + 5, replies, err, &imported) &&
              imported.size() == 1 && imported[0].id == post.id,
          "channel_update imports signed discoverable post");
    std::vector<FeedEntry> channel_entries;
    FeedCursor next;
    bool more = false;
    CHECK(store.entriesByHashtag("peeria", true, 20, FeedCursor(),
                                 channel_entries, next, more, err) &&
              channel_entries.size() == 1 &&
              channel_entries[0].id == post.id,
          "pushed channel entry queryable by tag");

    CatalogSyncMessage wrong_tag = update;
    wrong_tag.channel_tag = "other";
    imported.clear();
    CHECK(session.handleMessage(wrong_tag, now + 6, replies, err, &imported) &&
              imported.empty(),
          "channel_update for wrong tag ignored");

    FeedEntry secret;
    CHECK(buildPost(author_sk, author_auth, author_pk, "Secret",
                    "{\"hashtags\":[\"peeria\"],\"discoverable\":false,"
                    "\"comment_policy\":\"anyone\"}",
                    now + 7, secret),
          "non-discoverable post built");
    CatalogSyncMessage secret_update = update;
    secret_update.items.clear();
    secret_update.items.push_back(buildFeedEntryJson(secret));
    imported.clear();
    CHECK(session.handleMessage(secret_update, now + 7, replies, err,
                                &imported) &&
              imported.empty(),
          "non-discoverable channel_update rejected");

    CHECK(store.removeChannelPushSubscriber("peeria", peer, err),
          "channel push subscriber removed");
    subs.clear();
    CHECK(store.listChannelPushSubscribers("peeria", subs, err) && subs.empty(),
          "removed push subscriber gone");

    if (g_failures) {
        std::fprintf(stderr, "test_channel_push: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_channel_push: all checks passed\n");
    return 0;
}
