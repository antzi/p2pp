#include "p2pp/upnp.h"

#include <stddef.h>

/* Android/mobile stub: UPnP port mapping is not used on the mobile app.
   The daemon also sets skip_upnp on Android; this keeps the core linkable
   without building the desktop miniupnpc dependency. */

p2pp_upnp_t *p2pp_upnp_create(void)
{
    return NULL;
}

void p2pp_upnp_destroy(p2pp_upnp_t *ctx)
{
    (void)ctx;
}

int p2pp_upnp_add_mapping(p2pp_upnp_t *ctx, uint16_t port,
                          const char *protocol, const char *description)
{
    (void)ctx;
    (void)port;
    (void)protocol;
    (void)description;
    return -1;
}

int p2pp_upnp_remove_mapping(p2pp_upnp_t *ctx, uint16_t port,
                             const char *protocol)
{
    (void)ctx;
    (void)port;
    (void)protocol;
    return -1;
}

const char *p2pp_upnp_external_ip(p2pp_upnp_t *ctx)
{
    (void)ctx;
    return NULL;
}
