#ifndef P2PP_PEX_H
#define P2PP_PEX_H

#include <stdint.h>
#include <stddef.h>

#define P2PP_PEX_MAX_PEERS 50

typedef struct {
    uint8_t ip[16];
    uint16_t port;
    int is_ipv6;
} p2pp_pex_peer_t;

typedef struct {
    p2pp_pex_peer_t peers[P2PP_PEX_MAX_PEERS];
    int count;
} p2pp_pex_list_t;

int pex_encode_compact(const p2pp_pex_peer_t *peers, int count,
                       uint8_t *out, size_t out_cap);
int pex_encode_compact6(const p2pp_pex_peer_t *peers, int count,
                        uint8_t *out, size_t out_cap);

int pex_decode_compact(const uint8_t *data, size_t len,
                       p2pp_pex_list_t *out);
int pex_decode_compact6(const uint8_t *data, size_t len,
                        p2pp_pex_list_t *out);

int pex_merge(p2pp_pex_list_t *dst, const p2pp_pex_list_t *added);

#endif
