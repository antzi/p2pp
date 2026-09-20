#include "p2pp/bep44.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sodium.h>

/* BEP-46: Updating Torrents via DHT Mutable Items
 * An author publishes their current infohash as a BEP-44 mutable item.
 * Consumers look up the author's public key to find the current torrent. */

typedef struct {
    uint8_t infohash[20];
    uint8_t author_pk[32];
    uint64_t seq;
    uint8_t sig[64];
} bep46_record_t;

int p2pp_bep46_publish(p2pp_bep44_t *store,
                       const uint8_t author_sk[64],
                       const uint8_t infohash[20],
                       uint64_t seq)
{
    uint8_t author_pk[32];
    crypto_sign_ed25519_sk_to_pk(author_pk, author_sk);

    /* Build value: d2:ih20:<infohash>e */
    size_t vlen = 2 + 1 + 1 + 20 + 2 + 1 + 1; /* "d" + "2:ih" + 20 bytes + "e" */
    uint8_t *v = malloc(vlen);
    if (!v) return -1;

    size_t pos = 0;
    v[pos++] = 'd';
    v[pos++] = '2';
    v[pos++] = ':';
    v[pos++] = 'i';
    v[pos++] = 'h';
    v[pos++] = '2';
    v[pos++] = '0';
    v[pos++] = ':';
    memcpy(v + pos, infohash, 20);
    pos += 20;
    v[pos++] = 'e';

    int ret = p2pp_bep44_put_mutable(store, author_sk, v, vlen, seq, NULL, 0);
    free(v);

    if (ret == 0) {
        P2PP_INFO("bep46 published infohash for key %02x%02x%02x%02x seq=%lu",
                  author_pk[0], author_pk[1], author_pk[2], author_pk[3],
                  (unsigned long)seq);
    }
    return ret;
}

int p2pp_bep46_lookup(p2pp_bep44_t *store,
                      const uint8_t author_pk[32],
                      uint8_t infohash_out[20])
{
    uint8_t target[20];
    uint8_t tmp[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(tmp, author_pk, 32);
    memcpy(target, tmp, 20);

    /* This would need to be async in a real implementation */
    P2PP_WARN("bep46 lookup not fully implemented");
    (void)store;
    (void)infohash_out;
    return -1;
}
