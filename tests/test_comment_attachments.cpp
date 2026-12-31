#include "catalog_protocol.h"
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

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

static void makeKey(unsigned char seed_byte, unsigned char sk[64],
                    std::string &pk)
{
    unsigned char seed[crypto_sign_SEEDBYTES];
    std::memset(seed, seed_byte, sizeof(seed));
    unsigned char pub[crypto_sign_PUBLICKEYBYTES];
    crypto_sign_seed_keypair(pub, sk, seed);
    pk = toHex(pub, sizeof(pub));
}

static AuthFields makeAuth(const unsigned char sk[64], uint64_t now,
                           std::string &err)
{
    AuthFields auth;
    makeAuthFields(sk, sk, "Attachment Device", "primary",
                   "control,endorse,message,post,profile,react,sync", now,
                   now + 86400 * 30, auth, err);
    return auth;
}

static FeedMediaRef makeRef(uint64_t size = 1024,
                            const std::string &kind = "image",
                            const std::string &mime = "image/png")
{
    FeedMediaRef m;
    m.collection = std::string(64, 'c');
    m.path = "media/photo.png";
    m.name = "photo.png";
    m.size = size;
    m.mime = mime;
    m.kind = kind;
    return m;
}

static PostActivity makeComment(const std::string &pk, uint64_t now,
                                const AuthFields &auth)
{
    PostActivity a;
    a.kind = "comment";
    a.post_id = std::string(64, 'a');
    a.author = pk;
    a.ts = now;
    a.extra = "{\"post_id\":\"" + a.post_id + "\",\"parent_id\":\"\"}";
    a.auth = auth;
    return a;
}

int main()
{
    if (sodium_init() < 0)
        return 1;
    unsigned char sk[64];
    std::string pk;
    makeKey(7, sk, pk);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string err;
    const AuthFields auth = makeAuth(sk, now, err);
    CHECK(!auth.device_cert.empty(), "test auth fields created");

    {
        PostActivity a = makeComment(pk, now, auth);
        a.text = "plain comment";
        std::string signing;
        CHECK(preparePostActivity(a, signing, err), "text comment prepares");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.media.push_back(makeRef());
        std::string signing;
        CHECK(preparePostActivity(a, signing, err),
              "media-only comment prepares");
        CHECK(buildPostActivity(a, sk, err), "media-only comment signs");
        CHECK(verifyPostActivity(a, now, 300, err),
              "signed media-only comment verifies");
        PostActivity parsed;
        CHECK(parsePostActivityJson(buildPostActivityJson(a), parsed, err) &&
                  parsed.media.size() == 1 &&
                  parsed.media[0].collection == std::string(64, 'c'),
              "comment media reference roundtrips through activity JSON");
        CHECK(verifyPostActivity(parsed, now, 300, err),
              "roundtripped comment attachment record verifies");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        for (int i = 0; i < 5; ++i)
            a.media.push_back(makeRef());
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("too many") != std::string::npos,
              "comment rejects more than 4 attachment refs");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.media.push_back(makeRef(kMaxCommentMediaFileBytes + 1));
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("too large") != std::string::npos,
              "comment rejects an attachment above the per-file limit");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.media.push_back(makeRef(kMaxCommentMediaTotalBytes / 2 + 1));
        a.media.push_back(makeRef(kMaxCommentMediaTotalBytes / 2 + 1));
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("total") != std::string::npos,
              "comment rejects attachments above the total size limit");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.text = std::string(kMaxCommentTextBytes + 1, 'x');
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("too large") != std::string::npos,
              "comment rejects text above the replicated text limit");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.media.push_back(makeRef(1024, "executable", "application/x-executable"));
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("kind") != std::string::npos,
              "comment rejects unsupported attachment kind metadata");
    }
    {
        PostActivity a = makeComment(pk, now, auth);
        a.media.push_back(makeRef(1024, "image", "image/png\"\r\n"));
        std::string signing;
        CHECK(!preparePostActivity(a, signing, err) &&
                  err.find("MIME") != std::string::npos,
              "comment rejects invalid attachment MIME metadata");
    }
    {
        PostActivity reaction = makeComment(pk, now, auth);
        reaction.kind = "reaction";
        reaction.extra = "{\"reaction\":\"ok\",\"scope\":\"content\"}";
        reaction.media.push_back(makeRef());
        std::string signing;
        CHECK(!preparePostActivity(reaction, signing, err),
              "reactions still reject media attachments");
    }
    if (g_failures != 0)
        return 1;
    std::printf("test_comment_attachments: all checks passed\n");
    return 0;
}
