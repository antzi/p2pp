#ifndef P2PP_LOCAL_DISC_H
#define P2PP_LOCAL_DISC_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define P2PP_MDNS_PORT       5353
#define P2PP_MDNS_GROUP      "224.0.0.251"
#define P2PP_MDNS_SERVICE    "_p2pp._tcp.local"
#define P2PP_MDNS_BUF_SIZE   1500

typedef struct {
    uint8_t infohash[20];
    char name[128];
    char hostname[64];
    uint16_t port;
    uint32_t ip;
    time_t last_seen;
} p2pp_mdns_peer_t;

typedef struct p2pp_mdns_ctx p2pp_mdns_ctx_t;

p2pp_mdns_ctx_t *p2pp_mdns_create(const char *service_name,
                                   const char *hostname,
                                   uint16_t port);
void p2pp_mdns_destroy(p2pp_mdns_ctx_t *ctx);

int p2pp_mdns_start(p2pp_mdns_ctx_t *ctx);
int p2pp_mdns_stop(p2pp_mdns_ctx_t *ctx);

int p2pp_mdns_announce(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20],
                       const char *name, uint16_t port);
int p2pp_mdns_withdraw(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20]);

int p2pp_mdns_query(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20]);
int p2pp_mdns_get_peers(p2pp_mdns_ctx_t *ctx, const uint8_t infohash[20],
                        p2pp_mdns_peer_t *peers, int max_peers, int *out_count);

int p2pp_mdns_handle_packet(p2pp_mdns_ctx_t *ctx, const uint8_t *buf, size_t len);

#endif
