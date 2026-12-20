#include "p2pp/identity.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sodium.h>

static void make_keypair(uint8_t pk[32], uint8_t sk[64], unsigned char fill)
{
    uint8_t seed[32];
    memset(seed, fill, sizeof(seed));
    crypto_sign_seed_keypair(pk, sk, seed);
    sodium_memzero(seed, sizeof(seed));
}

static void fill_device_cert(p2pp_device_cert_t *cert,
                             const uint8_t root_pk[32],
                             const uint8_t device_pk[32],
                             uint64_t now)
{
    memset(cert, 0, sizeof(*cert));
    snprintf(cert->root_alg, sizeof(cert->root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(cert->root_pk, root_pk, 32);
    snprintf(cert->device_alg, sizeof(cert->device_alg), "%s", P2PP_ALG_ED25519);
    memcpy(cert->device_pk, device_pk, 32);
    snprintf(cert->enc_alg, sizeof(cert->enc_alg), "%s", P2PP_ALG_X25519);
    assert(crypto_sign_ed25519_pk_to_curve25519(cert->enc_pk, device_pk) == 0);
    snprintf(cert->name, sizeof(cert->name), "%s", "Alice's phone");
    snprintf(cert->kind, sizeof(cert->kind), "%s", "mobile");
    snprintf(cert->capabilities, sizeof(cert->capabilities), "%s",
             "message,post,profile,react");
    cert->issued_at = now;
    cert->expires_at = now + P2PP_DEVICE_CERT_DEFAULT_LIFETIME;
    snprintf(cert->serial, sizeof(cert->serial), "%s", "0123456789abcdef0123456789abcdef");
}

static void test_device_certs(void)
{
    uint8_t root_pk[32], root_sk[64], dev_pk[32], dev_sk[64];
    make_keypair(root_pk, root_sk, 0x11);
    make_keypair(dev_pk, dev_sk, 0x22);
    const uint64_t now = 1800000000ULL;

    p2pp_device_cert_t primary;
    assert(p2pp_device_cert_make_primary(&primary, root_sk, "Primary", now) == 0);
    assert(p2pp_device_cert_verify(&primary, now, P2PP_CLOCK_SKEW_SECONDS, NULL));
    assert(p2pp_device_cert_has_capability(&primary, "post"));
    assert(!p2pp_device_cert_has_capability(&primary, "endorsement"));
    char *ptok = p2pp_device_cert_to_token(&primary);
    assert(ptok != NULL);
    p2pp_device_cert_t parsed;
    assert(p2pp_device_cert_from_token(ptok, &parsed) == 0);
    assert(memcmp(parsed.root_pk, root_pk, 32) == 0);
    assert(memcmp(parsed.device_pk, root_pk, 32) == 0);
    assert(parsed.expires_at == primary.expires_at);
    assert(p2pp_device_cert_verify(&parsed, now, P2PP_CLOCK_SKEW_SECONDS, NULL));
    free(ptok);

    p2pp_device_cert_t cert;
    fill_device_cert(&cert, root_pk, dev_pk, now);
    assert(p2pp_device_cert_sign(&cert, root_sk) == 0);
    assert(p2pp_device_cert_verify(&cert, now, P2PP_CLOCK_SKEW_SECONDS, NULL));
    char *tok = p2pp_device_cert_to_token(&cert);
    assert(tok != NULL);
    char hash1[65], hash2[65];
    assert(p2pp_device_cert_token_hash_hex(tok, hash1) == 0);
    assert(p2pp_device_cert_token_hash_hex(tok, hash2) == 0);
    assert(strcmp(hash1, hash2) == 0);
    assert(strlen(hash1) == 64);

    assert(p2pp_device_cert_from_token(tok, &parsed) == 0);
    assert(strcmp(parsed.name, "Alice's phone") == 0);
    assert(strcmp(parsed.kind, "mobile") == 0);
    assert(p2pp_device_cert_verify(&parsed, now, P2PP_CLOCK_SKEW_SECONDS, NULL));

    /* Tampered field fails signature verification. */
    p2pp_device_cert_t bad = parsed;
    snprintf(bad.name, sizeof(bad.name), "%s", "Mallory");
    const char *reason = NULL;
    assert(!p2pp_device_cert_verify(&bad, now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    assert(reason != NULL && strstr(reason, "signature") != NULL);

    /* Expired and overlong certificates fail. */
    assert(!p2pp_device_cert_verify(&parsed, now + P2PP_DEVICE_CERT_DEFAULT_LIFETIME + 1000,
                                    P2PP_CLOCK_SKEW_SECONDS, &reason));
    bad = parsed;
    bad.issued_at = now;
    bad.expires_at = now + P2PP_DEVICE_CERT_MAX_LIFETIME + 1;
    assert(p2pp_device_cert_sign(&bad, root_sk) == 0);
    assert(!p2pp_device_cert_verify(&bad, now + 1, 0, &reason));
    assert(reason != NULL && strstr(reason, "lifetime") != NULL);

    /* Unknown algorithm rejected. */
    bad = parsed;
    snprintf(bad.device_alg, sizeof(bad.device_alg), "%s", "dilithium9");
    assert(!p2pp_device_cert_verify(&bad, now, 0, &reason));

    /* Envelope signing / verification. */
    const char *kind = "message";
    const char *author_hex = "0000000000000000000000000000000000000000000000000000000000000000";
    char root_hex[65];
    p2pp_bytes_to_hex(root_pk, 32, root_hex);
    (void)author_hex;
    const char *payload = "{\"peeria_message\":1,\"text\":\"hello\"}";
    char *bytes = NULL;
    size_t bytes_len = 0;
    assert(p2pp_envelope_signing_bytes(kind, root_hex, root_hex, tok,
                                       (const uint8_t *)payload, strlen(payload),
                                       &bytes, &bytes_len) == 0);
    uint8_t sig[64];
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes, bytes_len,
                                dev_sk) == 0);
    char sig_hex[129];
    p2pp_bytes_to_hex(sig, 64, sig_hex);
    assert(p2pp_envelope_verify(kind, root_hex, root_hex, tok,
                                (const uint8_t *)payload, strlen(payload),
                                P2PP_ALG_ED25519, sig_hex, "message",
                                now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    assert(!p2pp_envelope_verify(kind, root_hex, root_hex, tok,
                                 (const uint8_t *)payload, strlen(payload),
                                 P2PP_ALG_ED25519, sig_hex, "endorse",
                                 now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    assert(!p2pp_envelope_verify(kind, root_hex, root_hex, tok,
                                 (const uint8_t *)"other", 5,
                                 P2PP_ALG_ED25519, sig_hex, "message",
                                 now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    free(bytes);

    /* Profile v2 envelope verification uses the same canonical helper. */
    const char *profile_kind = "profile";
    const char *profile_payload = "{\"name\":\"Alice\"}";
    assert(p2pp_envelope_signing_bytes(
               profile_kind, root_hex, root_hex, tok,
               (const uint8_t *)profile_payload, strlen(profile_payload),
               &bytes, &bytes_len) == 0);
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes,
                                bytes_len, dev_sk) == 0);
    p2pp_bytes_to_hex(sig, 64, sig_hex);
    assert(p2pp_envelope_verify(profile_kind, root_hex, root_hex, tok,
                                (const uint8_t *)profile_payload,
                                strlen(profile_payload),
                                P2PP_ALG_ED25519, sig_hex, "profile",
                                now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    assert(!p2pp_envelope_verify(profile_kind, root_hex, root_hex, tok,
                                 (const uint8_t *)profile_payload,
                                 strlen(profile_payload),
                                 P2PP_ALG_ED25519, sig_hex, "endorse",
                                 now, P2PP_CLOCK_SKEW_SECONDS, &reason));
    free(bytes);
    free(tok);

    char key_id[65];
    assert(p2pp_identity_key_id_hex(P2PP_ALG_ED25519, root_pk, 32, key_id) == 0);
    assert(strlen(key_id) == 64);
    char key_id2[65];
    assert(p2pp_identity_key_id_hex(P2PP_ALG_ED25519, root_pk, 32, key_id2) == 0);
    assert(strcmp(key_id, key_id2) == 0);
}

static void test_root_rotation_and_witness(void)
{
    uint8_t root1_pk[32], root1_sk[64], root2_pk[32], root2_sk[64];
    uint8_t root3_pk[32], root3_sk[64], witness_pk[32], witness_sk[64];
    make_keypair(root1_pk, root1_sk, 0x31);
    make_keypair(root2_pk, root2_sk, 0x32);
    make_keypair(root3_pk, root3_sk, 0x33);
    make_keypair(witness_pk, witness_sk, 0x44);
    const uint64_t now = 1800000000ULL;

    p2pp_root_rotation_t rot;
    memset(&rot, 0, sizeof(rot));
    memcpy(rot.identity_pk, root1_pk, 32);
    rot.seq = 1;
    snprintf(rot.prev_root_alg, sizeof(rot.prev_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot.prev_root_pk, root1_pk, 32);
    snprintf(rot.new_root_alg, sizeof(rot.new_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot.new_root_pk, root2_pk, 32);
    rot.issued_at = now;
    rot.effective_at = now + 60;
    rot.new_not_after = now + P2PP_ROOT_KEY_DEFAULT_LIFETIME;
    rot.old_retire_at = now + 60 + 90ULL * 86400ULL;
    snprintf(rot.reason, sizeof(rot.reason), "%s", "planned");
    assert(p2pp_root_rotation_verify(&rot, NULL) == 0); /* unsigned */
    assert(p2pp_root_rotation_sign(&rot, root1_sk, root2_sk) == 0);
    assert(p2pp_root_rotation_verify(&rot, NULL) == 1);

    char *tok = p2pp_root_rotation_to_token(&rot);
    assert(tok != NULL);
    p2pp_root_rotation_t parsed;
    assert(p2pp_root_rotation_from_token(tok, &parsed) == 0);
    assert(parsed.seq == 1);
    assert(memcmp(parsed.new_root_pk, root2_pk, 32) == 0);
    assert(p2pp_root_rotation_verify(&parsed, NULL) == 1);

    p2pp_root_rotation_t tampered = rot;
    tampered.new_root_pk[0] ^= 0x01;
    assert(!p2pp_root_rotation_verify(&tampered, NULL));

    /* Chain apply and current root selection. */
    p2pp_root_chain_t chain;
    p2pp_root_chain_init(&chain, root1_pk, now + P2PP_ROOT_KEY_DEFAULT_LIFETIME);
    assert(p2pp_root_chain_apply(&chain, &rot, NULL) == 0);
    assert(chain.count == 1);
    uint8_t cur_pk[32];
    char cur_alg[16];
    uint64_t cur_not_after = 0;
    const char *reason = NULL;
    assert(p2pp_root_chain_current(&chain, now + 120, P2PP_CLOCK_SKEW_SECONDS,
                                   cur_pk, cur_alg, &cur_not_after, &reason) == 0);
    assert(memcmp(cur_pk, root2_pk, 32) == 0);
    assert(strcmp(cur_alg, P2PP_ALG_ED25519) == 0);
    assert(cur_not_after == rot.new_not_after);
    /* Not yet effective before effective_at. */
    assert(p2pp_root_chain_current(&chain, now, 0, cur_pk, cur_alg, NULL, &reason) != 0);
    /* Expired current root rejected. */
    assert(p2pp_root_chain_current(&chain, rot.new_not_after + 3600,
                                   P2PP_CLOCK_SKEW_SECONDS,
                                   cur_pk, cur_alg, NULL, &reason) != 0);

    /* Replaying / conflicting same sequence rejected (rollback/fork). */
    assert(p2pp_root_chain_apply(&chain, &rot, &reason) != 0);
    assert(reason != NULL);
    assert(strstr(reason, "stale") != NULL ||
           strstr(reason, "conflicting") != NULL ||
           strstr(reason, "gap") != NULL);

    p2pp_root_chain_t chain2;
    p2pp_root_chain_init(&chain2, root1_pk, now + P2PP_ROOT_KEY_DEFAULT_LIFETIME);
    p2pp_root_rotation_t fork = rot;
    memcpy(fork.new_root_pk, root3_pk, 32);
    assert(p2pp_root_rotation_sign(&fork, root1_sk, root3_sk) == 0);
    assert(p2pp_root_chain_apply(&chain2, &fork, NULL) == 0);
    /* chain already has seq1; a different seq1 is a fork/rollback */
    assert(p2pp_root_chain_apply(&chain2, &rot, &reason) != 0);

    /* Sequence gap rejected and rotation after previous root expiry rejected. */
    p2pp_root_chain_t chain3;
    p2pp_root_chain_init(&chain3, root1_pk, now - 1);
    assert(p2pp_root_chain_apply(&chain3, &rot, &reason) != 0);
    assert(reason != NULL && strstr(reason, "expired") != NULL);
    p2pp_root_rotation_t rot2;
    memset(&rot2, 0, sizeof(rot2));
    memcpy(rot2.identity_pk, root1_pk, 32);
    rot2.seq = 3;
    snprintf(rot2.prev_root_alg, sizeof(rot2.prev_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot2.prev_root_pk, root2_pk, 32);
    snprintf(rot2.new_root_alg, sizeof(rot2.new_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot2.new_root_pk, root3_pk, 32);
    rot2.issued_at = now + 120;
    rot2.effective_at = now + 180;
    rot2.new_not_after = now + 1000;
    rot2.old_retire_at = now + 600;
    snprintf(rot2.reason, sizeof(rot2.reason), "%s", "planned");
    assert(p2pp_root_rotation_sign(&rot2, root2_sk, root3_sk) == 0);
    p2pp_root_chain_t chain4;
    p2pp_root_chain_init(&chain4, root1_pk, now + P2PP_ROOT_KEY_DEFAULT_LIFETIME);
    assert(p2pp_root_chain_apply(&chain4, &rot, NULL) == 0);
    assert(p2pp_root_chain_apply(&chain4, &rot2, &reason) != 0);

    /* Witness creation/verification. */
    p2pp_rotation_witness_t witness;
    assert(p2pp_rotation_witness_create(&witness, &rot, witness_pk,
                                        witness_sk, now + 10) == 0);
    assert(p2pp_rotation_witness_verify(&witness, &rot, now + 20,
                                        P2PP_CLOCK_SKEW_SECONDS, NULL));
    char *wtok = p2pp_rotation_witness_to_token(&witness);
    assert(wtok != NULL);
    p2pp_rotation_witness_t wparsed;
    assert(p2pp_rotation_witness_from_token(wtok, &wparsed) == 0);
    assert(p2pp_rotation_witness_verify(&wparsed, &rot, now + 20,
                                        P2PP_CLOCK_SKEW_SECONDS, NULL));
    p2pp_rotation_witness_t wbad = witness;
    wbad.sig[0] ^= 0x80;
    assert(!p2pp_rotation_witness_verify(&wbad, &rot, now + 20,
                                         P2PP_CLOCK_SKEW_SECONDS, NULL));
    p2pp_root_rotation_t other = rot;
    other.seq = 2;
    assert(!p2pp_rotation_witness_verify(&witness, &other, now + 20,
                                         P2PP_CLOCK_SKEW_SECONDS, NULL));

    free(wtok);
    free(tok);
}

static void test_identity_backup(void)
{
    uint8_t seed[32], restored[32];
    memset(seed, 0x5a, sizeof(seed));
    char *backup = p2pp_identity_backup_export(seed, "correct horse battery staple");
    assert(backup != NULL);
    assert(strncmp(backup, "peeria-identity-backup-v1.", 26) == 0);
    assert(p2pp_identity_backup_import(backup, "correct horse battery staple",
                                       restored) == 0);
    assert(memcmp(seed, restored, 32) == 0);
    assert(p2pp_identity_backup_import(backup, "wrong password", restored) != 0);
    /* Tamper one base64url character. */
    size_t len = strlen(backup);
    backup[len - 1] = (backup[len - 1] == 'A') ? 'B' : 'A';
    assert(p2pp_identity_backup_import(backup, "correct horse battery staple",
                                       restored) != 0);
    free(backup);
}

static void test_identity_recovery_backup(void)
{
    uint8_t identity_seed[32], root_seed[32], restored_id[32], restored_root[32];
    memset(identity_seed, 0x11, sizeof(identity_seed));
    memset(root_seed, 0x22, sizeof(root_seed));
    char *token = p2pp_identity_recovery_export(
        identity_seed, root_seed, "recovery passphrase");
    assert(token != NULL);
    assert(strncmp(token, "peeria-identity-recovery-v1.", 28) == 0);
    assert(p2pp_identity_recovery_import(token, "recovery passphrase",
                                         restored_id, restored_root) == 0);
    assert(memcmp(identity_seed, restored_id, 32) == 0);
    assert(memcmp(root_seed, restored_root, 32) == 0);
    assert(p2pp_identity_recovery_import(token, "wrong passphrase",
                                         restored_id, restored_root) != 0);
    size_t len = strlen(token);
    token[len - 1] = (token[len - 1] == 'A') ? 'B' : 'A';
    assert(p2pp_identity_recovery_import(token, "recovery passphrase",
                                         restored_id, restored_root) != 0);
    free(token);
}

int main(void)
{
    assert(sodium_init() >= 0);
    test_device_certs();
    test_root_rotation_and_witness();
    test_identity_backup();
    test_identity_recovery_backup();
    printf("test_device_identity: all tests passed\n");
    return 0;
}
