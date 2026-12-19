#include "p2pp/merkle.h"

#include <sodium.h>
#include <stdlib.h>
#include <string.h>

static void hash_pair(const uint8_t left[32], const uint8_t right[32],
                      uint8_t out[32])
{
    crypto_hash_sha256_state state;
    crypto_hash_sha256_init(&state);
    crypto_hash_sha256_update(&state, left, 32);
    crypto_hash_sha256_update(&state, right, 32);
    crypto_hash_sha256_final(&state, out);
}

int p2pp_merkle_hash_block(const uint8_t *data, size_t len, uint8_t out[32])
{
    if (!out || (!data && len > 0))
        return -1;
    if (sodium_init() < 0)
        return -1;
    crypto_hash_sha256(out, data ? data : (const unsigned char *)"", len);
    return 0;
}

int p2pp_merkle_root(const uint8_t *leaves, size_t leaf_count, uint8_t root[32])
{
    if (!leaves || !root || leaf_count == 0)
        return -1;
    if (sodium_init() < 0)
        return -1;
    if (leaf_count == 1) {
        memcpy(root, leaves, 32);
        return 0;
    }
    uint8_t *current = malloc(leaf_count * 32);
    if (!current)
        return -1;
    memcpy(current, leaves, leaf_count * 32);
    size_t count = leaf_count;
    while (count > 1) {
        size_t next_count = (count + 1) / 2;
        for (size_t i = 0; i < next_count; ++i) {
            const size_t li = i * 2;
            if (li + 1 < count) {
                hash_pair(current + li * 32, current + (li + 1) * 32,
                          current + i * 32);
            } else if (li != i) {
                memcpy(current + i * 32, current + li * 32, 32);
            }
        }
        count = next_count;
    }
    memcpy(root, current, 32);
    free(current);
    return 0;
}

int p2pp_merkle_proof(const uint8_t *leaves, size_t leaf_count, size_t index,
                      uint8_t *proof_out, size_t proof_cap,
                      size_t *proof_count)
{
    if (!leaves || leaf_count == 0 || index >= leaf_count ||
        !proof_count || (proof_cap > 0 && !proof_out))
        return -1;
    if (sodium_init() < 0)
        return -1;
    *proof_count = 0;
    uint8_t *current = malloc(leaf_count * 32);
    if (!current)
        return -1;
    memcpy(current, leaves, leaf_count * 32);
    size_t count = leaf_count;
    size_t pos = index;
    size_t out_count = 0;
    while (count > 1) {
        if (pos % 2 == 0) {
            if (pos + 1 < count) {
                if (out_count >= proof_cap) {
                    free(current);
                    return -1;
                }
                memcpy(proof_out + out_count * 32, current + (pos + 1) * 32, 32);
                ++out_count;
            }
            /* Otherwise the unpaired node is promoted without a sibling. */
        } else {
            if (out_count >= proof_cap) {
                free(current);
                return -1;
            }
            memcpy(proof_out + out_count * 32, current + (pos - 1) * 32, 32);
            ++out_count;
        }
        size_t next_count = (count + 1) / 2;
        for (size_t i = 0; i < next_count; ++i) {
            const size_t li = i * 2;
            if (li + 1 < count) {
                hash_pair(current + li * 32, current + (li + 1) * 32,
                          current + i * 32);
            } else if (li != i) {
                memcpy(current + i * 32, current + li * 32, 32);
            }
        }
        count = next_count;
        pos /= 2;
    }
    free(current);
    *proof_count = out_count;
    return 0;
}

int p2pp_merkle_verify(const uint8_t root[32], const uint8_t leaf_hash[32],
                       size_t index, size_t leaf_count, const uint8_t *proof,
                       size_t proof_count)
{
    if (!root || !leaf_hash || leaf_count == 0 || index >= leaf_count ||
        (proof_count > 0 && !proof))
        return -1;
    if (sodium_init() < 0)
        return -1;
    uint8_t current[32];
    memcpy(current, leaf_hash, 32);
    size_t count = leaf_count;
    size_t pos = index;
    size_t used = 0;
    while (count > 1) {
        if (pos % 2 == 0) {
            if (pos + 1 < count) {
                if (used >= proof_count)
                    return -1;
                uint8_t next[32];
                hash_pair(current, proof + used * 32, next);
                memcpy(current, next, 32);
                ++used;
            }
            /* Unpaired last node is promoted and consumes no proof hash. */
        } else {
            if (used >= proof_count)
                return -1;
            uint8_t next[32];
            hash_pair(proof + used * 32, current, next);
            memcpy(current, next, 32);
            ++used;
        }
        count = (count + 1) / 2;
        pos /= 2;
    }
    if (used != proof_count)
        return -1;
    return memcmp(current, root, 32) == 0 ? 0 : -1;
}
