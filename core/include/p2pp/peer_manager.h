#ifndef P2PP_PEER_MANAGER_H
#define P2PP_PEER_MANAGER_H

#include "p2pp/bt_wire.h"
#include <stdint.h>
#include <time.h>

#define P2PP_PEER_MAX_PER_TORRENT  64
#define P2PP_PEER_SLOTS_DEFAULT    50
#define P2PP_PEER_BAN_DURATION_S   3600
#define P2PP_PEER_CHOKE_INTERVAL_S 10
#define P2PP_PEER_TIMEOUT_S        120

typedef enum {
    PEER_STATUS_ACTIVE,
    PEER_STATUS_CHOKED,
    PEER_STATUS_BANNED,
    PEER_STATUS_DISCONNECTED,
} p2pp_peer_status_t;

typedef struct {
    p2pp_bt_peer_t *bt;
    p2pp_peer_status_t status;
    uint8_t infohash[20];
    uint32_t download_rate;
    uint32_t upload_rate;
    uint32_t downloaded;
    uint32_t uploaded;
    time_t last_unchoke;
    time_t connected_at;
    int ban_reason;
    int download_slot;
} p2pp_peer_info_t;

typedef struct p2pp_peer_manager p2pp_peer_manager_t;

p2pp_peer_manager_t *p2pp_peer_manager_create(int max_slots);
void p2pp_peer_manager_destroy(p2pp_peer_manager_t *pm);

int p2pp_peer_manager_add(p2pp_peer_manager_t *pm, p2pp_bt_peer_t *peer,
                          const uint8_t infohash[20]);
int p2pp_peer_manager_remove(p2pp_peer_manager_t *pm, int fd);
p2pp_peer_info_t *p2pp_peer_manager_find(p2pp_peer_manager_t *pm, int fd);

int p2pp_peer_manager_count(const p2pp_peer_manager_t *pm, const uint8_t infohash[20]);
int p2pp_peer_manager_count_all(const p2pp_peer_manager_t *pm);

int p2pp_peer_manager_ban(p2pp_peer_manager_t *pm, int fd, int reason);
int p2pp_peer_manager_is_banned(const p2pp_peer_manager_t *pm, int fd);

int p2pp_peer_manager_choke_update(p2pp_peer_manager_t *pm,
                                   const uint8_t infohash[20]);

int p2pp_peer_manager_find_seeder(p2pp_peer_manager_t *pm,
                                  const uint8_t infohash[20]);

#endif
