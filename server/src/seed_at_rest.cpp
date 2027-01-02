#include "seed_at_rest.h"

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

constexpr uint8_t kMagic[4] = {'P', 'S', 'D', '1'};
constexpr size_t kDerivedKeyBytes = 32;
constexpr size_t kBlobBytes =
    sizeof(kMagic) + crypto_secretbox_NONCEBYTES + 32 +
    crypto_secretbox_MACBYTES;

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

bool pathIsWithin(const std::filesystem::path &path,
                  const std::filesystem::path &root)
{
    if (root.empty())
        return false;
    auto it = root.begin();
    auto pit = path.begin();
    for (; it != root.end(); ++it, ++pit) {
        if (it->empty())
            continue;
        if (pit == path.end() || *pit != *it)
            return false;
    }
    return true;
}

bool deriveSeedKey(const std::string &key_file, uint8_t key[32],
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
    static const char ctx[] = "peeria-seed-at-rest-v1";
    if (crypto_generichash(key, kDerivedKeyBytes, material.data(),
                           material.size(),
                           reinterpret_cast<const unsigned char *>(ctx),
                           sizeof(ctx) - 1) != 0) {
        error = "seed key derivation failed";
        secureZero(material.data(), material.size());
        secureZero(key, kDerivedKeyBytes);
        return false;
    }
    secureZero(material.data(), material.size());
    return true;
}

bool encryptSeed(const uint8_t seed[32], const uint8_t key[32],
                 std::vector<uint8_t> &blob, std::string &error)
{
    blob.assign(kBlobBytes, 0);
    std::memcpy(blob.data(), kMagic, sizeof(kMagic));
    uint8_t *nonce = blob.data() + sizeof(kMagic);
    randombytes_buf(nonce, crypto_secretbox_NONCEBYTES);
    uint8_t *cipher = nonce + crypto_secretbox_NONCEBYTES;
    if (crypto_secretbox_easy(cipher, seed, 32, nonce, key) != 0) {
        error = "seed encryption failed";
        blob.clear();
        return false;
    }
    return true;
}

bool decryptSeed(const uint8_t key[32], const std::vector<uint8_t> &blob,
                 uint8_t seed_out[32], std::string &error)
{
    if (blob.size() != kBlobBytes ||
        std::memcmp(blob.data(), kMagic, sizeof(kMagic)) != 0) {
        error = "encrypted seed blob has an invalid format";
        secureZero(seed_out, 32);
        return false;
    }
    const uint8_t *nonce = blob.data() + sizeof(kMagic);
    const uint8_t *cipher = nonce + crypto_secretbox_NONCEBYTES;
    if (crypto_secretbox_open_easy(seed_out, cipher,
                                   kBlobBytes - sizeof(kMagic) -
                                       crypto_secretbox_NONCEBYTES,
                                   nonce, key) != 0) {
        error = "seed decryption failed (wrong key or corrupted file)";
        secureZero(seed_out, 32);
        return false;
    }
    return true;
}

bool writePrivateFileAtomic(const std::string &path,
                            const std::vector<uint8_t> &data,
                            std::string &error)
{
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

std::string seedPlainPath(const std::string &data_dir, const std::string &name)
{
    return (std::filesystem::path(data_dir) / name).string();
}

std::string seedEncryptedPath(const std::string &data_dir,
                              const std::string &name)
{
    return (std::filesystem::path(data_dir) / (name + ".enc")).string();
}

bool validSeedName(const std::string &name)
{
    return !name.empty() && name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos &&
           name.find("..") == std::string::npos;
}

bool removePlaintextSeed(const std::string &plain_path, std::string &error)
{
    if (::unlink(plain_path.c_str()) != 0 && errno != ENOENT) {
        error = "cannot remove legacy plaintext seed " + plain_path + ": " +
                std::strerror(errno);
        return false;
    }
    return true;
}

} // namespace

bool validateSeedKeyFile(const std::string &key_file,
                         const std::string &data_dir, std::string &error)
{
    error.clear();
    if (key_file.empty()) {
        error = "seed key file is not configured";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    uint8_t key[32];
    if (!deriveSeedKey(key_file, key, error))
        return false;
    secureZero(key, sizeof(key));
    if (!data_dir.empty()) {
        std::error_code ec;
        const std::filesystem::path key_path =
            std::filesystem::canonical(key_file, ec);
        if (!ec) {
            const std::filesystem::path data_root =
                std::filesystem::weakly_canonical(data_dir, ec);
            if (!ec && pathIsWithin(key_path, data_root)) {
                error = "seed key file must be stored outside the data directory";
                return false;
            }
        }
    }
    return true;
}

bool readSeedFile(const std::string &data_dir, const std::string &name,
                  const std::string &key_file, uint8_t seed_out[32],
                  bool &found, std::string &error)
{
    error.clear();
    found = false;
    if (!seed_out) {
        error = "invalid seed output buffer";
        return false;
    }
    if (!validSeedName(name)) {
        error = "invalid seed file name";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    const std::string plain_path = seedPlainPath(data_dir, name);
    const std::string enc_path = seedEncryptedPath(data_dir, name);
    if (key_file.empty()) {
        std::vector<uint8_t> encrypted_probe;
        std::string probe_error;
        if (readSmallFile(enc_path, encrypted_probe, 256, probe_error)) {
            error = "encrypted seed " + name +
                    ".enc exists but seed_key_file is not configured";
            return false;
        }
        if (!probe_error.empty()) {
            error = probe_error;
            return false;
        }
        std::vector<uint8_t> raw;
        const bool exists = readSmallFile(plain_path, raw, 256, error);
        if (!error.empty())
            return false;
        if (!exists)
            return true;
        if (raw.size() != 32) {
            error = name + " is not a 32-byte seed";
            return false;
        }
        std::memcpy(seed_out, raw.data(), 32);
        secureZero(raw.data(), raw.size());
        found = true;
        return true;
    }

    uint8_t key[32];
    if (!deriveSeedKey(key_file, key, error))
        return false;
    std::vector<uint8_t> blob;
    const bool enc_exists = readSmallFile(enc_path, blob, 256, error);
    if (!error.empty()) {
        secureZero(key, sizeof(key));
        return false;
    }
    if (enc_exists) {
        const bool ok = decryptSeed(key, blob, seed_out, error);
        secureZero(key, sizeof(key));
        if (!ok)
            return false;
        if (!removePlaintextSeed(plain_path, error)) {
            secureZero(seed_out, 32);
            return false;
        }
        found = true;
        return true;
    }
    std::vector<uint8_t> raw;
    const bool plain_exists = readSmallFile(plain_path, raw, 256, error);
    if (!error.empty()) {
        secureZero(key, sizeof(key));
        return false;
    }
    if (!plain_exists) {
        secureZero(key, sizeof(key));
        return true;
    }
    if (raw.size() != 32) {
        error = name + " is not a 32-byte seed";
        secureZero(raw.data(), raw.size());
        secureZero(key, sizeof(key));
        return false;
    }
    std::memcpy(seed_out, raw.data(), 32);
    secureZero(raw.data(), raw.size());
    std::vector<uint8_t> encrypted;
    if (!encryptSeed(seed_out, key, encrypted, error)) {
        secureZero(key, sizeof(key));
        secureZero(seed_out, 32);
        return false;
    }
    secureZero(key, sizeof(key));
    if (!writePrivateFileAtomic(enc_path, encrypted, error)) {
        secureZero(seed_out, 32);
        return false;
    }
    if (!removePlaintextSeed(plain_path, error)) {
        secureZero(seed_out, 32);
        return false;
    }
    found = true;
    return true;
}

bool saveSeedFile(const std::string &data_dir, const std::string &name,
                  const std::string &key_file, const uint8_t seed[32],
                  std::string &error)
{
    error.clear();
    if (!seed) {
        error = "invalid seed input buffer";
        return false;
    }
    if (!validSeedName(name)) {
        error = "invalid seed file name";
        return false;
    }
    if (key_file.empty()) {
        std::vector<uint8_t> raw(seed, seed + 32);
        const bool ok = writePrivateFileAtomic(
            seedPlainPath(data_dir, name), raw, error);
        secureZero(raw.data(), raw.size());
        return ok;
    }
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    uint8_t key[32];
    if (!deriveSeedKey(key_file, key, error))
        return false;
    std::vector<uint8_t> blob;
    if (!encryptSeed(seed, key, blob, error)) {
        secureZero(key, sizeof(key));
        return false;
    }
    secureZero(key, sizeof(key));
    if (!writePrivateFileAtomic(seedEncryptedPath(data_dir, name), blob, error))
        return false;
    return removePlaintextSeed(seedPlainPath(data_dir, name), error);
}

} // namespace peeria
