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

static void make_endorsement(p2pp_endorsement_t *e,
                             const uint8_t endorser_pk[32],
                             const uint8_t endorser_root_pk[32],
                             const uint8_t subject_pk[32],
                             uint64_t now)
{
    memset(e, 0, sizeof(*e));
    memcpy(e->endorser_identity, endorser_pk, 32);
    snprintf(e->endorser_root_alg, sizeof(e->endorser_root_alg), "%s",
             P2PP_ALG_ED25519);
    memcpy(e->endorser_root_pk, endorser_root_pk, 32);
    memcpy(e->subject_identity, subject_pk, 32);
    snprintf(e->subject_root_alg, sizeof(e->subject_root_alg), "%s",
             P2PP_ALG_ED25519);
    memcpy(e->subject_root_pk, subject_pk, 32);
    e->subject_chain_seq = 0;
    e->issued_at = now;
    e->expires_at = now + 730ULL * 86400ULL;
    snprintf(e->visibility, sizeof(e->visibility), "%s", "public");
    snprintf(e->note, sizeof(e->note), "%s", "verified in person");
    e->claim_count = 3;
    snprintf(e->claims[0].type, sizeof(e->claims[0].type), "%s",
             "identity_verified");
    snprintf(e->claims[1].type, sizeof(e->claims[1].type), "%s", "name");
    snprintf(e->claims[1].value, sizeof(e->claims[1].value), "%s", "Alice");
    snprintf(e->claims[2].type, sizeof(e->claims[2].type), "%s",
             "custom.community");
    snprintf(e->claims[2].value, sizeof(e->claims[2].value), "%s", "member");
    snprintf(e->signer_alg, sizeof(e->signer_alg), "%s", P2PP_ALG_ED25519);
}

static char *sign_root_endorsement(p2pp_endorsement_t *e, const uint8_t root_sk[64])
{
    char *bytes = NULL;
    size_t bytes_len = 0;
    assert(p2pp_endorsement_signing_bytes(e, &bytes, &bytes_len) == 0);
    uint8_t sig[64];
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes,
                                bytes_len, root_sk) == 0);
    memcpy(e->sig, sig, 64);
    char *tok = p2pp_endorsement_token_with_sig(e, sig);
    free(bytes);
    return tok;
}

static void test_root_endorsement_and_withdrawal(void)
{
    uint8_t alice_pk[32], alice_sk[64], bob_pk[32], bob_sk[64], carol_pk[32];
    make_keypair(alice_pk, alice_sk, 0x11);
    make_keypair(bob_pk, bob_sk, 0x22);
    uint8_t carol_sk[64];
    make_keypair(carol_pk, carol_sk, 0x33);
    (void)alice_sk;
    (void)carol_pk;
    (void)carol_sk;
    const uint64_t now = 1800000000ULL;

    p2pp_endorsement_t e;
    make_endorsement(&e, bob_pk, bob_pk, alice_pk, now);
    char *tok = sign_root_endorsement(&e, bob_sk);
    assert(tok != NULL);
    assert(strncmp(tok, "peeria-endorsement-v1.", strlen("peeria-endorsement-v1.")) == 0);

    p2pp_endorsement_t parsed;
    p2pp_endorsement_t verified;
    assert(p2pp_endorsement_from_token(tok, &parsed) == 0);
    assert(strlen(parsed.id) == 64);
    assert(parsed.claim_count == 3);
    assert(strcmp(parsed.claims[1].type, "name") == 0);
    assert(strcmp(parsed.claims[1].value, "Alice") == 0);
    assert(memcmp(parsed.endorser_identity, bob_pk, 32) == 0);
    assert(memcmp(parsed.subject_identity, alice_pk, 32) == 0);
    char id[65];
    snprintf(id, sizeof(id), "%s", parsed.id);
    const char *reason = NULL;
    assert(p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                   &verified, &reason));
    assert(strcmp(verified.id, id) == 0);

    /* Deterministic content id. */
    char *tok2 = sign_root_endorsement(&e, bob_sk);
    assert(tok2 != NULL);
    p2pp_endorsement_t parsed2;
    assert(p2pp_endorsement_from_token(tok2, &parsed2) == 0);
    assert(strcmp(parsed.id, parsed2.id) == 0);
    free(tok2);

    /* Tampering and expiry/future checks. */
    tok[strlen(tok) - 1] = (tok[strlen(tok) - 1] == 'A') ? 'B' : 'A';
    assert(!p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                    NULL, &reason));
    free(tok);
    tok = sign_root_endorsement(&e, bob_sk);
    assert(tok != NULL);
    assert(!p2pp_endorsement_verify(tok, now + 731ULL * 86400ULL,
                                    P2PP_CLOCK_SKEW_SECONDS, NULL, &reason));
    assert(reason != NULL);
    assert(!p2pp_endorsement_verify(tok, now - 60, 0, NULL, &reason));
    free(tok);

    /* Self-endorsement is rejected. */
    make_endorsement(&e, alice_pk, alice_pk, alice_pk, now);
    tok = sign_root_endorsement(&e, alice_sk);
    assert(tok != NULL);
    assert(!p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                    NULL, &reason));
    free(tok);

    /* Missing root authority with a root mismatch fails. */
    make_endorsement(&e, bob_pk, carol_pk, alice_pk, now);
    tok = sign_root_endorsement(&e, bob_sk);
    assert(tok != NULL);
    assert(!p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                    NULL, &reason));
    free(tok);

    /* Valid withdrawal. */
    p2pp_endorsement_withdrawal_t w;
    memset(&w, 0, sizeof(w));
    snprintf(w.endorsement_id, sizeof(w.endorsement_id), "%s", id);
    memcpy(w.endorser_identity, bob_pk, 32);
    snprintf(w.endorser_root_alg, sizeof(w.endorser_root_alg), "%s",
             P2PP_ALG_ED25519);
    memcpy(w.endorser_root_pk, bob_pk, 32);
    memcpy(w.subject_identity, alice_pk, 32);
    w.issued_at = now + 30;
    snprintf(w.reason, sizeof(w.reason), "%s", "changed mind");
    snprintf(w.signer_alg, sizeof(w.signer_alg), "%s", P2PP_ALG_ED25519);
    char *bytes = NULL;
    size_t bytes_len = 0;
    assert(p2pp_endorsement_withdrawal_signing_bytes(&w, &bytes, &bytes_len) == 0);
    uint8_t sig[64];
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes,
                                bytes_len, bob_sk) == 0);
    memcpy(w.sig, sig, 64);
    char *wtok = p2pp_endorsement_withdrawal_token_with_sig(&w, sig);
    free(bytes);
    assert(wtok != NULL);
    assert(strncmp(wtok, "peeria-endorsement-withdrawal-v1.", strlen("peeria-endorsement-withdrawal-v1.")) == 0);
    p2pp_endorsement_withdrawal_t wparsed;
    p2pp_endorsement_withdrawal_t wverified;
    assert(p2pp_endorsement_withdrawal_from_token(wtok, &wparsed) == 0);
    assert(strcmp(wparsed.endorsement_id, id) == 0);
    assert(p2pp_endorsement_withdrawal_verify(
        wtok, now + 40, P2PP_CLOCK_SKEW_SECONDS, &wverified, &reason));
    wtok[strlen(wtok) - 1] = (wtok[strlen(wtok) - 1] == 'A') ? 'B' : 'A';
    assert(!p2pp_endorsement_withdrawal_verify(
        wtok, now + 40, P2PP_CLOCK_SKEW_SECONDS, NULL, &reason));
    free(wtok);
}

static void test_device_endorsement_capability(void)
{
    uint8_t alice_pk[32], alice_sk[64], bob_pk[32], bob_sk[64];
    uint8_t dev_pk[32], dev_sk[64];
    make_keypair(alice_pk, alice_sk, 0x41);
    make_keypair(bob_pk, bob_sk, 0x42);
    make_keypair(dev_pk, dev_sk, 0x43);
    (void)alice_sk;
    const uint64_t now = 1800000000ULL;

    p2pp_device_cert_t cert;
    memset(&cert, 0, sizeof(cert));
    snprintf(cert.root_alg, sizeof(cert.root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(cert.root_pk, bob_pk, 32);
    snprintf(cert.device_alg, sizeof(cert.device_alg), "%s", P2PP_ALG_ED25519);
    memcpy(cert.device_pk, dev_pk, 32);
    snprintf(cert.enc_alg, sizeof(cert.enc_alg), "%s", P2PP_ALG_X25519);
    assert(crypto_sign_ed25519_pk_to_curve25519(cert.enc_pk, dev_pk) == 0);
    snprintf(cert.name, sizeof(cert.name), "%s", "Bob phone");
    snprintf(cert.kind, sizeof(cert.kind), "%s", "mobile");
    snprintf(cert.capabilities, sizeof(cert.capabilities), "%s",
             "message,post,react");
    cert.issued_at = now;
    cert.expires_at = now + P2PP_DEVICE_CERT_DEFAULT_LIFETIME;
    snprintf(cert.serial, sizeof(cert.serial), "%s",
             "fedcba9876543210fedcba9876543210");
    assert(p2pp_device_cert_sign(&cert, bob_sk) == 0);
    char *cert_tok = p2pp_device_cert_to_token(&cert);
    assert(cert_tok != NULL);

    p2pp_endorsement_t e;
    make_endorsement(&e, bob_pk, bob_pk, alice_pk, now);
    snprintf(e.cert_token, sizeof(e.cert_token), "%s", cert_tok);
    char *bytes = NULL;
    size_t bytes_len = 0;
    assert(p2pp_endorsement_signing_bytes(&e, &bytes, &bytes_len) == 0);
    uint8_t sig[64];
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes,
                                bytes_len, dev_sk) == 0);
    memcpy(e.sig, sig, 64);
    char *tok = p2pp_endorsement_token_with_sig(&e, sig);
    free(bytes);
    assert(tok != NULL);
    const char *reason = NULL;
    assert(!p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                    NULL, &reason));
    assert(reason != NULL && strstr(reason, "capability") != NULL);
    free(tok);

    /* Grant endorse capability -> accepted. */
    snprintf(cert.capabilities, sizeof(cert.capabilities), "%s",
             "endorse,message,post,react");
    assert(p2pp_device_cert_sign(&cert, bob_sk) == 0);
    free(cert_tok);
    cert_tok = p2pp_device_cert_to_token(&cert);
    assert(cert_tok != NULL);
    snprintf(e.cert_token, sizeof(e.cert_token), "%s", cert_tok);
    bytes = NULL;
    bytes_len = 0;
    assert(p2pp_endorsement_signing_bytes(&e, &bytes, &bytes_len) == 0);
    assert(crypto_sign_detached(sig, NULL, (const unsigned char *)bytes,
                                bytes_len, dev_sk) == 0);
    memcpy(e.sig, sig, 64);
    tok = p2pp_endorsement_token_with_sig(&e, sig);
    free(bytes);
    assert(tok != NULL);
    p2pp_endorsement_t verified;
    assert(p2pp_endorsement_verify(tok, now + 10, P2PP_CLOCK_SKEW_SECONDS,
                                   &verified, &reason));
    assert(strcmp(verified.cert_token, cert_tok) == 0);
    free(tok);
    free(cert_tok);
}

int main(void)
{
    assert(sodium_init() >= 0);
    test_root_endorsement_and_withdrawal();
    test_device_endorsement_capability();
    printf("test_endorsement: all tests passed\n");
    return 0;
}
