#include "p2pp/local_disc.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>

#define MAX_MDNS_PEERS 32

struct p2pp_mdns_ctx {
    char service_name[128];
    char hostname[64];
    uint16_t port;
    int mdns_fd;
    int running;

    struct {
        uint8_t infohash[20];
        char name[128];
        uint16_t port;
        time_t announced_at;
        int active;
    } announcements[MAX_MDNS_PEERS];

    p2pp_mdns_peer_t peers[MAX_MDNS_PEERS];
    int peer_count;
};

static uint16_t mdns_checksum(const uint8_t *buf, size_t len)
{
    uint32_t sum = 0;
    for (size_t i = 0; i < len; i += 2) {
        sum += buf[i];
        if (i + 1 < len) sum += buf[i + 1] << 8;
    }
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static int create_mdns_socket(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(P2PP_MDNS_PORT);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    struct ip_mreq mreq;
    inet_pton(AF_INET, P2PP_MDNS_GROUP, &mreq.imr_multiaddr);
    mreq.imr_interface.s_addr = INADDR_ANY;
    setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

    return fd;
}

p2pp_mdns_ctx_t *p2pp_mdns_create(const char *service_name,
                                   const char *hostname,
                                   uint16_t port)
{
    p2pp_mdns_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;

    strncpy(ctx->service_name, service_name ? service_name : P2PP_MDNS_SERVICE,
            sizeof(ctx->service_name) - 1);
    strncpy(ctx->hostname, hostname ? hostname : "p2pp.local",
            sizeof(ctx->hostname) - 1);
    ctx->port = port > 0 ? port : 6881;
    ctx->mdns_fd = -1;
    ctx->running = 0;
    ctx->peer_count = 0;

    return ctx;
}

void p2pp_mdns_destroy(p2pp_mdns_ctx_t *ctx)
{
    if (!ctx) return;
    p2pp_mdns_stop(ctx);
    free(ctx);
}

int p2pp_mdns_start(p2pp_mdns_ctx_t *ctx)
{
    if (ctx->running) return 0;
    ctx->mdns_fd = create_mdns_socket();
    if (ctx->mdns_fd < 0) {
        P2PP_ERROR("failed to create mDNS socket");
        return -1;
    }
    ctx->running = 1;
    P2PP_INFO("mDNS started on %s:%u", ctx->hostname, ctx->port);
    return 0;
}

int p2pp_mdns_stop(p2pp_mdns_ctx_t *ctx)
{
    if (!ctx || !ctx->running) return 0;
    if (ctx->mdns_fd >= 0) close(ctx->mdns_fd);
    ctx->mdns_fd = -1;
    ctx->running = 0;
    return 0;
}

int p2pp_mdns_announce(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20],
                       const char *name, uint16_t port)
{
    for (int i = 0; i < MAX_MDNS_PEERS; i++) {
        if (!ctx->announcements[i].active) {
            memcpy(ctx->announcements[i].infohash, infohash, 20);
            strncpy(ctx->announcements[i].name, name,
                    sizeof(ctx->announcements[i].name) - 1);
            ctx->announcements[i].port = port;
            ctx->announcements[i].announced_at = time(NULL);
            ctx->announcements[i].active = 1;
            return 0;
        }
    }
    return -1;
}

int p2pp_mdns_withdraw(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20])
{
    for (int i = 0; i < MAX_MDNS_PEERS; i++) {
        if (ctx->announcements[i].active &&
            memcmp(ctx->announcements[i].infohash, infohash, 20) == 0) {
            ctx->announcements[i].active = 0;
            return 0;
        }
    }
    return -1;
}

int p2pp_mdns_query(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20])
{
    if (!ctx->running) return -1;

    uint8_t packet[P2PP_MDNS_BUF_SIZE];
    memset(packet, 0, sizeof(packet));

    /* DNS header: ID=0, flags=0, QDCOUNT=1, ANCOUNT=0, NSCOUNT=0, ARCOUNT=0 */
    packet[2] = 0; packet[3] = 1; /* OPCODE=0, QU=1 */

    size_t off = 12;

    /* Query name: _p2pp._tcp.local */
    const char *svc = ctx->service_name;
    while (*svc) {
        const char *dot = strchr(svc, '.');
        size_t nlen = dot ? (size_t)(dot - svc) : strlen(svc);
        packet[off++] = (uint8_t)nlen;
        memcpy(packet + off, svc, nlen);
        off += nlen;
        svc = dot ? dot + 1 : svc + nlen;
    }
    packet[off++] = 0;

    /* Type TXT (16), Class IN (1) */
    packet[off++] = 0; packet[off++] = 16;
    packet[off++] = 0; packet[off++] = 1;

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(P2PP_MDNS_PORT);
    inet_pton(AF_INET, P2PP_MDNS_GROUP, &addr.sin_addr);

    sendto(ctx->mdns_fd, packet, off, 0,
           (struct sockaddr *)&addr, sizeof(addr));

    return 0;
}

int p2pp_mdns_get_peers(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20],
                        p2pp_mdns_peer_t *peers, int max_peers, int *out_count)
{
    int count = 0;
    for (int i = 0; i < ctx->peer_count && count < max_peers; i++) {
        if (memcmp(ctx->peers[i].infohash, infohash, 20) == 0) {
            peers[count++] = ctx->peers[i];
        }
    }
    *out_count = count;
    return 0;
}

int p2pp_mdns_handle_packet(p2pp_mdns_ctx_t *ctx, const uint8_t *buf, size_t len)
{
    if (len < 12) return -1;

    uint16_t ancount = (buf[6] << 8) | buf[7];
    size_t off = 12;

    /* Skip question section */
    while (buf[off] != 0 && off < len) {
        off += buf[off] + 1;
    }
    off += 5; /* null + type + class */

    for (uint16_t i = 0; i < ancount && off < len; i++) {
        /* Skip name (assume pointer) */
        if (buf[off] & 0xC0) off += 2;
        else { while (buf[off] && off < len) off += buf[off] + 1; off++; }

        if (off + 10 > len) break;
        off += 8; /* type, class, ttl */

        uint16_t rdlen = (buf[off] << 8) | buf[off + 1];
        off += 2;

        if (off + rdlen > len) break;

        if (ctx->peer_count < MAX_MDNS_PEERS) {
            p2pp_mdns_peer_t *p = &ctx->peers[ctx->peer_count];
            memset(p, 0, sizeof(*p));
            p->port = ctx->port;
            p->last_seen = time(NULL);
            ctx->peer_count++;
        }

        off += rdlen;
    }

    return 0;
}
