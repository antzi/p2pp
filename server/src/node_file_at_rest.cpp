#include "node_file_at_rest.h"

#include <sodium.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace peeria {

namespace {

constexpr uint8_t kMagic[4] = {'P', 'E', 'F', '1'};
constexpr size_t kDerivedKeyBytes = 32;
constexpr size_t kOverhead =
    sizeof(kMagic) + crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES;

void secureZero(void *data, size_t len)
{
    if (data && len)
        sodium_memzero(data, len);
}

bool readSmallFile(const std::string &path, std::vector<uint8_t> &out,
                   size_t max_bytes, std::string &error)
{
    error.clear();
    out.clear();
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        if (errno == ENOENT)
            return false;
        error = "cannot stat " + path + ": " + std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        error = "not a regular file: " + path;
        return false;
    }
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > max_bytes) {
        error = "file is too large: " + path;
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    if (!out.empty() &&
        !in.read(reinterpret_cast<char *>(out.data()),
                 static_cast<std::streamsize>(out.size()))) {
        error = "cannot read " + path;
        out.clear();
        return false;
    }
    return true;
}

bool deriveKey(const std::string &key_file, uint8_t key[32],
               std::string &error)
{
    error.clear();
    if (key_file.empty()) {
        error = "seed key file is not configured";
        return false;
    }
    std::vector<uint8_t> material;
    if (!readSmallFile(key_file, material, 4096, error)) {
        if (error.empty())
            error = "seed key file not found: " + key_file;
        secureZero(key, kDerivedKeyBytes);
        return false;
    }
    if (material.size() < 16) {
        error = "seed key file must contain at least 16 bytes";
        secureZero(material.data(), material.size());
        secureZero(key, kDerivedKeyBytes);
        return false;
    }
    static const char ctx[] = "peeria-node-file-at-rest-v1";
    if (crypto_generichash(key, kDerivedKeyBytes, material.data(),
                           material.size(),
                           reinterpret_cast<const unsigned char *>(ctx),
                           sizeof(ctx) - 1) != 0) {
        error = "at-rest key derivation failed";
        secureZero(material.data(), material.size());
        secureZero(key, kDerivedKeyBytes);
        return false;
    }
    secureZero(material.data(), material.size());
    return true;
}

bool writePrivateFileAtomic(const std::string &path,
                            const std::string &data, std::string &error)
{
    error.clear();
    const std::string temp = path + ".tmp";
    const int fd = ::open(temp.c_str(),
                          O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        error = "cannot create " + temp + ": " + std::strerror(errno);
        return false;
    }
    if (::fchmod(fd, 0600) != 0) {
        error = "cannot secure " + temp + ": " + std::strerror(errno);
        ::close(fd);
        ::unlink(temp.c_str());
        return false;
    }
    size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written,
                                  data.size() - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            error = "cannot write " + temp + ": " + std::strerror(errno);
            ::close(fd);
            ::unlink(temp.c_str());
            return false;
        }
        if (n == 0) {
            error = "cannot write " + temp + ": short write";
            ::close(fd);
            ::unlink(temp.c_str());
            return false;
        }
        written += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0 && errno != EINVAL && errno != EROFS) {
        error = "cannot sync " + temp + ": " + std::strerror(errno);
        ::close(fd);
        ::unlink(temp.c_str());
        return false;
    }
    ::close(fd);
    if (::rename(temp.c_str(), path.c_str()) != 0) {
        error = "cannot replace " + path + ": " + std::strerror(errno);
        ::unlink(temp.c_str());
        return false;
    }
    return true;
}

bool readWholeFile(const std::string &path, std::string &out, bool &exists,
                   std::string &error)
{
    error.clear();
    out.clear();
    exists = false;
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        if (errno == ENOENT)
            return true;
        error = "cannot stat " + path + ": " + std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        error = "not a regular file: " + path;
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    if (!out.empty() &&
        !in.read(&out[0], static_cast<std::streamsize>(out.size()))) {
        error = "cannot read " + path;
        out.clear();
        return false;
    }
    exists = true;
    return true;
}

} // namespace

bool isProtectedFileBlob(const std::string &raw)
{
    return raw.size() >= sizeof(kMagic) &&
           std::memcmp(raw.data(), kMagic, sizeof(kMagic)) == 0;
}

bool protectFileBytes(const std::string &key_file,
                      const std::string &plaintext, std::string &blob,
                      std::string &error)
{
    error.clear();
    blob.clear();
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    uint8_t key[32];
    if (!deriveKey(key_file, key, error))
        return false;
    std::vector<uint8_t> out(kOverhead + plaintext.size());
    std::memcpy(out.data(), kMagic, sizeof(kMagic));
    uint8_t *nonce = out.data() + sizeof(kMagic);
    randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
    uint8_t *cipher = nonce + crypto_secretbox_NONCEBYTES;
    const int rc = crypto_secretbox_easy(
        cipher,
        reinterpret_cast<const unsigned char *>(plaintext.data()),
        plaintext.size(), nonce, key);
    secureZero(key, sizeof(key));
    if (rc != 0) {
        error = "at-rest encryption failed";
        return false;
    }
    blob.assign(reinterpret_cast<const char *>(out.data()), out.size());
    return true;
}

bool unprotectFileBytes(const std::string &key_file, const std::string &blob,
                        std::string &plaintext, std::string &error)
{
    error.clear();
    plaintext.clear();
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    if (blob.size() < kOverhead ||
        std::memcmp(blob.data(), kMagic, sizeof(kMagic)) != 0) {
        error = "encrypted at-rest file has an invalid format";
        return false;
    }
    uint8_t key[32];
    if (!deriveKey(key_file, key, error))
        return false;
    const uint8_t *nonce =
        reinterpret_cast<const uint8_t *>(blob.data()) + sizeof(kMagic);
    const uint8_t *cipher = nonce + crypto_secretbox_NONCEBYTES;
    const size_t plain_len = blob.size() - kOverhead;
    std::vector<uint8_t> out(plain_len);
    const int rc = crypto_secretbox_open_easy(
        out.data(), cipher, blob.size() - sizeof(kMagic) -
                                crypto_secretbox_NONCEBYTES,
        nonce, key);
    secureZero(key, sizeof(key));
    if (rc != 0) {
        if (!out.empty())
            secureZero(out.data(), out.size());
        error = "at-rest decryption failed (wrong key or corrupted file)";
        return false;
    }
    plaintext.assign(reinterpret_cast<const char *>(out.data()), out.size());
    if (!out.empty())
        secureZero(out.data(), out.size());
    return true;
}

bool readAtRestFile(const std::string &path, const std::string &key_file,
                    std::string &out, bool &exists, std::string &error,
                    bool migrate_plaintext)
{
    error.clear();
    out.clear();
    exists = false;
    std::string raw;
    if (!readWholeFile(path, raw, exists, error))
        return false;
    if (!exists)
        return true;
    if (isProtectedFileBlob(raw)) {
        if (key_file.empty()) {
            error = "encrypted at-rest file " + path +
                    " requires seed_key_file to be configured";
            return false;
        }
        if (!unprotectFileBytes(key_file, raw, out, error)) {
            error = path + ": " + error;
            return false;
        }
        return true;
    }
    out = raw;
    if (migrate_plaintext && !key_file.empty()) {
        std::string protected_blob;
        if (!protectFileBytes(key_file, out, protected_blob, error) ||
            !writePrivateFileAtomic(path, protected_blob, error))
            return false;
    }
    return true;
}

bool writeAtRestFile(const std::string &path, const std::string &key_file,
                     const std::string &data, std::string &error)
{
    error.clear();
    if (key_file.empty())
        return writePrivateFileAtomic(path, data, error);
    std::string blob;
    if (!protectFileBytes(key_file, data, blob, error))
        return false;
    return writePrivateFileAtomic(path, blob, error);
}

} // namespace peeria
