#include "p2pp/merkle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);     \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

int main(void)
{
    /* Leaf hash helper. */
    uint8_t h0[32], h1[32];
    CHECK(p2pp_merkle_hash_block((const uint8_t *)"abc", 3, h0) == 0,
          "hash block");
    CHECK(p2pp_merkle_hash_block((const uint8_t *)"abc", 3, h1) == 0 &&
              memcmp(h0, h1, 32) == 0,
          "hash deterministic");
    CHECK(p2pp_merkle_root(NULL, 0, h0) != 0, "empty tree rejected");

    const size_t max_leaves = 24;
    uint8_t leaves[max_leaves * 32];
    for (size_t i = 0; i < max_leaves; ++i) {
        unsigned char block[16];
        for (size_t j = 0; j < sizeof(block); ++j)
            block[j] = (unsigned char)(i * 17 + j * 3);
        CHECK(p2pp_merkle_hash_block(block, sizeof(block), leaves + i * 32) == 0,
              "leaf hash");
    }

    /* One leaf: root == leaf, empty proof. */
    uint8_t root1[32];
    CHECK(p2pp_merkle_root(leaves, 1, root1) == 0 &&
              memcmp(root1, leaves, 32) == 0,
          "single leaf root");
    size_t proof_count = 99;
    CHECK(p2pp_merkle_proof(leaves, 1, 0, NULL, 0, &proof_count) == 0 &&
              proof_count == 0,
          "single leaf proof empty");
    CHECK(p2pp_merkle_verify(root1, leaves, 0, 1, NULL, 0) == 0,
          "single leaf verifies");

    for (size_t n = 2; n <= max_leaves; ++n) {
        uint8_t root[32];
        CHECK(p2pp_merkle_root(leaves, n, root) == 0, "root computed");
        for (size_t i = 0; i < n; ++i) {
            uint8_t proof[64 * 32];
            size_t pcount = 0;
            CHECK(p2pp_merkle_proof(leaves, n, i, proof, 64, &pcount) == 0,
                  "proof generated");
            CHECK(p2pp_merkle_verify(root, leaves + i * 32, i, n, proof,
                                     pcount) == 0,
                  "proof verifies");
            /* Wrong index, leaf, sibling and truncation must fail. */
            size_t wrong_index = (i + 1) % n;
            CHECK(p2pp_merkle_verify(root, leaves + i * 32, wrong_index, n,
                                     proof, pcount) != 0,
                  "wrong index rejected");
            uint8_t bad_leaf[32];
            memcpy(bad_leaf, leaves + i * 32, 32);
            bad_leaf[0] ^= 1;
            CHECK(p2pp_merkle_verify(root, bad_leaf, i, n, proof, pcount) != 0,
                  "tampered leaf rejected");
            if (pcount > 0) {
                uint8_t bad_proof[64 * 32];
                memcpy(bad_proof, proof, pcount * 32);
                bad_proof[0] ^= 1;
                CHECK(p2pp_merkle_verify(root, leaves + i * 32, i, n, bad_proof,
                                         pcount) != 0,
                      "tampered proof rejected");
                CHECK(p2pp_merkle_verify(root, leaves + i * 32, i, n, proof,
                                         pcount - 1) != 0,
                      "truncated proof rejected");
            }
            if (pcount < 64) {
                uint8_t extra[64 * 32];
                memcpy(extra, proof, pcount * 32);
                memset(extra + pcount * 32, 0, 32);
                CHECK(p2pp_merkle_verify(root, leaves + i * 32, i, n, extra,
                                         pcount + 1) != 0,
                      "extra proof hash rejected");
            }
        }
    }

    /* Different leaf order changes the root. */
    uint8_t root[32], swapped_root[32];
    CHECK(p2pp_merkle_root(leaves, 5, root) == 0, "five-leaf root");
    uint8_t swapped[5 * 32];
    memcpy(swapped, leaves, sizeof(swapped));
    memcpy(swapped, leaves + 32, 32);
    memcpy(swapped + 32, leaves, 32);
    CHECK(p2pp_merkle_root(swapped, 5, swapped_root) == 0 &&
              memcmp(root, swapped_root, 32) != 0,
          "root order-sensitive");

    if (failures == 0)
        printf("test_merkle: all checks passed\n");
    return failures ? 1 : 0;
}
