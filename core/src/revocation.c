#include "p2pp/bep44.h"
#include "p2pp/log.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* Revocation list management.
 * Publishes revoked keys as BEP-44 mutable items.
 * To be fully implemented with DHT integration. */

typedef struct {
    uint64_t seq;
    uint8_t revoked_keys[12][32];
    uint64_t revoked_count;
} revocation_list_t;

int p2pp_revocation_create(p2pp_bep44_t *store,
                           const uint8_t sk[64],
                           const uint8_t revoked_keys[][32],
                           size_t count,
                           uint64_t seq)
{
    if (count > 12) return -1;

    revocation_list_t list;
    list.seq = seq;
    list.revoked_count = count;
    memset(list.revoked_keys, 0, sizeof(list.revoked_keys));
    for (size_t i = 0; i < count; i++)
        memcpy(list.revoked_keys[i], revoked_keys[i], 32);

    uint8_t salt[] = "revocations";
    int ret = p2pp_bep44_put_mutable(store, sk,
                                     (const uint8_t *)&list, sizeof(list),
                                     seq, salt, sizeof(salt) - 1);
    if (ret == 0) {
        P2PP_INFO("revocation list published, seq=%lu count=%zu",
                  (unsigned long)seq, count);
    }
    return ret;
}
