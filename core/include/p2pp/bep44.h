#ifndef P2PP_BEP44_H
#define P2PP_BEP44_H

#include <stdint.h>
#include <stddef.h>

#define P2PP_BEP44_MAX_VALUE 1000

typedef struct p2pp_bep44 p2pp_bep44_t;

typedef void (*p2pp_bep44_get_cb)(const uint8_t *value, size_t value_len,
                                  uint64_t seq, const uint8_t *sig,
                                  void *userdata);

p2pp_bep44_t *p2pp_bep44_create(size_t max_entries);
void p2pp_bep44_destroy(p2pp_bep44_t *store);

int p2pp_bep44_put_immutable(p2pp_bep44_t *store,
                             const uint8_t *value, size_t value_len,
                             uint8_t target_out[20]);

int p2pp_bep44_put_mutable(p2pp_bep44_t *store,
                           const uint8_t sk[64],
                           const uint8_t *value, size_t value_len,
                           uint64_t seq,
                           const uint8_t *salt, size_t salt_len);

int p2pp_bep44_get(p2pp_bep44_t *store,
                   const uint8_t target[20],
                   p2pp_bep44_get_cb cb, void *userdata);

int p2pp_bep44_verify_mutable(const uint8_t *value, size_t value_len,
                              uint64_t seq,
                              const uint8_t *salt, size_t salt_len,
                              const uint8_t sig[64],
                              const uint8_t pk[32]);

#endif
