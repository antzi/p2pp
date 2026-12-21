#include "p2pp/mse.h"
#include "p2pp/log.h"
#include <string.h>
#include <stdlib.h>
#include <sodium.h>
#ifndef P2PP_NO_OPENSSL
#include <openssl/bn.h>
#endif
#include "sha1_compat.h"

static const uint8_t MSE_DH_G = 2;

static const uint8_t MSE_DH_P[MSE_DH_KEY_LEN] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xC9,0x0F,0xDA,0xA2,0x21,0x68,0xC2,0x34,
    0xC4,0xC6,0x62,0x8B,0x80,0xDC,0x1C,0xD1,
    0x29,0x02,0x4E,0x08,0x8A,0x67,0xCC,0x74,
    0x02,0x0B,0xBE,0xA6,0x3B,0x13,0x9B,0x22,
    0x51,0x4A,0x08,0x79,0x8E,0x34,0x04,0xDD,
    0xEF,0x95,0x19,0xB3,0xCD,0x3A,0x43,0x1B,
    0x30,0x2B,0x0A,0x6D,0xF2,0x5F,0x14,0x37,
    0x4F,0xE1,0x35,0x6D,0x6D,0x51,0xC2,0x45,
    0xE4,0x85,0xB5,0x76,0x62,0x5E,0x7E,0xC6,
    0xF4,0x4C,0x42,0xE9,0xA6,0x37,0xED,0x6B,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

static void rc4_init(mse_rc4_t *rc, const uint8_t *key, size_t key_len)
{
    for (int i = 0; i < 256; i++) rc->S[i] = (uint8_t)i;
    rc->i = 0;
    rc->j = 0;

    uint8_t j = 0;
    for (int i = 0; i < 256; i++) {
        j += rc->S[i] + key[i % key_len];
        uint8_t tmp = rc->S[i];
        rc->S[i] = rc->S[j];
        rc->S[j] = tmp;
    }

    for (int k = 0; k < 1024; k++) {
        rc->i = (rc->i + 1) & 0xFF;
        rc->j = (rc->j + rc->S[rc->i]) & 0xFF;
        uint8_t tmp = rc->S[rc->i];
        rc->S[rc->i] = rc->S[rc->j];
        rc->S[rc->j] = tmp;
    }
}

static void rc4_crypt(mse_rc4_t *rc, uint8_t *data, size_t len)
{
    for (size_t k = 0; k < len; k++) {
        rc->i = (rc->i + 1) & 0xFF;
        rc->j = (rc->j + rc->S[rc->i]) & 0xFF;
        uint8_t tmp = rc->S[rc->i];
        rc->S[rc->i] = rc->S[rc->j];
        rc->S[rc->j] = tmp;
        data[k] ^= rc->S[(rc->S[rc->i] + rc->S[rc->j]) & 0xFF];
    }
}

void mse_rc4_init(mse_rc4_t *rc4, const uint8_t *key, size_t key_len)
{
    rc4_init(rc4, key, key_len);
}

void mse_rc4_crypt(mse_rc4_t *rc4, uint8_t *data, size_t len)
{
    rc4_crypt(rc4, data, len);
}

#ifndef P2PP_NO_OPENSSL
static int dh_generate_keypair(uint8_t pub_out[MSE_DH_KEY_LEN],
                               uint8_t secret_out[MSE_DH_KEY_LEN])
{
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_bin2bn(MSE_DH_P, MSE_DH_KEY_LEN, NULL);
    BIGNUM *g = BN_new();
    BIGNUM *priv = BN_new();
    BIGNUM *pub = BN_new();

    BN_set_word(g, MSE_DH_G);

    BN_priv_rand(priv, 768, -1, -1);

    BN_mod_exp(pub, g, priv, p, ctx);

    memset(pub_out, 0, MSE_DH_KEY_LEN);
    int len = BN_num_bytes(pub);
    BN_bn2bin(pub, pub_out + (MSE_DH_KEY_LEN - len));

    memset(secret_out, 0, MSE_DH_KEY_LEN);
    int slen = BN_num_bytes(priv);
    BN_bn2bin(priv, secret_out + (MSE_DH_KEY_LEN - slen));

    BN_free(pub);
    BN_free(priv);
    BN_free(g);
    BN_free(p);
    BN_CTX_free(ctx);
    return 0;
}
#else
static int dh_generate_keypair(uint8_t pub_out[MSE_DH_KEY_LEN],
                               uint8_t secret_out[MSE_DH_KEY_LEN])
{
    (void)pub_out;
    (void)secret_out;
    return -1;
}
#endif

void mse_peer_init(p2pp_mse_peer_t *mp)
{
    memset(mp, 0, sizeof(*mp));
    mp->stage = 0;
}

int mse_peer_responder_handshake(p2pp_mse_peer_t *mp,
                                 const uint8_t peer_dh[MSE_DH_KEY_LEN],
                                 uint8_t our_dh[MSE_DH_KEY_LEN])
{
    memcpy(mp->dh_peer_pub, peer_dh, MSE_DH_KEY_LEN);

#ifdef P2PP_NO_OPENSSL
    (void)our_dh;
    return -1;
#else
    dh_generate_keypair(mp->dh_my_pub, mp->dh_secret);
    memcpy(our_dh, mp->dh_my_pub, MSE_DH_KEY_LEN);

    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_bin2bn(MSE_DH_P, MSE_DH_KEY_LEN, NULL);
    BIGNUM *pub = BN_bin2bn(peer_dh, MSE_DH_KEY_LEN, NULL);
    BIGNUM *priv = BN_bin2bn(mp->dh_secret, MSE_DH_KEY_LEN, NULL);
    BIGNUM *shared = BN_new();

    BN_mod_exp(shared, pub, priv, p, ctx);

    uint8_t shared_bytes[MSE_DH_KEY_LEN];
    memset(shared_bytes, 0, MSE_DH_KEY_LEN);
    int slen = BN_num_bytes(shared);
    BN_bn2bin(shared, shared_bytes + (MSE_DH_KEY_LEN - slen));

    memcpy(mp->dh_shared, shared_bytes, MSE_DH_KEY_LEN);
    p2pp_sha1(shared_bytes, MSE_DH_KEY_LEN, mp->int_key);

    BN_free(shared);
    BN_free(priv);
    BN_free(pub);
    BN_free(p);
    BN_CTX_free(ctx);

    mse_rc4_init(&mp->rc4_recv, mp->int_key, 5);
    mse_rc4_init(&mp->rc4_send, mp->int_key, 5);

    mp->stage = 1;
    P2PP_DEBUG("MSE DH complete, int_key=%02x%02x%02x%02x%02x",
               mp->int_key[0], mp->int_key[1], mp->int_key[2],
               mp->int_key[3], mp->int_key[4]);
    return 0;
#endif
}

int mse_peer_find_infohash(p2pp_mse_peer_t *mp,
                           const uint8_t *enc, size_t len,
                           uint8_t infohash_out[MSE_INFOHASH_LEN])
{
    uint8_t work[552];
    size_t work_len = len > sizeof(work) ? sizeof(work) : len;
    memcpy(work, enc, work_len);

    mse_rc4_t rc4;
    memcpy(&rc4, &mp->rc4_recv, sizeof(rc4));
    mse_rc4_crypt(&rc4, work, work_len);

    for (size_t pad = 0; pad <= 512; pad++) {
        if (20 + 20 + pad > work_len) break;

        uint8_t hash_input[512 + MSE_DH_KEY_LEN + MSE_DH_KEY_LEN];
        size_t hash_len = 0;

        uint8_t pad_buf[512];
        memset(pad_buf, 0, pad);
        memcpy(hash_input, pad_buf, pad);
        hash_len += pad;

        memcpy(hash_input + hash_len, mp->dh_shared, MSE_DH_KEY_LEN);
        hash_len += MSE_DH_KEY_LEN;

        memcpy(hash_input + hash_len, mp->dh_peer_pub, MSE_DH_KEY_LEN);
        hash_len += MSE_DH_KEY_LEN;

        uint8_t sha1_out[20];
        p2pp_sha1(hash_input, hash_len, sha1_out);

        uint8_t candidate[20];
        for (int i = 0; i < 20; i++)
            candidate[i] = work[i] ^ sha1_out[i];

        if (memcmp(candidate, work + 20, 20) == 0) {
            memcpy(infohash_out, candidate, MSE_INFOHASH_LEN);
            P2PP_INFO("MSE infohash found: %02x%02x%02x%02x..",
                      candidate[0], candidate[1], candidate[2], candidate[3]);
            return 0;
        }
    }

    P2PP_ERROR("MSE: could not find infohash in encrypted block");
    return -1;
}

void mse_peer_derive_final_keys(p2pp_mse_peer_t *mp,
                                const uint8_t infohash[MSE_INFOHASH_LEN])
{
    uint8_t combined[20 + MSE_INFOHASH_LEN];
    memcpy(combined, mp->int_key, 20);
    memcpy(combined + 20, infohash, MSE_INFOHASH_LEN);

    uint8_t hash[20];
    p2pp_sha1(combined, sizeof(combined), hash);
    mse_rc4_init(&mp->rc4_recv, hash, 5);
    mse_rc4_init(&mp->rc4_send, hash, 5);

    mp->recv_final = 1;
    mp->send_final = 1;

    P2PP_DEBUG("MSE final keys derived: %02x%02x%02x%02x%02x",
               hash[0], hash[1], hash[2], hash[3], hash[4]);
}

void mse_init(p2pp_mse_state_t *state)
{
    memset(state, 0, sizeof(*state));
    state->initialized = 0;
}

int mse_generate_keypair(p2pp_mse_state_t *state)
{
    crypto_kx_keypair(state->dh_my_pub, state->dh_secret);
    state->initialized = 1;
    return 0;
}

int mse_handshake_send(p2pp_mse_state_t *state,
                       uint8_t *buf, size_t *len,
                       const uint8_t infohash[20])
{
    if (!state->initialized) {
        mse_generate_keypair(state);
    }

    memcpy(buf, state->dh_my_pub, 32);
    size_t offset = 32;

    *len = offset;
    return 0;
}

int mse_handshake_recv(p2pp_mse_state_t *state,
                       const uint8_t *buf, size_t len,
                       uint8_t infohash_out[20])
{
    if (len < 32) return -1;

    memcpy(state->dh_peer_pub, buf, 32);

    uint8_t shared_key[crypto_kx_SESSIONKEYBYTES];
    uint8_t rx_key[crypto_kx_SESSIONKEYBYTES];
    if (crypto_kx_client_session_keys(rx_key, shared_key,
                                       state->dh_my_pub,
                                       state->dh_secret,
                                       state->dh_peer_pub) != 0) {
        return -1;
    }

    crypto_generichash_state h;
    crypto_generichash_init(&h, NULL, 0, 64);
    crypto_generichash_update(&h, shared_key, sizeof(shared_key));
    uint8_t hash[64];
    crypto_generichash_final(&h, hash, sizeof(hash));
    memcpy(state->rc4_send_key, hash, 64);

    crypto_generichash_init(&h, NULL, 0, 64);
    crypto_generichash_update(&h, shared_key, sizeof(shared_key));
    crypto_generichash_update(&h, shared_key, sizeof(shared_key));
    crypto_generichash_final(&h, hash, sizeof(hash));
    memcpy(state->rc4_recv_key, hash, sizeof(hash));

    return 0;
}

void mse_derive_keys(p2pp_mse_state_t *state, const uint8_t infohash[20])
{
    crypto_generichash_state h;
    uint8_t combined[32 + 20];
    memcpy(combined, state->dh_secret, 32);
    memcpy(combined + 32, infohash, 20);

    crypto_generichash_init(&h, NULL, 0, 64);
    crypto_generichash_update(&h, combined, sizeof(combined));
    uint8_t hash[64];
    crypto_generichash_final(&h, hash, sizeof(hash));
    memcpy(state->rc4_send_key, hash, 64);

    crypto_generichash_init(&h, NULL, 0, 64);
    crypto_generichash_update(&h, combined, sizeof(combined));
    crypto_generichash_update(&h, combined, sizeof(combined));
    crypto_generichash_final(&h, hash, sizeof(hash));
    memcpy(state->rc4_recv_key, hash, 64);
}

int mse_encrypt_inplace(uint8_t *data, size_t len,
                        p2pp_mse_state_t *state, int send)
{
    mse_rc4_t rc;
    const uint8_t *key = send ? state->rc4_send_key : state->rc4_recv_key;
    rc4_init(&rc, key, 64);
    rc4_crypt(&rc, data, len);
    return 0;
}
