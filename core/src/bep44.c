#include "p2pp/bep44.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include <sodium.h>

typedef struct {
    uint8_t target[20];
    uint8_t *value;
    size_t value_len;
    uint64_t seq;
    uint8_t sig[64];
    uint8_t pk[32];
    int is_mutable;
    time_t expires;
} bep44_entry_t;

struct p2pp_bep44 {
    bep44_entry_t *entries;
    size_t count;
    size_t capacity;
    size_t max_entries;
};

p2pp_bep44_t *p2pp_bep44_create(size_t max_entries)
{
    p2pp_bep44_t *store = calloc(1, sizeof(*store));
    if (!store) return NULL;
    store->max_entries = max_entries;
    store->capacity = max_entries > 256 ? 256 : max_entries;
    store->entries = calloc(store->capacity, sizeof(bep44_entry_t));
    if (!store->entries) { free(store); return NULL; }
    return store;
}

void p2pp_bep44_destroy(p2pp_bep44_t *store)
{
    if (!store) return;
    for (size_t i = 0; i < store->count; i++)
        free(store->entries[i].value);
    free(store->entries);
    free(store);
}

static void compute_immutable_target(uint8_t target[20],
                                     const uint8_t *value, size_t len)
{
    /* Use SHA-256 truncated to 20 bytes for target (like IPFS CIDv0) */
    uint8_t sha256[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(sha256, value, len);
    memcpy(target, sha256, 20);
}

int p2pp_bep44_put_immutable(p2pp_bep44_t *store,
                             const uint8_t *value, size_t value_len,
                             uint8_t target_out[20])
{
    if (value_len > P2PP_BEP44_MAX_VALUE) return -1;

    bep44_entry_t *e = NULL;
    if (store->count >= store->capacity) {
        store->capacity *= 2;
        store->entries = realloc(store->entries,
                                 store->capacity * sizeof(bep44_entry_t));
    }

    e = &store->entries[store->count++];
    memset(e, 0, sizeof(*e));
    compute_immutable_target(e->target, value, value_len);
    e->value = malloc(value_len);
    if (!e->value) { store->count--; return -1; }
    memcpy(e->value, value, value_len);
    e->value_len = value_len;
    e->is_mutable = 0;
    e->expires = time(NULL) + 1800;

    memcpy(target_out, e->target, 20);
    P2PP_DEBUG("bep44 put immutable, target=%02x%02x%02x%02x",
               target_out[0], target_out[1], target_out[2], target_out[3]);
    return 0;
}

int p2pp_bep44_put_mutable(p2pp_bep44_t *store,
                           const uint8_t sk[64],
                           const uint8_t *value, size_t value_len,
                           uint64_t seq,
                           const uint8_t *salt, size_t salt_len)
{
    if (value_len > P2PP_BEP44_MAX_VALUE) return -1;

    uint8_t pk[32];
    crypto_sign_ed25519_sk_to_pk(pk, sk);

    uint8_t target[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(target, pk, 32);

    /* Check if we already have a higher seq for this target */
    for (size_t i = 0; i < store->count; i++) {
        if (store->entries[i].is_mutable &&
            memcmp(store->entries[i].target, target, 20) == 0) {
            if (store->entries[i].seq >= seq) {
                P2PP_DEBUG("bep44 put mutable: seq %lu <= existing %lu, skipping",
                           (unsigned long)seq, (unsigned long)store->entries[i].seq);
                return -1;
            }
            /* Update existing entry */
            free(store->entries[i].value);
            store->entries[i].value = malloc(value_len);
            memcpy(store->entries[i].value, value, value_len);
            store->entries[i].value_len = value_len;
            store->entries[i].seq = seq;
            store->entries[i].expires = time(NULL) + 1800;
            memcpy(store->entries[i].pk, pk, 32);
            return 0;
        }
    }

    if (store->count >= store->capacity) {
        store->capacity *= 2;
        store->entries = realloc(store->entries,
                                 store->capacity * sizeof(bep44_entry_t));
    }

    bep44_entry_t *e = &store->entries[store->count++];
    memset(e, 0, sizeof(*e));
    memcpy(e->target, target, 20);
    e->value = malloc(value_len);
    memcpy(e->value, value, value_len);
    e->value_len = value_len;
    e->seq = seq;
    e->is_mutable = 1;
    memcpy(e->pk, pk, 32);
    e->expires = time(NULL) + 1800;

    return 0;
}

int p2pp_bep44_get(p2pp_bep44_t *store,
                   const uint8_t target[20],
                   p2pp_bep44_get_cb cb, void *userdata)
{
    time_t now = time(NULL);
    for (size_t i = 0; i < store->count; i++) {
        if (memcmp(store->entries[i].target, target, 20) == 0) {
            if (store->entries[i].expires < now) continue;
            bep44_entry_t *e = &store->entries[i];
            cb(e->value, e->value_len, e->seq, e->sig, userdata);
            return 0;
        }
    }
    return -1;
}

int p2pp_bep44_verify_mutable(const uint8_t *value, size_t value_len,
                              uint64_t seq,
                              const uint8_t *salt, size_t salt_len,
                              const uint8_t sig[64],
                              const uint8_t pk[32])
{
    /* Build canonical signing payload per BEP-44 spec */
    char prefix[128];
    size_t prefix_len = 0;

    if (salt && salt_len > 0) {
        prefix_len = snprintf(prefix, sizeof(prefix),
                              "4:salt%zu:", salt_len);
        memcpy(prefix + prefix_len, salt, salt_len);
        prefix_len += salt_len;
        prefix_len += snprintf(prefix + prefix_len,
                               sizeof(prefix) - prefix_len,
                               "3:seqi%llue1:v%zu:",
                               (unsigned long long)seq, value_len);
    } else {
        prefix_len = snprintf(prefix, sizeof(prefix),
                              "3:seqi%llue1:v%zu:",
                              (unsigned long long)seq, value_len);
    }

    /* Use Ed25519ph for safety with values up to 1000 bytes */
    crypto_sign_ed25519ph_state state;
    crypto_sign_ed25519ph_init(&state);
    crypto_sign_ed25519ph_update(&state, (const uint8_t *)prefix, prefix_len);
    crypto_sign_ed25519ph_update(&state, value, value_len);

    return crypto_sign_ed25519ph_final_verify(&state, sig, pk);
}
