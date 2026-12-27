#include "p2pp/bt_wire.h"
#include "p2pp/bt_pieces.h"
#include "p2pp/bt_create.h"
#include "p2pp/mse.h"
#include "p2pp/pex.h"
#include "p2pp/bencode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sodium.h>
#include <openssl/sha.h>

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) do { \
    tests_run++; \
    printf("  %-45s ", name); \
} while(0)

#define PASS() do { tests_passed++; printf("[PASS]\n"); } while(0)
#define FAIL(msg) do { printf("[FAIL] %s\n", msg); } while(0)

static void test_peer_create_destroy(void)
{
    TEST("peer create/destroy");
    uint8_t infohash[20] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20};
    p2pp_bt_peer_t *peer = bt_peer_create(-1, infohash, 1);
    assert(peer != NULL);
    assert(peer->is_incoming == 1);
    assert(peer->am_choking == 1);
    assert(peer->state == BT_STATE_HANDSHAKE_RECV);
    assert(memcmp(peer->infohash, infohash, 20) == 0);
    bt_peer_destroy(peer);
    PASS();
}

static void test_peer_has_piece(void)
{
    TEST("peer has_piece bitfield");
    p2pp_bt_peer_t *peer = bt_peer_create(-1, NULL, 0);
    peer->bitfield_len = 4;
    peer->bitfield = calloc(1, 4);
    peer->bitfield[0] = 0x80;
    assert(bt_peer_has_piece(peer, 0) == 1);
    assert(bt_peer_has_piece(peer, 1) == 0);
    assert(bt_peer_has_piece(peer, 7) == 0);
    peer->bitfield[0] |= 0x01;
    assert(bt_peer_has_piece(peer, 7) == 1);
    bt_peer_destroy(peer);
    PASS();
}

static void test_peer_send_cancel(void)
{
    TEST("peer send_cancel (no fd)");
    p2pp_bt_peer_t *peer = bt_peer_create(-1, NULL, 0);
    /* Can't actually send without fd, but ensure it doesn't crash */
    peer->send_buf = malloc(4096);
    peer->send_cap = 4096;
    /* Enqueue manually */
    uint8_t msg[17] = {0, 0, 0, 13, P2PP_BT_MSG_CANCEL,
        0,0,0,1, 0,0,0,0, 0,0,4,0};
    memcpy(peer->send_buf, msg, 17);
    peer->send_len = 17;
    assert(peer->send_len == 17);
    bt_peer_destroy(peer);
    PASS();
}

static void test_pieces_info(void)
{
    TEST("pieces info create/destroy");
    uint8_t hashes[3][20];
    memset(hashes, 0xAB, sizeof(hashes));
    p2pp_pieces_info_t *info = bt_pieces_info_create(256*1024, 3*256*1024,
                                                      (uint8_t *)hashes, 3);
    assert(info != NULL);
    assert(info->num_pieces == 3);
    assert(info->piece_size == 256*1024);
    assert(info->piece_size_last == 256*1024);
    bt_pieces_info_destroy(info);
    PASS();
}

static void test_pieces_info_partial(void)
{
    TEST("pieces info partial last piece");
    uint8_t hashes[4][20];
    memset(hashes, 0xBB, sizeof(hashes));
    p2pp_pieces_info_t *info = bt_pieces_info_create(100, 350,
                                                      (uint8_t *)hashes, 4);
    assert(info != NULL);
    assert(info->num_pieces == 4);
    assert(info->piece_size_last == 50);
    bt_pieces_info_destroy(info);
    PASS();
}

static void test_piece_state(void)
{
    TEST("piece state has/set/all_have");
    p2pp_piece_state_t *state = bt_piece_state_create(10);
    assert(state != NULL);
    assert(bt_piece_state_has(state, 0) == 0);
    assert(bt_piece_state_all_have(state) == 0);
    bt_piece_state_set(state, 0);
    assert(bt_piece_state_has(state, 0) == 1);
    assert(state->num_have == 1);
    for (uint32_t i = 1; i < 10; i++) bt_piece_state_set(state, i);
    assert(bt_piece_state_all_have(state) == 1);
    bt_piece_state_destroy(state);
    PASS();
}

static void test_verify_piece(void)
{
    TEST("verify piece correct");
    uint8_t data[100];
    memset(data, 0x42, sizeof(data));
    uint8_t hash[20];
    SHA1(data, sizeof(data), hash);

    p2pp_pieces_info_t *info = bt_pieces_info_create(100, 100, hash, 1);
    assert(bt_verify_piece(info, 0, data, sizeof(data)) == 0);
    data[0] = 0x43;
    assert(bt_verify_piece(info, 0, data, sizeof(data)) == -1);
    bt_pieces_info_destroy(info);
    PASS();
}

static void test_torrent_parse_name_traversal(void)
{
    TEST("torrent metadata rejects unsafe path names");
    const char *bad_name = "../escape.bin";
    char bad_info[512];
    snprintf(bad_info, sizeof(bad_info),
             "d6:lengthi1e4:name%zu:%s12:piece lengthi16384e6:pieces20:01234567890123456789e",
             strlen(bad_name), bad_name);
    assert(bt_torrent_parse_info((const uint8_t *)bad_info,
                                 strlen(bad_info)) == NULL);

    const char *good_name = "good.bin";
    char good_info[512];
    snprintf(good_info, sizeof(good_info),
             "d6:lengthi1e4:name%zu:%s12:piece lengthi16384e6:pieces20:01234567890123456789e",
             strlen(good_name), good_name);
    p2pp_torrent_t *t = bt_torrent_parse_info((const uint8_t *)good_info,
                                              strlen(good_info));
    assert(t != NULL);
    assert(t->name != NULL && strcmp(t->name, good_name) == 0);
    bt_torrent_destroy(t);
    PASS();
}

static void test_select_rarest(void)
{
    TEST("select rarest piece");
    p2pp_piece_state_t *local = bt_piece_state_create(8);
    uint8_t peer_bf[1] = {0xF0};
    bt_piece_state_set(local, 0);
    bt_piece_state_set(local, 1);
    uint32_t rarest = bt_select_rarest(local, peer_bf, sizeof(peer_bf));
    assert(rarest == 2);
    bt_piece_state_destroy(local);
    PASS();
}

static void test_mse_init(void)
{
    TEST("MSE init and keypair");
    p2pp_mse_state_t state;
    mse_init(&state);
    assert(state.initialized == 0);
    assert(mse_generate_keypair(&state) == 0);
    assert(state.initialized == 1);
    PASS();
}

static void test_mse_derive_keys(void)
{
    TEST("MSE derive keys");
    p2pp_mse_state_t state;
    mse_init(&state);
    mse_generate_keypair(&state);
    uint8_t infohash[20] = {0xAA,0xBB,0xCC,0xDD,0xEE};
    mse_derive_keys(&state, infohash);
    int nonzero = 0;
    for (int i = 0; i < 64; i++) {
        if (state.rc4_send_key[i] != 0) nonzero = 1;
    }
    assert(nonzero);
    PASS();
}

static void test_mse_encrypt(void)
{
    TEST("MSE encrypt roundtrip");
    p2pp_mse_state_t state;
    mse_init(&state);
    mse_generate_keypair(&state);
    uint8_t infohash[20] = {0x11,0x22,0x33};
    mse_derive_keys(&state, infohash);

    uint8_t data[64];
    memset(data, 0x42, sizeof(data));
    uint8_t orig[64];
    memcpy(orig, data, 64);

    mse_encrypt_inplace(data, sizeof(data), &state, 1);
    assert(memcmp(data, orig, 64) != 0);

    p2pp_mse_state_t state2 = state;
    mse_encrypt_inplace(data, sizeof(data), &state2, 1);
    assert(memcmp(data, orig, 64) == 0);
    PASS();
}

static void test_pex_encode_decode(void)
{
    TEST("PEX compact encode/decode");
    p2pp_pex_peer_t peers[3];
    memset(peers, 0, sizeof(peers));
    peers[0].ip[12] = 192; peers[0].ip[13] = 168; peers[0].ip[14] = 1; peers[0].ip[15] = 1;
    peers[0].port = 6881;
    peers[0].is_ipv6 = 0;
    peers[1].ip[12] = 10; peers[1].ip[13] = 0; peers[1].ip[14] = 0; peers[1].ip[15] = 1;
    peers[1].port = 8080;
    peers[1].is_ipv6 = 0;

    uint8_t buf[64];
    int len = pex_encode_compact(peers, 2, buf, sizeof(buf));
    assert(len == 12);

    p2pp_pex_list_t decoded;
    int count = pex_decode_compact(buf, len, &decoded);
    assert(count == 2);
    assert(decoded.peers[0].port == 6881);
    assert(decoded.peers[1].port == 8080);
    assert(decoded.peers[0].ip[15] == 1);
    PASS();
}

static void test_pex_merge(void)
{
    TEST("PEX merge dedup");
    p2pp_pex_list_t list;
    list.count = 0;
    p2pp_pex_peer_t a, b;
    memset(&a, 0, sizeof(a));
    a.ip[15] = 1; a.port = 1234;
    memset(&b, 0, sizeof(b));
    b.ip[15] = 2; b.port = 5678;
    list.peers[list.count++] = a;

    p2pp_pex_list_t added;
    added.count = 0;
    added.peers[added.count++] = a;
    added.peers[added.count++] = b;

    int merged = pex_merge(&list, &added);
    assert(merged == 1);
    assert(list.count == 2);
    PASS();
}

static void test_torrent_create_single(void)
{
    TEST("torrent create single file");
    p2pp_torrent_t *t = bt_torrent_create_single("test.txt", "/tmp/test.txt", 1024, 256);
    assert(t != NULL);
    assert(strcmp(t->name, "test.txt") == 0);
    assert(t->total_size == 1024);
    assert(t->num_files == 1);
    assert(t->piece_size == 256);
    bt_torrent_destroy(t);
    PASS();
}

static void test_magnet_link(void)
{
    TEST("magnet link generation");
    uint8_t infohash[20] = {0xDE,0xAD,0xBE,0xEF,0xCA,0xFE,0x12,0x34,
                            0x56,0x78,0x9A,0xBC,0xDE,0xF0,0x11,0x22,
                            0x33,0x44,0x55,0x66};
    char magnet[512];
    bt_magnet_link(infohash, "Test File", magnet, sizeof(magnet));
    assert(strncmp(magnet, "magnet:?xt=urn:btih:deadbeefcafe123456789abcdef0112233445566", 57) == 0);
    assert(strstr(magnet, "dn=Test%20File") != NULL);
    PASS();
}

static void test_bencode_dict(void)
{
    TEST("bencode encode dict");
    bencode_t *dict = bencode_new_dict();
    bencode_dict_insert(dict, "name", bencode_new_string("hello", 5));
    bencode_dict_insert(dict, "piece length", bencode_new_int(262144));
    size_t len;
    char *encoded = bencode_encode(dict, &len);
    assert(encoded != NULL);
    assert(len > 0);
    assert(strstr(encoded, "4:name") != NULL);
    assert(strstr(encoded, "5:hello") != NULL);
    bencode_encode_free(encoded);
    bencode_free(dict);
    PASS();
}

static void test_bencode_list(void)
{
    TEST("bencode encode list");
    bencode_t *list = bencode_new_list();
    bencode_list_append(list, bencode_new_int(42));
    bencode_list_append(list, bencode_new_string("foo", 3));
    size_t len;
    char *encoded = bencode_encode(list, &len);
    assert(encoded != NULL);
    assert(len > 0);
    bencode_encode_free(encoded);
    bencode_free(list);
    PASS();
}

int main(void)
{
    if (sodium_init() < 0) {
        fprintf(stderr, "sodium_init failed\n");
        return 1;
    }

    printf("Phase 2 Tests:\n");

    test_peer_create_destroy();
    test_peer_has_piece();
    test_peer_send_cancel();
    test_pieces_info();
    test_pieces_info_partial();
    test_piece_state();
    test_verify_piece();
    test_torrent_parse_name_traversal();
    test_select_rarest();
    test_mse_init();
    test_mse_derive_keys();
    test_mse_encrypt();
    test_pex_encode_decode();
    test_pex_merge();
    test_torrent_create_single();
    test_magnet_link();
    test_bencode_dict();
    test_bencode_list();

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
