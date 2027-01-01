/* BEP-43 tests: peers receiving ro=1 queries service them without adding the
 * sender to the routing table; read-only queries carry ro=1 and receive no
 * responses (covered in test_bep44_codes). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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
    return me.sin_addr.s_addr == 0 ? htonl(INADDR_LOOPBACK) : me.sin_addr.s_addr;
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

static int send_ping_query(int dht_fd, int peer_fd,
                           struct sockaddr_in *peer, const uint8_t *peerid,
                           int ro, const char *tid, int expect_reply)
{
    char msg[256];
    int i = 0;
    i += snprintf(msg + i, sizeof(msg) - i, "d1:ad2:id20:");
    memcpy(msg + i, peerid, 20); i += 20;
    i += snprintf(msg + i, sizeof(msg) - i, "e1:q4:ping");
    if (ro)
        i += snprintf(msg + i, sizeof(msg) - i, "2:roi1e");
    i += snprintf(msg + i, sizeof(msg) - i, "1:t4:%s1:y1:qe", tid);
    char buf[256];
    memcpy(buf, msg, (size_t)i);
    buf[i] = '\0';
    time_t tosleep = 0;
    (void)dht_fd;
    dht_periodic(buf, (size_t)i, (struct sockaddr *)peer, sizeof(*peer),
                 &tosleep, NULL, NULL);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(peer_fd, &set);
    struct timeval tv = {0, 300000};
    int ready = select(peer_fd + 1, &set, NULL, NULL, &tv);
    if (!expect_reply)
        return ready <= 0 ? 1 : 0;
    if (ready <= 0)
        return 0;
    char resp[512];
    int n = (int)recv(peer_fd, resp, sizeof(resp), 0);
    if (n <= 0) return 0;
    char needle[32];
    int nlen = snprintf(needle, sizeof(needle), "1:t4:%s", tid);
    return memmem(resp, (size_t)n, needle, (size_t)nlen) != NULL ? 1 : 0;
}

int main(void)
{
    if (sodium_init() < 0) return 1;
    uint16_t dht_port = 0, peer_port = 0;
    int dht_fd = make_sock(&dht_port);
    int peer_fd = make_sock(&peer_port);
    if (dht_fd < 0 || peer_fd < 0) return 1;
    uint8_t myid[20], peerid[20];
    randombytes_buf(myid, 20);
    randombytes_buf(peerid, 20);
    if (dht_init(dht_fd, -1, myid, NULL) < 0) return 1;
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_addr.s_addr = local_ip();
    peer.sin_port = htons(peer_port);

    /* ro=1 query is still serviced as usual. */
    CHECK(send_ping_query(dht_fd, peer_fd, &peer, peerid, 1, "rd01", 1),
          "query with ro=1 receives normal response");
    int good = -1, dubious = -1, cached = -1, incoming = -1;
    dht_nodes(AF_INET, &good, &dubious, &cached, &incoming);
    CHECK(good == 0 && dubious == 0 && cached == 0,
          "ro=1 query sender is not added to routing table");

    /* A normal query still adds the sender as a (not yet verified) node. */
    uint8_t peerid2[20];
    randombytes_buf(peerid2, 20);
    CHECK(send_ping_query(dht_fd, peer_fd, &peer, peerid2, 0, "rd02", 1),
          "normal query without ro receives response");
    dht_nodes(AF_INET, &good, &dubious, &cached, &incoming);
    CHECK(dubious == 1,
          "normal query sender is added to routing table");

    dht_uninit();
    close(peer_fd);
    close(dht_fd);
    printf("test_bep43: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
