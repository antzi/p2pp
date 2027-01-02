#ifndef PEERIA_SERVER_NODE_FILE_AT_REST_H
#define PEERIA_SERVER_NODE_FILE_AT_REST_H

#include <string>

namespace peeria {

/* Optional at-rest encryption for Peeria Node operational files using the same
   external key-file material as seed encryption, with a distinct
   domain-separation context. Protected files use a 'PEF1' magic followed by a
   random nonce and XSalsa20-Poly1305 ciphertext; key files must contain at
   least 16 bytes. Legacy plaintext files are accepted and migrated on read
   when a key file is configured; protected files fail closed without the
   correct key. */

bool isProtectedFileBlob(const std::string &raw);
bool protectFileBytes(const std::string &key_file,
                      const std::string &plaintext, std::string &blob,
                      std::string &error);
bool unprotectFileBytes(const std::string &key_file, const std::string &blob,
                        std::string &plaintext, std::string &error);
bool readAtRestFile(const std::string &path, const std::string &key_file,
                    std::string &out, bool &exists, std::string &error,
                    bool migrate_plaintext = true);
bool writeAtRestFile(const std::string &path, const std::string &key_file,
                     const std::string &data, std::string &error);

} // namespace peeria

#endif
