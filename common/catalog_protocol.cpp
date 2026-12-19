#include "catalog_protocol.h"

#include <cstring>
#include <cstdio>
#include <ctime>
#include <cstdlib>

#include <sodium.h>

extern "C" {
#include "p2pp/daemon.h"
#include "p2pp/identity.h"
}

namespace peeria {
namespace catalog {

std::string toHex(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0f]);
    }
    return out;
}

bool fromHex(const std::string &hex, uint8_t *out, size_t bytes)
{
    if (!out || hex.size() != bytes * 2)
        return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < bytes; ++i) {
        int hi = nibble(hex[i * 2]);
        int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool isHex(const std::string &text, size_t hex_chars)
{
    if (text.size() != hex_chars)
        return false;
    for (char c : text) {
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F');
        if (!ok)
            return false;
    }
    return true;
}

std::string sha256Hex(const void *data, size_t len)
{
    uint8_t digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(digest,
                       static_cast<const unsigned char *>(data),
                       static_cast<unsigned long long>(len));
    return toHex(digest, sizeof(digest));
}

std::string sha256Hex(const std::string &data)
{
    return sha256Hex(data.data(), data.size());
}

void appendField(std::string &out, const std::string &value)
{
    out += std::to_string(value.size());
    out.push_back(':');
    out += value;
    out.push_back('\n');
}

void appendField(std::string &out, uint64_t value)
{
    appendField(out, std::to_string(value));
}

void appendField(std::string &out, int value)
{
    appendField(out, std::to_string(value));
}

bool envelopeSigningBytes(const std::string &kind,
                          const std::string &payload,
                          const std::string &author_hex,
                          const std::string &root_pk_hex,
                          const std::string &device_pk_hex,
                          const std::string &device_cert_token,
                          const std::vector<std::string> &root_chain,
                          std::string &out,
                          std::string &error)
{
    (void)root_chain;
    out.clear();
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    if (!isHex(author_hex, 64) || !isHex(root_pk_hex, 64) ||
        !isHex(device_pk_hex, 64)) {
        error = "incomplete catalog auth fields";
        return false;
    }
    if (device_cert_token.empty()) {
        error = "missing device certificate";
        return false;
    }
    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(device_cert_token.c_str(), &cert) != 0) {
        error = "invalid device certificate token";
        return false;
    }
    uint8_t declared[32], root[32];
    if (!fromHex(device_pk_hex, declared, 32) ||
        !fromHex(root_pk_hex, root, 32) ||
        std::memcmp(cert.device_pk, declared, 32) != 0 ||
        std::memcmp(cert.root_pk, root, 32) != 0) {
        error = "device key does not match certificate";
        return false;
    }
    char *bytes = nullptr;
    size_t bytes_len = 0;
    if (p2pp_envelope_signing_bytes(kind.c_str(), author_hex.c_str(),
                                    root_pk_hex.c_str(),
                                    device_cert_token.c_str(),
                                    reinterpret_cast<const uint8_t *>(payload.data()),
                                    payload.size(), &bytes, &bytes_len) != 0 ||
        !bytes) {
        error = "failed to encode signing payload";
        return false;
    }
    out.assign(bytes, bytes_len);
    std::free(bytes);
    return true;
}

bool signBytesDetached(const std::string &bytes, const uint8_t sk[64],
                       std::string &sig_hex, std::string &error)
{
    sig_hex.clear();
    if (!sk) {
        error = "missing signing key";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    uint8_t sig[crypto_sign_BYTES];
    if (crypto_sign_detached(sig, nullptr,
                             reinterpret_cast<const unsigned char *>(bytes.data()),
                             bytes.size(), sk) != 0) {
        error = "signing failed";
        return false;
    }
    sig_hex = toHex(sig, sizeof(sig));
    return true;
}

bool signEnvelopePayload(const std::string &kind,
                         const std::string &payload,
                         const std::string &author_hex,
                         const std::string &root_pk_hex,
                         const std::string &device_pk_hex,
                         const std::string &device_cert_token,
                         const std::vector<std::string> &root_chain,
                         const uint8_t sk[64],
                         std::string &sig_hex,
                         std::string &error)
{
    sig_hex.clear();
    std::string bytes;
    if (!envelopeSigningBytes(kind, payload, author_hex, root_pk_hex,
                              device_pk_hex, device_cert_token, root_chain,
                              bytes, error))
        return false;
    return signBytesDetached(bytes, sk, sig_hex, error);
}

bool verifyEnvelopePayload(const std::string &kind,
                           const std::string &payload,
                           const std::string &author_hex,
                           const std::string &root_pk_hex,
                           const std::string &device_pk_hex,
                           const std::string &device_cert_token,
                           const std::vector<std::string> &root_chain,
                           const std::string &sig_hex,
                           const char *required_capability,
                           uint64_t now,
                           uint64_t skew_seconds,
                           std::string &error)
{
    if (sodium_init() < 0) {
        error = "libsodium init failed";
        return false;
    }
    if (!isHex(author_hex, 64) || !isHex(root_pk_hex, 64) ||
        !isHex(device_pk_hex, 64) || !isHex(sig_hex, 128)) {
        error = "incomplete or malformed auth fields";
        return false;
    }
    if (device_cert_token.empty()) {
        error = "missing device certificate";
        return false;
    }
    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(device_cert_token.c_str(), &cert) != 0) {
        error = "invalid device certificate token";
        return false;
    }
    uint8_t dev[32], root[32];
    if (!fromHex(device_pk_hex, dev, 32) || !fromHex(root_pk_hex, root, 32) ||
        std::memcmp(cert.device_pk, dev, 32) != 0 ||
        std::memcmp(cert.root_pk, root, 32) != 0) {
        error = "device certificate key mismatch";
        return false;
    }

    std::vector<const char *> chain_ptrs;
    chain_ptrs.reserve(root_chain.size());
    for (const std::string &tok : root_chain)
        chain_ptrs.push_back(tok.c_str());

    const char *reason = nullptr;
    int ok = p2pp_envelope_verify_chain(
        kind.c_str(), author_hex.c_str(), root_pk_hex.c_str(),
        device_cert_token.c_str(),
        chain_ptrs.empty() ? nullptr : chain_ptrs.data(), chain_ptrs.size(),
        reinterpret_cast<const uint8_t *>(payload.data()), payload.size(),
        "ed25519", sig_hex.c_str(), required_capability, now, skew_seconds,
        &reason);
    if (!ok) {
        error = reason ? reason : "signature verification failed";
        return false;
    }
    return true;
}

bool makeAuthFields(const uint8_t root_sk[64],
                    const uint8_t device_sk[64],
                    const std::string &name,
                    const std::string &kind,
                    const std::string &capabilities,
                    uint64_t issued_at,
                    uint64_t expires_at,
                    AuthFields &out,
                    std::string &error)
{
    if (!root_sk || !device_sk || sodium_init() < 0) {
        error = "invalid key material";
        return false;
    }
    uint8_t root_pk[32], device_pk[32];
    if (crypto_sign_ed25519_sk_to_pk(root_pk, root_sk) != 0 ||
        crypto_sign_ed25519_sk_to_pk(device_pk, device_sk) != 0) {
        error = "failed to derive public keys";
        return false;
    }
    p2pp_device_cert_t cert;
    std::memset(&cert, 0, sizeof(cert));
    std::snprintf(cert.root_alg, sizeof(cert.root_alg), "%s", P2PP_ALG_ED25519);
    std::snprintf(cert.device_alg, sizeof(cert.device_alg), "%s", P2PP_ALG_ED25519);
    std::snprintf(cert.enc_alg, sizeof(cert.enc_alg), "%s", P2PP_ALG_X25519);
    std::memcpy(cert.root_pk, root_pk, 32);
    std::memcpy(cert.device_pk, device_pk, 32);
    if (crypto_sign_ed25519_pk_to_curve25519(cert.enc_pk, device_pk) != 0) {
        error = "failed to derive encryption key";
        return false;
    }
    std::snprintf(cert.name, sizeof(cert.name), "%s",
                  name.empty() ? "Peeria device" : name.c_str());
    std::snprintf(cert.kind, sizeof(cert.kind), "%s",
                  kind.empty() ? "primary" : kind.c_str());
    std::snprintf(cert.capabilities, sizeof(cert.capabilities), "%s",
                  capabilities.empty() ? "post" : capabilities.c_str());
    cert.issued_at = issued_at;
    cert.expires_at = expires_at;
    uint8_t serial[16];
    randombytes_buf(serial, sizeof(serial));
    p2pp_bytes_to_hex(serial, sizeof(serial), cert.serial);
    if (p2pp_device_cert_sign(&cert, root_sk) != 0) {
        error = "failed to sign device certificate";
        return false;
    }
    char *token = p2pp_device_cert_to_token(&cert);
    if (!token) {
        error = "failed to encode device certificate";
        return false;
    }
    out.root_pk = toHex(root_pk, 32);
    out.device_pk = toHex(device_pk, 32);
    out.device_cert = token;
    std::free(token);
    out.root_chain.clear();
    out.sig.clear();
    return true;
}

} // namespace catalog
} // namespace peeria
