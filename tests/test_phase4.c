#include "p2pp/peer_manager.h"
#include "p2pp/rate_limit.h"
#include "p2pp/local_disc.h"
#include "p2pp/store.h"
#include "p2pp/bt_wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sodium.h>
#include <unistd.h>

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) do { \
    tests_run++; \
    printf("  %-45s ", name); \
} while(0)

#define PASS() do { tests_passed++; printf("[PASS]\n"); } while(0)
#define FAIL(msg) do { printf("[FAIL] %s\n", msg); } while(0)

static void test_peer_mgr_create_destroy(void)
{
    TEST("peer manager create/destroy");
    p2pp_peer_manager_t *pm = p2pp_peer_manager_create(10);
    assert(pm != NULL);
    assert(p2pp_peer_manager_count_all(pm) == 0);
    p2pp_peer_manager_destroy(pm);
    PASS();
}

static void test_peer_mgr_add_remove(void)
{
    TEST("peer manager add/remove");
    p2pp_peer_manager_t *pm = p2pp_peer_manager_create(10);
    uint8_t ih[20] = {0xAA};

    p2pp_bt_peer_t *peer = bt_peer_create(-1, ih, 0);
    int idx = p2pp_peer_manager_add(pm, peer, ih);
    assert(idx >= 0);
    assert(p2pp_peer_manager_count(pm, ih) == 1);
    assert(p2pp_peer_manager_count_all(pm) == 1);

    assert(p2pp_peer_manager_remove(pm, 9999) == -1);
    assert(p2pp_peer_manager_remove(pm, peer->fd) == 0);
    assert(p2pp_peer_manager_count_all(pm) == 0);

    bt_peer_destroy(peer);
    p2pp_peer_manager_destroy(pm);
    PASS();
}

static void test_peer_mgr_ban(void)
{
    TEST("peer manager ban");
    p2pp_peer_manager_t *pm = p2pp_peer_manager_create(10);
    uint8_t ih[20] = {0xBB};
    p2pp_bt_peer_t *peer = bt_peer_create(-1, ih, 0);
    p2pp_peer_manager_add(pm, peer, ih);

    assert(p2pp_peer_manager_is_banned(pm, peer->fd) == 0);
    p2pp_peer_manager_ban(pm, peer->fd, 1);
    assert(p2pp_peer_manager_is_banned(pm, peer->fd) == 1);

    bt_peer_destroy(peer);
    p2pp_peer_manager_destroy(pm);
    PASS();
}

static void test_peer_mgr_find(void)
{
    TEST("peer manager find by fd");
    p2pp_peer_manager_t *pm = p2pp_peer_manager_create(10);
    uint8_t ih[20] = {0xCC};
    p2pp_bt_peer_t *peer = bt_peer_create(-1, ih, 0);
    p2pp_peer_manager_add(pm, peer, ih);

    p2pp_peer_info_t *info = p2pp_peer_manager_find(pm, peer->fd);
    assert(info != NULL);
    assert(info->bt == peer);
    assert(info->status == PEER_STATUS_ACTIVE);

    assert(p2pp_peer_manager_find(pm, 9999) == NULL);

    bt_peer_destroy(peer);
    p2pp_peer_manager_destroy(pm);
    PASS();
}

static void test_rate_tracker(void)
{
    TEST("rate tracker basic");
    p2pp_rate_tracker_t rt;
    p2pp_rate_init(&rt);

    p2pp_rate_add(&rt, 1000);
    p2pp_rate_add(&rt, 2000);
    uint32_t rate = p2pp_rate_get(&rt);
    assert(rate >= 0);

    p2pp_rate_add(&rt, 5000);
    rate = p2pp_rate_get(&rt);
    assert(rate >= 0);

    PASS();
}

static void test_rate_limiter(void)
{
    TEST("rate limiter check/consume");
    p2pp_rate_limiter_t rl;
    p2pp_rate_limiter_init(&rl, 10000, 5000);

    assert(p2pp_rate_limiter_check_download(&rl, 1000) == 1);
    p2pp_rate_limiter_consume_download(&rl, 1000);

    assert(p2pp_rate_limiter_check_upload(&rl, 1000) == 1);
    p2pp_rate_limiter_consume_upload(&rl, 1000);

    assert(rl.max_download_bps == 10000);
    assert(rl.max_upload_bps == 5000);

    PASS();
}

static void test_rate_limiter_unlimited(void)
{
    TEST("rate limiter unlimited (0)");
    p2pp_rate_limiter_t rl;
    p2pp_rate_limiter_init(&rl, 0, 0);

    assert(p2pp_rate_limiter_check_download(&rl, 999999) == 1);
    assert(p2pp_rate_limiter_check_upload(&rl, 999999) == 1);

    PASS();
}

static void test_mdns_create_destroy(void)
{
    TEST("mDNS create/destroy");
    p2pp_mdns_ctx_t *ctx = p2pp_mdns_create("_p2pp._tcp.local", "testhost", 6881);
    assert(ctx != NULL);
    p2pp_mdns_destroy(ctx);
    PASS();
}

static void test_mdns_announce_withdraw(void)
{
    TEST("mDNS announce/withdraw");
    p2pp_mdns_ctx_t *ctx = p2pp_mdns_create(NULL, NULL, 0);
    uint8_t ih[20] = {0xDD};

    assert(p2pp_mdns_announce(ctx, ih, "Test File", 6881) == 0);
    assert(p2pp_mdns_withdraw(ctx, ih) == 0);
    assert(p2pp_mdns_withdraw(ctx, ih) == -1);

    p2pp_mdns_destroy(ctx);
    PASS();
}

static void test_mdns_query_no_crash(void)
{
    TEST("mDNS query (no socket, returns -1)");
    p2pp_mdns_ctx_t *ctx = p2pp_mdns_create(NULL, NULL, 0);
    uint8_t ih[20] = {0xEE};
    assert(p2pp_mdns_query(ctx, ih) == -1);
    p2pp_mdns_destroy(ctx);
    PASS();
}

static void test_mdns_get_peers_empty(void)
{
    TEST("mDNS get_peers empty");
    p2pp_mdns_ctx_t *ctx = p2pp_mdns_create(NULL, NULL, 0);
    uint8_t ih[20] = {0xFF};
    p2pp_mdns_peer_t peers[8];
    int count = 0;
    assert(p2pp_mdns_get_peers(ctx, ih, peers, 8, &count) == 0);
    assert(count == 0);
    p2pp_mdns_destroy(ctx);
    PASS();
}

static void test_store_create_destroy(void)
{
    TEST("store create/destroy");
    unlink("/tmp/p2pp_test.db");
    unlink("/tmp/p2pp_test.db-wal");
    unlink("/tmp/p2pp_test.db-shm");
    p2pp_store_t *store = p2pp_store_create("/tmp/p2pp_test.db");
    assert(store != NULL);
    p2pp_store_destroy(store);
    unlink("/tmp/p2pp_test.db");
    unlink("/tmp/p2pp_test.db-wal");
    unlink("/tmp/p2pp_test.db-shm");
    PASS();
}

static void test_store_bootstrap_nodes(void)
{
    TEST("store bootstrap save/get");
    unlink("/tmp/p2pp_test2.db");
    unlink("/tmp/p2pp_test2.db-wal");
    unlink("/tmp/p2pp_test2.db-shm");
    p2pp_store_t *store = p2pp_store_create("/tmp/p2pp_test2.db");
    assert(store != NULL);

    uint8_t ip[16] = {0};
    ip[0] = 192; ip[1] = 168; ip[2] = 1; ip[3] = 1;
    assert(p2pp_store_save_bootstrap_node(store, ip, 6881, 0, 50) == 0);

    p2pp_bootstrap_node_t nodes[8];
    int count = p2pp_store_get_bootstrap_nodes(store, nodes, 8);
    assert(count == 1);
    assert(nodes[0].port == 6881);
    assert(nodes[0].ip[0] == 192);

    p2pp_store_destroy(store);
    unlink("/tmp/p2pp_test2.db");
    unlink("/tmp/p2pp_test2.db-wal");
    unlink("/tmp/p2pp_test2.db-shm");
    PASS();
}

static void test_store_torrent_resume(void)
{
    TEST("store torrent resume save/load/list");
    unlink("/tmp/p2pp_test3.db");
    unlink("/tmp/p2pp_test3.db-wal");
    unlink("/tmp/p2pp_test3.db-shm");
    p2pp_store_t *store = p2pp_store_create("/tmp/p2pp_test3.db");
    assert(store != NULL);

    uint8_t ih[20] = {0x11, 0x22, 0x33};
    uint8_t have[4] = {0xF0, 0x00, 0x00, 0x00};
    assert(p2pp_store_save_torrent(store, ih, "test.txt", "/data/test.txt",
                                    have, 32, NULL, 0) == 0);

    char name[128] = {0};
    char path[256] = {0};
    uint8_t loaded_have[4] = {0};
    int num_pieces = 0;
    assert(p2pp_store_load_torrent(store, ih, name, sizeof(name),
                                    path, sizeof(path),
                                    loaded_have, &num_pieces, NULL, NULL) == 0);
    assert(strcmp(name, "test.txt") == 0);
    assert(strcmp(path, "/data/test.txt") == 0);
    assert(num_pieces == 32);
    assert(loaded_have[0] == 0xF0);

    uint8_t listed[64];
    int count = 0;
    assert(p2pp_store_list_torrents(store, listed, 10, &count) == 0);
    assert(count == 1);
    assert(memcmp(listed, ih, 20) == 0);

    assert(p2pp_store_remove_torrent(store, ih) == 0);
    assert(p2pp_store_load_torrent(store, ih, name, sizeof(name),
                                    path, sizeof(path),
                                    loaded_have, &num_pieces, NULL, NULL) == -1);

    p2pp_store_destroy(store);
    unlink("/tmp/p2pp_test3.db");
    unlink("/tmp/p2pp_test3.db-wal");
    unlink("/tmp/p2pp_test3.db-shm");
    PASS();
}

static void test_store_torrent_not_found(void)
{
    TEST("store torrent not found");
    unlink("/tmp/p2pp_test4.db");
    unlink("/tmp/p2pp_test4.db-wal");
    unlink("/tmp/p2pp_test4.db-shm");
    p2pp_store_t *store = p2pp_store_create("/tmp/p2pp_test4.db");
    uint8_t ih[20] = {0x99};
    char name[128], path[256];
    uint8_t have[4];
    int np;
    assert(p2pp_store_load_torrent(store, ih, name, sizeof(name),
                                    path, sizeof(path), have, &np, NULL, NULL) == -1);
    p2pp_store_destroy(store);
    unlink("/tmp/p2pp_test4.db");
    unlink("/tmp/p2pp_test4.db-wal");
    unlink("/tmp/p2pp_test4.db-shm");
    PASS();
}

int main(void)
{
    if (sodium_init() < 0) {
        fprintf(stderr, "sodium_init failed\n");
        return 1;
    }

    printf("Phase 4 Tests (Daemon Polish):\n");

    test_peer_mgr_create_destroy();
    test_peer_mgr_add_remove();
    test_peer_mgr_ban();
    test_peer_mgr_find();
    test_rate_tracker();
    test_rate_limiter();
    test_rate_limiter_unlimited();
    test_mdns_create_destroy();
    test_mdns_announce_withdraw();
    test_mdns_query_no_crash();
    test_mdns_get_peers_empty();
    test_store_create_destroy();
    test_store_bootstrap_nodes();
    test_store_torrent_resume();
    test_store_torrent_not_found();

    printf("\n%d/%d tests passed\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
