#include "p2pp/bootstrap.h"
#include "p2pp/log.h"
#include "p2pp/anti_censor.h"
#include "p2pp/store.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

struct p2pp_bootstrap_ctx {
    p2pp_bootstrap_config_t config;
    p2pp_store_t *db;
};

static const char *default_hardcoded_hosts[] = {
    "router.bittorrent.com",
    "router.utorrent.com",
    "dht.transmissionbt.com",
    "dht.aelitis.com",
    NULL
};

static const uint16_t default_ports[] = { 6881, 6881, 6881, 6881 };

static void add_default_hardcoded(p2pp_bootstrap_config_t *cfg)
{
    cfg->num_hardcoded = 0;
    for (int i = 0; default_hardcoded_hosts[i] && i < 4; i++) {
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo *res = NULL;
        if (getaddrinfo(default_hardcoded_hosts[i], NULL, &hints, &res) != 0 ||
            !res)
            continue;
        int added = 0;
        for (struct addrinfo *ai = res; ai && added < 2; ai = ai->ai_next) {
            if (cfg->num_hardcoded >= P2PP_BOOTSTRAP_MAX_NODES)
                break;
            p2pp_bootstrap_node_t *slot = &cfg->hardcoded[cfg->num_hardcoded];
            memset(slot, 0, sizeof(*slot));
            if (ai->ai_family == AF_INET) {
                const struct sockaddr_in *sa =
                    (const struct sockaddr_in *)ai->ai_addr;
                memcpy(slot->ip, &sa->sin_addr, 4);
                slot->port = default_ports[i];
                slot->is_ipv6 = 0;
            } else if (ai->ai_family == AF_INET6) {
                const struct sockaddr_in6 *sa6 =
                    (const struct sockaddr_in6 *)ai->ai_addr;
                memcpy(slot->ip, &sa6->sin6_addr, 16);
                slot->port = default_ports[i];
                slot->is_ipv6 = 1;
            } else {
                continue;
            }
            cfg->num_hardcoded++;
            added++;
        }
        freeaddrinfo(res);
    }
}

p2pp_bootstrap_ctx_t *p2pp_bootstrap_create(const p2pp_bootstrap_config_t *cfg)
{
    p2pp_bootstrap_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;

    ctx->config = *cfg;

    if (cfg->num_hardcoded == 0)
        add_default_hardcoded(&ctx->config);

    ctx->db = p2pp_store_create(cfg->tor_data_dir[0] ? cfg->tor_data_dir
                                                      : "/tmp/p2pp/p2pp.db");

    return ctx;
}

void p2pp_bootstrap_destroy(p2pp_bootstrap_ctx_t *ctx)
{
    if (!ctx) return;
    p2pp_store_destroy(ctx->db);
    free(ctx);
}

static int try_connect(const p2pp_bootstrap_node_t *node, int timeout_ms)
{
    int family = node->is_ipv6 ? AF_INET6 : AF_INET;
    int fd = socket(family, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    /* Set non-blocking */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    struct sockaddr_storage addr;
    socklen_t addrlen;
    memset(&addr, 0, sizeof(addr));
    if (node->is_ipv6) {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&addr;
        sa6->sin6_family = AF_INET6;
        sa6->sin6_port = htons(node->port);
        memcpy(&sa6->sin6_addr, node->ip, 16);
        addrlen = sizeof(*sa6);
    } else {
        struct sockaddr_in *sa = (struct sockaddr_in *)&addr;
        sa->sin_family = AF_INET;
        sa->sin_port = htons(node->port);
        memcpy(&sa->sin_addr, node->ip, 4);
        addrlen = sizeof(*sa);
    }

    /* Send a DHT ping packet */
    uint8_t ping[] = "d1:t2:aa1:y1:q1:q4:ping1:ad2:id20:00000000000000000000eeeeeeeeeeeeeeeee";
    if (sendto(fd, ping, sizeof(ping) - 1, 0,
               (struct sockaddr *)&addr, addrlen) < 0) {
        close(fd);
        return -1;
    }

    /* Wait for response */
    fd_set rfds;
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);

    int ret = select(fd + 1, &rfds, NULL, NULL, &tv);
    close(fd);
    return ret > 0 ? 0 : -1;
}

static int try_direct(p2pp_bootstrap_node_t *nodes, int count, int timeout_ms)
{
    int found = 0;
    for (int i = 0; i < count; i++) {
        if (try_connect(&nodes[i], timeout_ms) == 0) {
            P2PP_DEBUG("bootstrap: node %02x%02x:%d reachable",
                       nodes[i].ip[0], nodes[i].ip[1], nodes[i].port);
            found++;
        }
    }
    return found;
}

int p2pp_bootstrap_discover(p2pp_bootstrap_ctx_t *ctx,
                            p2pp_bootstrap_node_t *out_nodes,
                            int *out_count, int max_nodes)
{
    int total = 0;

    /* Phase 1: Try hardcoded nodes directly */
    P2PP_INFO("bootstrap phase 1: trying %d hardcoded nodes",
              ctx->config.num_hardcoded);
    if (try_direct(ctx->config.hardcoded, ctx->config.num_hardcoded,
                   P2PP_BOOTSTRAP_DIRECT_TIMEOUT_MS) > 0) {
        for (int i = 0; i < ctx->config.num_hardcoded && total < max_nodes; i++) {
            out_nodes[total++] = ctx->config.hardcoded[i];
        }
        *out_count = total;
        return 0;
    }

    /* Phase 2: Try cached DHT nodes */
    P2PP_INFO("bootstrap phase 2: trying cached DHT nodes");
    if (ctx->db) {
        p2pp_bootstrap_node_t cached[64];
        int num_cached = p2pp_store_get_bootstrap_nodes(ctx->db, cached, 64);
        if (num_cached > 0 && try_direct(cached, num_cached,
                                         P2PP_BOOTSTRAP_DIRECT_TIMEOUT_MS) > 0) {
            for (int i = 0; i < num_cached && total < max_nodes; i++) {
                out_nodes[total++] = cached[i];
            }
            *out_count = total;
            return 0;
        }
    }

    /* Phase 3: Try fetching via Tor */
    if (ctx->config.use_tor && ctx->config.fetch_url[0]) {
        P2PP_INFO("bootstrap phase 3: fetching via Tor");
        /* Tor bootstrap fetch would go here */
        P2PP_WARN("Tor bootstrap not yet implemented");
    }

    *out_count = total;
    return total > 0 ? 0 : -1;
}

int p2pp_bootstrap_save_node(p2pp_bootstrap_ctx_t *ctx,
                             const uint8_t ip[16], uint16_t port,
                             int is_ipv6, int response_ms)
{
    if (!ctx->db) return -1;
    return p2pp_store_save_bootstrap_node(ctx->db, ip, port, is_ipv6,
                                          response_ms);
}
