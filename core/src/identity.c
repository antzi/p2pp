#include "p2pp/identity.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sodium.h>

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} idbuf_t;

static void set_reason(const char **reason, const char *msg)
{
    if (reason) *reason = msg;
}

static void buf_free(idbuf_t *b)
{
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_append(idbuf_t *b, const void *data, size_t len)
{
    if (len == 0) return 0;
    if (b->len + len > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 512;
        while (ncap < b->len + len) ncap *= 2;
        unsigned char *nd = realloc(b->data, ncap);
        if (!nd) return -1;
        b->data = nd;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return 0;
}

static int buf_str(idbuf_t *b, const char *s)
{
    return buf_append(b, s, s ? strlen(s) : 0);
}

static int buf_field(idbuf_t *b, const void *data, size_t len)
{
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "%zu:", len);
    if (n <= 0 || (size_t)n >= sizeof(hdr)) return -1;
    if (buf_append(b, hdr, (size_t)n) != 0) return -1;
    if (buf_append(b, data, len) != 0) return -1;
    return buf_append(b, "\n", 1);
}

static int buf_field_str(idbuf_t *b, const char *s)
{
    return buf_field(b, s ? s : "", s ? strlen(s) : 0);
}

static int buf_field_u64(idbuf_t *b, uint64_t v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)v);
    if (n <= 0) return -1;
    return buf_field(b, tmp, (size_t)n);
}

static int take_field(const unsigned char *buf, size_t len, size_t *pos,
                      const unsigned char **out, size_t *out_len)
{
    size_t p = *pos;
    if (p >= len) return -1;
    size_t v = 0;
    int digits = 0;
    while (p < len && buf[p] >= '0' && buf[p] <= '9') {
        if (v > 1024 * 1024) return -1;
        v = v * 10 + (size_t)(buf[p] - '0');
        p++;
        digits++;
    }
    if (!digits || p >= len || buf[p] != ':') return -1;
    p++;
    if (v > len - p) return -1;
    *out = buf + p;
    *out_len = v;
    p += v;
    if (p >= len || buf[p] != '\n') return -1;
    p++;
    *pos = p;
    return 0;
}

static int field_to_cstr(const unsigned char *data, size_t len,
                         char *out, size_t cap)
{
    if (len >= cap) return -1;
    memcpy(out, data, len);
    out[len] = '\0';
    return 0;
}

static int parse_u64_field(const unsigned char *data, size_t len, uint64_t *out)
{
    if (len == 0 || len > 20) return -1;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        if (data[i] < '0' || data[i] > '9') return -1;
        uint64_t d = (uint64_t)(data[i] - '0');
        if (v > (UINT64_MAX - d) / 10) return -1;
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

static int cstr_bounded_len(const char *s, size_t cap, size_t *out_len)
{
    if (!s) return -1;
    for (size_t i = 0; i < cap; i++) {
        if (s[i] == '\0') {
            if (out_len) *out_len = i;
            return 0;
        }
    }
    return -1;
}

static int is_hex_str_len(const char *s, size_t len)
{
    if (len == 0) return 0;
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)s[i])) return 0;
    }
    return 1;
}

static int safe_printable_len(const char *s, size_t cap, size_t *out_len,
                              int allow_utf8)
{
    size_t len = 0;
    if (cstr_bounded_len(s, cap, &len) != 0 || len == 0) return -1;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return -1;
        if (!allow_utf8 && c >= 0x80) return -1;
    }
    if (out_len) *out_len = len;
    return 0;
}

void p2pp_bytes_to_hex(const uint8_t *data, size_t len, char *out_hex)
{
    static const char hex[] = "0123456789abcdef";
    if (!out_hex) return;
    for (size_t i = 0; i < len; i++) {
        out_hex[i * 2] = hex[data[i] >> 4];
        out_hex[i * 2 + 1] = hex[data[i] & 0x0F];
    }
    out_hex[len * 2] = '\0';
}

int p2pp_hex_to_bytes(const char *hex, uint8_t *out, size_t bytes)
{
    if (!hex || !out) return -1;
    if (strlen(hex) != bytes * 2) return -1;
    for (size_t i = 0; i < bytes; i++) {
        int hi = -1, lo = -1;
        char a = hex[i * 2], b = hex[i * 2 + 1];
        if (a >= '0' && a <= '9') hi = a - '0';
        else if (a >= 'a' && a <= 'f') hi = a - 'a' + 10;
        else if (a >= 'A' && a <= 'F') hi = a - 'A' + 10;
        if (b >= '0' && b <= '9') lo = b - '0';
        else if (b >= 'a' && b <= 'f') lo = b - 'a' + 10;
        else if (b >= 'A' && b <= 'F') lo = b - 'A' + 10;
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

void p2pp_identity_pk_from_seed(const uint8_t seed[32], uint8_t pk[32])
{
    uint8_t sk[64];
    if (sodium_init() < 0) {
        memset(pk, 0, 32);
        return;
    }
    crypto_sign_seed_keypair(pk, sk, seed);
    sodium_memzero(sk, sizeof(sk));
}

int p2pp_identity_alg_is_signing(const char *alg)
{
    return alg && strcmp(alg, P2PP_ALG_ED25519) == 0;
}

int p2pp_identity_alg_is_encryption(const char *alg)
{
    return alg && strcmp(alg, P2PP_ALG_X25519) == 0;
}

int p2pp_sha256_hex(const void *data, size_t len, char out_hex[65])
{
    if (!out_hex) return -1;
    if (sodium_init() < 0) return -1;
    uint8_t hash[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(hash, (const unsigned char *)data, len);
    p2pp_bytes_to_hex(hash, sizeof(hash), out_hex);
    return 0;
}

int p2pp_identity_key_id_hex(const char *alg, const uint8_t *pk, size_t pk_len,
                             char out_hex[65])
{
    if (!alg || !pk || !out_hex || pk_len == 0) return -1;
    if (sodium_init() < 0) return -1;
    idbuf_t b = {0};
    int rc = -1;
    if (buf_str(&b, "peeria-key-id-v1\n") != 0) goto done;
    if (buf_field_str(&b, alg) != 0) goto done;
    if (buf_field(&b, pk, pk_len) != 0) goto done;
    if (p2pp_sha256_hex(b.data, b.len, out_hex) != 0) goto done;
    rc = 0;
done:
    buf_free(&b);
    return rc;
}

char *p2pp_base64url_encode(const uint8_t *data, size_t len)
{
    if (sodium_init() < 0) return NULL;
    if (!data && len > 0) return NULL;
    size_t out_len = sodium_base64_ENCODED_LEN(len, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    char *out = malloc(out_len);
    if (!out) return NULL;
    if (!sodium_bin2base64(out, out_len, data, len,
                           sodium_base64_VARIANT_URLSAFE_NO_PADDING)) {
        free(out);
        return NULL;
    }
    return out;
}

int p2pp_base64url_decode(const char *text, uint8_t **out, size_t *out_len)
{
    if (!text || !out || !out_len) return -1;
    if (sodium_init() < 0) return -1;
    size_t in_len = strlen(text);
    size_t max_len = (in_len / 4 + 1) * 3 + 3;
    uint8_t *buf = malloc(max_len ? max_len : 1);
    if (!buf) return -1;
    size_t decoded = 0;
    const char *end = NULL;
    if (sodium_base642bin(buf, max_len, text, in_len, "",
                          &decoded, &end, sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0 ||
        (end && *end != '\0')) {
        free(buf);
        return -1;
    }
    *out = buf;
    *out_len = decoded;
    return 0;
}

static char *token_encode(const char *prefix, const char *token_prefix,
                          const uint8_t *data, size_t len)
{
    char *b64 = p2pp_base64url_encode(data, len);
    if (!b64) return NULL;
    size_t plen = strlen(token_prefix);
    char *out = malloc(plen + 1 + strlen(b64) + 1);
    if (!out) {
        free(b64);
        return NULL;
    }
    memcpy(out, token_prefix, plen);
    out[plen] = '.';
    strcpy(out + plen + 1, b64);
    free(b64);
    (void)prefix;
    return out;
}

static int token_decode(const char *token, const char *token_prefix,
                        uint8_t **out, size_t *out_len)
{
    if (!token || !token_prefix) return -1;
    size_t plen = strlen(token_prefix);
    if (strncmp(token, token_prefix, plen) != 0 || token[plen] != '.')
        return -1;
    return p2pp_base64url_decode(token + plen + 1, out, out_len);
}

/* ---------------------------------------------------------------- certs -- */

static int device_cert_signing_buf(const p2pp_device_cert_t *cert, idbuf_t *b)
{
    char root_hex[65], dev_hex[65], enc_hex[65];
    p2pp_bytes_to_hex(cert->root_pk, 32, root_hex);
    p2pp_bytes_to_hex(cert->device_pk, 32, dev_hex);
    p2pp_bytes_to_hex(cert->enc_pk, 32, enc_hex);
    if (buf_str(b, "peeria-device-cert-v1\n") != 0) return -1;
    if (buf_field_str(b, cert->root_alg) != 0) return -1;
    if (buf_field_str(b, root_hex) != 0) return -1;
    if (buf_field_str(b, cert->device_alg) != 0) return -1;
    if (buf_field_str(b, dev_hex) != 0) return -1;
    if (buf_field_str(b, cert->enc_alg) != 0) return -1;
    if (buf_field_str(b, enc_hex) != 0) return -1;
    if (buf_field_str(b, cert->name) != 0) return -1;
    if (buf_field_str(b, cert->kind) != 0) return -1;
    if (buf_field_str(b, cert->capabilities) != 0) return -1;
    if (buf_field_u64(b, cert->issued_at) != 0) return -1;
    if (buf_field_u64(b, cert->expires_at) != 0) return -1;
    if (buf_field_str(b, cert->serial) != 0) return -1;
    return 0;
}

int p2pp_device_cert_make_primary(p2pp_device_cert_t *cert,
                                  const uint8_t sk[64],
                                  const char *name, uint64_t now)
{
    if (!cert || !sk) return -1;
    if (sodium_init() < 0) return -1;
    memset(cert, 0, sizeof(*cert));
    snprintf(cert->root_alg, sizeof(cert->root_alg), "%s", P2PP_ALG_ED25519);
    snprintf(cert->device_alg, sizeof(cert->device_alg), "%s", P2PP_ALG_ED25519);
    snprintf(cert->enc_alg, sizeof(cert->enc_alg), "%s", P2PP_ALG_X25519);
    if (crypto_sign_ed25519_sk_to_pk(cert->root_pk, sk) != 0) return -2;
    memcpy(cert->device_pk, cert->root_pk, 32);
    if (crypto_sign_ed25519_pk_to_curve25519(cert->enc_pk, cert->device_pk) != 0)
        return -3;
    snprintf(cert->name, sizeof(cert->name), "%s",
             (name && name[0]) ? name : "Primary device");
    snprintf(cert->kind, sizeof(cert->kind), "%s", "primary");
    snprintf(cert->capabilities, sizeof(cert->capabilities), "%s",
             "control,endorse,message,post,profile,react,sync,live");
    cert->issued_at = now;
    cert->expires_at = now + P2PP_DEVICE_CERT_DEFAULT_LIFETIME;
    uint8_t serial[16];
    randombytes_buf(serial, sizeof(serial));
    p2pp_bytes_to_hex(serial, sizeof(serial), cert->serial);
    if (p2pp_device_cert_sign(cert, sk) != 0) return -4;
    return 0;
}

int p2pp_device_cert_sign(p2pp_device_cert_t *cert, const uint8_t root_sk[64])
{
    if (!cert || !root_sk) return -1;
    if (sodium_init() < 0) return -1;
    if (cert->root_alg[0] == '\0')
        snprintf(cert->root_alg, sizeof(cert->root_alg), "%s", P2PP_ALG_ED25519);
    if (cert->device_alg[0] == '\0')
        snprintf(cert->device_alg, sizeof(cert->device_alg), "%s", P2PP_ALG_ED25519);
    if (cert->enc_alg[0] == '\0')
        snprintf(cert->enc_alg, sizeof(cert->enc_alg), "%s", P2PP_ALG_X25519);
    if (!p2pp_identity_alg_is_signing(cert->root_alg) ||
        !p2pp_identity_alg_is_signing(cert->device_alg))
        return -2;
    uint8_t root_pk[32];
    if (crypto_sign_ed25519_sk_to_pk(root_pk, root_sk) != 0) return -3;
    if (memcmp(root_pk, cert->root_pk, 32) != 0) return -4;
    idbuf_t b = {0};
    int rc = -1;
    if (device_cert_signing_buf(cert, &b) != 0) goto done;
    if (crypto_sign_detached(cert->sig, NULL, b.data, b.len, root_sk) != 0)
        goto done;
    rc = 0;
done:
    buf_free(&b);
    return rc;
}

int p2pp_device_cert_verify(const p2pp_device_cert_t *cert, uint64_t now,
                            uint64_t skew_seconds, const char **reason)
{
    if (!cert) {
        set_reason(reason, "missing device certificate");
        return 0;
    }
    if (sodium_init() < 0) {
        set_reason(reason, "libsodium init failed");
        return 0;
    }
    if (!p2pp_identity_alg_is_signing(cert->root_alg) ||
        !p2pp_identity_alg_is_signing(cert->device_alg)) {
        set_reason(reason, "unsupported signing algorithm");
        return 0;
    }
    if (!p2pp_identity_alg_is_encryption(cert->enc_alg)) {
        set_reason(reason, "unsupported encryption algorithm");
        return 0;
    }
    size_t nlen = 0, klen = 0, clen = 0, slen = 0;
    if (safe_printable_len(cert->name, sizeof(cert->name), &nlen, 1) != 0) {
        set_reason(reason, "invalid device name");
        return 0;
    }
    if (safe_printable_len(cert->kind, sizeof(cert->kind), &klen, 0) != 0) {
        set_reason(reason, "invalid device kind");
        return 0;
    }
    if (safe_printable_len(cert->capabilities, sizeof(cert->capabilities), &clen, 0) != 0) {
        set_reason(reason, "invalid device capabilities");
        return 0;
    }
    if (cstr_bounded_len(cert->serial, sizeof(cert->serial), &slen) != 0 ||
        slen < 8 || !is_hex_str_len(cert->serial, slen)) {
        set_reason(reason, "invalid device certificate serial");
        return 0;
    }
    int nonzero = 0;
    for (int i = 0; i < 32; i++) {
        if (cert->root_pk[i] || cert->device_pk[i] || cert->enc_pk[i]) {
            nonzero = 1;
            break;
        }
    }
    if (!nonzero) {
        set_reason(reason, "empty device certificate key");
        return 0;
    }
    if (cert->issued_at == 0 || cert->expires_at <= cert->issued_at) {
        set_reason(reason, "invalid device certificate validity window");
        return 0;
    }
    if (cert->expires_at - cert->issued_at > P2PP_DEVICE_CERT_MAX_LIFETIME) {
        set_reason(reason, "device certificate lifetime exceeds maximum (2 years)");
        return 0;
    }
    if (now + skew_seconds < cert->issued_at) {
        set_reason(reason, "device certificate not yet valid");
        return 0;
    }
    if (now > cert->expires_at &&
        now - cert->expires_at > skew_seconds) {
        set_reason(reason, "device certificate expired");
        return 0;
    }
    idbuf_t b = {0};
    int ok = 0;
    if (device_cert_signing_buf(cert, &b) != 0) {
        set_reason(reason, "failed to encode device certificate");
        goto done;
    }
    if (crypto_sign_verify_detached(cert->sig, b.data, b.len, cert->root_pk) != 0) {
        set_reason(reason, "invalid device certificate signature");
        goto done;
    }
    ok = 1;
done:
    buf_free(&b);
    return ok;
}

int p2pp_device_cert_has_capability(const p2pp_device_cert_t *cert,
                                    const char *capability)
{
    if (!cert || !capability || !capability[0]) return 0;
    const char *p = cert->capabilities;
    size_t clen = strlen(capability);
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == clen && memcmp(p, capability, len) == 0)
            return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

char *p2pp_device_cert_to_token(const p2pp_device_cert_t *cert)
{
    if (!cert) return NULL;
    idbuf_t b = {0};
    char *out = NULL;
    if (device_cert_signing_buf(cert, &b) != 0) goto done;
    size_t total = b.len + 64;
    uint8_t *bin = malloc(total);
    if (!bin) goto done;
    memcpy(bin, b.data, b.len);
    memcpy(bin + b.len, cert->sig, 64);
    out = token_encode("device", "peeria-device-cert-v1", bin, total);
    free(bin);
done:
    buf_free(&b);
    return out;
}

int p2pp_device_cert_from_token(const char *token, p2pp_device_cert_t *out)
{
    if (!token || !out) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-device-cert-v1", &bin, &bin_len) != 0)
        return -1;
    if (bin_len <= 64) {
        free(bin);
        return -1;
    }
    size_t signing_len = bin_len - 64;
    const char *header = "peeria-device-cert-v1\n";
    size_t hlen = strlen(header);
    if (signing_len < hlen || memcmp(bin, header, hlen) != 0) {
        free(bin);
        return -1;
    }
    p2pp_device_cert_t c;
    memset(&c, 0, sizeof(c));
    size_t pos = hlen;
    const unsigned char *f = NULL;
    size_t flen = 0;
    char root_hex[65], dev_hex[65], enc_hex[65];
#define TAKE_CERT_STR(dst, cap) do { \
        if (take_field(bin, signing_len, &pos, &f, &flen) != 0 || \
            field_to_cstr(f, flen, (dst), (cap)) != 0) goto bad; \
    } while (0)
    TAKE_CERT_STR(c.root_alg, sizeof(c.root_alg));
    TAKE_CERT_STR(root_hex, sizeof(root_hex));
    TAKE_CERT_STR(c.device_alg, sizeof(c.device_alg));
    TAKE_CERT_STR(dev_hex, sizeof(dev_hex));
    TAKE_CERT_STR(c.enc_alg, sizeof(c.enc_alg));
    TAKE_CERT_STR(enc_hex, sizeof(enc_hex));
    TAKE_CERT_STR(c.name, sizeof(c.name));
    TAKE_CERT_STR(c.kind, sizeof(c.kind));
    TAKE_CERT_STR(c.capabilities, sizeof(c.capabilities));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &c.issued_at) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &c.expires_at) != 0) goto bad;
    TAKE_CERT_STR(c.serial, sizeof(c.serial));
#undef TAKE_CERT_STR
    if (pos != signing_len) goto bad;
    if (p2pp_hex_to_bytes(root_hex, c.root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(dev_hex, c.device_pk, 32) != 0 ||
        p2pp_hex_to_bytes(enc_hex, c.enc_pk, 32) != 0) goto bad;
    memcpy(c.sig, bin + signing_len, 64);
    *out = c;
    free(bin);
    return 0;
bad:
    free(bin);
    return -1;
}

int p2pp_device_cert_token_hash_hex(const char *token, char out_hex[65])
{
    if (!token || !out_hex) return -1;
    return p2pp_sha256_hex(token, strlen(token), out_hex);
}

/* ------------------------------------------------------- root rotation --- */

static int root_rotation_signing_buf(const p2pp_root_rotation_t *r, idbuf_t *b)
{
    char id_hex[65], prev_hex[65], new_hex[65];
    p2pp_bytes_to_hex(r->identity_pk, 32, id_hex);
    p2pp_bytes_to_hex(r->prev_root_pk, 32, prev_hex);
    p2pp_bytes_to_hex(r->new_root_pk, 32, new_hex);
    if (buf_str(b, "peeria-root-rotation-v1\n") != 0) return -1;
    if (buf_field_str(b, id_hex) != 0) return -1;
    if (buf_field_u64(b, r->seq) != 0) return -1;
    if (buf_field_str(b, r->prev_root_alg) != 0) return -1;
    if (buf_field_str(b, prev_hex) != 0) return -1;
    if (buf_field_str(b, r->new_root_alg) != 0) return -1;
    if (buf_field_str(b, new_hex) != 0) return -1;
    if (buf_field_u64(b, r->issued_at) != 0) return -1;
    if (buf_field_u64(b, r->effective_at) != 0) return -1;
    if (buf_field_u64(b, r->new_not_after) != 0) return -1;
    if (buf_field_u64(b, r->old_retire_at) != 0) return -1;
    if (buf_field_str(b, r->reason) != 0) return -1;
    return 0;
}

int p2pp_root_rotation_sign(p2pp_root_rotation_t *rotation,
                            const uint8_t prev_sk[64],
                            const uint8_t new_sk[64])
{
    if (!rotation || !prev_sk || !new_sk) return -1;
    if (sodium_init() < 0) return -1;
    if (rotation->prev_root_alg[0] == '\0')
        snprintf(rotation->prev_root_alg, sizeof(rotation->prev_root_alg), "%s",
                 P2PP_ALG_ED25519);
    if (rotation->new_root_alg[0] == '\0')
        snprintf(rotation->new_root_alg, sizeof(rotation->new_root_alg), "%s",
                 P2PP_ALG_ED25519);
    if (!p2pp_identity_alg_is_signing(rotation->prev_root_alg) ||
        !p2pp_identity_alg_is_signing(rotation->new_root_alg))
        return -2;
    uint8_t prev_pk[32], new_pk[32];
    if (crypto_sign_ed25519_sk_to_pk(prev_pk, prev_sk) != 0 ||
        crypto_sign_ed25519_sk_to_pk(new_pk, new_sk) != 0)
        return -3;
    if (memcmp(prev_pk, rotation->prev_root_pk, 32) != 0 ||
        memcmp(new_pk, rotation->new_root_pk, 32) != 0)
        return -4;
    idbuf_t b = {0};
    int rc = -1;
    if (root_rotation_signing_buf(rotation, &b) != 0) goto done;
    if (crypto_sign_detached(rotation->old_sig, NULL, b.data, b.len, prev_sk) != 0)
        goto done;
    if (crypto_sign_detached(rotation->new_sig, NULL, b.data, b.len, new_sk) != 0)
        goto done;
    rc = 0;
done:
    buf_free(&b);
    return rc;
}

int p2pp_root_rotation_verify(const p2pp_root_rotation_t *r,
                              const char **reason)
{
    if (!r) {
        set_reason(reason, "missing root rotation");
        return 0;
    }
    if (sodium_init() < 0) {
        set_reason(reason, "libsodium init failed");
        return 0;
    }
    if (!p2pp_identity_alg_is_signing(r->prev_root_alg) ||
        !p2pp_identity_alg_is_signing(r->new_root_alg)) {
        set_reason(reason, "unsupported root rotation algorithm");
        return 0;
    }
    size_t rlen = 0;
    if (cstr_bounded_len(r->reason, sizeof(r->reason), &rlen) != 0 ||
        safe_printable_len(r->reason, sizeof(r->reason), NULL, 0) != 0) {
        set_reason(reason, "invalid root rotation reason");
        return 0;
    }
    if (r->seq == 0) {
        set_reason(reason, "root rotation sequence must start at 1");
        return 0;
    }
    if (memcmp(r->prev_root_pk, r->new_root_pk, 32) == 0 &&
        strcmp(r->prev_root_alg, r->new_root_alg) == 0) {
        set_reason(reason, "root rotation must change the root key");
        return 0;
    }
    if (r->issued_at == 0 || r->effective_at < r->issued_at) {
        set_reason(reason, "invalid root rotation timestamps");
        return 0;
    }
    if (r->effective_at >= r->new_not_after) {
        set_reason(reason, "new root key expires before rotation becomes effective");
        return 0;
    }
    if (r->old_retire_at < r->effective_at || r->old_retire_at > r->new_not_after) {
        set_reason(reason, "invalid old root retirement time");
        return 0;
    }
    if (r->new_not_after - r->issued_at > P2PP_ROOT_KEY_MAX_LIFETIME) {
        set_reason(reason, "root key lifetime exceeds maximum");
        return 0;
    }
    idbuf_t b = {0};
    int ok = 0;
    if (root_rotation_signing_buf(r, &b) != 0) {
        set_reason(reason, "failed to encode root rotation");
        goto done;
    }
    if (crypto_sign_verify_detached(r->old_sig, b.data, b.len,
                                    r->prev_root_pk) != 0) {
        set_reason(reason, "invalid old root rotation signature");
        goto done;
    }
    if (crypto_sign_verify_detached(r->new_sig, b.data, b.len,
                                    r->new_root_pk) != 0) {
        set_reason(reason, "invalid new root rotation signature");
        goto done;
    }
    ok = 1;
done:
    buf_free(&b);
    return ok;
}

char *p2pp_root_rotation_to_token(const p2pp_root_rotation_t *r)
{
    if (!r) return NULL;
    idbuf_t b = {0};
    char *out = NULL;
    if (root_rotation_signing_buf(r, &b) != 0) goto done;
    size_t total = b.len + 128;
    uint8_t *bin = malloc(total);
    if (!bin) goto done;
    memcpy(bin, b.data, b.len);
    memcpy(bin + b.len, r->old_sig, 64);
    memcpy(bin + b.len + 64, r->new_sig, 64);
    out = token_encode("rotation", "peeria-root-rotation-v1", bin, total);
    free(bin);
done:
    buf_free(&b);
    return out;
}

int p2pp_root_rotation_from_token(const char *token, p2pp_root_rotation_t *out)
{
    if (!token || !out) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-root-rotation-v1", &bin, &bin_len) != 0)
        return -1;
    if (bin_len <= 128) {
        free(bin);
        return -1;
    }
    size_t signing_len = bin_len - 128;
    const char *header = "peeria-root-rotation-v1\n";
    size_t hlen = strlen(header);
    if (signing_len < hlen || memcmp(bin, header, hlen) != 0) {
        free(bin);
        return -1;
    }
    p2pp_root_rotation_t r;
    memset(&r, 0, sizeof(r));
    size_t pos = hlen;
    const unsigned char *f = NULL;
    size_t flen = 0;
    char id_hex[65], prev_hex[65], new_hex[65];
#define TAKE_ROT_STR(dst, cap) do { \
        if (take_field(bin, signing_len, &pos, &f, &flen) != 0 || \
            field_to_cstr(f, flen, (dst), (cap)) != 0) goto bad; \
    } while (0)
    TAKE_ROT_STR(id_hex, sizeof(id_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &r.seq) != 0) goto bad;
    TAKE_ROT_STR(r.prev_root_alg, sizeof(r.prev_root_alg));
    TAKE_ROT_STR(prev_hex, sizeof(prev_hex));
    TAKE_ROT_STR(r.new_root_alg, sizeof(r.new_root_alg));
    TAKE_ROT_STR(new_hex, sizeof(new_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &r.issued_at) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &r.effective_at) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &r.new_not_after) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &r.old_retire_at) != 0) goto bad;
    TAKE_ROT_STR(r.reason, sizeof(r.reason));
#undef TAKE_ROT_STR
    if (pos != signing_len) goto bad;
    if (p2pp_hex_to_bytes(id_hex, r.identity_pk, 32) != 0 ||
        p2pp_hex_to_bytes(prev_hex, r.prev_root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(new_hex, r.new_root_pk, 32) != 0) goto bad;
    memcpy(r.old_sig, bin + signing_len, 64);
    memcpy(r.new_sig, bin + signing_len + 64, 64);
    *out = r;
    free(bin);
    return 0;
bad:
    free(bin);
    return -1;
}

void p2pp_root_chain_init(p2pp_root_chain_t *chain,
                          const uint8_t identity_pk[32],
                          uint64_t genesis_not_after)
{
    if (!chain) return;
    memset(chain, 0, sizeof(*chain));
    if (identity_pk) memcpy(chain->identity_pk, identity_pk, 32);
    chain->genesis_not_after = genesis_not_after;
}

int p2pp_root_chain_apply(p2pp_root_chain_t *chain,
                          const p2pp_root_rotation_t *rotation,
                          const char **reason)
{
    if (!chain || !rotation) return -1;
    if (chain->count >= P2PP_MAX_ROOT_CHAIN) {
        set_reason(reason, "root rotation chain too long");
        return -1;
    }
    if (memcmp(rotation->identity_pk, chain->identity_pk, 32) != 0) {
        set_reason(reason, "root rotation for a different identity");
        return -1;
    }
    if (rotation->seq <= chain->count) {
        set_reason(reason, "stale or conflicting root rotation");
        return -1;
    }
    if (rotation->seq != chain->count + 1) {
        set_reason(reason, "root rotation sequence gap");
        return -1;
    }
    uint8_t cur_pk[32];
    char cur_alg[16];
    uint64_t cur_not_after;
    if (chain->count == 0) {
        memcpy(cur_pk, chain->identity_pk, 32);
        snprintf(cur_alg, sizeof(cur_alg), "%s", P2PP_ALG_ED25519);
        cur_not_after = chain->genesis_not_after;
    } else {
        const p2pp_root_rotation_t *prev = &chain->rotations[chain->count - 1];
        memcpy(cur_pk, prev->new_root_pk, 32);
        snprintf(cur_alg, sizeof(cur_alg), "%s", prev->new_root_alg);
        cur_not_after = prev->new_not_after;
    }
    if (strcmp(rotation->prev_root_alg, cur_alg) != 0 ||
        memcmp(rotation->prev_root_pk, cur_pk, 32) != 0) {
        set_reason(reason, "root rotation does not chain to current root");
        return -1;
    }
    if (!p2pp_root_rotation_verify(rotation, reason))
        return -1;
    if (cur_not_after != 0 && rotation->issued_at > cur_not_after) {
        set_reason(reason, "root rotation signed after previous root expired");
        return -1;
    }
    if (rotation->new_not_after <= rotation->issued_at) {
        set_reason(reason, "new root already expired at issuance");
        return -1;
    }
    chain->rotations[chain->count++] = *rotation;
    return 0;
}

int p2pp_root_chain_apply_token(p2pp_root_chain_t *chain, const char *token,
                                const char **reason)
{
    p2pp_root_rotation_t r;
    if (p2pp_root_rotation_from_token(token, &r) != 0) {
        set_reason(reason, "invalid root rotation token");
        return -1;
    }
    return p2pp_root_chain_apply(chain, &r, reason);
}

int p2pp_root_chain_from_tokens(const uint8_t identity_pk[32],
                                uint64_t genesis_not_after,
                                const char *const *tokens, size_t token_count,
                                uint64_t now, uint64_t skew_seconds,
                                p2pp_root_chain_t *out_chain,
                                const char **reason)
{
    if (!identity_pk || !out_chain) {
        set_reason(reason, "invalid root chain arguments");
        return -1;
    }
    if (token_count > P2PP_MAX_ROOT_CHAIN) {
        set_reason(reason, "root rotation chain too long");
        return -1;
    }
    p2pp_root_chain_t chain;
    p2pp_root_chain_init(&chain, identity_pk, genesis_not_after);
    for (size_t i = 0; i < token_count; i++) {
        if (!tokens || !tokens[i]) {
            set_reason(reason, "missing root chain token");
            return -1;
        }
        p2pp_root_rotation_t rot;
        if (p2pp_root_rotation_from_token(tokens[i], &rot) != 0) {
            set_reason(reason, "invalid root chain token");
            return -1;
        }
        if (p2pp_root_chain_apply(&chain, &rot, reason) != 0)
            return -1;
    }
    uint8_t cur_pk[32];
    char cur_alg[16];
    if (p2pp_root_chain_current(&chain, now, skew_seconds, cur_pk, cur_alg,
                                NULL, reason) != 0)
        return -1;
    if (out_chain) *out_chain = chain;
    return 0;
}

int p2pp_root_chain_current(const p2pp_root_chain_t *chain, uint64_t now,
                            uint64_t skew_seconds, uint8_t out_root_pk[32],
                            char out_root_alg[16], uint64_t *out_not_after,
                            const char **reason)
{
    if (!chain || !out_root_pk || !out_root_alg) {
        set_reason(reason, "invalid root chain arguments");
        return -1;
    }
    uint8_t pk[32];
    char alg[16];
    uint64_t not_after;
    if (chain->count == 0) {
        memcpy(pk, chain->identity_pk, 32);
        snprintf(alg, sizeof(alg), "%s", P2PP_ALG_ED25519);
        not_after = chain->genesis_not_after;
    } else {
        const p2pp_root_rotation_t *last = &chain->rotations[chain->count - 1];
        memcpy(pk, last->new_root_pk, 32);
        snprintf(alg, sizeof(alg), "%s", last->new_root_alg);
        not_after = last->new_not_after;
        if (now + skew_seconds < last->effective_at) {
            set_reason(reason, "root rotation not yet effective");
            return -1;
        }
    }
    if (not_after != 0 && now > not_after &&
        now - not_after > skew_seconds) {
        set_reason(reason, "current root key expired");
        return -1;
    }
    memcpy(out_root_pk, pk, 32);
    snprintf(out_root_alg, 16, "%s", alg);
    if (out_not_after) *out_not_after = not_after;
    return 0;
}

/* ----------------------------------------------------------- witnesses --- */

static int witness_signing_buf(const p2pp_rotation_witness_t *w, idbuf_t *b)
{
    char id_hex[65], prev_hex[65], new_hex[65], hash_hex[65];
    char wit_id_hex[65], wit_pk_hex[65];
    p2pp_bytes_to_hex(w->identity_pk, 32, id_hex);
    p2pp_bytes_to_hex(w->prev_root_pk, 32, prev_hex);
    p2pp_bytes_to_hex(w->new_root_pk, 32, new_hex);
    p2pp_bytes_to_hex(w->chain_hash, 32, hash_hex);
    p2pp_bytes_to_hex(w->witness_identity, 32, wit_id_hex);
    p2pp_bytes_to_hex(w->witness_root_pk, 32, wit_pk_hex);
    if (buf_str(b, "peeria-rotation-witness-v1\n") != 0) return -1;
    if (buf_field_str(b, id_hex) != 0) return -1;
    if (buf_field_u64(b, w->seq) != 0) return -1;
    if (buf_field_str(b, w->prev_root_alg) != 0) return -1;
    if (buf_field_str(b, prev_hex) != 0) return -1;
    if (buf_field_str(b, w->new_root_alg) != 0) return -1;
    if (buf_field_str(b, new_hex) != 0) return -1;
    if (buf_field_str(b, hash_hex) != 0) return -1;
    if (buf_field_str(b, wit_id_hex) != 0) return -1;
    if (buf_field_str(b, w->witness_root_alg) != 0) return -1;
    if (buf_field_str(b, wit_pk_hex) != 0) return -1;
    if (buf_field_u64(b, w->issued_at) != 0) return -1;
    return 0;
}

int p2pp_rotation_witness_create(p2pp_rotation_witness_t *witness,
                                 const p2pp_root_rotation_t *rotation,
                                 const uint8_t witness_identity_pk[32],
                                 const uint8_t witness_root_sk[64],
                                 uint64_t issued_at)
{
    if (!witness || !rotation || !witness_identity_pk || !witness_root_sk)
        return -1;
    if (sodium_init() < 0) return -1;
    if (!p2pp_root_rotation_verify(rotation, NULL)) return -2;
    memset(witness, 0, sizeof(*witness));
    memcpy(witness->identity_pk, rotation->identity_pk, 32);
    witness->seq = rotation->seq;
    snprintf(witness->prev_root_alg, sizeof(witness->prev_root_alg), "%s",
             rotation->prev_root_alg);
    memcpy(witness->prev_root_pk, rotation->prev_root_pk, 32);
    snprintf(witness->new_root_alg, sizeof(witness->new_root_alg), "%s",
             rotation->new_root_alg);
    memcpy(witness->new_root_pk, rotation->new_root_pk, 32);
    idbuf_t rb = {0};
    if (root_rotation_signing_buf(rotation, &rb) != 0) {
        buf_free(&rb);
        return -3;
    }
    crypto_hash_sha256(witness->chain_hash, rb.data, rb.len);
    buf_free(&rb);
    memcpy(witness->witness_identity, witness_identity_pk, 32);
    snprintf(witness->witness_root_alg, sizeof(witness->witness_root_alg), "%s",
             P2PP_ALG_ED25519);
    if (crypto_sign_ed25519_sk_to_pk(witness->witness_root_pk, witness_root_sk) != 0)
        return -4;
    witness->issued_at = issued_at;
    idbuf_t wb = {0};
    int rc = -1;
    if (witness_signing_buf(witness, &wb) != 0) goto done;
    if (crypto_sign_detached(witness->sig, NULL, wb.data, wb.len,
                             witness_root_sk) != 0)
        goto done;
    rc = 0;
done:
    buf_free(&wb);
    return rc;
}

int p2pp_rotation_witness_verify(const p2pp_rotation_witness_t *witness,
                                 const p2pp_root_rotation_t *rotation,
                                 uint64_t now, uint64_t skew_seconds,
                                 const char **reason)
{
    if (!witness || !rotation) {
        set_reason(reason, "missing rotation witness");
        return 0;
    }
    if (!p2pp_root_rotation_verify(rotation, reason))
        return 0;
    if (memcmp(witness->identity_pk, rotation->identity_pk, 32) != 0 ||
        witness->seq != rotation->seq ||
        strcmp(witness->prev_root_alg, rotation->prev_root_alg) != 0 ||
        memcmp(witness->prev_root_pk, rotation->prev_root_pk, 32) != 0 ||
        strcmp(witness->new_root_alg, rotation->new_root_alg) != 0 ||
        memcmp(witness->new_root_pk, rotation->new_root_pk, 32) != 0) {
        set_reason(reason, "rotation witness does not match rotation");
        return 0;
    }
    if (!p2pp_identity_alg_is_signing(witness->witness_root_alg)) {
        set_reason(reason, "unsupported witness algorithm");
        return 0;
    }
    idbuf_t rb = {0};
    int ok = 0;
    if (root_rotation_signing_buf(rotation, &rb) != 0) {
        set_reason(reason, "failed to encode rotation for witness verification");
        goto done;
    }
    uint8_t expect_hash[32];
    crypto_hash_sha256(expect_hash, rb.data, rb.len);
    if (memcmp(expect_hash, witness->chain_hash, 32) != 0) {
        set_reason(reason, "rotation witness chain hash mismatch");
        goto done;
    }
    if (witness->issued_at == 0) {
        set_reason(reason, "invalid witness timestamp");
        goto done;
    }
    if (now + skew_seconds < witness->issued_at) {
        set_reason(reason, "rotation witness issued in the future");
        goto done;
    }
    if (witness->issued_at + skew_seconds < rotation->issued_at) {
        set_reason(reason, "rotation witness predates rotation");
        goto done;
    }
    idbuf_t wb = {0};
    if (witness_signing_buf(witness, &wb) != 0) {
        set_reason(reason, "failed to encode rotation witness");
        buf_free(&wb);
        goto done;
    }
    if (crypto_sign_verify_detached(witness->sig, wb.data, wb.len,
                                    witness->witness_root_pk) != 0) {
        set_reason(reason, "invalid rotation witness signature");
        buf_free(&wb);
        goto done;
    }
    buf_free(&wb);
    ok = 1;
done:
    buf_free(&rb);
    return ok;
}

char *p2pp_rotation_witness_to_token(const p2pp_rotation_witness_t *witness)
{
    if (!witness) return NULL;
    idbuf_t b = {0};
    char *out = NULL;
    if (witness_signing_buf(witness, &b) != 0) goto done;
    size_t total = b.len + 64;
    uint8_t *bin = malloc(total);
    if (!bin) goto done;
    memcpy(bin, b.data, b.len);
    memcpy(bin + b.len, witness->sig, 64);
    out = token_encode("witness", "peeria-rotation-witness-v1", bin, total);
    free(bin);
done:
    buf_free(&b);
    return out;
}

int p2pp_rotation_witness_from_token(const char *token,
                                     p2pp_rotation_witness_t *out)
{
    if (!token || !out) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-rotation-witness-v1", &bin, &bin_len) != 0)
        return -1;
    if (bin_len <= 64) {
        free(bin);
        return -1;
    }
    size_t signing_len = bin_len - 64;
    const char *header = "peeria-rotation-witness-v1\n";
    size_t hlen = strlen(header);
    if (signing_len < hlen || memcmp(bin, header, hlen) != 0) {
        free(bin);
        return -1;
    }
    p2pp_rotation_witness_t w;
    memset(&w, 0, sizeof(w));
    size_t pos = hlen;
    const unsigned char *f = NULL;
    size_t flen = 0;
    char id_hex[65], prev_hex[65], new_hex[65], hash_hex[65];
    char wit_id_hex[65], wit_pk_hex[65];
#define TAKE_WIT_STR(dst, cap) do { \
        if (take_field(bin, signing_len, &pos, &f, &flen) != 0 || \
            field_to_cstr(f, flen, (dst), (cap)) != 0) goto bad; \
    } while (0)
    TAKE_WIT_STR(id_hex, sizeof(id_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &w.seq) != 0) goto bad;
    TAKE_WIT_STR(w.prev_root_alg, sizeof(w.prev_root_alg));
    TAKE_WIT_STR(prev_hex, sizeof(prev_hex));
    TAKE_WIT_STR(w.new_root_alg, sizeof(w.new_root_alg));
    TAKE_WIT_STR(new_hex, sizeof(new_hex));
    TAKE_WIT_STR(hash_hex, sizeof(hash_hex));
    TAKE_WIT_STR(wit_id_hex, sizeof(wit_id_hex));
    TAKE_WIT_STR(w.witness_root_alg, sizeof(w.witness_root_alg));
    TAKE_WIT_STR(wit_pk_hex, sizeof(wit_pk_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &w.issued_at) != 0) goto bad;
#undef TAKE_WIT_STR
    if (pos != signing_len) goto bad;
    if (p2pp_hex_to_bytes(id_hex, w.identity_pk, 32) != 0 ||
        p2pp_hex_to_bytes(prev_hex, w.prev_root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(new_hex, w.new_root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(hash_hex, w.chain_hash, 32) != 0 ||
        p2pp_hex_to_bytes(wit_id_hex, w.witness_identity, 32) != 0 ||
        p2pp_hex_to_bytes(wit_pk_hex, w.witness_root_pk, 32) != 0) goto bad;
    memcpy(w.sig, bin + signing_len, 64);
    *out = w;
    free(bin);
    return 0;
bad:
    free(bin);
    return -1;
}

/* ------------------------------------------------ endorsements (M4) ----- */

static int claim_type_valid(const char *s)
{
    size_t len = 0;
    if (cstr_bounded_len(s, 64, &len) != 0 || len == 0 || len > 63)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static int note_valid(const char *s, size_t cap)
{
    size_t len = 0;
    if (cstr_bounded_len(s, cap, &len) != 0)
        return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f)
            return 0;
    }
    return 1;
}

static int endorsement_signing_buf(const p2pp_endorsement_t *e, idbuf_t *b)
{
    if (!e || !b) return -1;
    if (e->claim_count > P2PP_ENDORSEMENT_MAX_CLAIMS ||
        e->root_chain_count > P2PP_MAX_ROOT_CHAIN)
        return -1;
    char endorser_hex[65], endorser_root_hex[65];
    char subject_hex[65], subject_root_hex[65];
    p2pp_bytes_to_hex(e->endorser_identity, 32, endorser_hex);
    p2pp_bytes_to_hex(e->endorser_root_pk, 32, endorser_root_hex);
    p2pp_bytes_to_hex(e->subject_identity, 32, subject_hex);
    p2pp_bytes_to_hex(e->subject_root_pk, 32, subject_root_hex);
    if (buf_str(b, "peeria-endorsement-sign-v1\n") != 0 ||
        buf_field_str(b, endorser_hex) != 0 ||
        buf_field_str(b, e->endorser_root_alg) != 0 ||
        buf_field_str(b, endorser_root_hex) != 0 ||
        buf_field_str(b, subject_hex) != 0 ||
        buf_field_str(b, e->subject_root_alg) != 0 ||
        buf_field_str(b, subject_root_hex) != 0 ||
        buf_field_u64(b, e->subject_chain_seq) != 0 ||
        buf_field_u64(b, e->issued_at) != 0 ||
        buf_field_u64(b, e->expires_at) != 0 ||
        buf_field_str(b, e->visibility) != 0 ||
        buf_field_str(b, e->note) != 0 ||
        buf_field_u64(b, (uint64_t)e->claim_count) != 0)
        return -1;
    for (size_t i = 0; i < e->claim_count; i++) {
        if (buf_field_str(b, e->claims[i].type) != 0 ||
            buf_field_str(b, e->claims[i].value) != 0)
            return -1;
    }
    if (buf_field_u64(b, (uint64_t)e->root_chain_count) != 0)
        return -1;
    for (size_t i = 0; i < e->root_chain_count; i++) {
        if (!e->root_chain_tokens[i][0] ||
            buf_field_str(b, e->root_chain_tokens[i]) != 0)
            return -1;
    }
    if (buf_field_str(b, e->cert_token) != 0 ||
        buf_field_str(b, e->signer_alg) != 0)
        return -1;
    return 0;
}

int p2pp_endorsement_signing_bytes(const p2pp_endorsement_t *e,
                                   char **out, size_t *out_len)
{
    if (!e || !out || !out_len) return -1;
    idbuf_t b = {0};
    if (endorsement_signing_buf(e, &b) != 0) {
        buf_free(&b);
        return -1;
    }
    *out = (char *)b.data;
    *out_len = b.len;
    return 0;
}

char *p2pp_endorsement_token_with_sig(const p2pp_endorsement_t *e,
                                      const uint8_t sig[64])
{
    if (!e || !sig) return NULL;
    idbuf_t b = {0};
    char *out = NULL;
    if (endorsement_signing_buf(e, &b) != 0) goto done;
    size_t total = b.len + 64;
    uint8_t *bin = malloc(total);
    if (!bin) goto done;
    memcpy(bin, b.data, b.len);
    memcpy(bin + b.len, sig, 64);
    out = token_encode("endorsement", "peeria-endorsement-v1", bin, total);
    free(bin);
done:
    buf_free(&b);
    return out;
}

int p2pp_endorsement_from_token(const char *token, p2pp_endorsement_t *out)
{
    if (!token || !out) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-endorsement-v1", &bin, &bin_len) != 0)
        return -1;
    if (bin_len <= 64) {
        free(bin);
        return -1;
    }
    size_t signing_len = bin_len - 64;
    const char *header = "peeria-endorsement-sign-v1\n";
    size_t hlen = strlen(header);
    if (signing_len < hlen || memcmp(bin, header, hlen) != 0) {
        free(bin);
        return -1;
    }
    p2pp_endorsement_t e;
    memset(&e, 0, sizeof(e));
    size_t pos = hlen;
    const unsigned char *f = NULL;
    size_t flen = 0;
    char endorser_hex[65], endorser_root_hex[65];
    char subject_hex[65], subject_root_hex[65];
#define TAKE_END_STR(dst, cap) do { \
        if (take_field(bin, signing_len, &pos, &f, &flen) != 0 || \
            field_to_cstr(f, flen, (dst), (cap)) != 0) goto bad; \
    } while (0)
    TAKE_END_STR(endorser_hex, sizeof(endorser_hex));
    TAKE_END_STR(e.endorser_root_alg, sizeof(e.endorser_root_alg));
    TAKE_END_STR(endorser_root_hex, sizeof(endorser_root_hex));
    TAKE_END_STR(subject_hex, sizeof(subject_hex));
    TAKE_END_STR(e.subject_root_alg, sizeof(e.subject_root_alg));
    TAKE_END_STR(subject_root_hex, sizeof(subject_root_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &e.subject_chain_seq) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &e.issued_at) != 0) goto bad;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &e.expires_at) != 0) goto bad;
    TAKE_END_STR(e.visibility, sizeof(e.visibility));
    TAKE_END_STR(e.note, sizeof(e.note));
    uint64_t claim_count = 0;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &claim_count) != 0 ||
        claim_count > P2PP_ENDORSEMENT_MAX_CLAIMS) goto bad;
    e.claim_count = (size_t)claim_count;
    for (size_t i = 0; i < e.claim_count; i++) {
        TAKE_END_STR(e.claims[i].type, sizeof(e.claims[i].type));
        TAKE_END_STR(e.claims[i].value, sizeof(e.claims[i].value));
    }
    uint64_t chain_count = 0;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &chain_count) != 0 ||
        chain_count > P2PP_MAX_ROOT_CHAIN) goto bad;
    e.root_chain_count = (size_t)chain_count;
    for (size_t i = 0; i < e.root_chain_count; i++) {
        TAKE_END_STR(e.root_chain_tokens[i], 1024);
    }
    TAKE_END_STR(e.cert_token, sizeof(e.cert_token));
    TAKE_END_STR(e.signer_alg, sizeof(e.signer_alg));
#undef TAKE_END_STR
    if (pos != signing_len) goto bad;
    if (p2pp_hex_to_bytes(endorser_hex, e.endorser_identity, 32) != 0 ||
        p2pp_hex_to_bytes(endorser_root_hex, e.endorser_root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(subject_hex, e.subject_identity, 32) != 0 ||
        p2pp_hex_to_bytes(subject_root_hex, e.subject_root_pk, 32) != 0)
        goto bad;
    memcpy(e.sig, bin + signing_len, 64);
    if (p2pp_sha256_hex(bin, signing_len, e.id) != 0) goto bad;
    *out = e;
    free(bin);
    return 0;
bad:
    free(bin);
    return -1;
}

static int endorser_authority_verify(const uint8_t identity[32],
                                     const char *root_alg,
                                     const uint8_t root_pk[32],
                                     const char tokens[P2PP_MAX_ROOT_CHAIN][1024],
                                     size_t chain_count,
                                     const char *cert_token,
                                     const char *signer_alg,
                                     const uint8_t sig[64],
                                     const unsigned char *bytes, size_t bytes_len,
                                     uint64_t issued_at, uint64_t skew_seconds,
                                     const char **reason)
{
    if (!p2pp_identity_alg_is_signing(signer_alg) ||
        !p2pp_identity_alg_is_signing(root_alg)) {
        set_reason(reason, "unsupported endorsement signer algorithm");
        return 0;
    }
    if (chain_count > P2PP_MAX_ROOT_CHAIN) {
        set_reason(reason, "endorsement root chain too long");
        return 0;
    }
    const char *ptrs[P2PP_MAX_ROOT_CHAIN];
    for (size_t i = 0; i < chain_count; i++)
        ptrs[i] = tokens[i];

    uint8_t authorized_root[32];
    if (chain_count == 0) {
        if (memcmp(root_pk, identity, 32) != 0) {
            set_reason(reason, "endorsement root is not bound to the endorser identity");
            return 0;
        }
        memcpy(authorized_root, root_pk, 32);
    } else {
        p2pp_root_chain_t chain;
        if (p2pp_root_chain_from_tokens(identity, 0, ptrs, chain_count,
                                        issued_at, skew_seconds, &chain,
                                        reason) != 0)
            return 0;
        uint8_t cur_pk[32];
        char cur_alg[16];
        if (p2pp_root_chain_current(&chain, issued_at, skew_seconds,
                                    cur_pk, cur_alg, NULL, reason) != 0)
            return 0;
        if (memcmp(cur_pk, root_pk, 32) != 0 || strcmp(cur_alg, root_alg) != 0) {
            set_reason(reason, "endorsement root chain does not authorize the signer root");
            return 0;
        }
        memcpy(authorized_root, cur_pk, 32);
    }

    if (!cert_token || !cert_token[0]) {
        if (crypto_sign_verify_detached(sig, bytes, bytes_len,
                                        authorized_root) != 0) {
            set_reason(reason, "invalid endorsement signature");
            return 0;
        }
        return 1;
    }

    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(cert_token, &cert) != 0) {
        set_reason(reason, "invalid endorsement device certificate");
        return 0;
    }
    if (!p2pp_device_cert_verify(&cert, issued_at, skew_seconds, reason))
        return 0;
    if (memcmp(cert.root_pk, root_pk, 32) != 0 ||
        strcmp(cert.root_alg, root_alg) != 0) {
        set_reason(reason, "endorsement device certificate root mismatch");
        return 0;
    }
    if (!p2pp_device_cert_has_capability(&cert, "endorse")) {
        set_reason(reason, "device certificate lacks endorse capability");
        return 0;
    }
    if (crypto_sign_verify_detached(sig, bytes, bytes_len,
                                    cert.device_pk) != 0) {
        set_reason(reason, "invalid endorsement device signature");
        return 0;
    }
    return 1;
}

int p2pp_endorsement_verify(const char *token, uint64_t now,
                            uint64_t skew_seconds, p2pp_endorsement_t *out,
                            const char **reason)
{
    if (!token) {
        set_reason(reason, "missing endorsement token");
        return 0;
    }
    p2pp_endorsement_t e;
    if (p2pp_endorsement_from_token(token, &e) != 0) {
        set_reason(reason, "invalid endorsement token");
        return 0;
    }
    if (memcmp(e.endorser_identity, e.subject_identity, 32) == 0) {
        set_reason(reason, "self-endorsement is not allowed");
        return 0;
    }
    if (e.issued_at == 0) {
        set_reason(reason, "invalid endorsement timestamp");
        return 0;
    }
    if (now + skew_seconds < e.issued_at) {
        set_reason(reason, "endorsement issued in the future");
        return 0;
    }
    if (e.expires_at != 0) {
        if (e.expires_at <= e.issued_at) {
            set_reason(reason, "invalid endorsement expiry");
            return 0;
        }
        if (now > e.expires_at + skew_seconds) {
            set_reason(reason, "endorsement expired");
            return 0;
        }
    }
    if (strcmp(e.visibility, "public") != 0 &&
        strcmp(e.visibility, "contacts") != 0) {
        set_reason(reason, "invalid endorsement visibility");
        return 0;
    }
    if (!p2pp_identity_alg_is_signing(e.subject_root_alg)) {
        set_reason(reason, "invalid endorsement subject root algorithm");
        return 0;
    }
    if (!note_valid(e.note, sizeof(e.note))) {
        set_reason(reason, "invalid endorsement note");
        return 0;
    }
    if (e.claim_count == 0) {
        set_reason(reason, "endorsement requires at least one claim");
        return 0;
    }
    for (size_t i = 0; i < e.claim_count; i++) {
        if (!claim_type_valid(e.claims[i].type) ||
            !note_valid(e.claims[i].value, sizeof(e.claims[i].value))) {
            set_reason(reason, "invalid endorsement claim");
            return 0;
        }
    }
    char *bytes = NULL;
    size_t bytes_len = 0;
    if (p2pp_endorsement_signing_bytes(&e, &bytes, &bytes_len) != 0) {
        set_reason(reason, "failed to encode endorsement");
        return 0;
    }
    char hash[65];
    if (p2pp_sha256_hex(bytes, bytes_len, hash) != 0 ||
        strcmp(hash, e.id) != 0) {
        set_reason(reason, "endorsement content id mismatch");
        free(bytes);
        return 0;
    }
    int ok = endorser_authority_verify(
        e.endorser_identity, e.endorser_root_alg, e.endorser_root_pk,
        e.root_chain_tokens, e.root_chain_count, e.cert_token,
        e.signer_alg, e.sig, (const unsigned char *)bytes, bytes_len,
        e.issued_at, skew_seconds, reason);
    free(bytes);
    if (!ok) return 0;
    if (out) *out = e;
    return 1;
}

/* Withdrawal records. */

static int withdrawal_signing_buf(const p2pp_endorsement_withdrawal_t *w,
                                  idbuf_t *b)
{
    if (!w || !b) return -1;
    if (w->root_chain_count > P2PP_MAX_ROOT_CHAIN) return -1;
    char endorser_hex[65], root_hex[65], subject_hex[65];
    p2pp_bytes_to_hex(w->endorser_identity, 32, endorser_hex);
    p2pp_bytes_to_hex(w->endorser_root_pk, 32, root_hex);
    p2pp_bytes_to_hex(w->subject_identity, 32, subject_hex);
    if (buf_str(b, "peeria-endorsement-withdrawal-sign-v1\n") != 0 ||
        buf_field_str(b, w->endorsement_id) != 0 ||
        buf_field_str(b, endorser_hex) != 0 ||
        buf_field_str(b, w->endorser_root_alg) != 0 ||
        buf_field_str(b, root_hex) != 0 ||
        buf_field_str(b, subject_hex) != 0 ||
        buf_field_u64(b, w->issued_at) != 0 ||
        buf_field_str(b, w->reason) != 0 ||
        buf_field_u64(b, (uint64_t)w->root_chain_count) != 0)
        return -1;
    for (size_t i = 0; i < w->root_chain_count; i++) {
        if (!w->root_chain_tokens[i][0] ||
            buf_field_str(b, w->root_chain_tokens[i]) != 0)
            return -1;
    }
    if (buf_field_str(b, w->cert_token) != 0 ||
        buf_field_str(b, w->signer_alg) != 0)
        return -1;
    return 0;
}

int p2pp_endorsement_withdrawal_signing_bytes(
    const p2pp_endorsement_withdrawal_t *w, char **out, size_t *out_len)
{
    if (!w || !out || !out_len) return -1;
    idbuf_t b = {0};
    if (withdrawal_signing_buf(w, &b) != 0) {
        buf_free(&b);
        return -1;
    }
    *out = (char *)b.data;
    *out_len = b.len;
    return 0;
}

char *p2pp_endorsement_withdrawal_token_with_sig(
    const p2pp_endorsement_withdrawal_t *w, const uint8_t sig[64])
{
    if (!w || !sig) return NULL;
    idbuf_t b = {0};
    char *out = NULL;
    if (withdrawal_signing_buf(w, &b) != 0) goto done;
    size_t total = b.len + 64;
    uint8_t *bin = malloc(total);
    if (!bin) goto done;
    memcpy(bin, b.data, b.len);
    memcpy(bin + b.len, sig, 64);
    out = token_encode("endorsement-withdrawal",
                       "peeria-endorsement-withdrawal-v1", bin, total);
    free(bin);
done:
    buf_free(&b);
    return out;
}

int p2pp_endorsement_withdrawal_from_token(
    const char *token, p2pp_endorsement_withdrawal_t *out)
{
    if (!token || !out) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-endorsement-withdrawal-v1",
                     &bin, &bin_len) != 0)
        return -1;
    if (bin_len <= 64) {
        free(bin);
        return -1;
    }
    size_t signing_len = bin_len - 64;
    const char *header = "peeria-endorsement-withdrawal-sign-v1\n";
    size_t hlen = strlen(header);
    if (signing_len < hlen || memcmp(bin, header, hlen) != 0) {
        free(bin);
        return -1;
    }
    p2pp_endorsement_withdrawal_t w;
    memset(&w, 0, sizeof(w));
    size_t pos = hlen;
    const unsigned char *f = NULL;
    size_t flen = 0;
    char endorser_hex[65], root_hex[65], subject_hex[65];
#define TAKE_WD_STR(dst, cap) do { \
        if (take_field(bin, signing_len, &pos, &f, &flen) != 0 || \
            field_to_cstr(f, flen, (dst), (cap)) != 0) goto bad; \
    } while (0)
    TAKE_WD_STR(w.endorsement_id, sizeof(w.endorsement_id));
    TAKE_WD_STR(endorser_hex, sizeof(endorser_hex));
    TAKE_WD_STR(w.endorser_root_alg, sizeof(w.endorser_root_alg));
    TAKE_WD_STR(root_hex, sizeof(root_hex));
    TAKE_WD_STR(subject_hex, sizeof(subject_hex));
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &w.issued_at) != 0) goto bad;
    TAKE_WD_STR(w.reason, sizeof(w.reason));
    uint64_t chain_count = 0;
    if (take_field(bin, signing_len, &pos, &f, &flen) != 0 ||
        parse_u64_field(f, flen, &chain_count) != 0 ||
        chain_count > P2PP_MAX_ROOT_CHAIN) goto bad;
    w.root_chain_count = (size_t)chain_count;
    for (size_t i = 0; i < w.root_chain_count; i++)
        TAKE_WD_STR(w.root_chain_tokens[i], 1024);
    TAKE_WD_STR(w.cert_token, sizeof(w.cert_token));
    TAKE_WD_STR(w.signer_alg, sizeof(w.signer_alg));
#undef TAKE_WD_STR
    if (pos != signing_len) goto bad;
    if (strlen(w.endorsement_id) != 64 ||
        !is_hex_str_len(w.endorsement_id, 64)) goto bad;
    if (p2pp_hex_to_bytes(endorser_hex, w.endorser_identity, 32) != 0 ||
        p2pp_hex_to_bytes(root_hex, w.endorser_root_pk, 32) != 0 ||
        p2pp_hex_to_bytes(subject_hex, w.subject_identity, 32) != 0)
        goto bad;
    memcpy(w.sig, bin + signing_len, 64);
    *out = w;
    free(bin);
    return 0;
bad:
    free(bin);
    return -1;
}

int p2pp_endorsement_withdrawal_verify(
    const char *token, uint64_t now, uint64_t skew_seconds,
    p2pp_endorsement_withdrawal_t *out, const char **reason)
{
    if (!token) {
        set_reason(reason, "missing endorsement withdrawal token");
        return 0;
    }
    p2pp_endorsement_withdrawal_t w;
    if (p2pp_endorsement_withdrawal_from_token(token, &w) != 0) {
        set_reason(reason, "invalid endorsement withdrawal token");
        return 0;
    }
    if (w.issued_at == 0 || now + skew_seconds < w.issued_at) {
        set_reason(reason, "invalid endorsement withdrawal timestamp");
        return 0;
    }
    if (!note_valid(w.reason, sizeof(w.reason))) {
        set_reason(reason, "invalid endorsement withdrawal reason");
        return 0;
    }
    char *bytes = NULL;
    size_t bytes_len = 0;
    if (p2pp_endorsement_withdrawal_signing_bytes(&w, &bytes, &bytes_len) != 0) {
        set_reason(reason, "failed to encode endorsement withdrawal");
        return 0;
    }
    int ok = endorser_authority_verify(
        w.endorser_identity, w.endorser_root_alg, w.endorser_root_pk,
        w.root_chain_tokens, w.root_chain_count, w.cert_token,
        w.signer_alg, w.sig, (const unsigned char *)bytes, bytes_len,
        w.issued_at, skew_seconds, reason);
    free(bytes);
    if (!ok) return 0;
    if (out) *out = w;
    return 1;
}

/* ------------------------------------------------------- backup export --- */

char *p2pp_identity_backup_export(const uint8_t seed[32],
                                  const char *passphrase)
{
    if (!seed || !passphrase || !passphrase[0]) return NULL;
    if (sodium_init() < 0) return NULL;
    uint8_t salt[crypto_pwhash_SALTBYTES];
    uint8_t nonce[crypto_secretbox_NONCEBYTES];
    uint8_t key[crypto_secretbox_KEYBYTES];
    randombytes_buf(salt, sizeof(salt));
    randombytes_buf(nonce, sizeof(nonce));
    if (crypto_pwhash(key, sizeof(key), passphrase, strlen(passphrase),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0)
        return NULL;
    uint8_t ciphertext[32 + crypto_secretbox_MACBYTES];
    crypto_secretbox_easy(ciphertext, seed, 32, nonce, key);
    sodium_memzero(key, sizeof(key));
    uint8_t blob[crypto_pwhash_SALTBYTES + crypto_secretbox_NONCEBYTES +
                 32 + crypto_secretbox_MACBYTES];
    size_t pos = 0;
    memcpy(blob + pos, salt, sizeof(salt)); pos += sizeof(salt);
    memcpy(blob + pos, nonce, sizeof(nonce)); pos += sizeof(nonce);
    memcpy(blob + pos, ciphertext, sizeof(ciphertext)); pos += sizeof(ciphertext);
    char *out = token_encode("backup", "peeria-identity-backup-v1", blob, pos);
    sodium_memzero(blob, sizeof(blob));
    return out;
}

int p2pp_identity_backup_import(const char *token, const char *passphrase,
                                uint8_t seed_out[32])
{
    if (!token || !passphrase || !passphrase[0] || !seed_out) return -1;
    if (sodium_init() < 0) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-identity-backup-v1", &bin, &bin_len) != 0)
        return -1;
    const size_t expected = crypto_pwhash_SALTBYTES +
                            crypto_secretbox_NONCEBYTES + 32 +
                            crypto_secretbox_MACBYTES;
    if (bin_len != expected) {
        free(bin);
        return -1;
    }
    const uint8_t *salt = bin;
    const uint8_t *nonce = bin + crypto_pwhash_SALTBYTES;
    const uint8_t *ciphertext = nonce + crypto_secretbox_NONCEBYTES;
    uint8_t key[crypto_secretbox_KEYBYTES];
    if (crypto_pwhash(key, sizeof(key), passphrase, strlen(passphrase),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0) {
        free(bin);
        return -1;
    }
    uint8_t seed[32];
    int ok = crypto_secretbox_open_easy(seed, ciphertext,
                                        32 + crypto_secretbox_MACBYTES,
                                        nonce, key) == 0;
    sodium_memzero(key, sizeof(key));
    free(bin);
    if (!ok) return -1;
    memcpy(seed_out, seed, 32);
    sodium_memzero(seed, sizeof(seed));
    return 0;
}

/* -------------------------------------------- full identity recovery --- */

char *p2pp_identity_recovery_export(const uint8_t identity_seed[32],
                                    const uint8_t root_seed[32],
                                    const char *passphrase)
{
    if (!identity_seed || !root_seed || !passphrase || !passphrase[0])
        return NULL;
    if (sodium_init() < 0) return NULL;
    uint8_t salt[crypto_pwhash_SALTBYTES];
    uint8_t nonce[crypto_secretbox_NONCEBYTES];
    uint8_t key[crypto_secretbox_KEYBYTES];
    randombytes_buf(salt, sizeof(salt));
    randombytes_buf(nonce, sizeof(nonce));
    if (crypto_pwhash(key, sizeof(key), passphrase, strlen(passphrase),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0)
        return NULL;
    uint8_t plaintext[64];
    memcpy(plaintext, identity_seed, 32);
    memcpy(plaintext + 32, root_seed, 32);
    uint8_t ciphertext[sizeof(plaintext) + crypto_secretbox_MACBYTES];
    crypto_secretbox_easy(ciphertext, plaintext, sizeof(plaintext), nonce, key);
    sodium_memzero(key, sizeof(key));
    sodium_memzero(plaintext, sizeof(plaintext));
    uint8_t blob[crypto_pwhash_SALTBYTES + crypto_secretbox_NONCEBYTES +
                 sizeof(ciphertext)];
    size_t pos = 0;
    memcpy(blob + pos, salt, sizeof(salt)); pos += sizeof(salt);
    memcpy(blob + pos, nonce, sizeof(nonce)); pos += sizeof(nonce);
    memcpy(blob + pos, ciphertext, sizeof(ciphertext)); pos += sizeof(ciphertext);
    char *out = token_encode("recovery", "peeria-identity-recovery-v1",
                             blob, pos);
    sodium_memzero(blob, sizeof(blob));
    return out;
}

int p2pp_identity_recovery_import(const char *token, const char *passphrase,
                                  uint8_t identity_seed_out[32],
                                  uint8_t root_seed_out[32])
{
    if (!token || !passphrase || !passphrase[0] ||
        !identity_seed_out || !root_seed_out)
        return -1;
    if (sodium_init() < 0) return -1;
    uint8_t *bin = NULL;
    size_t bin_len = 0;
    if (token_decode(token, "peeria-identity-recovery-v1", &bin, &bin_len) != 0)
        return -1;
    const size_t expected = crypto_pwhash_SALTBYTES +
                            crypto_secretbox_NONCEBYTES + 64 +
                            crypto_secretbox_MACBYTES;
    if (bin_len != expected) {
        free(bin);
        return -1;
    }
    const uint8_t *salt = bin;
    const uint8_t *nonce = bin + crypto_pwhash_SALTBYTES;
    const uint8_t *ciphertext = nonce + crypto_secretbox_NONCEBYTES;
    uint8_t key[crypto_secretbox_KEYBYTES];
    if (crypto_pwhash(key, sizeof(key), passphrase, strlen(passphrase),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0) {
        free(bin);
        return -1;
    }
    uint8_t plaintext[64];
    int ok = crypto_secretbox_open_easy(plaintext, ciphertext,
                                        sizeof(plaintext) +
                                            crypto_secretbox_MACBYTES,
                                        nonce, key) == 0;
    sodium_memzero(key, sizeof(key));
    free(bin);
    if (!ok) return -1;
    memcpy(identity_seed_out, plaintext, 32);
    memcpy(root_seed_out, plaintext + 32, 32);
    sodium_memzero(plaintext, sizeof(plaintext));
    return 0;
}

/* ---------------------------------------------------------- envelopes --- */

int p2pp_envelope_signing_bytes(const char *kind, const char *author_hex,
                                const char *root_hex, const char *cert_token,
                                const uint8_t *payload, size_t payload_len,
                                char **out, size_t *out_len)
{
    if (!kind || !author_hex || !root_hex || !cert_token || !out || !out_len)
        return -1;
    idbuf_t b = {0};
    if (buf_str(&b, "peeria-envelope-sign-v1\n") != 0 ||
        buf_field_str(&b, kind) != 0 ||
        buf_field_str(&b, author_hex) != 0 ||
        buf_field_str(&b, root_hex) != 0 ||
        buf_field_str(&b, cert_token) != 0 ||
        buf_field(&b, payload ? payload : (const uint8_t *)"", payload_len) != 0) {
        buf_free(&b);
        return -1;
    }
    *out = (char *)b.data;
    *out_len = b.len;
    return 0;
}

int p2pp_envelope_verify(const char *kind, const char *author_hex,
                         const char *root_hex, const char *cert_token,
                         const uint8_t *payload, size_t payload_len,
                         const char *sig_alg, const char *sig_hex,
                         const char *required_capability,
                         uint64_t now, uint64_t skew_seconds,
                         const char **reason)
{
    return p2pp_envelope_verify_chain(kind, author_hex, root_hex, cert_token,
                                      NULL, 0, payload, payload_len,
                                      sig_alg, sig_hex, required_capability,
                                      now, skew_seconds, reason);
}

int p2pp_envelope_verify_chain(const char *kind, const char *author_hex,
                               const char *root_hex, const char *cert_token,
                               const char *const *root_chain_tokens,
                               size_t root_chain_count,
                               const uint8_t *payload, size_t payload_len,
                               const char *sig_alg, const char *sig_hex,
                               const char *required_capability,
                               uint64_t now, uint64_t skew_seconds,
                               const char **reason)
{
    if (!kind || !author_hex || !root_hex || !cert_token ||
        !sig_alg || !sig_hex) {
        set_reason(reason, "incomplete signed envelope");
        return 0;
    }
    if (!p2pp_identity_alg_is_signing(sig_alg)) {
        set_reason(reason, "unsupported envelope signature algorithm");
        return 0;
    }
    uint8_t author_pk[32], root_pk[32], sig[64];
    if (p2pp_hex_to_bytes(author_hex, author_pk, 32) != 0 ||
        p2pp_hex_to_bytes(root_hex, root_pk, 32) != 0) {
        set_reason(reason, "invalid envelope identity key");
        return 0;
    }
    if (p2pp_hex_to_bytes(sig_hex, sig, 64) != 0) {
        set_reason(reason, "invalid envelope signature");
        return 0;
    }
    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(cert_token, &cert) != 0) {
        set_reason(reason, "invalid device certificate token");
        return 0;
    }
    if (!p2pp_device_cert_verify(&cert, now, skew_seconds, reason))
        return 0;
    if (memcmp(cert.root_pk, root_pk, 32) != 0) {
        set_reason(reason, "device certificate does not match envelope root key");
        return 0;
    }
    if (root_chain_count == 0) {
        if (memcmp(cert.root_pk, author_pk, 32) != 0) {
            set_reason(reason, "device certificate is not bound to the author identity (missing root rotation chain)");
            return 0;
        }
    } else {
        p2pp_root_chain_t chain;
        if (p2pp_root_chain_from_tokens(author_pk, 0, root_chain_tokens,
                                        root_chain_count, now, skew_seconds,
                                        &chain, reason) != 0)
            return 0;
        uint8_t cur_pk[32];
        char cur_alg[16];
        if (p2pp_root_chain_current(&chain, now, skew_seconds, cur_pk, cur_alg,
                                    NULL, reason) != 0)
            return 0;
        if (memcmp(cur_pk, root_pk, 32) != 0 ||
            strcmp(cur_alg, cert.root_alg) != 0) {
            set_reason(reason, "root rotation chain does not authorize the device certificate root");
            return 0;
        }
    }
    if (required_capability && required_capability[0] &&
        !p2pp_device_cert_has_capability(&cert, required_capability)) {
        set_reason(reason, "device certificate lacks required capability");
        return 0;
    }
    char *bytes = NULL;
    size_t bytes_len = 0;
    if (p2pp_envelope_signing_bytes(kind, author_hex, root_hex, cert_token,
                                    payload, payload_len,
                                    &bytes, &bytes_len) != 0) {
        set_reason(reason, "failed to encode signed envelope");
        return 0;
    }
    int ok = crypto_sign_verify_detached(
        sig, (const unsigned char *)bytes, bytes_len, cert.device_pk) == 0;
    free(bytes);
    if (!ok) {
        set_reason(reason, "invalid envelope signature");
        return 0;
    }
    return 1;
}
