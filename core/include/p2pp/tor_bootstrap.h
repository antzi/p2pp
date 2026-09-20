#ifndef P2PP_TOR_BOOTSTRAP_H
#define P2PP_TOR_BOOTSTRAP_H

#include "p2pp/bootstrap.h"
#include <stdint.h>
#include <stddef.h>

typedef struct p2pp_tor_ctx p2pp_tor_ctx_t;

p2pp_tor_ctx_t *p2pp_tor_create(const char *socks_addr, int socks_port,
                                 const char *data_dir);
void p2pp_tor_destroy(p2pp_tor_ctx_t *ctx);

int p2pp_tor_start(p2pp_tor_ctx_t *ctx, int timeout_s);
int p2pp_tor_is_ready(p2pp_tor_ctx_t *ctx);
void p2pp_tor_stop(p2pp_tor_ctx_t *ctx);

int p2pp_tor_fetch_url(p2pp_tor_ctx_t *ctx, const char *url,
                       char *buf, size_t buf_cap, size_t *out_len);

int p2pp_tor_fetch_bootstrap_nodes(p2pp_tor_ctx_t *ctx, const char *url,
                                   p2pp_bootstrap_node_t *nodes,
                                   int max_nodes, int *out_count);

#endif
