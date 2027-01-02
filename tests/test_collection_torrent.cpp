#include "collection_torrent.h"
#include "collection_content.h"

extern "C" {
#include "p2pp/bencode.h"
}

#include <openssl/evp.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace peeria::catalog;

static int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

static std::string bytesHex(const unsigned char *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0f]);
    }
    return out;
}

static std::string sha256Bytes(const std::string &data)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    EVP_DigestUpdate(ctx, data.data(), data.size());
    EVP_DigestFinal_ex(ctx, digest, &len);
    EVP_MD_CTX_free(ctx);
    return std::string(reinterpret_cast<const char *>(digest), len);
}

static std::string mergeHash(const std::string &a, const std::string &b)
{
    return sha256Bytes(a + b);
}

static std::string testSha256Hex(const std::string &data)
{
    const std::string digest = sha256Bytes(data);
    return bytesHex(reinterpret_cast<const unsigned char *>(digest.data()), 32);
}

static std::string sha1Hex(const std::string &data)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr);
    EVP_DigestUpdate(ctx, data.data(), data.size());
    EVP_DigestFinal_ex(ctx, digest, &len);
    EVP_MD_CTX_free(ctx);
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned int i = 0; i < len; ++i) {
        out.push_back(hex[digest[i] >> 4]);
        out.push_back(hex[digest[i] & 0x0f]);
    }
    return out;
}

static std::string rawString(const bencode_t *b)
{
    return std::string(b->u.string.data, b->u.string.len);
}

int main()
{
    const std::string fa = "test_collection_torrent_a.tmp";
    const std::string fb = "test_collection_torrent_b.tmp";
    std::string a_data, b_data;
    for (int i = 0; i < 17000; ++i)
        a_data.push_back(static_cast<char>((i * 7 + 1) & 0xff));
    for (int i = 0; i < 35000; ++i)
        b_data.push_back(static_cast<char>((i * 11 + 3) & 0xff));
    {
        std::ofstream a(fa, std::ios::binary | std::ios::trunc);
        a.write(a_data.data(), a_data.size());
        std::ofstream b(fb, std::ios::binary | std::ios::trunc);
        b.write(b_data.data(), b_data.size());
    }

    CollectionContent content;
    content.manifest.author = std::string(64, 'a');
    content.manifest.ts = 123;
    std::string err;
    CHECK(buildCollectionContent(
              content,
              {{"dir/a.txt", fa, "text/plain", "text"},
               {"dir/b.bin", fb, "application/octet-stream", "file"}},
              16384, err),
          "collection content built with cross-file blocks");
    content.manifest.id = computeCollectionId(content.manifest);
    const CollectionManifest manifest = content.manifest;
    const std::string name = publicCollectionTorrentName(manifest);
    CHECK(name == "peeria-" + manifest.id.substr(0, 16),
          "deterministic torrent name derives from collection id");

    std::map<std::string, std::string> paths{{"dir/a.txt", fa},
                                             {"dir/b.bin", fb}};
    auto reader = [&](uint64_t block, std::vector<uint8_t> &out,
                      std::string &read_err) {
        return readCollectionBlock(manifest, paths, block, out, read_err);
    };
    const std::string webseed =
        "https://node.example/webseed/" + manifest.id + "/";
    PublicCollectionTorrent torrent;
    CHECK(buildPublicCollectionTorrent(manifest, content, webseed, reader,
                                       torrent, err),
          "public collection torrent builds");
    CHECK(torrent.infohash.size() == 40, "infohash is 40 hex");
    CHECK(torrent.torrent_name == name, "torrent name set");
    CHECK(torrent.webseeds.size() == 1 && torrent.webseeds[0] == webseed,
          "WebSeed root recorded");
    CHECK(torrent.piece_length == 16384 && torrent.piece_count == 4,
          "piece length equals block size and piece count equals blocks");
    CHECK(torrent.magnet.find("magnet:?xt=urn:btih:" + torrent.infohash) == 0 &&
              torrent.magnet.find("&dn=" + name) != std::string::npos &&
              torrent.magnet.find("&ws=https%3A%2F%2Fnode.example%2Fwebseed%2F") !=
                  std::string::npos,
          "magnet link carries infohash, name and WebSeed");

    PublicCollectionTorrent torrent2;
    CHECK(buildPublicCollectionTorrent(manifest, content, webseed, reader,
                                       torrent2, err) &&
              torrent2.torrent_bytes == torrent.torrent_bytes &&
              torrent2.infohash == torrent.infohash &&
              torrent2.magnet == torrent.magnet,
          "torrent build is deterministic");

    /* Inspect canonical bencode via the core decoder and verify the pieces. */
    const std::string &raw = torrent.torrent_bytes;
    bencode_t *root = bencode_decode(raw.data(), raw.size(), nullptr);
    CHECK(root && root->type == BENCODE_DICT, "torrent decodes as bencode dict");
    if (root && root->type == BENCODE_DICT) {
        const bencode_t *info = bencode_dict_get(root, "info");
        const bencode_t *url_list = bencode_dict_get(root, "url-list");
        const bencode_t *comment = bencode_dict_get(root, "comment");
        CHECK(info && info->type == BENCODE_DICT, "torrent has info dict");
        CHECK(url_list && url_list->type == BENCODE_LIST &&
                  url_list->u.list.count == 1 &&
                  rawString(url_list->u.list.items[0]) == webseed,
              "torrent url-list contains WebSeed root");
        CHECK(comment && comment->type == BENCODE_STRING &&
                  rawString(comment).find(manifest.id) != std::string::npos,
              "torrent comment binds signed collection id");
        if (info && info->type == BENCODE_DICT) {
            CHECK(rawString(bencode_dict_get(info, "name")) == name,
                  "info.name matches deterministic name");
            CHECK(bencode_dict_get_int(info, "piece length") == 16384,
                  "info.piece length equals collection block size");
            CHECK(bencode_dict_get_int(info, "length") == -1,
                  "multi-file torrent has no single-file length");
            const bencode_t *files = bencode_dict_get(info, "files");
            CHECK(files && files->type == BENCODE_LIST &&
                      files->u.list.count == 2,
                  "info.files lists both collection files");
            if (files && files->type == BENCODE_LIST &&
                files->u.list.count == 2) {
                const bencode_t *f0 = files->u.list.items[0];
                const bencode_t *f1 = files->u.list.items[1];
                CHECK(bencode_dict_get_int(f0, "length") == 17000 &&
                          bencode_dict_get_int(f1, "length") == 35000,
                      "torrent file lengths match manifest");
                const bencode_t *p0 = bencode_dict_get(f0, "path");
                CHECK(p0 && p0->u.list.count == 2 &&
                          rawString(p0->u.list.items[0]) == "dir" &&
                          rawString(p0->u.list.items[1]) == "a.txt",
                      "torrent path components split safely");
            }
            size_t pieces_len = 0;
            const char *pieces =
                bencode_dict_get_string(info, "pieces", &pieces_len);
            CHECK(pieces && pieces_len == 4 * 20,
                  "info.pieces contains one SHA-1 per collection block");
            if (pieces && pieces_len == 4 * 20) {
                const std::string all = a_data + b_data;
                for (size_t i = 0; i < 4; ++i) {
                    const size_t offset = i * 16384;
                    const size_t len =
                        std::min<size_t>(16384, all.size() - offset);
                    const std::string hash_hex =
                        sha1Hex(all.substr(offset, len));
                    std::string got;
                    for (int j = 0; j < 20; ++j) {
                        static const char hex[] = "0123456789abcdef";
                        const unsigned char c =
                            static_cast<unsigned char>(pieces[i * 20 + j]);
                        got.push_back(hex[c >> 4]);
                        got.push_back(hex[c & 0x0f]);
                    }
                    CHECK(got == hash_hex,
                          "piece hash matches SHA-1 of logical piece");
                }
            }
            size_t info_len = 0;
            char *info_bytes = bencode_encode(info, &info_len);
            CHECK(info_bytes &&
                      sha1Hex(std::string(info_bytes, info_len)) ==
                          torrent.infohash,
                  "infohash equals SHA-1 of encoded info dictionary");
            if (info_bytes)
                bencode_encode_free(info_bytes);
        }
    }
    if (root)
        bencode_free(root);

    /* Rejections: unsafe piece length, non-root WebSeed, corrupt/short block. */
    CollectionContent bad_size = content;
    bad_size.manifest.block_size = 20000;
    PublicCollectionTorrent rejected;
    CHECK(!buildPublicCollectionTorrent(manifest, bad_size, webseed, reader,
                                        rejected, err),
          "non-power-of-two block size rejected");
    CHECK(!buildPublicCollectionTorrent(manifest, content,
                                        "https://node.example/webseed", reader,
                                        rejected, err),
          "WebSeed URL without trailing slash rejected");
    CHECK(!buildPublicCollectionTorrent(
              manifest, content, "ftp://node.example/webseed/", reader,
              rejected, err),
          "non-http WebSeed URL rejected");
    auto corrupt_reader = [&](uint64_t block, std::vector<uint8_t> &out,
                              std::string &read_err) {
        if (!readCollectionBlock(manifest, paths, block, out, read_err))
            return false;
        if (block == 1 && !out.empty())
            out[0] ^= 0xff;
        return true;
    };
    CHECK(!buildPublicCollectionTorrent(manifest, content, webseed,
                                        corrupt_reader, rejected, err),
          "corrupt block failing signed manifest verification rejected");
    auto short_reader = [&](uint64_t block, std::vector<uint8_t> &out,
                            std::string &read_err) {
        if (!readCollectionBlock(manifest, paths, block, out, read_err))
            return false;
        if (block == 0)
            out.pop_back();
        return true;
    };
    CHECK(!buildPublicCollectionTorrent(manifest, content, webseed,
                                        short_reader, rejected, err),
          "short block rejected");

    /* BEP-52 v2 and hybrid torrents + BEP-53 selected-file magnets. */
    {
        PublicCollectionTorrent hybrid;
        CHECK(buildPublicCollectionTorrentWithFormat(
                  manifest, content, webseed, reader, "hybrid", hybrid, err),
              "hybrid public collection torrent builds");
        CHECK(hybrid.format == "hybrid" &&
                  hybrid.infohash_v1.size() == 40 &&
                  hybrid.infohash_v2.size() == 64 &&
                  hybrid.infohash == hybrid.infohash_v1 &&
                  hybrid.piece_length == 16384 &&
                  hybrid.piece_count == 5,
              "hybrid torrent has both infohashes and aligned piece count");
        CHECK(hybrid.magnet.find("xt=urn:btih:" + hybrid.infohash_v1) !=
                      std::string::npos &&
                  hybrid.magnet.find("xt=urn:btmh:1220" +
                                     hybrid.infohash_v2) !=
                      std::string::npos &&
                  hybrid.magnet.find("&so=") == std::string::npos,
              "hybrid magnet embeds both v1 and v2 multihashes");

        /* Independent BEP-52 file tree and piece-layer expectations. */
        const std::string leaf_a0 = sha256Bytes(a_data.substr(0, 16384));
        const std::string leaf_a1 = sha256Bytes(a_data.substr(16384));
        const std::string root_a = mergeHash(leaf_a0, leaf_a1);
        const std::string leaf_b0 = sha256Bytes(b_data.substr(0, 16384));
        const std::string leaf_b1 =
            sha256Bytes(b_data.substr(16384, 16384));
        const std::string leaf_b2 = sha256Bytes(b_data.substr(32768));
        const std::string zero32(32, '\0');
        const std::string root_b =
            mergeHash(mergeHash(leaf_b0, leaf_b1),
                      mergeHash(leaf_b2, zero32));
        const std::string b_layer = leaf_b0 + leaf_b1 + leaf_b2;

        bencode_t *hroot = bencode_decode(
            hybrid.torrent_bytes.data(), hybrid.torrent_bytes.size(), nullptr);
        CHECK(hroot && hroot->type == BENCODE_DICT,
              "hybrid torrent decodes as bencode dict");
        if (hroot && hroot->type == BENCODE_DICT) {
            const bencode_t *info = bencode_dict_get(hroot, "info");
            const bencode_t *layers = bencode_dict_get(hroot, "piece layers");
            CHECK(info && info->type == BENCODE_DICT &&
                      bencode_dict_get_int(info, "meta version") == 2,
                  "hybrid info has meta version 2");
            const bencode_t *files = info ? bencode_dict_get(info, "files")
                                          : nullptr;
            CHECK(files && files->type == BENCODE_LIST &&
                      files->u.list.count == 4 &&
                      bencode_dict_get_int(files->u.list.items[1], "length") ==
                          15768,
                  "hybrid v1 files include BEP-47 padding entries");
            size_t attr1_len = 0, attr3_len = 0;
            const char *attr1 = files && files->type == BENCODE_LIST &&
                    files->u.list.count == 4
                ? bencode_dict_get_string(files->u.list.items[1], "attr",
                                          &attr1_len)
                : nullptr;
            const char *attr3 = files && files->type == BENCODE_LIST &&
                    files->u.list.count == 4
                ? bencode_dict_get_string(files->u.list.items[3], "attr",
                                          &attr3_len)
                : nullptr;
            CHECK(attr1 && attr1_len == 1 && attr1[0] == 'p' &&
                      attr3 && attr3_len == 1 && attr3[0] == 'p',
                  "hybrid padding entries carry attr p");
            const bencode_t *tree = info ? bencode_dict_get(info, "file tree")
                                         : nullptr;
            const bencode_t *dir = tree && tree->type == BENCODE_DICT
                ? bencode_dict_get(tree, "dir") : nullptr;
            const bencode_t *fa_node = dir && dir->type == BENCODE_DICT
                ? bencode_dict_get(dir, "a.txt") : nullptr;
            const bencode_t *fa_props = fa_node && fa_node->type == BENCODE_DICT
                ? bencode_dict_get(fa_node, "") : nullptr;
            const bencode_t *root_field =
                fa_props && fa_props->type == BENCODE_DICT
                    ? bencode_dict_get(fa_props, "pieces root") : nullptr;
            CHECK(root_field && root_field->type == BENCODE_STRING &&
                      root_field->u.string.len == 32 &&
                      rawString(root_field) == root_a &&
                      bencode_dict_get_int(fa_props, "length") == 17000,
                  "hybrid file tree stores per-file pieces root and length");
            std::string layer_a_value;
            std::string layer_b_value;
            bool have_layer_a = false, have_layer_b = false;
            if (layers && layers->type == BENCODE_DICT) {
                for (size_t i = 0; i < layers->u.dict.count; ++i) {
                    const bencode_t *k = layers->u.dict.keys[i];
                    const bencode_t *v = layers->u.dict.values[i];
                    if (!k || !v || k->type != BENCODE_STRING ||
                        v->type != BENCODE_STRING)
                        continue;
                    const std::string key = rawString(k);
                    if (key == root_a) {
                        have_layer_a = true;
                        layer_a_value = rawString(v);
                    } else if (key == root_b) {
                        have_layer_b = true;
                        layer_b_value = rawString(v);
                    }
                }
            }
            CHECK(have_layer_a && layer_a_value == leaf_a0 + leaf_a1 &&
                      have_layer_b && layer_b_value == b_layer,
                  "hybrid piece layers match per-file BEP-52 hash layers");
            std::string info_raw;
            /* Reconstruct canonical info bytes by decoding/re-encoding is
               fine here because we verify both hashes against encoded info. */
            size_t info_len = 0;
            char *info_bytes = bencode_encode(info, &info_len);
            CHECK(info_bytes &&
                      sha1Hex(std::string(info_bytes, info_len)) ==
                          hybrid.infohash_v1 &&
                      testSha256Hex(std::string(info_bytes, info_len)) ==
                          hybrid.infohash_v2,
                  "hybrid v1/v2 infohashes hash encoded info dict");
            if (info_bytes)
                bencode_encode_free(info_bytes);
            (void)info_raw;
        }
        if (hroot)
            bencode_free(hroot);

        PublicCollectionTorrent hybrid2;
        CHECK(buildPublicCollectionTorrentWithFormat(
                  manifest, content, webseed, reader, "hybrid", hybrid2, err) &&
                  hybrid2.torrent_bytes == hybrid.torrent_bytes &&
                  hybrid2.infohash_v1 == hybrid.infohash_v1 &&
                  hybrid2.infohash_v2 == hybrid.infohash_v2,
              "hybrid torrent build is deterministic");

        PublicCollectionTorrent v2;
        CHECK(buildPublicCollectionTorrentWithFormat(
                  manifest, content, webseed, reader, "v2", v2, err),
              "v2 public collection torrent builds");
        CHECK(v2.format == "v2" && v2.infohash_v1.empty() &&
                  v2.infohash_v2.size() == 64 &&
                  v2.infohash == v2.infohash_v2 &&
                  v2.magnet.find("xt=urn:btmh:1220" + v2.infohash_v2) !=
                      std::string::npos &&
                  v2.magnet.find("urn:btih:") == std::string::npos,
              "v2 torrent uses a v2-only infohash and magnet");
        bencode_t *v2root = bencode_decode(
            v2.torrent_bytes.data(), v2.torrent_bytes.size(), nullptr);
        CHECK(v2root && v2root->type == BENCODE_DICT &&
                  bencode_dict_get(v2root, "piece layers") != nullptr,
              "v2 torrent includes piece layers");
        if (v2root && v2root->type == BENCODE_DICT) {
            const bencode_t *info = bencode_dict_get(v2root, "info");
            CHECK(info && info->type == BENCODE_DICT &&
                      bencode_dict_get(info, "pieces") == nullptr &&
                      bencode_dict_get(info, "files") == nullptr &&
                      bencode_dict_get(info, "file tree") != nullptr,
                  "v2-only info omits v1 pieces/files");
            size_t info_len = 0;
            char *info_bytes = bencode_encode(info, &info_len);
            CHECK(info_bytes &&
                      testSha256Hex(std::string(info_bytes, info_len)) ==
                          v2.infohash_v2,
                  "v2 infohash equals SHA-256 of encoded info dict");
            if (info_bytes)
                bencode_encode_free(info_bytes);
        }
        if (v2root)
            bencode_free(v2root);

        /* BEP-53 selected-file magnets with file indices and ranges. */
        std::string selected_magnet;
        std::vector<uint64_t> indices;
        CHECK(buildSelectedFileMagnet(manifest, torrent, {"dir/a.txt"},
                                      selected_magnet, indices, err) &&
                  indices.size() == 1 && indices[0] == 0 &&
                  selected_magnet == torrent.magnet + "&so=0",
              "v1 selected-file magnet adds BEP-53 so=0");
        CHECK(buildSelectedFileMagnet(
                  manifest, torrent, {"dir/a.txt", "dir/b.bin"},
                  selected_magnet, indices, err) &&
                  indices.size() == 2 && indices[0] == 0 && indices[1] == 1 &&
                  selected_magnet == torrent.magnet + "&so=0-1",
              "v1 selected-file magnet compresses contiguous indices");
        CHECK(buildSelectedFileMagnet(manifest, hybrid, {"dir/a.txt"},
                                      selected_magnet, indices, err) &&
                  indices.size() == 1 && indices[0] == 0 &&
                  selected_magnet == hybrid.magnet + "&so=0",
              "hybrid selected-file magnet uses real v1 file index");
        CHECK(buildSelectedFileMagnet(manifest, hybrid, {"dir/b.bin"},
                                      selected_magnet, indices, err) &&
                  indices.size() == 1 && indices[0] == 2 &&
                  selected_magnet == hybrid.magnet + "&so=2",
              "hybrid selected-file magnet accounts for padding file index");
        CHECK(!buildSelectedFileMagnet(manifest, v2, {"dir/a.txt"},
                                       selected_magnet, indices, err) &&
                  !err.empty(),
              "v2 selected-file magnet rejected without v1/hybrid indices");
        CHECK(!buildSelectedFileMagnet(manifest, torrent, {"missing.bin"},
                                       selected_magnet, indices, err),
              "selected-file magnet rejects unknown path");
        CHECK(!buildSelectedFileMagnet(manifest, torrent, {},
                                       selected_magnet, indices, err),
              "selected-file magnet requires a file selection");
        CHECK(!buildPublicCollectionTorrentWithFormat(
                  manifest, content, webseed, reader, "v3", rejected, err),
              "unknown public export format rejected");
    }

    std::error_code ec;
    std::filesystem::remove(fa, ec);
    std::filesystem::remove(fb, ec);

    if (failures == 0)
        std::printf("test_collection_torrent: all checks passed\n");
    return failures ? 1 : 0;
}
