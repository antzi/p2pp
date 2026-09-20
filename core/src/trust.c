#include "p2pp/log.h"
#include <stdint.h>
#include <stddef.h>
#include <sodium.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    uint8_t pk[32];
    char name[64];
    int trust_level; /* -1=blocked, 0=unknown, 1=trusted */
} trust_entry_t;

typedef struct p2pp_trust_store {
    trust_entry_t *entries;
    size_t count;
    size_t capacity;
} p2pp_trust_store_t;

static trust_entry_t *find_trust(p2pp_trust_store_t *store, const uint8_t pk[32])
{
    for (size_t i = 0; i < store->count; i++) {
        if (sodium_memcmp(store->entries[i].pk, pk, 32) == 0)
            return &store->entries[i];
    }
    return NULL;
}

p2pp_trust_store_t *p2pp_trust_store_create(void)
{
    p2pp_trust_store_t *store = calloc(1, sizeof(*store));
    if (!store) return NULL;
    store->capacity = 64;
    store->entries = calloc(store->capacity, sizeof(trust_entry_t));
    if (!store->entries) { free(store); return NULL; }
    return store;
}

void p2pp_trust_store_destroy(p2pp_trust_store_t *store)
{
    if (!store) return;
    free(store->entries);
    free(store);
}

int p2pp_trust_check(p2pp_trust_store_t *store, const uint8_t pk[32])
{
    trust_entry_t *e = find_trust(store, pk);
    return e ? e->trust_level : 0;
}

int p2pp_trust_author(p2pp_trust_store_t *store, const uint8_t pk[32],
                      const char *name)
{
    trust_entry_t *e = find_trust(store, pk);
    if (e) {
        e->trust_level = 1;
        if (name) strncpy(e->name, name, sizeof(e->name) - 1);
        return 0;
    }

    if (store->count >= store->capacity) {
        store->capacity *= 2;
        store->entries = realloc(store->entries,
                                 store->capacity * sizeof(trust_entry_t));
    }

    e = &store->entries[store->count++];
    memcpy(e->pk, pk, 32);
    if (name) strncpy(e->name, name, sizeof(e->name) - 1);
    else e->name[0] = 0;
    e->trust_level = 1;
    return 0;
}

int p2pp_trust_block(p2pp_trust_store_t *store, const uint8_t pk[32])
{
    trust_entry_t *e = find_trust(store, pk);
    if (e) {
        e->trust_level = -1;
        return 0;
    }
    if (p2pp_trust_author(store, pk, NULL) == 0) {
        store->entries[store->count - 1].trust_level = -1;
        return 0;
    }
    return -1;
}
