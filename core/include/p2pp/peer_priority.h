#ifndef P2PP_PEER_PRIORITY_H
#define P2PP_PEER_PRIORITY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* BEP-40 canonical peer priority for two endpoints of the same address
   family. Returns 0 and writes the priority (lower value = higher priority)
   on success, -1 on invalid arguments/family mismatch. */
int p2pp_bep40_peer_priority(const uint8_t *ip1, int ip1_len, uint16_t port1,
                             const uint8_t *ip2, int ip2_len, uint16_t port2,
                             uint32_t *priority_out);

#ifdef __cplusplus
}
#endif

#endif
