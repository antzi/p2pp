#include "p2pp/upnp.h"
#include "p2pp/log.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>

#include <miniupnpc/miniupnpc.h>
#include <miniupnpc/upnpcommands.h>
#include <miniupnpc/upnpdev.h>

struct p2pp_upnp {
    struct UPNPUrls urls;
    struct IGDdatas data;
    char lanaddr[64];
    char external_ip[64];
    int discovered;
};

p2pp_upnp_t *p2pp_upnp_create(void)
{
    p2pp_upnp_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    return ctx;
}

static int try_add_mapping(p2pp_upnp_t *ctx,
                           const char *port_str,
                           const char *protocol,
                           const char *description,
                           const char *service_type,
                           const char *lease_duration)
{
    int rc = UPNP_AddPortMapping(ctx->urls.controlURL,
                              service_type,
                              port_str, port_str,
                              ctx->lanaddr,
                              description ? description : "p2pp",
                              protocol, "", lease_duration);
    return rc;
}

static int discover(p2pp_upnp_t *ctx)
{
    if (ctx->discovered) return 0;

    int error = 0;
    struct UPNPDev *devlist = upnpDiscover(3000, NULL, NULL, 0, 0, 2, &error);

    if (devlist) {
        struct UPNPDev *d = devlist;
        while (d) {
            P2PP_DEBUG("UPnP SSDP: st=%s desc=%s", d->st, d->descURL);
            d = d->pNext;
        }
    }

    /* Use UPNP_GetValidIGD — the proper high-level API */
    if (devlist) {
        memset(&ctx->urls, 0, sizeof(ctx->urls));
        memset(&ctx->data, 0, sizeof(ctx->data));
        memset(ctx->lanaddr, 0, sizeof(ctx->lanaddr));

#if MINIUPNPC_API_VERSION >= 18
        memset(ctx->external_ip, 0, sizeof(ctx->external_ip));
        int igd_status = UPNP_GetValidIGD(devlist, &ctx->urls, &ctx->data,
                                           ctx->lanaddr, sizeof(ctx->lanaddr),
                                           ctx->external_ip, sizeof(ctx->external_ip));
        P2PP_DEBUG("UPnP: GetValidIGD returned %d, lanaddr=%s", igd_status, ctx->lanaddr);

        switch (igd_status) {
        case UPNP_CONNECTED_IGD:
        case UPNP_PRIVATEIP_IGD:
        case UPNP_DISCONNECTED_IGD:
            ctx->discovered = 1;
            P2PP_INFO("UPnP: IGD found (status=%d, lan=%s, ext=%s, control=%s, service=%s)",
                      igd_status, ctx->lanaddr, ctx->external_ip,
                      ctx->urls.controlURL, ctx->data.first.servicetype);
            freeUPNPDevlist(devlist);
            return 0;

        case UPNP_UNKNOWN_DEVICE:
            P2PP_WARN("UPnP: device found but not recognized as IGD");
            break;
        default:
            P2PP_WARN("UPnP: no valid IGD found (status=%d)", igd_status);
            break;
        }
#else
        int igd_status = UPNP_GetValidIGD(devlist, &ctx->urls, &ctx->data,
                                           ctx->lanaddr, sizeof(ctx->lanaddr));
        P2PP_DEBUG("UPnP: GetValidIGD returned %d, lanaddr=%s", igd_status, ctx->lanaddr);

        if (igd_status >= 1 && igd_status <= 3) {
            ctx->discovered = 1;
            P2PP_INFO("UPnP: IGD found (status=%d, lan=%s, control=%s, service=%s)",
                      igd_status, ctx->lanaddr,
                      ctx->urls.controlURL, ctx->data.first.servicetype);
            freeUPNPDevlist(devlist);
            return 0;
        } else if (igd_status == 0) {
            P2PP_WARN("UPnP: no valid IGD found");
        } else {
            P2PP_WARN("UPnP: no valid IGD found (status=%d)", igd_status);
        }
#endif
        freeUPNPDevlist(devlist);
    }

    /* Fallback: try the default gateway directly */
    {
        char gw_ip[64] = {0};
        FILE *f = fopen("/proc/net/route", "r");
        if (f) {
            char line[256];
            fgets(line, sizeof(line), f);
            while (fgets(line, sizeof(line), f)) {
                char iface[16] = {0};
                unsigned long dest = 0, gw = 0;
                if (sscanf(line, "%15s %lx %lx", iface, &dest, &gw) == 3) {
                    if (dest == 0 && gw != 0) {
                        struct in_addr addr = { .s_addr = gw };
                        strncpy(gw_ip, inet_ntoa(addr), sizeof(gw_ip) - 1);
                        break;
                    }
                }
            }
            fclose(f);
        }

        if (gw_ip[0]) {
            const char *paths[] = {
                "/rootDesc.xml",
                "/IGDdevicedesc.xml",
                "/tr64desc.xml",
                "/description.xml",
                NULL
            };

            for (int i = 0; paths[i]; i++) {
                char url[256];
                snprintf(url, sizeof(url), "http://%s:80%s", gw_ip, paths[i]);

                memset(&ctx->urls, 0, sizeof(ctx->urls));
                memset(&ctx->data, 0, sizeof(ctx->data));
                memset(ctx->lanaddr, 0, sizeof(ctx->lanaddr));

                int ret = UPNP_GetIGDFromUrl(url, &ctx->urls, &ctx->data,
                                       ctx->lanaddr, sizeof(ctx->lanaddr));
                if (ret == 0) {
                    if (ctx->urls.controlURL && ctx->urls.controlURL[0] &&
                        ctx->data.first.servicetype && ctx->data.first.servicetype[0]) {
                        ctx->discovered = 1;
                        P2PP_INFO("UPnP: IGD found at %s (lan=%s, control=%s, service=%s)",
                                  url, ctx->lanaddr, ctx->urls.controlURL,
                                  ctx->data.first.servicetype);

                        char ip[64] = {0};
                        int rc = UPNP_GetExternalIPAddress(ctx->urls.controlURL,
                                                            ctx->data.first.servicetype,
                                                            ip);
                        if (rc == UPNPCOMMAND_SUCCESS && ip[0]) {
                            strncpy(ctx->external_ip, ip, sizeof(ctx->external_ip) - 1);
                        }
                        return 0;
                    }
                    memset(&ctx->urls, 0, sizeof(ctx->urls));
                }
            }
        }
    }

    P2PP_WARN("UPnP: could not find IGD");
    return -1;
}

void p2pp_upnp_destroy(p2pp_upnp_t *ctx)
{
    if (!ctx) return;
    if (ctx->discovered) FreeUPNPUrls(&ctx->urls);
    free(ctx);
}

int p2pp_upnp_add_mapping(p2pp_upnp_t *ctx,
                           uint16_t port,
                           const char *protocol,
                           const char *description)
{
    if (!ctx || !protocol) return -1;
    if (discover(ctx) < 0) return -1;

    if (!ctx->urls.controlURL || !ctx->urls.controlURL[0] ||
        !ctx->data.first.servicetype || !ctx->data.first.servicetype[0]) {
        P2PP_WARN("UPnP: no valid control URL / service type");
        return -1;
    }

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);

    /* If external IP is empty (e.g. IGD status=3 DISCONNECTED), try to fetch it now */
    if (!ctx->external_ip[0]) {
        char ip[64] = {0};
        int rc = UPNP_GetExternalIPAddress(ctx->urls.controlURL,
                                            ctx->data.first.servicetype,
                                            ip);
        if (rc == UPNPCOMMAND_SUCCESS && ip[0]) {
            strncpy(ctx->external_ip, ip, sizeof(ctx->external_ip) - 1);
            P2PP_INFO("UPnP: external IP fetched = %s", ctx->external_ip);
        }
    }

    /* Try WANIPConnection first, then WANPPPConnection as fallback */
    int rc = try_add_mapping(ctx, port_str, protocol, description,
                             ctx->data.first.servicetype, "0");
    if (rc != UPNPCOMMAND_SUCCESS && ctx->data.second.servicetype[0]) {
        rc = try_add_mapping(ctx, port_str, protocol, description,
                             ctx->data.second.servicetype, "0");
    }

    /* Retry with non-zero lease duration (some routers require it) */
    if (rc != UPNPCOMMAND_SUCCESS) {
        rc = try_add_mapping(ctx, port_str, protocol, description,
                             ctx->data.first.servicetype, "3600");
        if (rc != UPNPCOMMAND_SUCCESS && ctx->data.second.servicetype[0]) {
            rc = try_add_mapping(ctx, port_str, protocol, description,
                                 ctx->data.second.servicetype, "3600");
        }
    }

    if (rc != UPNPCOMMAND_SUCCESS) {
        P2PP_WARN("UPnP: AddPortMapping(%s/%s) failed: %d", port_str, protocol, rc);
        return -1;
    }

    P2PP_INFO("UPnP: mapped port %s/%s -> %s (lan=%s)",
              port_str, protocol, ctx->external_ip, ctx->lanaddr);
    return 0;
}

int p2pp_upnp_remove_mapping(p2pp_upnp_t *ctx, uint16_t port,
                              const char *protocol)
{
    if (!ctx || !protocol) return -1;
    if (!ctx->discovered) return -1;

    if (!ctx->urls.controlURL || !ctx->urls.controlURL[0] ||
        !ctx->data.first.servicetype || !ctx->data.first.servicetype[0]) {
        return -1;
    }

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);

    int rc = UPNP_DeletePortMapping(ctx->urls.controlURL,
                                     ctx->data.first.servicetype,
                                     port_str, protocol, NULL);
    if (rc != UPNPCOMMAND_SUCCESS) {
        P2PP_WARN("UPnP: DeletePortMapping(%s/%s) failed: %d", port_str, protocol, rc);
        return -1;
    }

    P2PP_INFO("UPnP: removed mapping port %s/%s", port_str, protocol);
    return 0;
}

const char *p2pp_upnp_external_ip(p2pp_upnp_t *ctx)
{
    if (!ctx) return NULL;
    if (!ctx->discovered) {
        if (discover(ctx) < 0) return NULL;
    }
    return ctx->external_ip[0] ? ctx->external_ip : NULL;
}
