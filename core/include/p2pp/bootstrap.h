#ifndef P2PP_BOOTSTRAP_H
#define P2PP_BOOTSTRAP_H

#include <stdint.h>

#define P2PP_BOOTSTRAP_MAX_NODES 64
#define P2PP_BOOTSTRAP_DIRECT_TIMEOUT_MS 2000

typedef struct {
    uint8_t ip[16];
    uint16_t port;
    int is_ipv6;
} p2pp_bootstrap_node_t;

typedef struct {
    p2pp_bootstrap_node_t hardcoded[P2PP_BOOTSTRAP_MAX_NODES];
    int num_hardcoded;
    char fetch_url[256];
    int use_tor;
    int tor_socks_port;
    int tor_timeout_s;
    char tor_data_dir[256];
} p2pp_bootstrap_config_t;

typedef struct p2pp_bootstrap_ctx p2pp_bootstrap_ctx_t;

p2pp_bootstrap_ctx_t *p2pp_bootstrap_create(const p2pp_bootstrap_config_t *cfg);
void p2pp_bootstrap_destroy(p2pp_bootstrap_ctx_t *ctx);

int p2pp_bootstrap_discover(p2pp_bootstrap_ctx_t *ctx,
                            p2pp_bootstrap_node_t *out_nodes,
                            int *out_count, int max_nodes);

int p2pp_bootstrap_save_node(p2pp_bootstrap_ctx_t *ctx,
                             const uint8_t ip[16], uint16_t port,
                             int is_ipv6, int response_ms);

#endif
