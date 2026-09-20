#include "p2pp/peer_manager.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct p2pp_peer_manager {
    p2pp_peer_info_t peers[P2PP_PEER_MAX_PER_TORRENT];
    int count;
    int max_slots;
    int next_download_slot;
};

p2pp_peer_manager_t *p2pp_peer_manager_create(int max_slots)
{
    p2pp_peer_manager_t *pm = calloc(1, sizeof(*pm));
    if (!pm) return NULL;
    pm->max_slots = max_slots > 0 ? max_slots : P2PP_PEER_SLOTS_DEFAULT;
    pm->next_download_slot = 0;
    return pm;
}

void p2pp_peer_manager_destroy(p2pp_peer_manager_t *pm)
{
    free(pm);
}

int p2pp_peer_manager_add(p2pp_peer_manager_t *pm, p2pp_bt_peer_t *peer,
                          const uint8_t infohash[20])
{
    if (pm->count >= P2PP_PEER_MAX_PER_TORRENT) return -1;

    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt == NULL) {
            memset(pi, 0, sizeof(*pi));
            pi->bt = peer;
            pi->status = PEER_STATUS_ACTIVE;
            memcpy(pi->infohash, infohash, 20);
            pi->connected_at = time(NULL);
            pi->last_unchoke = time(NULL);
            pi->download_slot = pm->next_download_slot++;
            pm->count++;
            return i;
        }
    }
    return -1;
}

int p2pp_peer_manager_remove(p2pp_peer_manager_t *pm, int fd)
{
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt && pi->bt->fd == fd) {
            pi->bt = NULL;
            pi->status = PEER_STATUS_DISCONNECTED;
            pm->count--;
            return 0;
        }
    }
    return -1;
}

p2pp_peer_info_t *p2pp_peer_manager_find(p2pp_peer_manager_t *pm, int fd)
{
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt && pi->bt->fd == fd) return pi;
    }
    return NULL;
}

int p2pp_peer_manager_count(const p2pp_peer_manager_t *pm, const uint8_t infohash[20])
{
    int n = 0;
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        const p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt && pi->status == PEER_STATUS_ACTIVE &&
            memcmp(pi->infohash, infohash, 20) == 0)
            n++;
    }
    return n;
}

int p2pp_peer_manager_count_all(const p2pp_peer_manager_t *pm)
{
    return pm->count;
}

int p2pp_peer_manager_ban(p2pp_peer_manager_t *pm, int fd, int reason)
{
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt && pi->bt->fd == fd) {
            pi->status = PEER_STATUS_BANNED;
            pi->ban_reason = reason;
            P2PP_INFO("banned peer fd=%d reason=%d", fd, reason);
            return 0;
        }
    }
    return -1;
}

int p2pp_peer_manager_is_banned(const p2pp_peer_manager_t *pm, int fd)
{
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        const p2pp_peer_info_t *pi = &pm->peers[i];
        if (pi->bt && pi->bt->fd == fd)
            return pi->status == PEER_STATUS_BANNED;
    }
    return 0;
}

static void do_choke_unchoke(p2pp_peer_manager_t *pm, const uint8_t infohash[20])
{
    time_t now = time(NULL);

    int active_count = 0;
    p2pp_peer_info_t *candidates[P2PP_PEER_MAX_PER_TORRENT];

    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (!pi->bt || pi->status == PEER_STATUS_BANNED) continue;
        if (memcmp(pi->infohash, infohash, 20) != 0) continue;
        if (pi->bt->peer_interested && !pi->bt->peer_choking) {
            if (now - pi->last_unchoke >= P2PP_PEER_CHOKE_INTERVAL_S) {
                candidates[active_count++] = pi;
            }
        }
    }

    if (active_count > pm->max_slots) {
        for (int i = pm->max_slots; i < active_count; i++) {
            bt_peer_send_choke(candidates[i]->bt, 1);
            candidates[i]->status = PEER_STATUS_CHOKED;
        }
    }
}

int p2pp_peer_manager_choke_update(p2pp_peer_manager_t *pm,
                                   const uint8_t infohash[20])
{
    do_choke_unchoke(pm, infohash);
    return 0;
}

int p2pp_peer_manager_find_seeder(p2pp_peer_manager_t *pm,
                                  const uint8_t infohash[20])
{
    for (int i = 0; i < P2PP_PEER_MAX_PER_TORRENT; i++) {
        p2pp_peer_info_t *pi = &pm->peers[i];
        if (!pi->bt || pi->status != PEER_STATUS_ACTIVE) continue;
        if (memcmp(pi->infohash, infohash, 20) != 0) continue;
        if (!pi->bt->peer_choking && !pi->bt->am_choking)
            return pi->bt->fd;
    }
    return -1;
}
