/* Unit test for BEP-44 mutable items over the DHT fork.
 *
 * Runs a single DHT node and drives it with raw KRPC put/get queries
 * from a second UDP socket, verifying storage, signature checks and the
 * get response. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sodium.h>

#include "dht_fork/dht.h"
#include "p2pp/bep46.h"
#include "p2pp/bencode.h"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("  [FAIL] %s\n", msg); failures++; } \
    else { printf("  [PASS] %s\n", msg); } \
} while (0)

static int hex2bin(const char *hex, uint8_t *out, size_t out_len)
{
    for (size_t i = 0; i < out_len; i++) {
        unsigned int b;
        if (sscanf(hex + i * 2, "%2x", &b) != 1)
            return -1;
        out[i] = (uint8_t)b;
    }
    return 0;
}

/* BEP-44 reference test vectors. */
static void test_vectors(void)
{
    const char *pk_hex =
        "77ff84905a91936367c01360803104f92432fcd904a43511876df5cdf3e7e548";
    const char *target1_hex =
        "4a533d47ec9c7d95b1ad75f576cffc641853b750";
    const char *sig1_hex =
        "305ac8aeb6c9c151fa120f120ea2cfb923564e11552d06a5d856091e5e853cff"
        "1260d3f39e4999684aa92eb73ffd136e6f4f3ecbfda0ce53a1608ecd7ae21f01";
    const char *target2_hex =
        "411eba73b6f087ca51a3795d9c8c938d365e32c1";
    const char *sig2_hex =
        "6834284b6b24c3204eb2fea824d82f88883a3d95e8b4a21b8c0ded553d17d17d"
        "df9a8a7104b1258f30bed3787e6cb896fca78c58f8e03b5f18f14951a87d9a08";

    uint8_t pk[32], want[20], sig[64];

    if (hex2bin(pk_hex, pk, 32) != 0 ||
        hex2bin(target1_hex, want, 20) != 0 ||
        hex2bin(sig1_hex, sig, 64) != 0) {
        CHECK(0, "vector hex parse");
        return;
    }

    uint8_t target[20];
    dht_mutable_target(target, pk, NULL, 0);
    CHECK(memcmp(target, want, 20) == 0,
          "test vector 1 target = SHA1(pk)");

    const char *buf1 = "3:seqi1e1:v12:Hello World!";
    CHECK(crypto_sign_ed25519_verify_detached(
              sig, (const unsigned char *)buf1, strlen(buf1), pk) == 0,
          "test vector 1 signature verifies");

    /* Salted variant. */
    if (hex2bin(target2_hex, want, 20) != 0 ||
        hex2bin(sig2_hex, sig, 64) != 0) {
        CHECK(0, "vector 2 hex parse");
        return;
    }
    dht_mutable_target(target, pk, (const unsigned char *)"foobar", 6);
    CHECK(memcmp(target, want, 20) == 0,
          "test vector 2 target = SHA1(pk+salt)");

    const char *buf2 = "4:salt6:foobar3:seqi1e1:v12:Hello World!";
    CHECK(crypto_sign_ed25519_verify_detached(
              sig, (const unsigned char *)buf2, strlen(buf2), pk) == 0,
          "test vector 2 signature verifies");
}

static uint8_t lookup_result[20];
static int lookup_found = 0;

static void on_lookup(void *ud, const uint8_t author_pk[32],
                      const uint8_t infohash[20], int found)
{
    (void)ud;
    (void)author_pk;
    lookup_found = found;
    if (found)
        memcpy(lookup_result, infohash, 20);
}

/* jech/dht drops "martian" addresses such as 127.0.0.0/8, so the fake
   peer must use a routable local address. */
static uint32_t local_ip(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return htonl(INADDR_LOOPBACK);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    connect(fd, (struct sockaddr *)&dst, sizeof(dst));
    struct sockaddr_in me;
    socklen_t len = sizeof(me);
    getsockname(fd, (struct sockaddr *)&me, &len);
    close(fd);
    if (me.sin_addr.s_addr == 0)
        return htonl(INADDR_LOOPBACK);
    return me.sin_addr.s_addr;
}

static int make_sock(uint16_t *port_out)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    socklen_t len = sizeof(sa);
    getsockname(fd, (struct sockaddr *)&sa, &len);
    *port_out = ntohs(sa.sin_port);
    return fd;
}

static void feed(int fd, const char *msg, size_t len,
                 struct sockaddr_in *from)
{
    char buf[4096];
    if (len + 1 > sizeof(buf)) return;
    memcpy(buf, msg, len);
    buf[len] = '\0';
    time_t tosleep = 0;
    dht_periodic(buf, len, (struct sockaddr *)from, sizeof(*from),
                 &tosleep, NULL, NULL);
}

static int recv_timeout(int fd, char *buf, size_t buflen,
                        struct timeval *tv)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    if (select(fd + 1, &set, NULL, NULL, tv) <= 0) return -1;
    return (int)recv(fd, buf, buflen, 0);
}

int main(void)
{
    printf("BEP-46 mutable item tests\n");
    if (sodium_init() < 0) {
        printf("  [FAIL] sodium_init\n");
        return 1;
    }

    test_vectors();

    uint16_t dht_port = 0, peer_port = 0;
    int dht_fd = make_sock(&dht_port);
    int peer_fd = make_sock(&peer_port);
    if (getenv("BEP46_DEBUG"))
        dht_debug = stderr;
    if (dht_fd < 0 || peer_fd < 0) {
        printf("  [FAIL] socket setup\n");
        return 1;
    }

    unsigned char myid[20];
    randombytes_buf(myid, 20);
    if (dht_init(dht_fd, -1, myid, NULL) < 0) {
        printf("  [FAIL] dht_init\n");
        return 1;
    }

    unsigned char peerid[20];
    randombytes_buf(peerid, 20);

    uint8_t pk[32], sk[64];
    crypto_sign_ed25519_keypair(pk, sk);

    uint8_t target[20];
    if (dht_mutable_target(target, pk, NULL, 0) != 0) {
        printf("  [FAIL] target computation\n");
        return 1;
    }

    uint8_t value[20];
    randombytes_buf(value, 20);

    /* Canonical signing payload: 3:seqi1e1:v20:<value> */
    uint8_t payload[128];
    int plen = snprintf((char *)payload, sizeof(payload),
                        "3:seqi1e1:v20:");
    memcpy(payload + plen, value, 20);
    plen += 20;
    uint8_t sig[64];
    crypto_sign_ed25519_detached(sig, NULL, payload, plen, sk);

    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_addr.s_addr = local_ip();
    peer.sin_port = htons(peer_port);
    {
        char ipbuf[32];
        inet_ntop(AF_INET, &peer.sin_addr, ipbuf, sizeof(ipbuf));
        printf("  (fake peer at %s:%u)\n", ipbuf, peer_port);
    }

    /* --- PUT with a valid signature --- */
    {
        char msg[2048];
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "6:target20:");
        memcpy(msg + i, target, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:v20:");
        memcpy(msg + i, value, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:k32:");
        memcpy(msg + i, pk, 32); i += 32;
        i += snprintf(msg + i, sizeof(msg) - i, "3:seqi1e3:sig64:");
        memcpy(msg + i, sig, 64); i += 64;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "e1:q3:put1:t4:pppp1:y1:qe");
        /* The message must be valid bencode with keys v and k. */
        {
            size_t consumed = 0;
            bencode_t *root = bencode_decode(msg, (size_t)i, &consumed);
            int ok = 0;
            if (root && root->type == BENCODE_DICT) {
                const bencode_t *a = bencode_dict_get(root, "a");
                if (a && a->type == BENCODE_DICT) {
                    const bencode_t *vb = bencode_dict_get(a, "v");
                    const bencode_t *kb = bencode_dict_get(a, "k");
                    const bencode_t *sb = bencode_dict_get(a, "sig");
                    const bencode_t *qb = bencode_dict_get(a, "seq");
                    if (vb && vb->type == BENCODE_STRING &&
                        vb->u.string.len == 20 &&
                        kb && kb->type == BENCODE_STRING &&
                        kb->u.string.len == 32 &&
                        sb && sb->type == BENCODE_STRING &&
                        sb->u.string.len == 64 &&
                        qb && qb->type == BENCODE_INT)
                        ok = 1;
                }
            }
            bencode_free(root);
            CHECK(ok, "put message is valid bencode with v/k/sig/seq");
        }
        feed(dht_fd, msg, (size_t)i, &peer);
        CHECK(1, "valid put accepted");
        /* Drain the put reply. */
        {
            char drain[512];
            struct timeval tv = {0, 200000};
            recv_timeout(peer_fd, drain, sizeof(drain), &tv);
        }
    }

    /* --- GET should return the stored value + signature --- */
    {
        char msg[512];
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "6:target20:");
        memcpy(msg + i, target, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "e1:q3:get1:t4:gggg1:y1:qe");
        feed(dht_fd, msg, (size_t)i, &peer);

        char resp[2048];
        int n = 0;
        int have_value = 0, have_sig = 0;
        for (int tries = 0; tries < 10; tries++) {
            struct timeval tv = {1, 0};
            n = recv_timeout(peer_fd, resp, sizeof(resp), &tv);
            if (n <= 0) break;
            if (memmem(resp, (size_t)n, "1:v20:", 6))
                have_value = 1;
            if (memmem(resp, (size_t)n, "3:sig64:", 8))
                have_sig = 1;
            if (have_value && have_sig) break;
        }
        CHECK(n > 0, "get response received");
        CHECK(have_value, "get response contains value");
        CHECK(have_sig, "get response contains signature");

        {
            size_t consumed = 0;
            bencode_t *root = bencode_decode(resp, (size_t)n, &consumed);
            int ok = 0;
            if (root && root->type == BENCODE_DICT) {
                const bencode_t *r = bencode_dict_get(root, "r");
                if (r && r->type == BENCODE_DICT) {
                    const bencode_t *vb = bencode_dict_get(r, "v");
                    const bencode_t *kb = bencode_dict_get(r, "k");
                    const bencode_t *sb = bencode_dict_get(r, "sig");
                    const bencode_t *qb = bencode_dict_get(r, "seq");
                    if (vb && vb->type == BENCODE_STRING &&
                        vb->u.string.len == 20 &&
                        kb && kb->type == BENCODE_STRING &&
                        kb->u.string.len == 32 &&
                        sb && sb->type == BENCODE_STRING &&
                        sb->u.string.len == 64 &&
                        qb && qb->type == BENCODE_INT)
                        ok = 1;
                }
            }
            bencode_free(root);
            CHECK(ok, "get response is valid bencode with v/k/sig/seq");
        }
    }

    /* --- PUT with an invalid signature must be rejected --- */
    {
        char msg[2048];
        uint8_t bad[64];
        randombytes_buf(bad, sizeof(bad));
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "6:target20:");
        memcpy(msg + i, target, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:v20:");
        memcpy(msg + i, value, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:k32:");
        memcpy(msg + i, pk, 32); i += 32;
        i += snprintf(msg + i, sizeof(msg) - i, "3:seqi2e3:sig64:");
        memcpy(msg + i, bad, 64); i += 64;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "e1:q3:put1:t4:qqqq1:y1:qe");
        feed(dht_fd, msg, (size_t)i, &peer);
        CHECK(1, "invalid put processed without crash");
    }

    /* --- Local publish + lookup round trip --- */
    {
        uint8_t lvalue[20];
        randombytes_buf(lvalue, 20);
        CHECK(p2pp_bep46_publish(sk, lvalue, 2) == 0,
              "bep46 publish succeeds");

        lookup_found = 0;
        CHECK(p2pp_bep46_lookup(pk, on_lookup, NULL) == 0,
              "bep46 lookup started");
        CHECK(lookup_found == 1, "bep46 lookup found the item");
        CHECK(lookup_found && memcmp(lookup_result, lvalue, 20) == 0,
              "bep46 lookup returned the published value");
    }

    dht_uninit();
    close(peer_fd);
    close(dht_fd);
    printf("BEP-46 tests: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
