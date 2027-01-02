#include "catalog_client.h"
#include "catalog_protocol.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sodium.h>

using namespace peeria::catalog;

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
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
    makeKeypair(21, alice_sk, alice_pk);
    makeKeypair(22, bob_sk, bob_pk);
    AuthFields alice_auth, bob_auth;
    std::string err;
    CHECK(makeAuthFields(alice_sk.data(), alice_sk.data(), "Alice", "primary",
                         "control,post,profile,react", now, now + 86400,
                         alice_auth, err),
          "alice auth fields");
    CHECK(makeAuthFields(bob_sk.data(), bob_sk.data(), "Bob", "primary",
                         "control,post,profile,react", now, now + 86400,
                         bob_auth, err),
          "bob auth fields");

    const std::string root = "test_catalog_client_tmp";
    const std::string dir_a = root + "/alice";
    const std::string dir_b = root + "/bob";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(dir_a);
    std::filesystem::create_directories(dir_b);

    CatalogClient alice(dir_a);
    CatalogClient bob(dir_b);
    CHECK(alice.open(err), "alice catalog opens");
    CHECK(bob.open(err), "bob catalog opens");
    CatalogIdentity aid;
    aid.identity_pk = alice_pk;
    aid.root_pk = alice_pk;
    aid.device_pk = alice_pk;
    aid.device_cert = alice_auth.device_cert;
    aid.root_chain = alice_auth.root_chain;
    alice.setIdentity(aid);
    CatalogIdentity bid;
    bid.identity_pk = bob_pk;
    bid.root_pk = bob_pk;
    bid.device_pk = bob_pk;
    bid.device_cert = bob_auth.device_cert;
    bid.root_chain = bob_auth.root_chain;
    bob.setIdentity(bid);

    std::deque<Frame> queue;
    int bob_blocks_received = 0;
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
    acb.list_contacts = [&]() { return std::vector<std::string>{bob_pk}; };
    bcb.list_contacts = [&]() { return std::vector<std::string>{alice_pk}; };
    acb.peer_endpoint = [](const std::string &) { return std::string(); };
    bcb.peer_endpoint = [](const std::string &) { return std::string(); };
    acb.connect_contact = [](const std::string &, const std::string &,
                             uint16_t) { return false; };
    bcb.connect_contact = [](const std::string &, const std::string &,
                             uint16_t) { return false; };
    bcb.on_block = [&](const std::string &, uint64_t) {
        ++bob_blocks_received;
    };
    alice.setCallbacks(acb);
    bob.setCallbacks(bcb);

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

    const std::string source = root + "/asset.bin";
    std::string payload;
    for (int i = 0; i < 300 * 1024; ++i)
        payload.push_back(static_cast<char>((i * 29 + 7) % 256));
    {
        std::ofstream out(source, std::ios::binary | std::ios::trunc);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }

    CollectionManifest manifest;
    CHECK(alice.publishLocalCollection(
              "Client Album",
              {{"media/asset.bin", source, "application/octet-stream", "file"}},
              now, manifest, err),
          "alice publishes local collection");
    CHECK(isHex(manifest.id, 64) && manifest.files.size() == 1,
          "collection manifest signed and stored");
    CatalogCollectionStatus astatus;
    CHECK(alice.collectionStatus(manifest.id, astatus, err) &&
              astatus.blocks_known && astatus.block_count >= 2 &&
              astatus.blocks_present == astatus.block_count,
          "authored collection marks all blocks present");
    pump();

    FeedEntry entry;
    FeedMediaRef ref;
    ref.collection = manifest.id;
    ref.path = "media/asset.bin";
    ref.name = "asset.bin";
    ref.size = payload.size();
    ref.mime = "application/octet-stream";
    ref.kind = "file";
    CHECK(alice.publishEntry("post", "hello catalog client", {ref}, "", "",
                             entry, err),
          "alice queues signed catalog post");
    CHECK(entry.seq == 1 && isHex(entry.id, 64),
          "pending entry allocated sequence and id");
    CHECK(alice.flushPending(now, err), "alice seals pending entry");
    pump();

    std::vector<FeedEntry> entries;
    FeedCursor next;
    std::vector<FeedHead> heads;
    CHECK(bob.feedPage(50, FeedCursor(), {}, entries, next, heads, err),
          "bob pages synced catalog feed");
    CHECK(entries.size() == 1 && entries[0].kind == "post" &&
              entries[0].text == "hello catalog client" &&
              entries[0].media.size() == 1 &&
              entries[0].media[0].collection == manifest.id,
          "bob received signed post and media reference via catalog sync");
    CatalogCollectionStatus bstatus;
    CHECK(bob.collectionStatus(manifest.id, bstatus, err) &&
              bstatus.blocks_known && bstatus.blocks_present == 0,
          "bob synced collection manifest and block index");

    CatalogFetchResult fetch;
    CHECK(bob.fetchCollection(manifest.id, {}, now, fetch, err),
          "bob schedules collection block fetch");
    CHECK(fetch.wanted_blocks == fetch.block_count && fetch.requested_blocks > 0,
          "fetch request covers all missing blocks");
    pump();
    CHECK(bob.collectionStatus(manifest.id, bstatus, err) &&
              bstatus.blocks_present == bstatus.block_count,
          "bob completed verified block download");
    CHECK(bob_blocks_received == static_cast<int>(bstatus.block_count),
          "on_block callback fired for each verified block");
    std::string local_path, mime;
    uint64_t size = 0;
    CHECK(bob.collectionFileInfo(manifest.id, "media/asset.bin", local_path,
                                 mime, size, err),
          "bob resolves downloaded collection file");
    std::string got;
    {
        std::ifstream in(local_path, std::ios::binary);
        got.assign((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
    }
    CHECK(size == payload.size() && got == payload,
          "downloaded collection file matches source bytes");
    CHECK(alice.contentStatus().blocks_served >= bstatus.block_count,
          "alice served verified blocks");
    CHECK(bob.contentStatus().blocks_received >= bstatus.block_count,
          "bob records received blocks");

    std::string retention_response;
    CHECK(alice.retentionSettingsJson().find("\"v\":1") != std::string::npos,
          "client retention settings default loaded");
    CHECK(alice.applyRetentionPolicyRequest(
              "{\"auto_fetch_on_comment\":false}", retention_response, err),
          "client retention policy update succeeds");
    CHECK(!alice.retentionShouldAutoFetch(entry.id, "comment"),
          "client retention policy opt-out controls auto-fetch");
    CHECK(alice.applyRetentionOverrideRequest(
              "{\"scope\":\"post\",\"id\":\"" + entry.id +
                  "\",\"auto_fetch\":true}",
              retention_response, err),
          "client per-post retention override succeeds");
    CHECK(alice.retentionShouldAutoFetch(entry.id, "comment"),
          "client post auto_fetch override beats policy opt-out");
    CHECK(std::filesystem::is_regular_file(dir_a + "/retention_policy.json"),
          "client retention policy is persisted on disk");

    CHECK(bob.retentionNodeSettingsJson().find("\"opportunistic\"") !=
              std::string::npos,
          "embedded client defaults to opportunistic retention role");
    CHECK(!bob.applyRetentionNodeRequest("{\"role\":\"bogus\"}",
                                         retention_response, err) &&
              err.find("role") != std::string::npos,
          "client retention role validation rejects unknown roles");
    CHECK(bob.applyRetentionNodeRequest("{\"role\":\"opportunistic\"}",
                                        retention_response, err),
          "client retention role updates");
    CHECK(std::filesystem::is_regular_file(dir_b + "/retention_node.json"),
          "client retention role is persisted on disk");
    const std::string bob_inventory = bob.retentionInventorySyncJson();
    CHECK(bob_inventory.find("\"role\":\"opportunistic\"") !=
              std::string::npos &&
              bob_inventory.find(manifest.id) != std::string::npos &&
              bob_inventory.find("\"complete_collections\":1") !=
                  std::string::npos,
          "client inventory reports role and complete collection");
    const std::string remote_device(64, 'd');
    const std::string remote_inventory =
        "{\"device_pk\":\"" + remote_device +
        "\",\"role\":\"archive\",\"used_bytes\":4096,\"quota_bytes\":0,"
        "\"complete_collections\":1,\"partial_collections\":0,"
        "\"protected_collections\":1,\"updated_at\":" +
        std::to_string(now + 10) + ",\"retained_collections\":[\"" +
        manifest.id + "\"],\"complete_collection_ids\":[\"" + manifest.id +
        "\"]}";
    bool inventory_changed = false;
    CHECK(bob.applyRetentionInventorySyncJson(remote_device, remote_inventory,
                                              inventory_changed, err) &&
              inventory_changed,
          "client stores synced remote archive inventory");
    CHECK(!bob.retentionPlacementAllowsFetch(manifest.id),
          "opportunistic client defers duplicate auto-fetch to synced archive");
    const std::string aggregate = bob.retentionInventoryJson();
    CHECK(aggregate.find("\"device_count\":2") != std::string::npos &&
              aggregate.find(remote_device) != std::string::npos &&
              aggregate.find("\"unique_complete_collections\":1") !=
                  std::string::npos,
          "client aggregates local and remote owned-device inventories");
    CHECK(bob.applyRetentionNodeRequest("{\"role\":\"limited\"}",
                                        retention_response, err) &&
              !bob.retentionPlacementAllowsFetch(manifest.id),
          "limited client skips automatic media fetch");
    CHECK(bob.applyRetentionNodeRequest("{\"role\":\"archive\"}",
                                        retention_response, err) &&
              bob.retentionPlacementAllowsFetch(manifest.id),
          "archive client can perform automatic fetch");

    pump();
    const size_t alice_hints_before = alice.contentStatus().provider_hints;
    const size_t bob_hints_before = bob.contentStatus().provider_hints;
    CHECK(alice_hints_before >= 1 && bob_hints_before >= 1,
          "both clients exchange provider hints before eviction");
    CHECK(bob.purgeLocalCollection(manifest.id, err),
          "bob purges local collection copy");
    pump();
    CHECK(alice.contentStatus().provider_hints == alice_hints_before - 1,
          "DropBlocks removes evicted provider hint on remote client");
    CHECK(bob.contentStatus().provider_hints == 0,
          "evicting client clears its provider hints");

    {
        // Comment retraction cleanup: unreferenced commenter-owned attachment
        // collections are purged and internal sanitized sources deleted; a
        // second comment reference keeps the collection alive until removed.
        std::error_code sec;
        std::filesystem::create_directories(dir_a + "/sanitized_media", sec);
        const std::string sanitized_src =
            dir_a + "/sanitized_media/comment-test.bin";
        {
            std::ofstream out(sanitized_src,
                              std::ios::binary | std::ios::trunc);
            out << "sanitized comment attachment bytes";
        }
        ContentFileSource csrc;
        csrc.path = "media/comment-test.bin";
        csrc.source_path = sanitized_src;
        csrc.mime = "application/octet-stream";
        csrc.kind = "file";
        csrc.allow_internal_data_source = true;
        CollectionManifest comment_col;
        CHECK(alice.publishLocalCollection("Comment attachment", {csrc}, now,
                                           comment_col, err),
              "comment attachment collection publishes");
        FeedMediaRef cref;
        cref.collection = comment_col.id;
        cref.path = "media/comment-test.bin";
        cref.name = "comment-test.bin";
        cref.size = 0;
        cref.mime = "application/octet-stream";
        cref.kind = "file";
        PostActivity c1, c2, r1, r2;
        CHECK(alice.publishComment(entry.id, "", "with attachment", {cref},
                                   c1, err, now, {}, {"caption"}),
              "comment with attachment publishes");
        CHECK(alice.publishComment(entry.id, "", "second reference", {cref},
                                   c2, err, now),
              "second comment references attachment collection");
        CollectionReferences comment_refs;
        CHECK(alice.store().getCollectionReferences(comment_col.id,
                                                    comment_refs, err) &&
                  comment_refs.comment_only() &&
                  comment_refs.comment_count == 2 &&
                  comment_refs.referenced() && !comment_refs.feed_entry,
              "comment attachment collection is classified as comment-only");
        const std::string comment_inventory =
            alice.retentionInventorySyncJson();
        CHECK(comment_inventory.find("\"comment_only_collections\":1") !=
                  std::string::npos &&
                  comment_inventory.find(comment_col.id) != std::string::npos &&
                  comment_inventory.find("comment_only_collection_ids") !=
                      std::string::npos,
              "client retention inventory advertises comment-only attachment collections");
        std::string cleanup_response;
        CHECK(alice.cleanupLocalCollections(true, 0, 256, cleanup_response,
                                            err) &&
                  cleanup_response.find("\"dry_run\":true") !=
                      std::string::npos &&
                  cleanup_response.find(comment_col.id) == std::string::npos,
              "cleanup preview never selects referenced comment attachments");
        CHECK(alice.publishCommentRetract(entry.id, c1.id, "remove first",
                                          r1, err, now),
              "first comment retracts with default cleanup");
        CollectionManifest check_manifest;
        CHECK(alice.store().getCollection(comment_col.id, check_manifest, err),
              "referenced attachment collection is retained");
        CHECK(alice.publishCommentRetract(entry.id, c2.id, "remove second",
                                          r2, err, now),
              "second comment retracts with default cleanup");
        CHECK(!alice.store().getCollection(comment_col.id, check_manifest, err),
              "unreferenced attachment collection is purged after last retraction");
        CHECK(!std::filesystem::exists(sanitized_src),
              "internal sanitized source file is removed with collection");

        const std::string orphan_src =
            dir_a + "/sanitized_media/comment-orphan.bin";
        {
            std::ofstream out(orphan_src,
                              std::ios::binary | std::ios::trunc);
            out << "unreferenced sanitized source bytes";
        }
        ContentFileSource osrc;
        osrc.path = "media/comment-orphan.bin";
        osrc.source_path = orphan_src;
        osrc.mime = "application/octet-stream";
        osrc.kind = "file";
        osrc.allow_internal_data_source = true;
        CollectionManifest orphan_col;
        CHECK(alice.publishLocalCollection("Unreferenced attachment", {osrc},
                                           now, orphan_col, err),
              "unreferenced local attachment collection publishes");
        CHECK(alice.cleanupLocalCollections(true, 0, 256, cleanup_response,
                                            err) &&
                  cleanup_response.find(orphan_col.id) != std::string::npos &&
                  cleanup_response.find("\"sanitized_file_count\":1") !=
                      std::string::npos,
              "cleanup preview reports unreferenced collection and sanitized source");
        CHECK(std::filesystem::exists(orphan_src) &&
                  alice.store().getCollection(orphan_col.id, check_manifest,
                                              err),
              "cleanup preview does not remove data");
        CHECK(alice.cleanupLocalCollections(false, 0, 256, cleanup_response,
                                            err) &&
                  cleanup_response.find("\"applied\":true") !=
                      std::string::npos &&
                  cleanup_response.find("\"collection_count\":1") !=
                      std::string::npos &&
                  !std::filesystem::exists(orphan_src) &&
                  !alice.store().getCollection(orphan_col.id, check_manifest,
                                               err),
              "applied cleanup purges unreferenced collection and sanitized source");
    }

    std::filesystem::remove_all(root, ec);
    if (g_failures) {
        std::fprintf(stderr, "test_catalog_client: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_catalog_client: all checks passed\n");
    return 0;
}
