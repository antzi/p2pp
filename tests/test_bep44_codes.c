/* Unit tests for BEP-44 CAS, error codes, conditional get sequence checks,
 * implied mutable targets and BEP-43 read-only DHT behavior. */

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
#include "p2pp/bencode.h"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("  [FAIL] %s\n", msg); failures++; } \
    else { printf("  [PASS] %s\n", msg); } \
} while (0)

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
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    socklen_t len = sizeof(sa);
    getsockname(fd, (struct sockaddr *)&sa, &len);
    *port_out = ntohs(sa.sin_port);
    return fd;
}

static void feed(int dht_fd, const char *msg, size_t len,
                 struct sockaddr_in *from)
{
    (void)dht_fd;
    char buf[4096];
    if (len + 1 > sizeof(buf)) return;
    memcpy(buf, msg, len);
    buf[len] = '\0';
    time_t tosleep = 0;
    dht_periodic(buf, len, (struct sockaddr *)from, sizeof(*from),
                 &tosleep, NULL, NULL);
}

static int recv_timeout(int fd, char *buf, size_t buflen, long ms)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    if (select(fd + 1, &set, NULL, NULL, &tv) <= 0) return -1;
    return (int)recv(fd, buf, buflen, 0);
}

static void drain_socket(int fd)
{
    char buf[4096];
    while (recv_timeout(fd, buf, sizeof(buf), 20) > 0) {}
}

/* Returns 0 on success ack, or positive BEP-44 error code. -1 on no reply. */
static int wait_reply(int peer_fd, int *out_code)
{
    char resp[4096];
    for (int tries = 0; tries < 20; tries++) {
        int n = recv_timeout(peer_fd, resp, sizeof(resp), 500);
        if (n <= 0) return -1;
        size_t consumed = 0;
        bencode_t *root = bencode_decode(resp, (size_t)n, &consumed);
        if (!root || root->type != BENCODE_DICT) {
            if (root) bencode_free(root);
            continue;
        }
        size_t ylen = 0;
        const char *y = bencode_dict_get_string(root, "y", &ylen);
        char yc = (y && ylen == 1) ? y[0] : 0;
        if (yc == 'q') {
            bencode_free(root);
            continue;
        }
        int result = -1;
        if (yc == 'r') {
            result = 0;
        } else if (yc == 'e') {
            const bencode_t *e = bencode_dict_get(root, "e");
            if (e && e->type == BENCODE_LIST && e->u.list.count >= 2 &&
                e->u.list.items[0]->type == BENCODE_INT) {
                result = (int)e->u.list.items[0]->u.integer;
            } else {
                result = 999;
            }
        }
        bencode_free(root);
        if (out_code) *out_code = result;
        return result;
    }
    return -1;
}

static int put_mutable(int dht_fd, int peer_fd, struct sockaddr_in *peer,
                       const uint8_t *peerid, const uint8_t *pk,
                       const uint8_t *sk, const uint8_t *value, int vlen,
                       long long seq, int has_cas, long long cas,
                       const uint8_t *salt, int salt_len,
                       int omit_target, int bad_sig,
                       const char *tid)
{
    uint8_t payload[2048];
    int plen = 0;
    if (salt_len > 0) {
        plen += snprintf((char *)payload + plen, sizeof(payload) - plen,
                         "4:salt%d:", salt_len);
        memcpy(payload + plen, salt, salt_len);
        plen += salt_len;
    }
    plen += snprintf((char *)payload + plen, sizeof(payload) - plen,
                     "3:seqi%llde1:v%d:", seq, vlen);
    memcpy(payload + plen, value, vlen);
    plen += vlen;
    uint8_t sig[64];
    if (bad_sig) {
        randombytes_buf(sig, sizeof(sig));
    } else {
        crypto_sign_ed25519_detached(sig, NULL, payload, plen, sk);
    }

    char msg[4096];
    int i = 0;
    i += snprintf(msg + i, sizeof(msg) - i, "d1:ad");
    if (has_cas) {
        i += snprintf(msg + i, sizeof(msg) - i, "3:casi%llde", cas);
    }
    i += snprintf(msg + i, sizeof(msg) - i, "2:id20:");
    memcpy(msg + i, peerid, 20); i += 20;
    i += snprintf(msg + i, sizeof(msg) - i, "1:k32:");
    memcpy(msg + i, pk, 32); i += 32;
    if (salt_len > 0) {
        i += snprintf(msg + i, sizeof(msg) - i, "4:salt%d:", salt_len);
        memcpy(msg + i, salt, salt_len); i += salt_len;
    }
    i += snprintf(msg + i, sizeof(msg) - i, "3:seqi%llde3:sig64:",
                  seq);
    memcpy(msg + i, sig, 64); i += 64;
    i += snprintf(msg + i, sizeof(msg) - i, "1:v%d:", vlen);
    memcpy(msg + i, value, vlen); i += vlen;
    i += snprintf(msg + i, sizeof(msg) - i,
                  "e1:q3:put1:t4:%s1:y1:qe", tid);
    (void)omit_target;
    drain_socket(peer_fd);
    feed(dht_fd, msg, (size_t)i, peer);
    int code = -2;
    if (wait_reply(peer_fd, &code) < 0) return 998;
    return code;
}

struct GetResult {
    int error;
    int ok;
    int has_v;
    int has_sig;
    long long seq;
    unsigned char value[1024];
    int value_len;
};

static struct GetResult get_mutable(int dht_fd, int peer_fd,
                             struct sockaddr_in *peer,
                             const uint8_t *peerid,
                             const uint8_t *target,
                             const uint8_t *salt, int salt_len,
                             int has_seq, long long seq,
                             const char *tid)
{
    char msg[512];
    int i = 0;
    i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
    memcpy(msg + i, peerid, 20); i += 20;
    if (salt_len > 0) {
        i += snprintf(msg + i, sizeof(msg) - i, "4:salt%d:", salt_len);
        memcpy(msg + i, salt, salt_len); i += salt_len;
    }
    if (has_seq) {
        i += snprintf(msg + i, sizeof(msg) - i, "3:seqi%llde", seq);
    }
    i += snprintf(msg + i, sizeof(msg) - i, "6:target20:");
    memcpy(msg + i, target, 20); i += 20;
    i += snprintf(msg + i, sizeof(msg) - i,
                  "e1:q3:get1:t4:%s1:y1:qe", tid);
    drain_socket(peer_fd);
    feed(dht_fd, msg, (size_t)i, peer);

    struct GetResult out;
    memset(&out, 0, sizeof(out));
    out.seq = -1;
    char resp[4096];
    for (int tries = 0; tries < 20; tries++) {
        int n = recv_timeout(peer_fd, resp, sizeof(resp), 500);
        if (n <= 0) break;
        size_t consumed = 0;
        bencode_t *root = bencode_decode(resp, (size_t)n, &consumed);
        if (!root || root->type != BENCODE_DICT) {
            if (root) bencode_free(root);
            continue;
        }
        size_t ylen = 0;
        const char *y = bencode_dict_get_string(root, "y", &ylen);
        char yc = (y && ylen == 1) ? y[0] : 0;
        if (yc == 'q') {
            bencode_free(root);
            continue;
        }
        if (yc == 'e') {
            out.error = 1;
            bencode_free(root);
            return out;
        }
        const bencode_t *r = bencode_dict_get(root, "r");
        if (r && r->type == BENCODE_DICT) {
            out.ok = 1;
            const bencode_t *vb = bencode_dict_get(r, "v");
            const bencode_t *sb = bencode_dict_get(r, "sig");
            const bencode_t *qb = bencode_dict_get(r, "seq");
            if (vb && vb->type == BENCODE_STRING) {
                out.has_v = 1;
                out.value_len = (int)vb->u.string.len;
                if (out.value_len > (int)sizeof(out.value))
                    out.value_len = (int)sizeof(out.value);
                memcpy(out.value, vb->u.string.data, (size_t)out.value_len);
            }
            out.has_sig = sb && sb->type == BENCODE_STRING &&
                          sb->u.string.len == 64;
            if (qb && qb->type == BENCODE_INT)
                out.seq = (long long)qb->u.integer;
        }
        bencode_free(root);
        if (out.ok) return out;
    }
    return out;
}

int main(void)
{
    if (sodium_init() < 0) {
        printf("sodium_init failed\n");
        return 1;
    }
    uint16_t dht_port = 0, peer_port = 0;
    int dht_fd = make_sock(&dht_port);
    int peer_fd = make_sock(&peer_port);
    if (dht_fd < 0 || peer_fd < 0) return 1;
    unsigned char myid[20], peerid[20];
    randombytes_buf(myid, 20);
    randombytes_buf(peerid, 20);
    if (dht_init(dht_fd, -1, myid, NULL) < 0) return 1;
    if (getenv("BEP44_DEBUG"))
        dht_debug = stderr;

    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_addr.s_addr = local_ip();
    peer.sin_port = htons(peer_port);

    uint8_t pk[32], sk[64];
    crypto_sign_ed25519_keypair(pk, sk);
    uint8_t target[20];
    dht_mutable_target(target, pk, NULL, 0);

    uint8_t v1[20], v2[20], v3[20];
    randombytes_buf(v1, sizeof(v1));
    randombytes_buf(v2, sizeof(v2));
    randombytes_buf(v3, sizeof(v3));

    /* Initial put omits target (BEP-44 target is implied by SHA1(k+salt)). */
    int rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v1,
                         sizeof(v1), 1, 0, 0, NULL, 0, 1, 0, "p001");
    CHECK(rc == 0, "initial mutable put succeeds without wire target");

    struct GetResult g = get_mutable(dht_fd, peer_fd, &peer, peerid, target,
                              NULL, 0, 0, 0, "g001");
    CHECK(g.ok && g.has_v && g.has_sig && g.seq == 1 &&
              g.value_len == (int)sizeof(v1) &&
              memcmp(g.value, v1, sizeof(v1)) == 0,
          "get returns stored mutable value/signature/seq");

    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v2,
                     sizeof(v2), 2, 1, 99, NULL, 0, 1, 0, "p002");
    CHECK(rc == 301, "CAS mismatch returns error 301");
    g = get_mutable(dht_fd, peer_fd, &peer, peerid, target, NULL, 0, 0, 0,
                    "g002");
    CHECK(g.ok && g.seq == 1 && g.has_v &&
              memcmp(g.value, v1, sizeof(v1)) == 0,
          "CAS mismatch did not overwrite stored item");

    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v2,
                     sizeof(v2), 2, 1, 1, NULL, 0, 1, 0, "p003");
    CHECK(rc == 0, "matching CAS update succeeds");
    g = get_mutable(dht_fd, peer_fd, &peer, peerid, target, NULL, 0, 0, 0,
                    "g003");
    CHECK(g.ok && g.seq == 2 && g.has_v &&
              memcmp(g.value, v2, sizeof(v2)) == 0,
          "CAS update stored new seq/value");

    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v1,
                     sizeof(v1), 1, 0, 0, NULL, 0, 1, 0, "p004");
    CHECK(rc == 302, "lower sequence number returns error 302");
    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v1,
                     sizeof(v1), 2, 0, 0, NULL, 0, 1, 0, "p005");
    CHECK(rc == 302, "equal sequence with different value returns error 302");
    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v2,
                     sizeof(v2), 2, 0, 0, NULL, 0, 1, 0, "p006");
    CHECK(rc == 0, "equal sequence with identical value refreshes successfully");

    rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk, sk, v3,
                     sizeof(v3), 3, 0, 0, NULL, 0, 1, 1, "p007");
    CHECK(rc == 206, "invalid signature returns error 206");

    /* Value too big (> 1000 bytes) returns 205 before signature checks. */
    {
        char msg[4096];
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:k32:");
        memcpy(msg + i, pk, 32); i += 32;
        i += snprintf(msg + i, sizeof(msg) - i, "1:v1001:");
        memset(msg + i, 'x', 1001); i += 1001;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "e1:q3:put1:t4:big11:y1:qe");
        drain_socket(peer_fd);
        feed(dht_fd, msg, (size_t)i, &peer);
        int code = -1;
        wait_reply(peer_fd, &code);
        CHECK(code == 205, "oversized value returns error 205");
    }

    /* Salt too big (> 64 bytes) returns 207. */
    {
        char msg[4096];
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i, "1:k32:");
        memcpy(msg + i, pk, 32); i += 32;
        i += snprintf(msg + i, sizeof(msg) - i, "4:salt65:");
        memset(msg + i, 's', 65); i += 65;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "1:v1:xe1:q3:put1:t4:big21:y1:qe");
        drain_socket(peer_fd);
        feed(dht_fd, msg, (size_t)i, &peer);
        int code = -1;
        wait_reply(peer_fd, &code);
        CHECK(code == 207, "oversized salt returns error 207");
    }

    /* Missing fields returns 203. */
    {
        char msg[512];
        int i = 0;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "d1:ad2:id20:");
        memcpy(msg + i, peerid, 20); i += 20;
        i += snprintf(msg + i, sizeof(msg) - i,
                      "e1:q3:put1:t4:mis11:y1:qe");
        drain_socket(peer_fd);
        feed(dht_fd, msg, (size_t)i, &peer);
        int code = -1;
        wait_reply(peer_fd, &code);
        CHECK(code == 203, "missing put fields returns error 203");
    }

    /* Conditional get sequence: equal/current seq omits k/v/sig. */
    g = get_mutable(dht_fd, peer_fd, &peer, peerid, target, NULL, 0, 1, 2,
                    "g004");
    CHECK(g.ok && !g.has_v && !g.has_sig && g.seq == 2,
          "conditional get with seq >= stored omits value and signature");
    g = get_mutable(dht_fd, peer_fd, &peer, peerid, target, NULL, 0, 1, 1,
                    "g005");
    CHECK(g.ok && g.has_v && g.has_sig &&
              memcmp(g.value, v2, sizeof(v2)) == 0,
          "conditional get with lower seq returns value");

    /* Salted mutable item with implied target from k+salt. */
    {
        uint8_t pk2[32], sk2[64];
        crypto_sign_ed25519_keypair(pk2, sk2);
        const unsigned char salt[] = "peeria-salt";
        uint8_t target2[20], sv[12];
        randombytes_buf(sv, sizeof(sv));
        dht_mutable_target(target2, pk2, salt, (int)strlen((const char *)salt));
        rc = put_mutable(dht_fd, peer_fd, &peer, peerid, pk2, sk2, sv,
                         sizeof(sv), 1, 0, 0, salt,
                         (int)strlen((const char *)salt), 1, 0, "p008");
        CHECK(rc == 0, "salted mutable put succeeds");
        g = get_mutable(dht_fd, peer_fd, &peer, peerid, target2, salt,
                        (int)strlen((const char *)salt), 0, 0, "g006");
        CHECK(g.ok && g.has_v && g.value_len == (int)sizeof(sv) &&
                  memcmp(g.value, sv, sizeof(sv)) == 0,
              "salted target lookup returns salted value");
    }

    /* BEP-43 read-only mode: ignore inbound queries and mark outbound queries. */
    drain_socket(peer_fd);
    dht_set_read_only(1);
    CHECK(dht_get_read_only() == 1, "read-only mode toggles on");
    {
        char ping[256];
        int i = 0;
        i += snprintf(ping + i, sizeof(ping) - i, "d1:ad2:id20:");
        memcpy(ping + i, peerid, 20); i += 20;
        i += snprintf(ping + i, sizeof(ping) - i,
                      "e1:q4:ping1:t4:rd011:y1:qe");
        feed(dht_fd, ping, (size_t)i, &peer);
        int got_reply = 0;
        char buf[1024];
        for (int tries = 0; tries < 5; tries++) {
            int n = recv_timeout(peer_fd, buf, sizeof(buf), 100);
            if (n <= 0) break;
            if (memmem(buf, (size_t)n, "1:t4:rd01", 9))
                got_reply = 1;
        }
        CHECK(!got_reply, "read-only node does not reply to inbound query");
    }
    {
        drain_socket(peer_fd);
        CHECK(dht_ping_node((struct sockaddr *)&peer, sizeof(peer)) > 0,
              "read-only node can send outbound ping");
        char buf[1024];
        int n = recv_timeout(peer_fd, buf, sizeof(buf), 1000);
        CHECK(n > 0, "outbound ping sent");
        CHECK(n > 0 && memmem(buf, (size_t)n, "2:roi1e", 7) != NULL,
              "outbound query carries BEP-43 ro=1 flag");
        int ro_ok = 0;
        if (n > 0) {
            size_t consumed = 0;
            bencode_t *root = bencode_decode(buf, (size_t)n, &consumed);
            if (root && root->type == BENCODE_DICT) {
                const bencode_t *ro = bencode_dict_get(root, "ro");
                if (ro && ro->type == BENCODE_INT && ro->u.integer == 1)
                    ro_ok = 1;
            }
            if (root) bencode_free(root);
        }
        CHECK(ro_ok, "ro flag is valid top-level bencode integer 1");
    }
    dht_set_read_only(0);
    CHECK(dht_get_read_only() == 0, "read-only mode toggles off");

    dht_uninit();
    close(peer_fd);
    close(dht_fd);
    printf("test_bep44_codes: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
