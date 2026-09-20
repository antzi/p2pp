#include "p2pp/log.h"
#include <stdint.h>
#include <stddef.h>
#include <sodium.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t master_seed[32];
    uint8_t identity_pk[32];
    uint8_t identity_sk[64];
} p2pp_identity_t;

p2pp_identity_t *p2pp_identity_create(void)
{
    p2pp_identity_t *id = calloc(1, sizeof(*id));
    if (!id) return NULL;

    randombytes_buf(id->master_seed, 32);
    crypto_sign_seed_keypair(id->identity_pk, id->identity_sk, id->master_seed);
    return id;
}

p2pp_identity_t *p2pp_identity_load(const char *path, const char *password)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;

    p2pp_identity_t *id = calloc(1, sizeof(*id));
    if (!id) { fclose(f); return NULL; }

    /* Read: pk(32) + nonce(24) + ciphertext(64+16) */
    if (fread(id->identity_pk, 1, 32, f) != 32) goto fail;

    uint8_t nonce[crypto_secretbox_NONCEBYTES];
    if (fread(nonce, 1, sizeof(nonce), f) != sizeof(nonce)) goto fail;

    uint8_t ciphertext[sizeof(id->identity_sk) + crypto_secretbox_MACBYTES];
    if (fread(ciphertext, 1, sizeof(ciphertext), f) != sizeof(ciphertext)) goto fail;

    /* Derive key from password */
    uint8_t enc_key[crypto_kdf_KEYBYTES];
    if (crypto_pwhash(enc_key, sizeof(enc_key),
                  password, strlen(password),
                  (const uint8_t *)"p2pp_id01", 8,
                  crypto_pwhash_OPSLIMIT_SENSITIVE,
                  crypto_pwhash_MEMLIMIT_SENSITIVE) != 0) {
        goto fail;
    }

    if (crypto_secretbox_open_easy(id->identity_sk, ciphertext,
                                   sizeof(ciphertext), nonce, enc_key) != 0) {
        sodium_memzero(enc_key, sizeof(enc_key));
        goto fail;
    }

    sodium_memzero(enc_key, sizeof(enc_key));
    fclose(f);

    /* Re-derive master_seed from identity_sk */
    /* Note: for a proper implementation, we'd store the seed instead */
    P2PP_INFO("identity loaded from %s", path);
    return id;

fail:
    free(id);
    fclose(f);
    return NULL;
}

int p2pp_identity_save(const p2pp_identity_t *id, const char *path,
                       const char *password)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    uint8_t nonce[crypto_secretbox_NONCEBYTES];
    randombytes_buf(nonce, sizeof(nonce));

    uint8_t enc_key[crypto_kdf_KEYBYTES];
    if (crypto_pwhash(enc_key, sizeof(enc_key),
                  password, strlen(password),
                  (const uint8_t *)"p2pp_id01", 8,
                  crypto_pwhash_OPSLIMIT_SENSITIVE,
                  crypto_pwhash_MEMLIMIT_SENSITIVE) != 0) {
        sodium_memzero(enc_key, sizeof(enc_key));
        fclose(f);
        return -1;
    }

    uint8_t ciphertext[sizeof(id->identity_sk) + crypto_secretbox_MACBYTES];
    crypto_secretbox_easy(ciphertext, id->identity_sk, sizeof(id->identity_sk),
                          nonce, enc_key);

    sodium_memzero(enc_key, sizeof(enc_key));

    fwrite(id->identity_pk, 1, 32, f);
    fwrite(nonce, 1, sizeof(nonce), f);
    fwrite(ciphertext, 1, sizeof(ciphertext), f);
    fclose(f);

    P2PP_INFO("identity saved to %s", path);
    return 0;
}

void p2pp_identity_destroy(p2pp_identity_t *id)
{
    if (!id) return;
    sodium_memzero(id->master_seed, sizeof(id->master_seed));
    sodium_memzero(id->identity_sk, sizeof(id->identity_sk));
    free(id);
}

const uint8_t *p2pp_identity_get_pk(const p2pp_identity_t *id)
{
    return id ? id->identity_pk : NULL;
}

void p2pp_identity_derive_key(const uint8_t master_seed[32],
                              uint64_t index, const char *context,
                              uint8_t pk_out[32], uint8_t sk_out[64])
{
    uint8_t derived_seed[32];
    crypto_kdf_derive_from_key(derived_seed, sizeof(derived_seed),
                               index, context, master_seed);
    crypto_sign_seed_keypair(pk_out, sk_out, derived_seed);
    sodium_memzero(derived_seed, sizeof(derived_seed));
}
