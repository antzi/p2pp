#ifndef PEERIA_COMMON_CATALOG_PROTOCOL_H
#define PEERIA_COMMON_CATALOG_PROTOCOL_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct AuthFields {
    std::string root_pk;
    std::string device_pk;
    std::string device_cert;
    std::vector<std::string> root_chain;
    std::string sig;
};

std::string toHex(const uint8_t *data, size_t len);
bool fromHex(const std::string &hex, uint8_t *out, size_t bytes);
bool isHex(const std::string &text, size_t hex_chars);
std::string sha256Hex(const void *data, size_t len);
std::string sha256Hex(const std::string &data);

void appendField(std::string &out, const std::string &value);
void appendField(std::string &out, uint64_t value);
void appendField(std::string &out, int value);

/* Canonical bytes signed by the catalog envelope for the given auth fields.
   Checks that the device certificate matches device_pk/root_pk. */
bool envelopeSigningBytes(const std::string &kind,
                          const std::string &payload,
                          const std::string &author_hex,
                          const std::string &root_pk_hex,
                          const std::string &device_pk_hex,
                          const std::string &device_cert_token,
                          const std::vector<std::string> &root_chain,
                          std::string &out,
                          std::string &error);

bool signEnvelopePayload(const std::string &kind,
                         const std::string &payload,
                         const std::string &author_hex,
                         const std::string &root_pk_hex,
                         const std::string &device_pk_hex,
                         const std::string &device_cert_token,
                         const std::vector<std::string> &root_chain,
                         const uint8_t sk[64],
                         std::string &sig_hex,
                         std::string &error);

bool signBytesDetached(const std::string &bytes, const uint8_t sk[64],
                       std::string &sig_hex, std::string &error);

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
                           std::string &error);

/* Create auth fields carrying a device certificate for `device_sk`.
   If device_sk == root_sk the primary-style cert is issued. */
bool makeAuthFields(const uint8_t root_sk[64],
                    const uint8_t device_sk[64],
                    const std::string &name,
                    const std::string &kind,
                    const std::string &capabilities,
                    uint64_t issued_at,
                    uint64_t expires_at,
                    AuthFields &out,
                    std::string &error);

} // namespace catalog
} // namespace peeria

#endif
