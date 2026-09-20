#include "p2pp/log.h"
#include <stdint.h>
#include <stddef.h>

/* Peer connection management.
 * To be implemented in Phase 2-4. */

typedef struct {
    int fd;
    uint8_t peer_id[20];
    uint8_t infohash[20];
    int am_choking;
    int am_interested;
    int peer_choking;
    int peer_interested;
    uint8_t *bitfield;
    size_t bitfield_len;
} p2pp_peer_t;
