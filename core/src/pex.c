#include "p2pp/pex.h"
#include "p2pp/log.h"
#include <string.h>

/* Compact format: 6 bytes per IPv4 (4 IP + 2 port)
 * 18 bytes per IPv6 (16 IP + 2 port) */

int pex_encode_compact(const p2pp_pex_peer_t *peers, int count,
                       uint8_t *out, size_t out_cap)
{
    size_t needed = (size_t)count * 6;
    if (out_cap < needed) return -1;

    int written = 0;
    for (int i = 0; i < count; i++) {
        if (peers[i].is_ipv6) continue;
        memcpy(out + written * 6, peers[i].ip + 12, 4);
        out[written * 6 + 4] = (peers[i].port >> 8) & 0xFF;
        out[written * 6 + 5] = peers[i].port & 0xFF;
        written++;
    }
    return written * 6;
}

int pex_encode_compact6(const p2pp_pex_peer_t *peers, int count,
                        uint8_t *out, size_t out_cap)
{
    size_t needed = (size_t)count * 18;
    if (out_cap < needed) return -1;

    int written = 0;
    for (int i = 0; i < count; i++) {
        if (!peers[i].is_ipv6) continue;
        memcpy(out + written * 18, peers[i].ip, 16);
        out[written * 18 + 16] = (peers[i].port >> 8) & 0xFF;
        out[written * 18 + 17] = peers[i].port & 0xFF;
        written++;
    }
    return written * 18;
}

int pex_decode_compact(const uint8_t *data, size_t len,
                       p2pp_pex_list_t *out)
{
    if (len % 6 != 0) return -1;
    int count = (int)(len / 6);
    if (count > P2PP_PEX_MAX_PEERS) count = P2PP_PEX_MAX_PEERS;

    out->count = 0;
    for (int i = 0; i < count; i++) {
        p2pp_pex_peer_t *p = &out->peers[out->count];
        memset(p, 0, sizeof(*p));
        memcpy(p->ip + 12, data + i * 6, 4);
        p->ip[0] = 0; p->ip[1] = 0; p->ip[2] = 0; p->ip[3] = 0;
        p->ip[4] = 0; p->ip[5] = 0; p->ip[6] = 0; p->ip[7] = 0;
        p->ip[8] = 0; p->ip[9] = 0;
        p->ip[10] = 0xFF; p->ip[11] = 0xFF;
        p->port = ((uint16_t)data[i * 6 + 4] << 8) | data[i * 6 + 5];
        p->is_ipv6 = 0;
        out->count++;
    }
    return out->count;
}

int pex_decode_compact6(const uint8_t *data, size_t len,
                        p2pp_pex_list_t *out)
{
    if (len % 18 != 0) return -1;
    int count = (int)(len / 18);
    if (count > P2PP_PEX_MAX_PEERS - out->count) {
        count = P2PP_PEX_MAX_PEERS - out->count;
    }

    for (int i = 0; i < count; i++) {
        p2pp_pex_peer_t *p = &out->peers[out->count];
        memset(p, 0, sizeof(*p));
        memcpy(p->ip, data + i * 18, 16);
        p->port = ((uint16_t)data[i * 18 + 16] << 8) | data[i * 18 + 17];
        p->is_ipv6 = 1;
        out->count++;
    }
    return out->count;
}

int pex_merge(p2pp_pex_list_t *dst, const p2pp_pex_list_t *added)
{
    int merged = 0;
    for (int i = 0; i < added->count; i++) {
        int found = 0;
        for (int j = 0; j < dst->count; j++) {
            if (memcmp(dst->peers[j].ip, added->peers[i].ip, 16) == 0 &&
                dst->peers[j].port == added->peers[i].port) {
                found = 1;
                break;
            }
        }
        if (!found && dst->count < P2PP_PEX_MAX_PEERS) {
            dst->peers[dst->count++] = added->peers[i];
            merged++;
        }
    }
    return merged;
}
