#ifndef P2PP_UPNP_H
#define P2PP_UPNP_H

#include <stdint.h>

typedef struct p2pp_upnp p2pp_upnp_t;

p2pp_upnp_t *p2pp_upnp_create(void);
void p2pp_upnp_destroy(p2pp_upnp_t *ctx);

int p2pp_upnp_add_mapping(p2pp_upnp_t *ctx,
                           uint16_t port,
                           const char *protocol,
                           const char *description);

int p2pp_upnp_remove_mapping(p2pp_upnp_t *ctx, uint16_t port,
                              const char *protocol);

const char *p2pp_upnp_external_ip(p2pp_upnp_t *ctx);

#endif
