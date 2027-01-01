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

    std::error_code ec;
    std::filesystem::remove(fa, ec);
    std::filesystem::remove(fb, ec);

    if (failures == 0)
        std::printf("test_collection_torrent: all checks passed\n");
    return failures ? 1 : 0;
}
