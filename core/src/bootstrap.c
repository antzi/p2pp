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
        struct hostent *he = gethostbyname(default_hardcoded_hosts[i]);
        if (!he || !he->h_addr_list[0]) continue;

        struct in_addr addr;
        memcpy(&addr, he->h_addr_list[0], sizeof(addr));

        uint8_t ip[4];
        memcpy(ip, &addr.s_addr, 4);

        memcpy(cfg->hardcoded[cfg->num_hardcoded].ip, ip, 4);
        cfg->hardcoded[cfg->num_hardcoded].port = default_ports[i];
        cfg->hardcoded[cfg->num_hardcoded].is_ipv6 = 0;
        cfg->num_hardcoded++;

        P2PP_DEBUG("bootstrap: resolved %s -> %s:%d",
                   default_hardcoded_hosts[i],
                   inet_ntoa(addr), default_ports[i]);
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

static int try_connect(const uint8_t ip[4], uint16_t port, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    /* Set non-blocking */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    memcpy(&addr.sin_addr.s_addr, ip, 4);

    /* Send a DHT ping packet */
    uint8_t ping[] = "d1:t2:aa1:y1:q1:q4:ping1:ad2:id20:00000000000000000000eeeeeeeeeeeeeeeee";
    sendto(fd, ping, sizeof(ping) - 1, 0, (struct sockaddr *)&addr, sizeof(addr));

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
        if (try_connect(nodes[i].ip, nodes[i].port, timeout_ms) == 0) {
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
