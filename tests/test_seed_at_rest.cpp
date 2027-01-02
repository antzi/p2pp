#include "seed_at_rest.h"

#include <algorithm>
#include <array>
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

std::vector<uint8_t> readFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
}

void writeFile(const std::filesystem::path &path,
               const std::vector<uint8_t> &data, mode_t mode = 0600)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(data.data()),
              static_cast<std::streamsize>(data.size()));
    out.close();
    ::chmod(path.c_str(), mode);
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
    const fs::path root = "test_seed_at_rest_tmp";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "data");

    const fs::path data_dir = root / "data";
    const fs::path key_path = root / "seed.key";
    const fs::path wrong_key_path = root / "wrong.key";
    const fs::path short_key_path = root / "short.key";
    const fs::path inside_key_path = data_dir / "inside.key";

    std::vector<uint8_t> key(32);
    for (size_t i = 0; i < key.size(); ++i)
        key[i] = static_cast<uint8_t>(0xA0 + i);
    std::vector<uint8_t> wrong_key(32, 0x5A);
    writeFile(key_path, key);
    writeFile(wrong_key_path, wrong_key);
    writeFile(short_key_path, std::vector<uint8_t>(8, 0x11));
    writeFile(inside_key_path, key);

    std::string err;
    CHECK(!peeria::validateSeedKeyFile("", data_dir.string(), err) &&
              !err.empty(),
          "empty seed key file path is rejected");
    CHECK(!peeria::validateSeedKeyFile((root / "missing.key").string(),
                                       data_dir.string(), err) &&
              err.find("not found") != std::string::npos,
          "missing seed key file is rejected");
    CHECK(!peeria::validateSeedKeyFile(short_key_path.string(),
                                       data_dir.string(), err) &&
              err.find("at least 16") != std::string::npos,
          "short seed key file is rejected");
    CHECK(!peeria::validateSeedKeyFile(inside_key_path.string(),
                                       data_dir.string(), err) &&
              err.find("outside") != std::string::npos,
          "seed key file inside the data directory is rejected");
    CHECK(peeria::validateSeedKeyFile(key_path.string(), data_dir.string(),
                                      err),
          "valid external seed key file is accepted");

    std::array<uint8_t, 32> seed {};
    for (size_t i = 0; i < seed.size(); ++i)
        seed[i] = static_cast<uint8_t>(i * 7 + 3);
    std::array<uint8_t, 32> out {};

    bool found = false;
    CHECK(peeria::readSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), out.data(), found, err) &&
              !found && err.empty(),
          "missing encrypted seed reports not found without error");
    CHECK(peeria::readSeedFile(data_dir.string(), "identity.seed", "",
                               out.data(), found, err) &&
              !found && err.empty(),
          "missing plaintext seed reports not found without error");

    CHECK(peeria::saveSeedFile(data_dir.string(), "plain.seed", "",
                               seed.data(), err) &&
              fileMode(data_dir / "plain.seed") == 0600,
          "plaintext seed saves mode 0600");
    CHECK(peeria::readSeedFile(data_dir.string(), "plain.seed", "",
                               out.data(), found, err) &&
              found && out == seed,
          "plaintext seed roundtrips");
    CHECK(!fs::exists(data_dir / "plain.seed.tmp"),
          "plaintext seed atomic temp file is removed");

    CHECK(peeria::saveSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), seed.data(), err),
          "encrypted seed saves with key file");
    CHECK(!fs::exists(data_dir / "identity.seed") &&
              fs::is_regular_file(data_dir / "identity.seed.enc"),
          "encrypted seed is stored only as .enc");
    CHECK(fileMode(data_dir / "identity.seed.enc") == 0600,
          "encrypted seed file is mode 0600");
    const auto first_blob = readFile(data_dir / "identity.seed.enc");
    CHECK(first_blob.size() == 76 &&
              !std::equal(seed.begin(), seed.end(), first_blob.begin()),
          "encrypted seed blob has expected size and does not start with plaintext");
    CHECK(std::search(first_blob.begin(), first_blob.end(), seed.begin(),
                      seed.end()) == first_blob.end(),
          "encrypted seed blob contains no plaintext seed bytes");

    CHECK(peeria::readSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), out.data(), found, err) &&
              found && out == seed,
          "encrypted seed roundtrips with correct key");
    out.fill(0);
    CHECK(!peeria::readSeedFile(data_dir.string(), "identity.seed",
                                wrong_key_path.string(), out.data(), found,
                                err) &&
              err.find("decrypt") != std::string::npos && !found,
          "encrypted seed rejects wrong key");
    CHECK(peeria::readSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), out.data(), found, err) &&
              out == seed,
          "failed decrypt does not corrupt subsequent reads");

    {
        uint8_t probe[32] = {};
        bool probe_found = false;
        std::string probe_error;
        CHECK(!peeria::readSeedFile(data_dir.string(), "identity.seed", "",
                                    probe, probe_found, probe_error) &&
                  probe_error.find("seed_key_file") != std::string::npos &&
                  !probe_found,
              "encrypted seed without configured key fails instead of regenerating identity");
    }

    writeFile(data_dir / "identity.seed",
              std::vector<uint8_t>(seed.begin(), seed.end()));
    out.fill(0);
    CHECK(peeria::readSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), out.data(), found, err) &&
              found && out == seed &&
              !fs::exists(data_dir / "identity.seed"),
              "encrypted read removes a stray plaintext seed file");

    CHECK(peeria::saveSeedFile(data_dir.string(), "identity.seed",
                               key_path.string(), seed.data(), err),
          "encrypted seed can be rewritten");
    const auto second_blob = readFile(data_dir / "identity.seed.enc");
    CHECK(second_blob != first_blob,
          "rewriting encrypted seed uses a fresh random nonce");

    {
        auto corrupt = second_blob;
        corrupt.back() ^= 0xFF;
        writeFile(data_dir / "identity.seed.enc", corrupt);
        out.fill(0);
        CHECK(!peeria::readSeedFile(data_dir.string(), "identity.seed",
                                    key_path.string(), out.data(), found, err) &&
                  !found,
              "tampered encrypted seed ciphertext is rejected");

        std::vector<uint8_t> truncated(corrupt.begin(), corrupt.end() - 4);
        writeFile(data_dir / "identity.seed.enc", truncated);
        out.fill(0);
        CHECK(!peeria::readSeedFile(data_dir.string(), "identity.seed",
                                    key_path.string(), out.data(), found, err) &&
                  !found,
              "truncated encrypted seed blob is rejected");

        std::vector<uint8_t> bad_magic = second_blob;
        bad_magic[0] = 'X';
        writeFile(data_dir / "identity.seed.enc", bad_magic);
        CHECK(!peeria::readSeedFile(data_dir.string(), "identity.seed",
                                    key_path.string(), out.data(), found, err) &&
                  !found,
              "encrypted seed with wrong magic is rejected");
    }

    {
        // Migration from a legacy plaintext seed to encrypted storage.
        writeFile(data_dir / "migrate.seed",
                  std::vector<uint8_t>(seed.begin(), seed.end()));
        std::array<uint8_t, 32> migrated {};
        bool migrated_found = false;
        CHECK(peeria::readSeedFile(data_dir.string(), "migrate.seed",
                                   key_path.string(), migrated.data(),
                                   migrated_found, err) &&
                  migrated_found && migrated == seed,
              "legacy plaintext seed migrates on first encrypted read");
        CHECK(!fs::exists(data_dir / "migrate.seed") &&
                  fs::is_regular_file(data_dir / "migrate.seed.enc") &&
                  fileMode(data_dir / "migrate.seed.enc") == 0600,
              "migration removes plaintext seed and writes mode-0600 .enc");
        migrated.fill(0);
        migrated_found = false;
        CHECK(peeria::readSeedFile(data_dir.string(), "migrate.seed",
                                   key_path.string(), migrated.data(),
                                   migrated_found, err) &&
                  migrated_found && migrated == seed,
              "migrated seed reads back with the same key");

        // A corrupted .enc file must not fall back to a still-present plaintext
        // file, and migration must not overwrite the encrypted file.
        writeFile(data_dir / "migrate.seed",
                  std::vector<uint8_t>(seed.begin(), seed.end()));
        writeFile(data_dir / "migrate.seed.enc", std::vector<uint8_t>(76, 0));
        migrated.fill(0);
        migrated_found = false;
        CHECK(!peeria::readSeedFile(data_dir.string(), "migrate.seed",
                                    key_path.string(), migrated.data(),
                                    migrated_found, err) &&
                  !migrated_found,
              "corrupted encrypted seed is not bypassed by a plaintext fallback");
        fs::remove(data_dir / "migrate.seed");
    }

    CHECK(!peeria::readSeedFile(data_dir.string(), "../escape", "",
                                out.data(), found, err) &&
              err.find("invalid seed file name") != std::string::npos,
          "path traversal seed name is rejected on read");
    CHECK(!peeria::saveSeedFile(data_dir.string(), "sub/seed", "",
                                seed.data(), err) &&
              err.find("invalid seed file name") != std::string::npos,
          "path traversal seed name is rejected on save");

    fs::remove_all(root, ec);
    if (g_failures) {
        std::fprintf(stderr, "test_seed_at_rest: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_seed_at_rest: all checks passed\n");
    return 0;
}
