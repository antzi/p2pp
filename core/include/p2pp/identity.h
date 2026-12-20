#ifndef P2PP_IDENTITY_H
#define P2PP_IDENTITY_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Algorithm identifiers (Phase 7.6 algorithm-agile formats). */
#define P2PP_ALG_ED25519 "ed25519"
#define P2PP_ALG_X25519  "x25519"

/* Validity defaults and limits (seconds). */
#define P2PP_DEVICE_CERT_DEFAULT_LIFETIME (540ULL * 86400ULL) /* ~18 months */
#define P2PP_DEVICE_CERT_MAX_LIFETIME     (2ULL * 365ULL * 86400ULL)
#define P2PP_ROOT_KEY_DEFAULT_LIFETIME    (5ULL * 365ULL * 86400ULL)
#define P2PP_ROOT_KEY_MAX_LIFETIME        (10ULL * 365ULL * 86400ULL)
#define P2PP_CLOCK_SKEW_SECONDS           300ULL
#define P2PP_MAX_ROOT_CHAIN               16

typedef struct {
    char root_alg[16];
    uint8_t root_pk[32];
    char device_alg[16];
    uint8_t device_pk[32];
    char enc_alg[16];
    uint8_t enc_pk[32];
    char name[128];
    char kind[32];
    char capabilities[128]; /* sorted comma-separated capability names */
    uint64_t issued_at;
    uint64_t expires_at;
    char serial[64];        /* hex */
    uint8_t sig[64];        /* root signature */
} p2pp_device_cert_t;

typedef struct {
    uint8_t identity_pk[32]; /* stable person identity (genesis root pk) */
    uint64_t seq;
    char prev_root_alg[16];
    uint8_t prev_root_pk[32];
    char new_root_alg[16];
    uint8_t new_root_pk[32];
    uint64_t issued_at;
    uint64_t effective_at;
    uint64_t new_not_after;
    uint64_t old_retire_at;
    char reason[32];
    uint8_t old_sig[64];
    uint8_t new_sig[64];
} p2pp_root_rotation_t;

typedef struct {
    uint8_t identity_pk[32];
    uint64_t genesis_not_after;
    p2pp_root_rotation_t rotations[P2PP_MAX_ROOT_CHAIN];
    size_t count;
} p2pp_root_chain_t;

typedef struct {
    uint8_t identity_pk[32];
    uint64_t seq;
    char prev_root_alg[16];
    uint8_t prev_root_pk[32];
    char new_root_alg[16];
    uint8_t new_root_pk[32];
    uint8_t chain_hash[32];
    uint8_t witness_identity[32];
    char witness_root_alg[16];
    uint8_t witness_root_pk[32];
    uint64_t issued_at;
    uint8_t sig[64];
} p2pp_rotation_witness_t;

/* Key / encoding helpers. */
void p2pp_identity_pk_from_seed(const uint8_t seed[32], uint8_t pk[32]);
int p2pp_identity_alg_is_signing(const char *alg);
int p2pp_identity_alg_is_encryption(const char *alg);
int p2pp_sha256_hex(const void *data, size_t len, char out_hex[65]);
int p2pp_identity_key_id_hex(const char *alg, const uint8_t *pk, size_t pk_len,
                             char out_hex[65]);
int p2pp_hex_to_bytes(const char *hex, uint8_t *out, size_t bytes);
void p2pp_bytes_to_hex(const uint8_t *data, size_t len, char *out_hex);
char *p2pp_base64url_encode(const uint8_t *data, size_t len);
int p2pp_base64url_decode(const char *text, uint8_t **out, size_t *out_len);

/* Device certificates. */
int p2pp_device_cert_make_primary(p2pp_device_cert_t *cert,
                                  const uint8_t sk[64],
                                  const char *name, uint64_t now);
int p2pp_device_cert_sign(p2pp_device_cert_t *cert, const uint8_t root_sk[64]);
int p2pp_device_cert_verify(const p2pp_device_cert_t *cert, uint64_t now,
                            uint64_t skew_seconds, const char **reason);
int p2pp_device_cert_has_capability(const p2pp_device_cert_t *cert,
                                    const char *capability);
char *p2pp_device_cert_to_token(const p2pp_device_cert_t *cert);
int p2pp_device_cert_from_token(const char *token, p2pp_device_cert_t *out);
int p2pp_device_cert_token_hash_hex(const char *token, char out_hex[65]);

/* Root key rotation and chains. */
int p2pp_root_rotation_sign(p2pp_root_rotation_t *rotation,
                            const uint8_t prev_sk[64],
                            const uint8_t new_sk[64]);
int p2pp_root_rotation_verify(const p2pp_root_rotation_t *rotation,
                              const char **reason);
char *p2pp_root_rotation_to_token(const p2pp_root_rotation_t *rotation);
int p2pp_root_rotation_from_token(const char *token,
                                  p2pp_root_rotation_t *out);

void p2pp_root_chain_init(p2pp_root_chain_t *chain,
                          const uint8_t identity_pk[32],
                          uint64_t genesis_not_after);
int p2pp_root_chain_apply(p2pp_root_chain_t *chain,
                          const p2pp_root_rotation_t *rotation,
                          const char **reason);
int p2pp_root_chain_apply_token(p2pp_root_chain_t *chain, const char *token,
                                const char **reason);
int p2pp_root_chain_current(const p2pp_root_chain_t *chain, uint64_t now,
                            uint64_t skew_seconds, uint8_t out_root_pk[32],
                            char out_root_alg[16], uint64_t *out_not_after,
                            const char **reason);
/* Build/verify a chain from rotation tokens starting at identity_pk. */
int p2pp_root_chain_from_tokens(const uint8_t identity_pk[32],
                                uint64_t genesis_not_after,
                                const char *const *tokens, size_t token_count,
                                uint64_t now, uint64_t skew_seconds,
                                p2pp_root_chain_t *out_chain,
                                const char **reason);

/* Rotation witnesses. */
int p2pp_rotation_witness_create(p2pp_rotation_witness_t *witness,
                                 const p2pp_root_rotation_t *rotation,
                                 const uint8_t witness_identity_pk[32],
                                 const uint8_t witness_root_sk[64],
                                 uint64_t issued_at);
int p2pp_rotation_witness_verify(const p2pp_rotation_witness_t *witness,
                                 const p2pp_root_rotation_t *rotation,
                                 uint64_t now, uint64_t skew_seconds,
                                 const char **reason);
char *p2pp_rotation_witness_to_token(const p2pp_rotation_witness_t *witness);
int p2pp_rotation_witness_from_token(const char *token,
                                     p2pp_rotation_witness_t *out);

/* Cross-person endorsements (web of trust, peeria-endorsement-v1). */
#define P2PP_ENDORSEMENT_MAX_CLAIMS 16

typedef struct {
    char type[64];
    char value[256];
} p2pp_endorsement_claim_t;

typedef struct {
    uint8_t endorser_identity[32];
    char endorser_root_alg[16];
    uint8_t endorser_root_pk[32];
    uint8_t subject_identity[32];
    char subject_root_alg[16];
    uint8_t subject_root_pk[32];
    uint64_t subject_chain_seq;
    uint64_t issued_at;
    uint64_t expires_at; /* 0 = no expiry */
    char visibility[16]; /* public | contacts */
    char note[512];
    p2pp_endorsement_claim_t claims[P2PP_ENDORSEMENT_MAX_CLAIMS];
    size_t claim_count;
    char root_chain_tokens[P2PP_MAX_ROOT_CHAIN][1024];
    size_t root_chain_count;
    char cert_token[1024]; /* empty = root-signed; otherwise device cert */
    char signer_alg[16];
    uint8_t sig[64];
    char id[65]; /* content id: sha256 of canonical signing bytes */
} p2pp_endorsement_t;

typedef struct {
    char endorsement_id[65];
    uint8_t endorser_identity[32];
    char endorser_root_alg[16];
    uint8_t endorser_root_pk[32];
    uint8_t subject_identity[32];
    uint64_t issued_at;
    char reason[256];
    char root_chain_tokens[P2PP_MAX_ROOT_CHAIN][1024];
    size_t root_chain_count;
    char cert_token[1024];
    char signer_alg[16];
    uint8_t sig[64];
} p2pp_endorsement_withdrawal_t;

int p2pp_endorsement_signing_bytes(const p2pp_endorsement_t *e,
                                   char **out, size_t *out_len);
char *p2pp_endorsement_token_with_sig(const p2pp_endorsement_t *e,
                                      const uint8_t sig[64]);
int p2pp_endorsement_from_token(const char *token, p2pp_endorsement_t *out);
int p2pp_endorsement_verify(const char *token, uint64_t now,
                            uint64_t skew_seconds, p2pp_endorsement_t *out,
                            const char **reason);

int p2pp_endorsement_withdrawal_signing_bytes(
    const p2pp_endorsement_withdrawal_t *w, char **out, size_t *out_len);
char *p2pp_endorsement_withdrawal_token_with_sig(
    const p2pp_endorsement_withdrawal_t *w, const uint8_t sig[64]);
int p2pp_endorsement_withdrawal_from_token(
    const char *token, p2pp_endorsement_withdrawal_t *out);
int p2pp_endorsement_withdrawal_verify(
    const char *token, uint64_t now, uint64_t skew_seconds,
    p2pp_endorsement_withdrawal_t *out, const char **reason);

/* Encrypted root recovery backup (peeria-identity-backup-v1). */
char *p2pp_identity_backup_export(const uint8_t seed[32],
                                  const char *passphrase);
int p2pp_identity_backup_import(const char *token, const char *passphrase,
                                uint8_t seed_out[32]);

/* Encrypted full identity recovery (peeria-identity-recovery-v1):
   encrypts the genesis identity seed and the current root seed together. */
char *p2pp_identity_recovery_export(const uint8_t identity_seed[32],
                                    const uint8_t root_seed[32],
                                    const char *passphrase);
int p2pp_identity_recovery_import(const char *token, const char *passphrase,
                                  uint8_t identity_seed_out[32],
                                  uint8_t root_seed_out[32]);

/* Generic signed envelopes (events/messages/profile v2). */
int p2pp_envelope_signing_bytes(const char *kind, const char *author_hex,
                                const char *root_hex, const char *cert_token,
                                const uint8_t *payload, size_t payload_len,
                                char **out, size_t *out_len);
int p2pp_envelope_verify(const char *kind, const char *author_hex,
                         const char *root_hex, const char *cert_token,
                         const uint8_t *payload, size_t payload_len,
                         const char *sig_alg, const char *sig_hex,
                         const char *required_capability,
                         uint64_t now, uint64_t skew_seconds,
                         const char **reason);
int p2pp_envelope_verify_chain(const char *kind, const char *author_hex,
                               const char *root_hex, const char *cert_token,
                               const char *const *root_chain_tokens,
                               size_t root_chain_count,
                               const uint8_t *payload, size_t payload_len,
                               const char *sig_alg, const char *sig_hex,
                               const char *required_capability,
                               uint64_t now, uint64_t skew_seconds,
                               const char **reason);

#ifdef __cplusplus
}
#endif

#endif
