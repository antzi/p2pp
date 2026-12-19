#include "p2pp/bep46.h"
#include "p2pp/log.h"
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <time.h>
#include "dht_fork/dht.h"
#include <stdlib.h>
#include <string.h>
#include <sodium.h>

/* BEP-46: Updating Torrents via DHT Mutable Items.
 * An author publishes their current infohash as a BEP-44 mutable item
 * keyed by their public key.  Consumers look up the author's public key
 * to find the current torrent. */

#define MAX_PENDING_LOOKUPS 64

typedef struct {
    int used;
    uint8_t target[20];
    uint8_t pk[32];
    p2pp_bep46_lookup_cb cb;
    void *ud;
    time_t deadline;
} pending_lookup_t;

static pending_lookup_t pending[MAX_PENDING_LOOKUPS];

static void dispatch_value(const unsigned char *target,
                           const unsigned char *value, int value_len)
{
    if (!target || !value || value_len <= 0) return;

    for (int i = 0; i < MAX_PENDING_LOOKUPS; i++) {
        if (!pending[i].used) continue;
        if (memcmp(pending[i].target, target, 20) != 0) continue;

        P2PP_INFO("bep46 lookup resolved for key %02x%02x%02x%02x",
                  pending[i].pk[0], pending[i].pk[1],
                  pending[i].pk[2], pending[i].pk[3]);
        pending[i].cb(pending[i].ud, pending[i].pk, value, value_len, 1);
        pending[i].used = 0;
    }
}

void p2pp_bep46_on_mutable(const uint8_t target[20],
                           const void *mutable_value)
{
    const dht_mutable_t *mv = mutable_value;
    if (!mv) return;
    dispatch_value(target, mv->value, mv->value_len);
}

static void bep46_dht_cb(void *closure, int event,
                         const unsigned char *info_hash,
                         const void *data, size_t data_len)
{
    (void)closure;
    (void)data_len;

    if (event != DHT_EVENT_MUTABLE_VALUE)
        return;

    const dht_mutable_t *mv = data;
    if (!mv) return;
    dispatch_value(info_hash, mv->value, mv->value_len);
}

int p2pp_bep46_publish(const uint8_t sk[64],
                       const uint8_t infohash[20],
                       uint64_t seq)
{
    int rc = dht_put_mutable(NULL, 0, infohash, 20, (long long)seq, sk);
    if (rc == 0) {
        uint8_t pk[32];
        crypto_sign_ed25519_sk_to_pk(pk, sk);
        P2PP_INFO("bep46 published infohash for key %02x%02x%02x%02x seq=%lu",
                  pk[0], pk[1], pk[2], pk[3], (unsigned long)seq);
    }
    return rc;
}

int p2pp_bep46_lookup(const uint8_t author_pk[32],
                      p2pp_bep46_lookup_cb cb, void *ud)
{
    uint8_t target[20];
    if (dht_mutable_target(target, author_pk, NULL, 0) != 0)
        return -1;

    time_t now = time(NULL);
    int slot = -1;
    for (int i = 0; i < MAX_PENDING_LOOKUPS; i++) {
        if (pending[i].used && pending[i].deadline < now) {
            if (pending[i].cb)
                pending[i].cb(pending[i].ud, pending[i].pk, NULL, 0, 0);
            pending[i].used = 0;
        }
        if (pending[i].used &&
            memcmp(pending[i].target, target, 20) == 0) {
            if (pending[i].cb)
                pending[i].cb(pending[i].ud, pending[i].pk, NULL, 0, 0);
            pending[i].used = 0;
            slot = i;
            break;
        }
        if (slot < 0 && !pending[i].used)
            slot = i;
    }
    if (slot < 0) return -1;

    pending[slot].used = 1;
    memcpy(pending[slot].target, target, 20);
    memcpy(pending[slot].pk, author_pk, 32);
    pending[slot].cb = cb;
    pending[slot].ud = ud;
    pending[slot].deadline = time(NULL) + 60;

    P2PP_INFO("bep46 lookup started for key %02x%02x%02x%02x",
              author_pk[0], author_pk[1], author_pk[2], author_pk[3]);

    if (dht_get_mutable(target, NULL, 0, bep46_dht_cb, NULL) != 0) {
        P2PP_WARN("bep46 lookup: dht_get_mutable failed for key %02x%02x%02x%02x",
                  author_pk[0], author_pk[1], author_pk[2], author_pk[3]);
        pending[slot].used = 0;
        return -1;
    }
    return 0;
}
