#ifndef PEERIA_SERVER_SEED_AT_REST_H
#define PEERIA_SERVER_SEED_AT_REST_H

#include <cstdint>
#include <string>

namespace peeria {

/* Optional key-file encryption for Peeria Node identity seed files at rest.
   When seed_key_file is non-empty, seeds are stored as
   <data_dir>/<name>.enc (mode 0600) containing a PSD1 magic, random nonce and
   XSalsa20-Poly1305 ciphertext under a 32-byte key derived from the key file
   with domain-separated BLAKE2b. The key file must contain at least 16 bytes
   of random key material and must live outside data_dir (for example a
   systemd credential such as /run/credentials/peeria-node.service/seed_key).
   Existing plaintext seeds are migrated to encrypted files and removed on
   first load. When a .enc seed exists but no key file is configured, reads
   fail rather than silently generating a fresh identity. */
bool validateSeedKeyFile(const std::string &key_file,
                         const std::string &data_dir, std::string &error);
bool readSeedFile(const std::string &data_dir, const std::string &name,
                  const std::string &key_file, uint8_t seed_out[32],
                  bool &found, std::string &error);
bool saveSeedFile(const std::string &data_dir, const std::string &name,
                  const std::string &key_file, const uint8_t seed[32],
                  std::string &error);

} // namespace peeria

#endif
