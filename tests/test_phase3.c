#include "p2pp/bt_metadata.h"
#include "p2pp/bt_wire.h"
#include "p2pp/bencode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sodium.h>

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) do { \
    tests_run++; \
    printf("  %-45s ", name); \
} while(0)

#define PASS() do { tests_passed++; printf("[PASS]\n"); } while(0)
#define FAIL(msg) do { printf("[FAIL] %s\n", msg); } while(0)

static void test_parse_magnet_basic(void)
{
    TEST("parse magnet basic infohash");
    uint8_t ih[20];
    char name[128];
    const char *m = "magnet:?xt=urn:btih:deadbeefcafe123456789abcdef0112233445566&dn=Hello";
    assert(p2pp_parse_magnet(m, ih, name, sizeof(name)) == 0);
    assert(ih[0] == 0xDE);
    assert(ih[1] == 0xAD);
    assert(ih[2] == 0xBE);
    assert(ih[3] == 0xEF);
    assert(strcmp(name, "Hello") == 0);
    PASS();
}

static void test_parse_magnet_no_name(void)
{
    TEST("parse magnet no name");
    uint8_t ih[20];
    const char *m = "magnet:?xt=urn:btih:deadbeefcafe123456789abcdef0112233445566";
    assert(p2pp_parse_magnet(m, ih, NULL, 0) == 0);
    assert(ih[0] == 0xDE);
    PASS();
}

static void test_parse_magnet_invalid(void)
{
    TEST("parse magnet invalid");
    uint8_t ih[20];
    assert(p2pp_parse_magnet("not a magnet", ih, NULL, 0) == -1);
    assert(p2pp_parse_magnet("magnet:?foo=bar", ih, NULL, 0) == -1);
    PASS();
}

static void test_parse_magnet_encoded_name(void)
{
    TEST("parse magnet URL-encoded name");
    uint8_t ih[20];
    char name[128];
    const char *m = "magnet:?xt=urn:btih:0000000000000000000000000000000000000000&dn=Hello%20World";
    assert(p2pp_parse_magnet(m, ih, name, sizeof(name)) == 0);
    assert(strcmp(name, "Hello World") == 0);
    PASS();
}

static void test_ext_handshake_encode_decode(void)
{
    TEST("BEP-10 ext handshake encode/decode");
    uint8_t buf[1024];
    size_t len;
    assert(p2pp_ext_handshake_encode(buf, sizeof(buf), 0, NULL, NULL, 0, &len) == 0);
    assert(len > 6);
    assert(buf[4] == 20);  /* extended message type */
    assert(buf[5] == 0);   /* ext_id 0 = extension handshake */

    /* Decode the payload (skip 4-byte len + type byte + ext_id byte) */
    p2pp_peer_ext_t ext;
    assert(p2pp_ext_handshake_decode(buf + 6, len - 6, &ext) == 0);
    assert(ext.supports_extensions == 1);
    assert(ext.ut_metadata == 1);
    /* BEP-11 PEX is codec-only and not advertised until live-wired. */
    assert(ext.ut_pex == 0);

    /* Peeria custom extensions keep stable IDs when optional extensions
       such as ut_pex are not advertised. */
    assert(p2pp_ext_handshake_encode_ex(
               buf, sizeof(buf), 0, NULL, NULL, NULL, NULL,
               "ut_metadata,chat,torrents,outbox,catalog,content", 0, 0,
               &len) == 0);
    {
        size_t c2 = 0;
        bencode_t *hd = bencode_decode((const char *)buf + 6, len - 6, &c2);
        assert(hd && hd->type == BENCODE_DICT);
        const bencode_t *md = bencode_dict_get(hd, "m");
        assert(md && md->type == BENCODE_DICT);
        assert(bencode_dict_get_int(md, "ut_metadata") == 1);
        assert(!bencode_dict_has_key(md, "ut_pex"));
        assert(bencode_dict_get_int(md, "chat") == 3);
        assert(bencode_dict_get_int(md, "torrents") == 4);
        assert(bencode_dict_get_int(md, "outbox") == 5);
        assert(bencode_dict_get_int(md, "catalog") == 6);
        assert(bencode_dict_get_int(md, "content") == 7);
        bencode_free(hd);
    }

    /* Identity included when provided */
    uint8_t pk[32];
    for (int i = 0; i < 32; i++) pk[i] = (uint8_t)i;
    assert(p2pp_ext_handshake_encode(buf, sizeof(buf), 0, pk, NULL, 0, &len) == 0);
    size_t consumed = 0;
    bencode_t *dict = bencode_decode((const char *)buf + 6, len - 6, &consumed);
    assert(dict && dict->type == BENCODE_DICT);
    const bencode_t *pk_b = bencode_dict_get(dict, "p2pp_pk");
    assert(pk_b && pk_b->type == BENCODE_STRING && pk_b->u.string.len == 32);
    assert(memcmp(pk_b->u.string.data, pk, 32) == 0);
    bencode_free(dict);
    PASS();
}

static void test_ut_metadata_request(void)
{
    TEST("ut_metadata request encode/decode");
    uint8_t buf[256];
    size_t len;
    assert(p2pp_ut_metadata_encode_request(buf, sizeof(buf), 0, &len) == 0);
    assert(len > 6);

    /* Decode the bencoded dict portion (after 4-byte len + type + ext_id) */
    int msg_type;
    uint32_t piece;
    const uint8_t *data;
    size_t data_len;
    assert(p2pp_ut_metadata_decode(buf + 6, len - 6, &msg_type, &piece,
                                    &data, &data_len) == 0);
    assert(msg_type == P2PP_UT_METADATA_REQUEST);
    assert(piece == 0);
    PASS();
}

static void test_ut_metadata_data(void)
{
    TEST("ut_metadata data encode/decode");
    uint8_t payload[1024];
    memset(payload, 0xAB, 512);
    uint8_t buf[2048];
    size_t len;
    assert(p2pp_ut_metadata_encode_data(buf, sizeof(buf), 3, payload, 512, &len) == 0);
    assert(len > 6);

    int msg_type;
    uint32_t piece;
    const uint8_t *data;
    size_t data_len;
    assert(p2pp_ut_metadata_decode(buf + 6, len - 6, &msg_type, &piece,
                                    &data, &data_len) == 0);
    assert(msg_type == P2PP_UT_METADATA_DATA);
    assert(piece == 3);
    assert(data_len == 512);
    assert(memcmp(data, payload, 512) == 0);
    PASS();
}

static void test_ut_metadata_reject(void)
{
    TEST("ut_metadata reject encode/decode");
    uint8_t buf[256];
    size_t len;
    assert(p2pp_ut_metadata_encode_reject(buf, sizeof(buf), 7, &len) == 0);

    int msg_type;
    uint32_t piece;
    assert(p2pp_ut_metadata_decode(buf + 6, len - 6, &msg_type, &piece,
                                    NULL, NULL) == 0);
    assert(msg_type == P2PP_UT_METADATA_REJECT);
    assert(piece == 7);
    PASS();
}

static void test_meta_fetch_lifecycle(void)
{
    TEST("metadata fetch create/destroy");
    uint8_t ih[20] = {0xAA, 0xBB, 0xCC};
    p2pp_meta_fetch_t *fetch = p2pp_meta_fetch_create(ih);
    assert(fetch != NULL);
    assert(fetch->active == 1);
    assert(fetch->state == META_STATE_IDLE);
    assert(memcmp(fetch->infohash, ih, 20) == 0);
    p2pp_meta_fetch_destroy(fetch);
    PASS();
}

static void test_meta_fetch_data(void)
{
    TEST("metadata fetch handle data piece");
    uint8_t ih[20] = {0x11};
    p2pp_meta_fetch_t *fetch = p2pp_meta_fetch_create(ih);

    /* Create a valid data piece response */
    uint8_t piece_data[1024];
    memset(piece_data, 0x42, sizeof(piece_data));

    uint8_t buf[4096];
    size_t len;
    assert(p2pp_ut_metadata_encode_data(buf, sizeof(buf), 0, piece_data,
                                         sizeof(piece_data), &len) == 0);

    assert(p2pp_meta_fetch_handle_data(fetch, buf + 6, len - 6) == 0);

    /* Verify piece was stored */
    assert(fetch->metadata != NULL);
    assert(fetch->have_pieces[0] & 0x80);
    assert(fetch->metadata_received == sizeof(piece_data));

    p2pp_meta_fetch_destroy(fetch);
    PASS();
}

static void test_wire_peer_ext_fields(void)
{
    TEST("wire peer extension fields");
    p2pp_bt_peer_t *peer = bt_peer_create(-1, NULL, 0);
    assert(peer != NULL);
    assert(peer->extensions_enabled == 0);
    assert(peer->peer_supports_extensions == 0);
    assert(peer->ut_metadata_id == 0);

    peer->extensions_enabled = 1;
    peer->peer_supports_extensions = 1;
    peer->ut_metadata_id = 1;
    assert(peer->ut_metadata_id == 1);

    bt_peer_destroy(peer);
    PASS();
}

static void test_wire_ext_callback(void)
{
    TEST("wire ext callback set");
    p2pp_bt_peer_t *peer = bt_peer_create(-1, NULL, 0);
    bt_peer_set_ext_callback(peer, (p2pp_ext_msg_cb)0x1, (void *)0x2);
    assert(peer->ext_cb != NULL);
    assert(peer->ext_userdata == (void *)0x2);
    bt_peer_destroy(peer);
    PASS();
}

int main(void)
{
    if (sodium_init() < 0) {
        fprintf(stderr, "sodium_init failed\n");
        return 1;
    }

    printf("Phase 3 Tests (BEP-9/10 Metadata Exchange):\n");

    test_parse_magnet_basic();
    test_parse_magnet_no_name();
    test_parse_magnet_invalid();
    test_parse_magnet_encoded_name();
    test_ext_handshake_encode_decode();
    test_ut_metadata_request();
    test_ut_metadata_data();
    test_ut_metadata_reject();
    test_meta_fetch_lifecycle();
    test_meta_fetch_data();
    test_wire_peer_ext_fields();
    test_wire_ext_callback();

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
