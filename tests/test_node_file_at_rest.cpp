#include "node_file_at_rest.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {

void writeFile(const std::filesystem::path &path, const std::string &data,
               mode_t mode = 0600)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    ::chmod(path.c_str(), mode);
}

std::string readFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

mode_t fileMode(const std::filesystem::path &path)
{
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0)
        return 0;
    return st.st_mode & 0777;
}

} // namespace

int main()
{
    namespace fs = std::filesystem;
    const fs::path root = "test_node_file_at_rest_tmp";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);

    const fs::path key_path = root / "file.key";
    const fs::path wrong_key_path = root / "wrong.key";
    const fs::path short_key_path = root / "short.key";
    std::string key(32, '\0');
    for (size_t i = 0; i < key.size(); ++i)
        key[i] = static_cast<char>(0x41 + i);
    writeFile(key_path, key);
    writeFile(wrong_key_path, std::string(32, '\x5A'));
    writeFile(short_key_path, std::string(8, '\x11'));

    const std::string secret =
        std::string("{\"secret\":\"at-rest-value\"}\n") +
        std::string("binary\0bytes", 12);
    std::string error;
    std::string blob;
    CHECK(peeria::protectFileBytes(key_path.string(), secret, blob, error) &&
              peeria::isProtectedFileBlob(blob) &&
              blob.find(secret) == std::string::npos,
          "protectFileBytes writes a PEF1 blob without plaintext");
    std::string plain;
    CHECK(peeria::unprotectFileBytes(key_path.string(), blob, plain, error) &&
              plain == secret,
          "unprotectFileBytes restores exact bytes");
    std::string second_blob;
    CHECK(peeria::protectFileBytes(key_path.string(), secret, second_blob,
                                   error) &&
              second_blob != blob,
          "protectFileBytes uses a fresh random nonce");
    plain.clear();
    CHECK(!peeria::unprotectFileBytes(wrong_key_path.string(), second_blob,
                                      plain, error) &&
              error.find("decryption failed") != std::string::npos,
          "wrong key file cannot decrypt protected blob");
    CHECK(!peeria::protectFileBytes("", secret, blob, error) &&
              error.find("not configured") != std::string::npos,
          "empty key file is rejected for protection");
    CHECK(!peeria::protectFileBytes((root / "missing.key").string(), secret,
                                    blob, error) &&
              error.find("not found") != std::string::npos,
          "missing key file is rejected for protection");
    CHECK(!peeria::protectFileBytes(short_key_path.string(), secret, blob,
                                    error) &&
              error.find("at least 16") != std::string::npos,
          "short key file is rejected for protection");
    {
        auto corrupt = second_blob;
        corrupt.back() ^= 0xFF;
        plain.clear();
        CHECK(!peeria::unprotectFileBytes(key_path.string(), corrupt, plain,
                                          error) &&
                  error.find("decryption failed") != std::string::npos,
              "corrupted protected blob fails closed");
        std::string truncated = second_blob.substr(0, 10);
        plain.clear();
        CHECK(!peeria::unprotectFileBytes(key_path.string(), truncated, plain,
                                          error),
              "truncated protected blob fails closed");
    }

    const fs::path data_path = root / "state.json";
    CHECK(peeria::writeAtRestFile(data_path.string(), "", secret, error) &&
              fileMode(data_path) == 0600 && readFile(data_path) == secret &&
              !fs::exists(data_path.string() + ".tmp"),
          "writeAtRestFile without key writes private plaintext atomically");
    std::string read_back;
    bool exists = false;
    CHECK(peeria::readAtRestFile(data_path.string(), "", read_back, exists,
                                 error, true) &&
              exists && read_back == secret,
          "readAtRestFile reads plaintext when no key is configured");
    CHECK(!fs::exists(root / "missing.json") &&
              peeria::readAtRestFile((root / "missing.json").string(),
                                     key_path.string(), read_back, exists,
                                     error, true) &&
              !exists,
          "missing at-rest file reports not found");

    // Legacy plaintext is migrated to encrypted on first read with a key.
    CHECK(peeria::readAtRestFile(data_path.string(), key_path.string(),
                                 read_back, exists, error, true) &&
              exists && read_back == secret,
          "readAtRestFile with key returns legacy plaintext");
    const std::string migrated_raw = readFile(data_path);
    CHECK(peeria::isProtectedFileBlob(migrated_raw) &&
              migrated_raw.find("at-rest-value") == std::string::npos &&
              fileMode(data_path) == 0600,
          "readAtRestFile migrates legacy plaintext to PEF1 mode 0600");
    read_back.clear();
    exists = false;
    CHECK(peeria::readAtRestFile(data_path.string(), key_path.string(),
                                 read_back, exists, error, true) &&
              exists && read_back == secret,
          "migrated at-rest file decrypts with configured key");
    read_back.clear();
    exists = false;
    CHECK(!peeria::readAtRestFile(data_path.string(), wrong_key_path.string(),
                                  read_back, exists, error, true) &&
              error.find("decryption failed") != std::string::npos,
          "encrypted at-rest file rejects wrong key");
    read_back.clear();
    exists = false;
    CHECK(!peeria::readAtRestFile(data_path.string(), "", read_back, exists,
                                  error, true) &&
              error.find("seed_key_file") != std::string::npos,
          "encrypted at-rest file fails closed without configured key");
    CHECK(peeria::writeAtRestFile(data_path.string(), key_path.string(),
                                  secret, error) &&
              peeria::isProtectedFileBlob(readFile(data_path)) &&
              fileMode(data_path) == 0600,
          "writeAtRestFile with key writes protected mode-0600 file");
    CHECK(peeria::writeAtRestFile(data_path.string(), wrong_key_path.string(),
                                  "written-with-wrong-key", error),
          "writeAtRestFile encrypts with the configured key file");
    exists = false;
    CHECK(!peeria::readAtRestFile(data_path.string(), key_path.string(),
                                  read_back, exists, error, true),
          "file written with a different key cannot be read with the primary key");

    // Non-migrating read leaves a legacy plaintext file untouched.
    const fs::path legacy_path = root / "legacy.json";
    writeFile(legacy_path, "legacy plaintext\n");
    read_back.clear();
    exists = false;
    CHECK(peeria::readAtRestFile(legacy_path.string(), key_path.string(),
                                 read_back, exists, error, false) &&
              read_back == "legacy plaintext\n" &&
              readFile(legacy_path) == "legacy plaintext\n",
          "migrate_plaintext=false preserves legacy plaintext");

    fs::remove_all(root, ec);
    if (g_failures) {
        std::fprintf(stderr, "test_node_file_at_rest: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("test_node_file_at_rest: all checks passed\n");
    return 0;
}
