#ifndef P2PP_MERKLE_H
#define P2PP_MERKLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SHA-256 leaf hash for one content block. */
int p2pp_merkle_hash_block(const uint8_t *data, size_t len, uint8_t out[32]);

/* Peeria Merkle tree: parent = sha256(left || right); an unpaired final hash
   at any level is promoted unmodified. leaves are leaf_count * 32 bytes. */
int p2pp_merkle_root(const uint8_t *leaves, size_t leaf_count, uint8_t root[32]);

/* Write the bottom-up proof for leaf index. proof_cap is in hashes (each 32
   bytes); at most 64 hashes are needed for size_t leaf counts. */
int p2pp_merkle_proof(const uint8_t *leaves, size_t leaf_count, size_t index,
                      uint8_t *proof_out, size_t proof_cap,
                      size_t *proof_count);

/* Verify a leaf hash against root using a bottom-up proof. */
int p2pp_merkle_verify(const uint8_t root[32], const uint8_t leaf_hash[32],
                       size_t index, size_t leaf_count, const uint8_t *proof,
                       size_t proof_count);

#ifdef __cplusplus
}
#endif

#endif
