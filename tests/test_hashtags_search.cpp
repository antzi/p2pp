#include "hashtags.h"
#include "catalog_protocol.h"
#include "catalog_store.h"
#include "feed.h"
#include "post_activity.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include <sodium.h>

using namespace peeria::catalog;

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

int main()
{
    if (sodium_init() < 0)
        return 1;
    using namespace peeria::hashtags;
    {
        const std::string text = "Hello #Peeria #перия #Peeria https://example.com/x#frag café #café #123";
        const auto tokens = findTokens(text);
        CHECK(tokens.size() == 3, "hashtag token count (URL fragment skipped, duplicates collapsed)");
        CHECK(tokens.size() > 0 && tokens[0].canonical == "peeria", "ASCII hashtag canonicalization");
        CHECK(tokens.size() > 1 && tokens[1].display == "#перия", "Unicode hashtag preserved");
        CHECK(tokens.size() > 2 && tokens[2].canonical == "café", "accented hashtag canonicalization");
        CHECK(!isValidCanonical("123"), "numeric-only hashtag rejected");
        CHECK(canonicalize("ПРИВЕТ") == std::string("привет"), "Cyrillic case folding");
        CHECK(!isValidCanonical(""), "empty tag rejected");
        CHECK(!isValidCanonical("_"), "underscore-only tag rejected");
        CHECK(isValidCanonical("тест_1"), "unicode tag valid");
        std::string long_tag(65, 'a');
        CHECK(!isValidCanonical(long_tag), "overlong tag rejected");
    }

    unsigned char sk[64];
    std::string pk;
    makeKey(7, sk, pk);
    AuthFields auth;
    std::string err;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    CHECK(makeAuthFields(sk, sk, "Tester", "primary", "control,post,profile,react",
                         now, now + 86400, auth, err),
          "auth fields");

    FeedEntry post;
    post.kind = "post";
    post.author = pk;
    post.seq = 1;
    post.ts = now;
    post.text = "Hello #Peeria and #Тест café";
    post.auth = auth;
    post.extra = mergePostMetadataExtra(
        "", extractCanonical(post.text), true, true, err);
    CHECK(err.empty() && buildFeedEntry(post, sk, err), "signed post built");

    FeedSegment seg;
    const std::string raw_post = buildFeedEntryJson(post);
    CHECK(buildFeedSegment(pk, {raw_post}, genesisFeedHash(), now, auth, sk, now,
                           seg, err), "segment built");

    const std::string db_path = "/tmp/peeria_hashtags_search_test.db";
    std::remove(db_path.c_str());
    std::remove((db_path + "-wal").c_str());
    std::remove((db_path + "-shm").c_str());
    CatalogStore store(db_path);
    CHECK(store.ok(), "catalog store opens");
    CHECK(store.addSegment(seg, now, err), "segment stored and indexed");

    std::vector<SearchResult> hits;
    CHECK(store.searchEntries("peeria", 10, hits, err) && hits.size() == 1,
          "FTS search finds hashtagged post");
    CHECK(store.searchEntries("café", 10, hits, err) && hits.size() == 1,
          "FTS search handles unicode text");
    CHECK(store.searchEntries("missingword", 10, hits, err) && hits.empty(),
          "FTS search no false positives");

    PostActivity comment;
    comment.kind = "comment";
    comment.post_id = post.id;
    comment.author = pk;
    comment.ts = now + 1;
    comment.text = "Nice #peeria comment";
    comment.extra = "{\"post_id\":\"" + post.id + "\",\"parent_id\":\"\"}";
    comment.auth = auth;
    std::string activity_signing;
    CHECK(preparePostActivity(comment, activity_signing, err), "comment prepared");
    CHECK(signBytesDetached(activity_signing, sk, comment.auth.sig, err), "comment signed");
    bool inserted = false;
    CHECK(store.addPostActivity(buildPostActivityJson(comment), now + 1,
                                nullptr, inserted, err) && inserted,
          "comment stored and indexed");
    CHECK(store.searchComments("Nice", 10, hits, err) && hits.size() == 1 &&
          hits[0].post_id == post.id,
          "comment FTS search finds comment");

    std::vector<HashtagCount> tags;
    CHECK(store.listHashtags(20, false, tags, err) && tags.size() == 2,
          "hashtag counts indexed");
    std::vector<FeedEntry> tag_entries;
    FeedCursor next;
    bool more = false;
    CHECK(store.entriesByHashtag("ТЕСТ", true, 10, FeedCursor(), tag_entries,
                                 next, more, err) && tag_entries.size() == 1 &&
          more == false,
          "unicode case-folded hashtag channel query returns discoverable post");
    CHECK(store.entriesByHashtag("peeria", true, 10, FeedCursor(), tag_entries,
                                 next, more, err) && tag_entries.size() == 1,
          "discoverable hashtag query");

    // Non-discoverable post still searchable locally but excluded from channel query.
    FeedEntry hidden = post;
    hidden.seq = 2;
    hidden.id.clear();
    hidden.auth.sig.clear();
    hidden.ts = now + 2;
    hidden.text = "Hidden #secret";
    hidden.extra = mergePostMetadataExtra("", {"secret"}, true, false, err);
    CHECK(buildFeedEntry(hidden, sk, err), "hidden post built");
    std::string raw_hidden = buildFeedEntryJson(hidden);
    FeedSegment seg2;
    CHECK(buildFeedSegment(pk, {raw_hidden}, seg.id, now + 2, auth, sk, now + 2,
                           seg2, err) &&
          store.addSegment(seg2, now + 2, err),
          "second segment stored");
    CHECK(store.entriesByHashtag("secret", true, 10, FeedCursor(), tag_entries,
                                 next, more, err) && tag_entries.empty(),
          "non-discoverable post excluded from channel query");
    CHECK(store.searchEntries("Hidden", 10, hits, err) && hits.size() == 1,
          "non-discoverable post still locally searchable");

    if (g_failures) {
        std::fprintf(stderr, "test_hashtags_search: %d failures\n", g_failures);
        return 1;
    }
    std::printf("test_hashtags_search: all checks passed\n");
    return 0;
}
