#ifndef P2PP_MSE_H
#define P2PP_MSE_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t rc4_send_key[64];
    uint8_t rc4_recv_key[64];
    uint8_t dh_secret[32];
    uint8_t dh_peer_pub[32];
    uint8_t dh_my_pub[32];
    int initialized;
} p2pp_mse_state_t;

#define MSE_DH_KEY_LEN   96
#define MSE_DHPAD_LEN    96
#define MSE_INFOHASH_LEN 20

typedef struct {
    uint8_t S[256];
    int i, j;
} mse_rc4_t;

typedef struct {
    int stage;
    uint8_t dh_secret[MSE_DH_KEY_LEN];
    uint8_t dh_shared[MSE_DH_KEY_LEN];
    uint8_t dh_my_pub[MSE_DH_KEY_LEN];
    uint8_t dh_peer_pub[MSE_DH_KEY_LEN];
    uint8_t int_key[20];
    mse_rc4_t rc4_recv;
    mse_rc4_t rc4_send;
    int recv_final;
    int send_final;
} p2pp_mse_peer_t;

void mse_init(p2pp_mse_state_t *state);
int mse_generate_keypair(p2pp_mse_state_t *state);

int mse_handshake_send(p2pp_mse_state_t *state,
                       uint8_t *buf, size_t *len,
                       const uint8_t infohash[20]);

int mse_handshake_recv(p2pp_mse_state_t *state,
                       const uint8_t *buf, size_t len,
                       uint8_t infohash_out[20]);

void mse_derive_keys(p2pp_mse_state_t *state,
                     const uint8_t infohash[20]);

int mse_encrypt_inplace(uint8_t *data, size_t len,
                        p2pp_mse_state_t *state, int send);

void mse_peer_init(p2pp_mse_peer_t *mp);
int mse_peer_responder_handshake(p2pp_mse_peer_t *mp,
                                 const uint8_t peer_dh[MSE_DH_KEY_LEN],
                                 uint8_t our_dh[MSE_DH_KEY_LEN]);
int mse_peer_find_infohash(p2pp_mse_peer_t *mp,
                           const uint8_t *enc, size_t len,
                           uint8_t infohash_out[MSE_INFOHASH_LEN]);
void mse_peer_derive_final_keys(p2pp_mse_peer_t *mp,
                                const uint8_t infohash[MSE_INFOHASH_LEN]);
void mse_rc4_init(mse_rc4_t *rc4, const uint8_t *key, size_t key_len);
void mse_rc4_crypt(mse_rc4_t *rc4, uint8_t *data, size_t len);

#endif
