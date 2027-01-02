#include "node.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

#include <sodium.h>

#include "json.h"
#include "media.h"
#include "node_file_at_rest.h"
#include "seed_at_rest.h"

extern "C" {
#include "p2pp/identity.h"
#include "p2pp/log.h"
}

namespace {

using peeria::json::Value;
using peeria::json::quote;
namespace cat = peeria::catalog;

std::string hexOf(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint64_t nowUnix()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

std::string trimCopy(std::string s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool looksHex(const std::string &s, size_t n)
{
    if (s.size() != n) return false;
    for (unsigned char c : s)
        if (!std::isxdigit(c)) return false;
    return true;
}

bool parseHex(const std::string &s, uint8_t *out, size_t bytes)
{
    if (s.size() != bytes * 2) return false;
    return p2pp_hex_to_bytes(s.c_str(), out, bytes) == 0;
}

std::string randomHex(size_t bytes)
{
    if (sodium_init() < 0) return std::string();
    std::vector<uint8_t> buf(bytes);
    randombytes_buf(buf.data(), buf.size());
    return hexOf(buf.data(), buf.size());
}

std::string readTextFile(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writePrivateTextFile(const std::string &path, const std::string &data,
                          std::string &error)
{
    std::error_code ec;
    std::filesystem::path p(path);
    std::filesystem::create_directories(p.parent_path(), ec);
    if (ec) {
        error = "cannot create directory: " + ec.message();
        return false;
    }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            error = "cannot write file: " + path;
            return false;
        }
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) {
            error = "cannot write file: " + path;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    chmod(tmp.c_str(), 0600);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "cannot finalize file: " + ec.message();
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

std::string stringArrayJson(const std::vector<std::string> &items)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const std::string &s : items) {
        if (!first) out << ",";
        first = false;
        out << quote(s);
    }
    out << "]";
    return out.str();
}

std::string recoveryManifestBytes(const std::string &bundle_id,
                                  const std::string &identity_id,
                                  const std::string &root_pk,
                                  uint64_t root_seq, uint64_t issued_at,
                                  uint64_t directory_revision,
                                  const std::string &recovery_token,
                                  const std::string &directory_sha256)
{
    std::ostringstream out;
    out << "peeria-recovery-manifest-v1\n"
        << "bundle_id=" << bundle_id << "\n"
        << "identity_id=" << identity_id << "\n"
        << "root_pk=" << root_pk << "\n"
        << "root_seq=" << root_seq << "\n"
        << "issued_at=" << issued_at << "\n"
        << "directory_revision=" << directory_revision << "\n"
        << "recovery_token=" << recovery_token << "\n"
        << "directory_sha256=" << directory_sha256 << "\n";
    return out.str();
}

bool verifyRecoveryBundleRaw(const std::string &raw, std::string &identity_id,
                             std::string &root_pk, uint64_t &root_seq,
                             uint64_t &issued_at, uint64_t &directory_revision,
                             std::string &error)
{
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "invalid recovery bundle JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("format", "") != "peeria-recovery-bundle-v1") {
        error = "unsupported recovery bundle format";
        return false;
    }
    const std::string bundle_id = lower(root.getString("bundle_id", ""));
    identity_id = lower(root.getString("identity_id", ""));
    root_pk = lower(root.getString("root_pk", ""));
    const uint64_t seq = static_cast<uint64_t>(root.getInt("root_seq", -1));
    issued_at = static_cast<uint64_t>(root.getInt("issued_at", 0));
    directory_revision = static_cast<uint64_t>(
        root.getInt("device_directory_revision", 0));
    const std::string recovery_token = root.getString("recovery_token", "");
    const std::string directory_raw = root.getString("device_directory", "");
    const std::string directory_sha = lower(root.getString("directory_sha256", ""));
    const std::string manifest_sig = lower(root.getString("manifest_sig", ""));
    const std::string manifest_alg = lower(root.getString("manifest_sig_alg", "ed25519"));
    if (!looksHex(bundle_id, 64) || !looksHex(identity_id, 64) ||
        !looksHex(root_pk, 64)) {
        error = "recovery bundle has invalid identity/bundle fields";
        return false;
    }
    if (recovery_token.rfind("peeria-identity-recovery-v1.", 0) != 0) {
        error = "recovery bundle has no full identity recovery token";
        return false;
    }
    if (directory_raw.empty() || !looksHex(directory_sha, 64) ||
        manifest_alg != "ed25519" || !looksHex(manifest_sig, 128)) {
        error = "recovery bundle manifest is incomplete";
        return false;
    }
    char dir_hash[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(), dir_hash) != 0 ||
        lower(dir_hash) != directory_sha) {
        error = "recovery bundle device directory hash mismatch";
        return false;
    }
    const Value *chain_v = root.get("root_chain");
    if (!chain_v || !chain_v->isArray()) {
        error = "recovery bundle root_chain is missing";
        return false;
    }
    std::vector<std::string> chain;
    for (const Value &tv : chain_v->array) {
        if (!tv.isString() || tv.string.empty()) {
            error = "recovery bundle root_chain is invalid";
            return false;
        }
        chain.push_back(tv.string);
    }
    if (chain.size() != seq) {
        error = "recovery bundle root_seq does not match root_chain";
        return false;
    }
    uint8_t identity_pk[32], bundle_root_pk[32], current_root_pk[32];
    if (p2pp_hex_to_bytes(identity_id.c_str(), identity_pk, 32) != 0 ||
        p2pp_hex_to_bytes(root_pk.c_str(), bundle_root_pk, 32) != 0) {
        error = "recovery bundle has invalid keys";
        return false;
    }
    std::vector<const char *> chain_ptrs;
    chain_ptrs.reserve(chain.size());
    for (const std::string &tok : chain)
        chain_ptrs.push_back(tok.c_str());
    p2pp_root_chain_t parsed_chain;
    const char *reason = nullptr;
    if (p2pp_root_chain_from_tokens(
            identity_pk, 0, chain_ptrs.empty() ? nullptr : chain_ptrs.data(),
            chain_ptrs.size(), nowUnix(), P2PP_CLOCK_SKEW_SECONDS,
            &parsed_chain, &reason) != 0) {
        error = std::string("recovery bundle root chain invalid: ") +
                (reason ? reason : "verification failed");
        return false;
    }
    char current_alg[16] = {0};
    if (p2pp_root_chain_current(&parsed_chain, nowUnix(),
                                P2PP_CLOCK_SKEW_SECONDS, current_root_pk,
                                current_alg, nullptr, &reason) != 0 ||
        strcmp(current_alg, P2PP_ALG_ED25519) != 0 ||
        memcmp(current_root_pk, bundle_root_pk, 32) != 0) {
        error = std::string("recovery bundle current root mismatch: ") +
                (reason ? reason : "key mismatch");
        return false;
    }
    const std::string manifest = recoveryManifestBytes(
        bundle_id, identity_id, root_pk, seq, issued_at, directory_revision,
        recovery_token, directory_sha);
    uint8_t sig[64];
    if (sodium_hex2bin(sig, sizeof(sig), manifest_sig.c_str(),
                       manifest_sig.size(), nullptr, nullptr, nullptr) != 0 ||
        crypto_sign_verify_detached(sig,
                                    reinterpret_cast<const unsigned char *>(manifest.data()),
                                    manifest.size(), bundle_root_pk) != 0) {
        error = "recovery bundle manifest signature invalid";
        return false;
    }
    DeviceDirectory dir;
    std::string dir_error;
    if (!verifyDeviceDirectoryJson(directory_raw, identity_id, dir, dir_error)) {
        error = "recovery bundle device directory invalid: " + dir_error;
        return false;
    }
    if (lower(dir.root_pk_hex) != root_pk ||
        lower(dir.identity_pk_hex) != identity_id ||
        dir.revision != directory_revision) {
        error = "recovery bundle device directory metadata mismatch";
        return false;
    }
    if (dir.root_chain_tokens.size() != seq) {
        error = "recovery bundle device directory root chain mismatch";
        return false;
    }
    for (size_t i = 0; i < seq; i++) {
        if (dir.root_chain_tokens[i] != chain[i]) {
            error = "recovery bundle device directory root chain differs";
            return false;
        }
    }
    root_seq = seq;
    return true;
}

std::string stripTrailingJson(const std::string &s)
{
    return trimCopy(s);
}

bool normalizeReplicaOrigin(const std::string &raw, std::string &out,
                            std::string &error)
{
    const std::string v = trimCopy(raw);
    if (v.rfind("http://", 0) != 0) {
        error = "backup replica target URL must start with http:// (host[:port])";
        return false;
    }
    std::string rest = v.substr(7);
    const size_t cut = rest.find_first_of("/?#");
    if (cut != std::string::npos) {
        if (rest.substr(cut) != "/") {
            error = "backup replica target URL must be an origin (host[:port])";
            return false;
        }
        rest = rest.substr(0, cut);
    }
    if (rest.empty() ||
        rest.find_first_of(" \t\r\n") != std::string::npos) {
        error = "backup replica target URL is invalid";
        return false;
    }
    out = "http://" + rest;
    return true;
}

std::string ownDeviceShareManifestBytes(const std::string &share_id,
                                        const std::string &identity_id,
                                        const std::string &root_pk,
                                        uint64_t root_seq, uint64_t issued_at,
                                        const std::string &recipient_device_pk,
                                        const std::string &recipient_enc_pk,
                                        const std::string &directory_sha256,
                                        const std::string &recovery_sha256)
{
    std::ostringstream out;
    out << "peeria-own-device-share-manifest-v1\n"
        << "share_id=" << share_id << "\n"
        << "identity_id=" << identity_id << "\n"
        << "root_pk=" << root_pk << "\n"
        << "root_seq=" << root_seq << "\n"
        << "issued_at=" << issued_at << "\n"
        << "recipient_device_pk=" << recipient_device_pk << "\n"
        << "recipient_enc_pk=" << recipient_enc_pk << "\n"
        << "directory_sha256=" << directory_sha256 << "\n"
        << "recovery_sha256=" << recovery_sha256 << "\n";
    return out.str();
}

bool verifyOwnDeviceShareRaw(const std::string &raw,
                             const std::string &expected_recipient_device_pk,
                             std::string &identity_id, std::string &root_pk,
                             uint64_t &root_seq, uint64_t &issued_at,
                             uint64_t &directory_revision,
                             std::string &error)
{
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "invalid own-device share JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("format", "") != "peeria-own-device-share-v1") {
        error = "unsupported own-device share format";
        return false;
    }
    const std::string share_id = lower(root.getString("share_id", ""));
    identity_id = lower(root.getString("identity_id", ""));
    root_pk = lower(root.getString("root_pk", ""));
    const uint64_t seq = static_cast<uint64_t>(root.getInt("root_seq", -1));
    issued_at = static_cast<uint64_t>(root.getInt("issued_at", 0));
    directory_revision = static_cast<uint64_t>(
        root.getInt("device_directory_revision", 0));
    const std::string recipient_device_pk =
        lower(root.getString("recipient_device_pk", ""));
    const std::string recipient_enc_pk =
        lower(root.getString("recipient_enc_pk", ""));
    const std::string directory_raw = root.getString("device_directory", "");
    const std::string directory_sha = lower(root.getString("directory_sha256", ""));
    const std::string recovery_hex = lower(root.getString("recovery_ciphertext", ""));
    const std::string recovery_sha = lower(root.getString("recovery_sha256", ""));
    const std::string sig_hex = lower(root.getString("sig", ""));
    const std::string sig_alg = lower(root.getString("sig_alg", "ed25519"));
    if (!looksHex(share_id, 64) || !looksHex(identity_id, 64) ||
        !looksHex(root_pk, 64) || !looksHex(recipient_device_pk, 64) ||
        !looksHex(recipient_enc_pk, 64)) {
        error = "own-device share has invalid identifier/key fields";
        return false;
    }
    if (!expected_recipient_device_pk.empty() &&
        recipient_device_pk != lower(expected_recipient_device_pk)) {
        error = "own-device share is addressed to a different device";
        return false;
    }
    if (directory_raw.empty() || !looksHex(directory_sha, 64) ||
        sig_alg != "ed25519" || !looksHex(sig_hex, 128)) {
        error = "own-device share manifest is incomplete";
        return false;
    }
    if (recovery_hex.size() != (64 + crypto_box_SEALBYTES) * 2 ||
        !looksHex(recovery_hex, recovery_hex.size()) ||
        !looksHex(recovery_sha, 64)) {
        error = "own-device share recovery ciphertext is invalid";
        return false;
    }
    char dir_hash[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(),
                        dir_hash) != 0 ||
        lower(dir_hash) != directory_sha) {
        error = "own-device share device directory hash mismatch";
        return false;
    }
    std::vector<unsigned char> cipher((64 + crypto_box_SEALBYTES));
    if (sodium_hex2bin(cipher.data(), cipher.size(), recovery_hex.c_str(),
                       recovery_hex.size(), nullptr, nullptr, nullptr) != 0) {
        error = "own-device share recovery ciphertext encoding invalid";
        return false;
    }
    char recovery_hash[65] = {0};
    if (p2pp_sha256_hex(reinterpret_cast<const char *>(cipher.data()),
                        cipher.size(), recovery_hash) != 0 ||
        lower(recovery_hash) != recovery_sha) {
        error = "own-device share recovery ciphertext hash mismatch";
        return false;
    }
    const Value *chain_v = root.get("root_chain");
    if (!chain_v || !chain_v->isArray()) {
        error = "own-device share root_chain is missing";
        return false;
    }
    std::vector<std::string> chain;
    for (const Value &tv : chain_v->array) {
        if (!tv.isString() || tv.string.empty()) {
            error = "own-device share root_chain is invalid";
            return false;
        }
        chain.push_back(tv.string);
    }
    if (chain.size() != seq) {
        error = "own-device share root_seq does not match root_chain";
        return false;
    }
    uint8_t identity_pk[32], bundle_root_pk[32], current_root_pk[32];
    if (p2pp_hex_to_bytes(identity_id.c_str(), identity_pk, 32) != 0 ||
        p2pp_hex_to_bytes(root_pk.c_str(), bundle_root_pk, 32) != 0) {
        error = "own-device share has invalid keys";
        return false;
    }
    std::vector<const char *> chain_ptrs;
    chain_ptrs.reserve(chain.size());
    for (const std::string &tok : chain)
        chain_ptrs.push_back(tok.c_str());
    p2pp_root_chain_t parsed_chain;
    const char *reason = nullptr;
    if (p2pp_root_chain_from_tokens(
            identity_pk, 0, chain_ptrs.empty() ? nullptr : chain_ptrs.data(),
            chain_ptrs.size(), nowUnix(), P2PP_CLOCK_SKEW_SECONDS,
            &parsed_chain, &reason) != 0) {
        error = std::string("own-device share root chain invalid: ") +
                (reason ? reason : "verification failed");
        return false;
    }
    char current_alg[16] = {0};
    if (p2pp_root_chain_current(&parsed_chain, nowUnix(),
                                P2PP_CLOCK_SKEW_SECONDS, current_root_pk,
                                current_alg, nullptr, &reason) != 0 ||
        strcmp(current_alg, P2PP_ALG_ED25519) != 0 ||
        memcmp(current_root_pk, bundle_root_pk, 32) != 0) {
        error = std::string("own-device share current root mismatch: ") +
                (reason ? reason : "key mismatch");
        return false;
    }
    DeviceDirectory dir;
    std::string dir_error;
    if (!verifyDeviceDirectoryJson(directory_raw, identity_id, dir, dir_error)) {
        error = "own-device share device directory invalid: " + dir_error;
        return false;
    }
    if (lower(dir.root_pk_hex) != root_pk ||
        lower(dir.identity_pk_hex) != identity_id ||
        dir.revision != directory_revision ||
        dir.root_chain_tokens.size() != seq) {
        error = "own-device share device directory metadata mismatch";
        return false;
    }
    for (size_t i = 0; i < seq; i++) {
        if (dir.root_chain_tokens[i] != chain[i]) {
            error = "own-device share device directory root chain differs";
            return false;
        }
    }
    bool recipient_found = false;
    for (const DeviceDirectoryEntry &e : dir.devices) {
        if (e.device_pk != recipient_device_pk)
            continue;
        if (e.revoked) {
            error = "own-device share recipient device is revoked";
            return false;
        }
        p2pp_device_cert_t cert;
        if (p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) != 0) {
            error = "own-device share recipient certificate invalid";
            return false;
        }
        if (hexOf(cert.enc_pk, 32) != recipient_enc_pk) {
            error = "own-device share recipient encryption key mismatch";
            return false;
        }
        recipient_found = true;
        break;
    }
    if (!recipient_found) {
        error = "own-device share recipient is not in the device directory";
        return false;
    }
    const std::string manifest = ownDeviceShareManifestBytes(
        share_id, identity_id, root_pk, seq, issued_at, recipient_device_pk,
        recipient_enc_pk, directory_sha, recovery_sha);
    uint8_t sig[64];
    if (sodium_hex2bin(sig, sizeof(sig), sig_hex.c_str(), sig_hex.size(),
                       nullptr, nullptr, nullptr) != 0 ||
        crypto_sign_verify_detached(
            sig, reinterpret_cast<const unsigned char *>(manifest.data()),
            manifest.size(), bundle_root_pk) != 0) {
        error = "own-device share manifest signature invalid";
        return false;
    }
    root_seq = seq;
    return true;
}

const char *const kStateSnapshotPrefix = "peeria-state-snapshot-v1.";

std::string stateSnapshotManifestBytes(const std::string &snapshot_id,
                                       const std::string &identity_id,
                                       const std::string &root_pk,
                                       uint64_t root_seq, uint64_t issued_at,
                                       uint64_t directory_revision,
                                       const std::string &ciphertext_sha256,
                                       const std::string &directory_sha256)
{
    std::ostringstream out;
    out << "peeria-state-snapshot-manifest-v1\n"
        << "snapshot_id=" << snapshot_id << "\n"
        << "identity_id=" << identity_id << "\n"
        << "root_pk=" << root_pk << "\n"
        << "root_seq=" << root_seq << "\n"
        << "issued_at=" << issued_at << "\n"
        << "directory_revision=" << directory_revision << "\n"
        << "ciphertext_sha256=" << ciphertext_sha256 << "\n"
        << "directory_sha256=" << directory_sha256 << "\n";
    return out.str();
}

bool encryptStateSnapshotToken(const std::string &plaintext,
                               const std::string &passphrase,
                               std::string &token, std::string &error)
{
    token.clear();
    if (plaintext.empty() || passphrase.empty()) {
        error = "state snapshot payload and passphrase are required";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium unavailable";
        return false;
    }
    unsigned char salt[crypto_pwhash_SALTBYTES];
    unsigned char nonce[crypto_secretbox_NONCEBYTES];
    unsigned char key[crypto_secretbox_KEYBYTES];
    randombytes_buf(salt, sizeof(salt));
    randombytes_buf(nonce, sizeof(nonce));
    if (crypto_pwhash(key, sizeof(key), passphrase.c_str(), passphrase.size(),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0) {
        error = "failed to derive state snapshot key";
        return false;
    }
    std::vector<unsigned char> cipher(plaintext.size() +
                                      crypto_secretbox_MACBYTES);
    if (crypto_secretbox_easy(
            cipher.data(),
            reinterpret_cast<const unsigned char *>(plaintext.data()),
            plaintext.size(), nonce, key) != 0) {
        sodium_memzero(key, sizeof(key));
        error = "failed to encrypt state snapshot";
        return false;
    }
    std::vector<unsigned char> blob;
    blob.reserve(sizeof(salt) + sizeof(nonce) + cipher.size());
    blob.insert(blob.end(), salt, salt + sizeof(salt));
    blob.insert(blob.end(), nonce, nonce + sizeof(nonce));
    blob.insert(blob.end(), cipher.begin(), cipher.end());
    char *b64 = p2pp_base64url_encode(blob.data(), blob.size());
    sodium_memzero(key, sizeof(key));
    if (!b64) {
        error = "failed to encode state snapshot";
        return false;
    }
    token = std::string(kStateSnapshotPrefix) + b64;
    free(b64);
    return true;
}

bool decryptStateSnapshotToken(const std::string &token,
                               const std::string &passphrase,
                               std::string &plaintext, std::string &error)
{
    plaintext.clear();
    if (token.rfind(kStateSnapshotPrefix, 0) != 0) {
        error = "unsupported state snapshot token format";
        return false;
    }
    if (passphrase.empty()) {
        error = "state snapshot passphrase is required";
        return false;
    }
    if (sodium_init() < 0) {
        error = "libsodium unavailable";
        return false;
    }
    const std::string encoded = token.substr(strlen(kStateSnapshotPrefix));
    uint8_t *bin = nullptr;
    size_t bin_len = 0;
    if (p2pp_base64url_decode(encoded.c_str(), &bin, &bin_len) != 0 ||
        !bin) {
        error = "invalid state snapshot token encoding";
        return false;
    }
    const size_t min_len = crypto_pwhash_SALTBYTES +
                           crypto_secretbox_NONCEBYTES +
                           crypto_secretbox_MACBYTES;
    if (bin_len < min_len) {
        free(bin);
        error = "state snapshot token has unexpected length";
        return false;
    }
    const unsigned char *salt = bin;
    const unsigned char *nonce = bin + crypto_pwhash_SALTBYTES;
    const unsigned char *cipher = nonce + crypto_secretbox_NONCEBYTES;
    const size_t cipher_len = bin_len - crypto_pwhash_SALTBYTES -
                              crypto_secretbox_NONCEBYTES;
    unsigned char key[crypto_secretbox_KEYBYTES];
    if (crypto_pwhash(key, sizeof(key), passphrase.c_str(), passphrase.size(),
                      salt, crypto_pwhash_OPSLIMIT_INTERACTIVE,
                      crypto_pwhash_MEMLIMIT_INTERACTIVE,
                      crypto_pwhash_ALG_ARGON2ID13) != 0) {
        free(bin);
        error = "failed to derive state snapshot key";
        return false;
    }
    const size_t plain_len = cipher_len - crypto_secretbox_MACBYTES;
    std::string plain(plain_len, '\0');
    const bool ok = plain_len > 0 &&
        crypto_secretbox_open_easy(
            reinterpret_cast<unsigned char *>(plain.data()), cipher,
            cipher_len, nonce, key) == 0;
    sodium_memzero(key, sizeof(key));
    free(bin);
    if (!ok) {
        error = "wrong state snapshot passphrase or tampered snapshot";
        return false;
    }
    plaintext = std::move(plain);
    return true;
}

bool verifyStateSnapshotRaw(const std::string &raw,
                            std::string &identity_id, std::string &root_pk,
                            std::string &snapshot_id, uint64_t &root_seq,
                            uint64_t &issued_at, uint64_t &directory_revision,
                            std::string &error)
{
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "invalid state snapshot JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("format", "") != "peeria-state-snapshot-v1") {
        error = "unsupported state snapshot format";
        return false;
    }
    snapshot_id = lower(root.getString("snapshot_id", ""));
    identity_id = lower(root.getString("identity_id", ""));
    root_pk = lower(root.getString("root_pk", ""));
    root_seq = static_cast<uint64_t>(root.getInt("root_seq", -1));
    issued_at = static_cast<uint64_t>(root.getInt("issued_at", 0));
    directory_revision = static_cast<uint64_t>(
        root.getInt("device_directory_revision", 0));
    const std::string directory_raw = root.getString("device_directory", "");
    const std::string directory_sha = lower(root.getString("directory_sha256", ""));
    const std::string ciphertext_token = root.getString("ciphertext_token", "");
    const std::string ciphertext_sha = lower(root.getString("ciphertext_sha256", ""));
    const std::string sig_hex = lower(root.getString("manifest_sig", ""));
    const std::string sig_alg = lower(root.getString("manifest_sig_alg", "ed25519"));
    if (!looksHex(snapshot_id, 64) || !looksHex(identity_id, 64) ||
        !looksHex(root_pk, 64)) {
        error = "state snapshot has invalid identifier/key fields";
        return false;
    }
    if (directory_raw.empty() || !looksHex(directory_sha, 64) ||
        ciphertext_token.rfind(kStateSnapshotPrefix, 0) != 0 ||
        !looksHex(ciphertext_sha, 64) || sig_alg != "ed25519" ||
        !looksHex(sig_hex, 128)) {
        error = "state snapshot manifest is incomplete";
        return false;
    }
    char dir_hash[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(), dir_hash) != 0 ||
        lower(dir_hash) != directory_sha) {
        error = "state snapshot device directory hash mismatch";
        return false;
    }
    char ct_hash[65] = {0};
    if (p2pp_sha256_hex(ciphertext_token.data(), ciphertext_token.size(),
                        ct_hash) != 0 ||
        lower(ct_hash) != ciphertext_sha) {
        error = "state snapshot ciphertext hash mismatch";
        return false;
    }
    const Value *chain_v = root.get("root_chain");
    if (!chain_v || !chain_v->isArray()) {
        error = "state snapshot root_chain is missing";
        return false;
    }
    std::vector<std::string> chain;
    for (const Value &tv : chain_v->array) {
        if (!tv.isString() || tv.string.empty()) {
            error = "state snapshot root_chain is invalid";
            return false;
        }
        chain.push_back(tv.string);
    }
    if (chain.size() != root_seq) {
        error = "state snapshot root_seq does not match root_chain";
        return false;
    }
    uint8_t identity_pk[32], snapshot_root_pk[32];
    if (p2pp_hex_to_bytes(identity_id.c_str(), identity_pk, 32) != 0 ||
        p2pp_hex_to_bytes(root_pk.c_str(), snapshot_root_pk, 32) != 0) {
        error = "state snapshot has invalid keys";
        return false;
    }
    if (!chain.empty()) {
        std::vector<const char *> ptrs;
        ptrs.reserve(chain.size());
        for (const std::string &tok : chain)
            ptrs.push_back(tok.c_str());
        p2pp_root_chain_t parsed;
        const char *reason = nullptr;
        if (p2pp_root_chain_from_tokens(identity_pk, 0, ptrs.data(),
                                        ptrs.size(), nowUnix(),
                                        P2PP_CLOCK_SKEW_SECONDS, &parsed,
                                        &reason) != 0) {
            error = std::string("state snapshot root chain invalid: ") +
                    (reason ? reason : "verification failed");
            return false;
        }
        uint8_t current_pk[32];
        char current_alg[16] = {0};
        if (p2pp_root_chain_current(&parsed, nowUnix(),
                                    P2PP_CLOCK_SKEW_SECONDS, current_pk,
                                    current_alg, nullptr, &reason) != 0 ||
            std::strcmp(current_alg, P2PP_ALG_ED25519) != 0 ||
            std::memcmp(current_pk, snapshot_root_pk, 32) != 0) {
            error = "state snapshot current root mismatch";
            return false;
        }
    } else if (std::memcmp(identity_pk, snapshot_root_pk, 32) != 0) {
        error = "state snapshot is missing root rotation chain";
        return false;
    }
    DeviceDirectory dir;
    std::string dir_error;
    if (!verifyDeviceDirectoryJson(directory_raw, identity_id, dir, dir_error)) {
        error = "state snapshot device directory invalid: " + dir_error;
        return false;
    }
    if (lower(dir.root_pk_hex) != root_pk ||
        lower(dir.identity_pk_hex) != identity_id ||
        dir.revision != directory_revision ||
        dir.root_chain_tokens != chain) {
        error = "state snapshot device directory metadata mismatch";
        return false;
    }
    const std::string manifest = stateSnapshotManifestBytes(
        snapshot_id, identity_id, root_pk, root_seq, issued_at,
        directory_revision, ciphertext_sha, directory_sha);
    uint8_t sig[64];
    if (sodium_hex2bin(sig, sizeof(sig), sig_hex.c_str(), sig_hex.size(),
                       nullptr, nullptr, nullptr) != 0 ||
        crypto_sign_verify_detached(
            sig, reinterpret_cast<const unsigned char *>(manifest.data()),
            manifest.size(), snapshot_root_pk) != 0) {
        error = "state snapshot manifest signature invalid";
        return false;
    }
    return true;
}

} // namespace

bool Node::isTrustedContactDirect(const std::string &pk_hex) const
{
    if (!m_daemon || !looksHex(pk_hex, 64)) return false;
    uint8_t pk[32];
    if (p2pp_hex_to_bytes(pk_hex.c_str(), pk, 32) != 0) return false;
    p2pp_contact_t contacts[256];
    int count = 0;
    if (p2pp_daemon_list_contacts(m_daemon, contacts, 256, &count) != 0)
        return false;
    for (int i = 0; i < count; i++) {
        if (memcmp(contacts[i].pk, pk, 32) == 0) return true;
    }
    return false;
}

bool Node::buildRecoveryBundle(const std::string &passphrase,
                               std::string &bundle_json,
                               std::string &bundle_id,
                               uint64_t &root_seq, std::string &error)
{
    error.clear();
    if (!m_has_root_key || !m_daemon) {
        error = "recovery bundle requires the primary/root device";
        return false;
    }
    if (passphrase.empty()) {
        error = "backup passphrase is required";
        return false;
    }
    std::string identity_hex, root_hex, directory_raw;
    std::vector<std::string> chain;
    uint64_t directory_revision = 0;
    {
        std::lock_guard<std::mutex> dlock(m_devices_mutex);
        std::lock_guard<std::mutex> slock(m_state_mutex);
        if (!m_device_directory_loaded) {
            error = "device directory unavailable";
            return false;
        }
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        chain = m_root_chain_tokens;
        directory_revision = m_device_directory.revision;
        directory_raw = buildDeviceDirectoryJson(m_device_directory);
    }
    char recovery_token[2048] = {0};
    bool exported = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_export_identity_recovery(
                d, passphrase.c_str(), recovery_token,
                sizeof(recovery_token)) == 0)
            exported = true;
    });
    if (!ok || !exported) {
        error = "failed to export full identity recovery token";
        return false;
    }
    bundle_id = randomHex(32);
    if (bundle_id.empty()) {
        error = "random generation failed";
        return false;
    }
    root_seq = chain.size();
    const uint64_t issued_at = nowUnix();
    char directory_sha[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(),
                        directory_sha) != 0) {
        error = "failed to hash device directory";
        return false;
    }
    const std::string manifest = recoveryManifestBytes(
        bundle_id, identity_hex, root_hex, root_seq, issued_at,
        directory_revision, recovery_token, directory_sha);
    uint8_t sig[64] = {0};
    bool signed_ok = false;
    ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_sign_root(
                d, reinterpret_cast<const unsigned char *>(manifest.data()),
                manifest.size(), sig) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        sodium_memzero(recovery_token, sizeof(recovery_token));
        error = "failed to sign recovery bundle manifest";
        return false;
    }
    std::ostringstream out;
    out << "{\"v\":1,\"format\":\"peeria-recovery-bundle-v1\""
        << ",\"bundle_id\":" << quote(bundle_id)
        << ",\"identity_id\":" << quote(identity_hex)
        << ",\"root_pk\":" << quote(root_hex)
        << ",\"root_seq\":" << root_seq
        << ",\"issued_at\":" << issued_at
        << ",\"expires_at\":0"
        << ",\"key_hierarchy\":{\"version\":1,"
        << "\"root_backup\":\"peeria-identity-recovery-v1 (Argon2id + XSalsa20-Poly1305; genesis identity seed + current root seed)\""
        << ",\"device_certs\":\"peeria-device-cert-v1 root-signed; root chain verified\""
        << ",\"manifest_signature\":\"Ed25519 by current root\"}"
        << ",\"recovery_token\":" << quote(recovery_token)
        << ",\"root_chain\":" << stringArrayJson(chain)
        << ",\"device_directory_revision\":" << directory_revision
        << ",\"device_directory\":" << quote(directory_raw)
        << ",\"directory_sha256\":" << quote(lower(directory_sha))
        << ",\"manifest_sig_alg\":\"ed25519\""
        << ",\"manifest_sig\":" << quote(hexOf(sig, sizeof(sig)))
        << "}";
    sodium_memzero(recovery_token, sizeof(recovery_token));
    bundle_json = out.str();
    return true;
}

bool Node::identityRecoveryBundle(const std::string &passphrase,
                                  std::string &response_json,
                                  std::string &error)
{
    std::string bundle, bundle_id;
    uint64_t root_seq = 0;
    if (!buildRecoveryBundle(passphrase, bundle, bundle_id, root_seq, error))
        return false;
    cacheLatestRecoveryBundle(bundle);
    std::ostringstream out;
    out << "{\"ok\":true,\"bundle_format\":\"peeria-recovery-bundle-v1\""
        << ",\"bundle_id\":" << quote(bundle_id)
        << ",\"root_seq\":" << root_seq
        << ",\"bundle\":" << bundle << "}\n";
    response_json = out.str();
    return true;
}

bool Node::identityRecoveryVerify(const std::string &bundle_json,
                                  std::string &response_json,
                                  std::string &error)
{
    std::string identity_id, root_pk;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyRecoveryBundleRaw(bundle_json, identity_id, root_pk, root_seq,
                                 issued_at, directory_revision, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"valid\":true"
        << ",\"bundle_format\":\"peeria-recovery-bundle-v1\""
        << ",\"identity_id\":" << quote(identity_id)
        << ",\"root_pk\":" << quote(root_pk)
        << ",\"root_seq\":" << root_seq
        << ",\"issued_at\":" << issued_at
        << ",\"device_directory_revision\":" << directory_revision
        << "}\n";
    response_json = out.str();
    return true;
}

bool Node::buildOwnDeviceShareFor(const std::string &device_pk_hex,
                                  bool on_daemon_thread,
                                  std::string &share_json,
                                  std::string &error)
{
    error.clear();
    const std::string target = lower(trimCopy(device_pk_hex));
    if (!m_has_root_key || !m_daemon) {
        error = "own-device recovery shares require the primary/root device";
        return false;
    }
    if (!looksHex(target, 64)) {
        error = "device_pk must be 64 lowercase hexadecimal characters";
        return false;
    }
    std::string identity_hex, root_hex, own_device_hex, directory_raw;
    std::string recipient_enc_hex;
    std::vector<std::string> chain;
    uint64_t directory_revision = 0;
    {
        std::lock_guard<std::mutex> dlock(m_devices_mutex);
        std::lock_guard<std::mutex> slock(m_state_mutex);
        if (!m_device_directory_loaded) {
            error = "device directory unavailable";
            return false;
        }
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        own_device_hex = m_device_pk_hex;
        chain = m_root_chain_tokens;
        directory_revision = m_device_directory.revision;
        if (target == own_device_hex || target == identity_hex) {
            error = "cannot export an own-device share for the primary device";
            return false;
        }
        bool found = false;
        for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
            if (e.device_pk != target)
                continue;
            if (e.revoked) {
                error = "recipient device is revoked";
                return false;
            }
            p2pp_device_cert_t cert;
            if (p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) != 0) {
                error = "recipient device certificate is invalid";
                return false;
            }
            recipient_enc_hex = hexOf(cert.enc_pk, 32);
            found = true;
            break;
        }
        if (!found) {
            error = "recipient device is not in the device directory";
            return false;
        }
        directory_raw = buildDeviceDirectoryJson(m_device_directory);
    }

    uint8_t identity_seed[32] = {0};
    uint8_t root_seed[32] = {0};
    bool found = false;
    std::string seed_error;
    if (!peeria::readSeedFile(m_cfg.data_dir, "identity.seed",
                              m_cfg.seed_key_file, identity_seed, found,
                              seed_error) ||
        !found ||
        !peeria::readSeedFile(m_cfg.data_dir, "root.seed",
                              m_cfg.seed_key_file, root_seed, found,
                              seed_error) ||
        !found) {
        sodium_memzero(identity_seed, sizeof(identity_seed));
        sodium_memzero(root_seed, sizeof(root_seed));
        error = "identity/root seed files are unavailable";
        if (!seed_error.empty())
            error += ": " + seed_error;
        return false;
    }
    if (sodium_init() < 0) {
        sodium_memzero(identity_seed, sizeof(identity_seed));
        sodium_memzero(root_seed, sizeof(root_seed));
        error = "sodium unavailable";
        return false;
    }
    uint8_t id_pk[32], rt_pk[32], expected_id[32], expected_root[32];
    uint8_t id_sk[64], rt_sk[64];
    crypto_sign_seed_keypair(id_pk, id_sk, identity_seed);
    crypto_sign_seed_keypair(rt_pk, rt_sk, root_seed);
    sodium_memzero(id_sk, sizeof(id_sk));
    sodium_memzero(rt_sk, sizeof(rt_sk));
    if (p2pp_hex_to_bytes(identity_hex.c_str(), expected_id, 32) != 0 ||
        p2pp_hex_to_bytes(root_hex.c_str(), expected_root, 32) != 0 ||
        memcmp(id_pk, expected_id, 32) != 0 ||
        memcmp(rt_pk, expected_root, 32) != 0) {
        sodium_memzero(identity_seed, sizeof(identity_seed));
        sodium_memzero(root_seed, sizeof(root_seed));
        error = "seed files do not match current identity/root";
        return false;
    }
    uint8_t enc_pk[32];
    if (p2pp_hex_to_bytes(recipient_enc_hex.c_str(), enc_pk, 32) != 0) {
        sodium_memzero(identity_seed, sizeof(identity_seed));
        sodium_memzero(root_seed, sizeof(root_seed));
        error = "recipient encryption key invalid";
        return false;
    }
    uint8_t seeds[64];
    memcpy(seeds, identity_seed, 32);
    memcpy(seeds + 32, root_seed, 32);
    sodium_memzero(identity_seed, sizeof(identity_seed));
    sodium_memzero(root_seed, sizeof(root_seed));
    std::vector<unsigned char> cipher(sizeof(seeds) + crypto_box_SEALBYTES);
    if (crypto_box_seal(cipher.data(), seeds, sizeof(seeds), enc_pk) != 0) {
        sodium_memzero(seeds, sizeof(seeds));
        error = "failed to seal recovery seeds to recipient device";
        return false;
    }
    sodium_memzero(seeds, sizeof(seeds));
    const std::string cipher_hex = hexOf(cipher.data(), cipher.size());
    char recovery_hash[65] = {0};
    if (p2pp_sha256_hex(reinterpret_cast<const char *>(cipher.data()),
                        cipher.size(), recovery_hash) != 0) {
        error = "failed to hash recovery share ciphertext";
        return false;
    }
    char dir_hash[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(),
                        dir_hash) != 0) {
        error = "failed to hash device directory";
        return false;
    }
    const std::string share_id = randomHex(32);
    if (share_id.empty()) {
        error = "random generation failed";
        return false;
    }
    const uint64_t seq = chain.size();
    const uint64_t issued_at = nowUnix();
    const std::string manifest = ownDeviceShareManifestBytes(
        share_id, identity_hex, root_hex, seq, issued_at, target,
        recipient_enc_hex, lower(dir_hash), lower(recovery_hash));
    uint8_t sig[64] = {0};
    bool signed_ok = false;
    if (on_daemon_thread && m_daemon) {
        signed_ok = p2pp_daemon_sign_root(
            m_daemon,
            reinterpret_cast<const unsigned char *>(manifest.data()),
            manifest.size(), sig) == 0;
    } else {
        bool ok = callSync([&](p2pp_daemon_t *d) {
            if (p2pp_daemon_sign_root(
                    d, reinterpret_cast<const unsigned char *>(manifest.data()),
                    manifest.size(), sig) == 0)
                signed_ok = true;
        });
        if (!ok)
            signed_ok = false;
    }
    if (!signed_ok) {
        error = "failed to sign own-device recovery share";
        return false;
    }
    std::ostringstream out;
    out << "{\"v\":1,\"format\":\"peeria-own-device-share-v1\""
        << ",\"share_id\":" << quote(share_id)
        << ",\"identity_id\":" << quote(identity_hex)
        << ",\"root_pk\":" << quote(root_hex)
        << ",\"root_seq\":" << seq
        << ",\"issued_at\":" << issued_at
        << ",\"recipient_device_pk\":" << quote(target)
        << ",\"recipient_enc_pk\":" << quote(recipient_enc_hex)
        << ",\"root_chain\":" << stringArrayJson(chain)
        << ",\"device_directory_revision\":" << directory_revision
        << ",\"device_directory\":" << quote(directory_raw)
        << ",\"directory_sha256\":" << quote(lower(dir_hash))
        << ",\"recovery_ciphertext\":" << quote(cipher_hex)
        << ",\"recovery_sha256\":" << quote(lower(recovery_hash))
        << ",\"sig_alg\":\"ed25519\""
        << ",\"sig\":" << quote(hexOf(sig, sizeof(sig))) << "}";
    share_json = out.str();
    return true;
}

bool Node::identityOwnDeviceShare(const std::string &device_pk_hex,
                                  std::string &response_json,
                                  std::string &error)
{
    std::string share;
    if (!buildOwnDeviceShareFor(device_pk_hex, false, share, error))
        return false;
    response_json = "{\"ok\":true,\"share\":" + share + "}\n";
    return true;
}

void Node::sendOwnRecoveryShareToDevice(const std::string &device_pk_hex)
{
    if (!m_daemon || !m_has_root_key) return;
    std::string share, error;
    if (!buildOwnDeviceShareFor(device_pk_hex, true, share, error)) {
        P2PP_DEBUG("own-device recovery share not sent: %s", error.c_str());
        return;
    }
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    if (!identity) return;
    uint8_t identity_copy[32];
    memcpy(identity_copy, identity, 32);
    char cert_token[1024] = {0};
    if (p2pp_daemon_get_device_cert_token(m_daemon, cert_token,
                                          sizeof(cert_token)) != 0)
        return;
    const std::string wire = buildSignedEnvelopeJson(
        m_daemon, "own_share", hexOf(identity_copy, 32), cert_token, share);
    if (wire.empty()) return;
    if (p2pp_send_message(m_daemon, identity_copy, wire.data(), wire.size()) == 0)
        addActivity("recovery", "Sent encrypted own-device recovery share");
}

bool Node::handleOwnDeviceShareEnvelope(const std::string &author_hex,
                                        const std::string &payload)
{
    if (!m_daemon || m_has_root_key || !m_delegated_device) return false;
    std::string own_identity, own_device;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
        own_device = m_device_pk_hex;
    }
    if (lower(author_hex) != own_identity) {
        P2PP_WARN("rejecting own_share from different identity %s",
                  author_hex.substr(0, 8).c_str());
        return false;
    }
    std::string identity_id, root_pk, error;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyOwnDeviceShareRaw(payload, own_device, identity_id, root_pk,
                                 root_seq, issued_at, directory_revision,
                                 error)) {
        P2PP_WARN("rejecting own_share: %s", error.c_str());
        return false;
    }
    if (identity_id != own_identity) return false;
    // A share must extend our known root chain (never roll back a newer one).
    Value parsed;
    if (!peeria::json::parse(payload, parsed) || !parsed.isObject())
        return false;
    const Value *chain_v = parsed.get("root_chain");
    if (!chain_v || !chain_v->isArray()) return false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        if (root_seq < m_root_chain_tokens.size())
            return false;
        for (size_t i = 0; i < m_root_chain_tokens.size(); i++) {
            if (i >= chain_v->array.size() ||
                !chain_v->array[i].isString() ||
                chain_v->array[i].string != m_root_chain_tokens[i])
                return false;
        }
    }
    const std::string path = m_cfg.data_dir + "/own_recovery_share.json";
    const std::string existing = readTextFile(path);
    if (!existing.empty()) {
        Value old;
        if (peeria::json::parse(existing, old) && old.isObject()) {
            const uint64_t old_seq = static_cast<uint64_t>(old.getInt("root_seq", 0));
            if (old_seq > root_seq) {
                P2PP_WARN("ignoring older own_share root_seq %llu < %llu",
                          static_cast<unsigned long long>(root_seq),
                          static_cast<unsigned long long>(old_seq));
                return false;
            }
        }
    }
    if (!writePrivateTextFile(path, payload + "\n", error)) {
        P2PP_WARN("failed to store own-device recovery share: %s",
                  error.c_str());
        return false;
    }
    addActivity("recovery",
                "Stored encrypted own-device recovery share (root seq " +
                    std::to_string(root_seq) + ")");
    return true;
}

void Node::loadBackupShares()
{
    if (m_backup_shares_loaded) return;
    m_backup_shares_loaded = true;
    m_backup_shares.clear();
    const std::string raw = readTextFile(m_cfg.data_dir + "/backup_shares.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        BackupShareRecord r;
        r.bundle_id = lower(v.getString("bundle_id", ""));
        r.peer_pk = lower(v.getString("peer_pk", ""));
        r.issued_at = static_cast<uint64_t>(v.getInt("issued_at", 0));
        r.root_seq = static_cast<uint64_t>(v.getInt("root_seq", 0));
        if (!r.bundle_id.empty() && !r.peer_pk.empty())
            m_backup_shares.push_back(std::move(r));
    }
}

void Node::saveBackupShares()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const BackupShareRecord &r : m_backup_shares) {
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"peer_pk\":" << quote(r.peer_pk)
            << ",\"issued_at\":" << r.issued_at
            << ",\"root_seq\":" << r.root_seq << "}";
    }
    out << "]\n";
    std::string err;
    writePrivateTextFile(m_cfg.data_dir + "/backup_shares.json", out.str(), err);
}

void Node::loadReceivedBackups()
{
    if (m_received_backups_loaded) return;
    m_received_backups_loaded = true;
    m_received_backups.clear();
    const std::string raw = readTextFile(m_cfg.data_dir + "/received_backups.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        ReceivedBackupRecord r;
        r.bundle_id = lower(v.getString("bundle_id", ""));
        r.owner_identity = lower(v.getString("owner_identity", ""));
        r.from_peer = lower(v.getString("from_peer", ""));
        r.bundle_json = v.getString("bundle_json", "");
        r.received_at = static_cast<uint64_t>(v.getInt("received_at", 0));
        r.root_seq = static_cast<uint64_t>(v.getInt("root_seq", 0));
        if (!r.bundle_id.empty() && !r.bundle_json.empty())
            m_received_backups.push_back(std::move(r));
    }
}

void Node::saveReceivedBackups()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_received_backups) {
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"from_peer\":" << quote(r.from_peer)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"bundle_json\":" << quote(r.bundle_json) << "}";
    }
    out << "]\n";
    std::string err;
    writePrivateTextFile(m_cfg.data_dir + "/received_backups.json",
                         out.str(), err);
}

void Node::loadBackupAlerts()
{
    if (m_backup_alerts_loaded) return;
    m_backup_alerts_loaded = true;
    m_backup_alerts.clear();
    const std::string raw = readTextFile(m_cfg.data_dir + "/backup_alerts.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        BackupAlertRecord a;
        a.id = lower(v.getString("id", ""));
        a.peer_pk = lower(v.getString("peer_pk", ""));
        a.bundle_id = lower(v.getString("bundle_id", ""));
        a.reason = v.getString("reason", "");
        a.received_at = static_cast<uint64_t>(v.getInt("received_at", 0));
        a.acknowledged = v.getBool("acknowledged", false);
        if (!a.id.empty() && !a.peer_pk.empty())
            m_backup_alerts.push_back(std::move(a));
    }
}

void Node::saveBackupAlerts()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const BackupAlertRecord &a : m_backup_alerts) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(a.id)
            << ",\"peer_pk\":" << quote(a.peer_pk)
            << ",\"bundle_id\":" << quote(a.bundle_id)
            << ",\"reason\":" << quote(a.reason)
            << ",\"received_at\":" << a.received_at
            << ",\"acknowledged\":" << (a.acknowledged ? "true" : "false")
            << "}";
    }
    out << "]\n";
    std::string err;
    writePrivateTextFile(m_cfg.data_dir + "/backup_alerts.json",
                         out.str(), err);
}

bool Node::identityBackupShare(const std::string &peer_hex,
                               const std::string &passphrase,
                               std::string &response_json, std::string &error)
{
    const std::string peer = lower(peer_hex);
    if (!looksHex(peer, 64)) {
        error = "peer must be 64 lowercase hexadecimal characters";
        return false;
    }
    std::string own_identity;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    if (peer == own_identity) {
        error = "cannot share a recovery backup with this same identity";
        return false;
    }
    bool is_contact = false;
    bool daemon_ok = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[256];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 256, &count) != 0)
            return;
        for (int i = 0; i < count; i++)
            if (hexOf(contacts[i].pk, 32) == peer) {
                is_contact = true;
                break;
            }
    });
    if (!daemon_ok) {
        error = "daemon unavailable";
        return false;
    }
    if (!is_contact) {
        error = "backup sharing is restricted to trusted contacts";
        return false;
    }
    std::string bundle, bundle_id;
    uint64_t root_seq = 0;
    if (!buildRecoveryBundle(passphrase, bundle, bundle_id, root_seq, error))
        return false;
    cacheLatestRecoveryBundle(bundle);
    const uint64_t issued_at = nowUnix();
    bool sent = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) return;
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0)
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, "backup_share", hexOf(identity, 32), cert_token, bundle);
        if (wire.empty()) return;
        uint8_t peer_pk[32];
        if (p2pp_hex_to_bytes(peer.c_str(), peer_pk, 32) != 0) return;
        if (p2pp_send_message(d, peer_pk, wire.data(), wire.size()) == 0)
            sent = true;
    });
    if (!ok || !sent) {
        error = "failed to send encrypted recovery backup share";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadBackupShares();
        bool exists = false;
        for (const BackupShareRecord &r : m_backup_shares) {
            if (r.bundle_id == bundle_id && r.peer_pk == peer) exists = true;
        }
        if (!exists) {
            BackupShareRecord rec;
            rec.bundle_id = bundle_id;
            rec.peer_pk = peer;
            rec.issued_at = issued_at;
            rec.root_seq = root_seq;
            m_backup_shares.push_back(rec);
            saveBackupShares();
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"shared_with\":" << quote(peer)
        << ",\"bundle_id\":" << quote(bundle_id)
        << ",\"root_seq\":" << root_seq
        << ",\"issued_at\":" << issued_at
        << ",\"encrypted\":true}\n";
    response_json = out.str();
    return true;
}

std::string Node::backupSharesJson()
{
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadBackupShares();
    std::ostringstream out;
    out << "{\"ok\":true,\"shares\":[";
    bool first = true;
    for (const BackupShareRecord &r : m_backup_shares) {
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"peer_pk\":" << quote(r.peer_pk)
            << ",\"issued_at\":" << r.issued_at
            << ",\"root_seq\":" << r.root_seq << "}";
    }
    out << "]}\n";
    return out.str();
}

std::string Node::receivedBackupsJson()
{
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadReceivedBackups();
    std::ostringstream out;
    out << "{\"ok\":true,\"backups\":[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_received_backups) {
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"from_peer\":" << quote(r.from_peer)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"bundle\":" << r.bundle_json << "}";
    }
    out << "]}\n";
    return out.str();
}

bool Node::handleBackupShareEnvelope(const std::string &author_hex,
                                     const std::string &payload)
{
    std::string identity_id, root_pk;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    std::string error;
    if (!verifyRecoveryBundleRaw(payload, identity_id, root_pk, root_seq,
                                 issued_at, directory_revision, error)) {
        P2PP_WARN("rejecting backup_share from %s: %s",
                  author_hex.substr(0, 8).c_str(), error.c_str());
        return false;
    }
    if (identity_id != lower(author_hex)) {
        P2PP_WARN("rejecting backup_share: bundle identity does not match sender");
        return false;
    }
    const std::string bundle_id = lower([&]() {
        Value v;
        return peeria::json::parse(payload, v) && v.isObject()
            ? v.getString("bundle_id", "") : std::string();
    }());
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadReceivedBackups();
        bool exists = false;
        for (ReceivedBackupRecord &r : m_received_backups) {
            if (r.bundle_id == bundle_id && r.from_peer == identity_id &&
                r.owner_identity == identity_id) {
                r.bundle_json = payload;
                r.received_at = nowUnix();
                r.root_seq = root_seq;
                exists = true;
                break;
            }
        }
        if (!exists) {
            ReceivedBackupRecord rec;
            rec.bundle_id = bundle_id;
            rec.owner_identity = identity_id;
            rec.from_peer = identity_id;
            rec.bundle_json = payload;
            rec.received_at = nowUnix();
            rec.root_seq = root_seq;
            m_received_backups.push_back(std::move(rec));
        }
        saveReceivedBackups();
    }
    addActivity("backup", "Received encrypted recovery backup share from " +
                              identity_id.substr(0, 8));
    return true;
}

bool Node::identityBackupNotifyCompromise(const std::string &owner_hex,
                                          const std::string &bundle_id,
                                          const std::string &reason,
                                          std::string &response_json,
                                          std::string &error)
{
    const std::string owner = lower(owner_hex);
    const std::string bundle = lower(bundle_id);
    if (!looksHex(owner, 64)) {
        error = "owner_pk must be 64 lowercase hexadecimal characters";
        return false;
    }
    if (!bundle.empty() && !looksHex(bundle, 64)) {
        error = "bundle_id must be 64 hexadecimal characters";
        return false;
    }
    std::string own_identity;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    if (owner == own_identity) {
        error = "owner_pk must be another identity";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadReceivedBackups();
        bool has_backup = false;
        for (const ReceivedBackupRecord &r : m_received_backups) {
            if (r.owner_identity == owner &&
                (bundle.empty() || r.bundle_id == bundle)) {
                has_backup = true;
                break;
            }
        }
        if (!has_backup) {
            error = "no shared recovery backup from that owner is stored here";
            return false;
        }
    }
    const std::string clean_reason = trimCopy(reason.empty() ? "device-lost" : reason);
    const uint64_t now = nowUnix();
    std::ostringstream payload;
    payload << "{\"peeria_backup_compromise\":1"
            << ",\"owner_pk\":" << quote(owner)
            << ",\"bundle_id\":" << quote(bundle)
            << ",\"reason\":" << quote(clean_reason)
            << ",\"ts\":" << now << "}";
    bool sent = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) return;
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0)
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, "backup_compromise", hexOf(identity, 32), cert_token,
            payload.str());
        if (wire.empty()) return;
        uint8_t owner_pk[32];
        if (p2pp_hex_to_bytes(owner.c_str(), owner_pk, 32) != 0) return;
        if (p2pp_send_message(d, owner_pk, wire.data(), wire.size()) == 0)
            sent = true;
    });
    if (!ok || !sent) {
        error = "failed to send backup compromise notification";
        return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"notified\":" << quote(owner)
        << ",\"bundle_id\":" << quote(bundle)
        << ",\"reason\":" << quote(clean_reason) << "}\n";
    response_json = out.str();
    return true;
}

bool Node::handleBackupCompromiseEnvelope(const std::string &author_hex,
                                          const std::string &payload)
{
    Value obj;
    if (!peeria::json::parse(payload, obj) || !obj.isObject() ||
        obj.getInt("peeria_backup_compromise", 0) != 1)
        return false;
    const std::string author = lower(author_hex);
    if (!isTrustedContactDirect(author)) {
        P2PP_WARN("ignoring backup_compromise from non-contact %s",
                  author.substr(0, 8).c_str());
        return false;
    }
    std::string own_identity;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    const std::string owner = lower(obj.getString("owner_pk", ""));
    if (owner != own_identity)
        return false;
    BackupAlertRecord alert;
    alert.id = randomHex(8);
    alert.peer_pk = author;
    alert.bundle_id = lower(obj.getString("bundle_id", ""));
    alert.reason = trimCopy(obj.getString("reason", "backup-compromise"));
    alert.received_at = nowUnix();
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadBackupAlerts();
        bool duplicate = false;
        for (const BackupAlertRecord &a : m_backup_alerts) {
            if (!a.acknowledged && a.peer_pk == alert.peer_pk &&
                a.bundle_id == alert.bundle_id)
                duplicate = true;
        }
        if (!duplicate) {
            m_backup_alerts.push_back(alert);
            saveBackupAlerts();
        }
    }
    addActivity("warning", "Backup compromise reported by trusted peer " +
                               author.substr(0, 8) + " — review and rotate identity keys");
    if (m_has_root_key && autoRotateOnCompromise()) {
        m_auto_rotation_pending.store(true);
        addActivity("warning",
                    "Automatic emergency rotation queued for backup compromise alert");
    }
    return true;
}

std::string Node::backupAlertsJson()
{
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadBackupAlerts();
    std::ostringstream out;
    out << "{\"ok\":true,\"alerts\":[";
    bool first = true;
    size_t unack = 0;
    for (const BackupAlertRecord &a : m_backup_alerts) {
        if (!first) out << ",";
        first = false;
        if (!a.acknowledged) ++unack;
        out << "{\"id\":" << quote(a.id)
            << ",\"peer_pk\":" << quote(a.peer_pk)
            << ",\"bundle_id\":" << quote(a.bundle_id)
            << ",\"reason\":" << quote(a.reason)
            << ",\"received_at\":" << a.received_at
            << ",\"acknowledged\":" << (a.acknowledged ? "true" : "false")
            << "}";
    }
    out << "],\"unacknowledged\":" << unack << "}\n";
    return out.str();
}

bool Node::backupAlertsAck(const std::string &id, bool all,
                           std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadBackupAlerts();
    size_t acked = 0;
    if (all) {
        for (BackupAlertRecord &a : m_backup_alerts) {
            if (!a.acknowledged) {
                a.acknowledged = true;
                ++acked;
            }
        }
    } else {
        const std::string clean = lower(id);
        if (clean.empty()) {
            error = "alert id is required (or set all=true)";
            return false;
        }
        auto it = std::find_if(m_backup_alerts.begin(), m_backup_alerts.end(),
                               [&](const BackupAlertRecord &a) {
                                   return a.id == clean;
                               });
        if (it == m_backup_alerts.end()) {
            error = "backup alert not found";
            return false;
        }
        if (!it->acknowledged) {
            it->acknowledged = true;
            ++acked;
        }
    }
    saveBackupAlerts();
    response_json = "{\"ok\":true,\"acknowledged\":" +
                    std::to_string(acked) + "}\n";
    return true;
}

bool Node::cacheLatestRecoveryBundle(const std::string &bundle_json)
{
    std::string err;
    if (!writePrivateTextFile(m_cfg.data_dir + "/latest_recovery_bundle.json",
                              bundle_json + "\n", err)) {
        P2PP_WARN("failed to cache encrypted recovery bundle: %s", err.c_str());
        return false;
    }
    return true;
}

void Node::loadReplicaTargets()
{
    if (m_replica_targets_loaded) return;
    m_replica_targets_loaded = true;
    m_replica_targets.clear();
    std::string raw;
    bool exists = false;
    std::string read_error;
    if (!peeria::readAtRestFile(m_cfg.data_dir + "/backup_replica_targets.json",
                                m_cfg.seed_key_file, raw, exists, read_error,
                                true)) {
        P2PP_WARN("backup replica targets could not be read: %s",
                  read_error.c_str());
        return;
    }
    if (!exists || raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        BackupReplicaTarget t;
        t.id = lower(v.getString("id", ""));
        t.label = trimCopy(v.getString("label", ""));
        t.url = trimCopy(v.getString("url", ""));
        t.token = v.getString("token", "");
        t.last_bundle_id = lower(v.getString("last_bundle_id", ""));
        t.last_root_seq =
            static_cast<uint64_t>(v.getInt("last_root_seq", 0));
        t.last_pushed_at =
            static_cast<uint64_t>(v.getInt("last_pushed_at", 0));
        t.last_attempt_at =
            static_cast<uint64_t>(v.getInt("last_attempt_at", 0));
        t.last_error = trimCopy(v.getString("last_error", ""));
        t.last_snapshot_id = lower(v.getString("last_snapshot_id", ""));
        t.last_snapshot_root_seq =
            static_cast<uint64_t>(v.getInt("last_snapshot_root_seq", 0));
        t.last_snapshot_pushed_at =
            static_cast<uint64_t>(v.getInt("last_snapshot_pushed_at", 0));
        t.last_state_attempt_at =
            static_cast<uint64_t>(v.getInt("last_state_attempt_at", 0));
        t.last_state_error = trimCopy(v.getString("last_state_error", ""));
        if (!t.id.empty() && !t.url.empty())
            m_replica_targets.push_back(std::move(t));
    }
}

void Node::saveReplicaTargets()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const BackupReplicaTarget &t : m_replica_targets) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(t.id)
            << ",\"label\":" << quote(t.label)
            << ",\"url\":" << quote(t.url)
            << ",\"token\":" << quote(t.token)
            << ",\"last_bundle_id\":" << quote(t.last_bundle_id)
            << ",\"last_root_seq\":" << t.last_root_seq
            << ",\"last_pushed_at\":" << t.last_pushed_at
            << ",\"last_attempt_at\":" << t.last_attempt_at
            << ",\"last_error\":" << quote(t.last_error)
            << ",\"last_snapshot_id\":" << quote(t.last_snapshot_id)
            << ",\"last_snapshot_root_seq\":" << t.last_snapshot_root_seq
            << ",\"last_snapshot_pushed_at\":" << t.last_snapshot_pushed_at
            << ",\"last_state_attempt_at\":" << t.last_state_attempt_at
            << ",\"last_state_error\":" << quote(t.last_state_error) << "}";
    }
    out << "]\n";
    std::string err;
    if (!peeria::writeAtRestFile(m_cfg.data_dir + "/backup_replica_targets.json",
                                 m_cfg.seed_key_file, out.str(), err))
        P2PP_WARN("backup replica targets could not be written: %s",
                  err.c_str());
}

void Node::loadVaultBackups()
{
    if (m_vault_backups_loaded) return;
    m_vault_backups_loaded = true;
    m_vault_backups.clear();
    const std::string raw =
        readTextFile(m_cfg.data_dir + "/vault_backups.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        ReceivedBackupRecord r;
        r.bundle_id = lower(v.getString("bundle_id", ""));
        r.owner_identity = lower(v.getString("owner_identity", ""));
        r.from_peer = "vault";
        r.bundle_json = v.getString("bundle_json", "");
        r.received_at = static_cast<uint64_t>(v.getInt("received_at", 0));
        r.root_seq = static_cast<uint64_t>(v.getInt("root_seq", 0));
        if (!r.bundle_id.empty() && !r.bundle_json.empty())
            m_vault_backups.push_back(std::move(r));
    }
}

void Node::saveVaultBackups()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_vault_backups) {
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"bundle_json\":" << quote(r.bundle_json) << "}";
    }
    out << "]\n";
    std::string err;
    writePrivateTextFile(m_cfg.data_dir + "/vault_backups.json",
                         out.str(), err);
}

bool Node::identityReplicaTargetAdd(const std::string &url,
                                    const std::string &token,
                                    const std::string &label,
                                    std::string &response_json,
                                    std::string &error)
{
    std::string clean_url;
    if (!normalizeReplicaOrigin(url, clean_url, error))
        return false;
    const std::string clean_token = trimCopy(token);
    if (clean_token.empty()) {
        error = "backup replica target token is required";
        return false;
    }
    std::string clean_label = trimCopy(label);
    if (clean_label.size() > 80) clean_label.resize(80);
    if (clean_label.empty()) clean_label = "Offsite backup vault";
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadReplicaTargets();
    BackupReplicaTarget t;
    t.id = randomHex(8);
    if (t.id.empty()) {
        error = "random generation failed";
        return false;
    }
    t.label = clean_label;
    t.url = clean_url;
    t.token = clean_token;
    m_replica_targets.push_back(t);
    saveReplicaTargets();
    std::ostringstream out;
    out << "{\"ok\":true,\"target\":{\"id\":" << quote(t.id)
        << ",\"label\":" << quote(t.label)
        << ",\"url\":" << quote(t.url)
        << ",\"last_bundle_id\":\"\",\"last_root_seq\":0"
        << ",\"last_pushed_at\":0,\"last_attempt_at\":0"
        << ",\"last_error\":\"\""
        << ",\"last_snapshot_id\":\"\",\"last_snapshot_root_seq\":0"
        << ",\"last_snapshot_pushed_at\":0,\"last_state_attempt_at\":0"
        << ",\"last_state_error\":\"\"}}\n";
    response_json = out.str();
    return true;
}

bool Node::identityReplicaTargetRemove(const std::string &id,
                                       std::string &response_json,
                                       std::string &error)
{
    const std::string clean = lower(trimCopy(id));
    if (clean.empty()) {
        error = "replica target id is required";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadReplicaTargets();
    auto it = std::find_if(m_replica_targets.begin(), m_replica_targets.end(),
                           [&](const BackupReplicaTarget &t) {
                               return t.id == clean;
                           });
    if (it == m_replica_targets.end()) {
        error = "backup replica target not found";
        return false;
    }
    m_replica_targets.erase(it);
    saveReplicaTargets();
    response_json = "{\"ok\":true,\"removed\":" + quote(clean) + "}\n";
    return true;
}

std::string Node::backupReplicasJson()
{
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadReplicaTargets();
    std::string latest_id;
    uint64_t latest_seq = 0;
    const std::string latest = readTextFile(
        m_cfg.data_dir + "/latest_recovery_bundle.json");
    if (!latest.empty()) {
        Value b;
        if (peeria::json::parse(latest, b) && b.isObject()) {
            latest_id = lower(b.getString("bundle_id", ""));
            latest_seq =
                static_cast<uint64_t>(b.getInt("root_seq", 0));
        }
    }
    std::string latest_snapshot_id;
    uint64_t latest_snapshot_seq = 0;
    const std::string latest_state = readTextFile(
        m_cfg.data_dir + "/latest_state_snapshot.json");
    if (!latest_state.empty()) {
        Value st;
        if (peeria::json::parse(latest_state, st) && st.isObject()) {
            latest_snapshot_id = lower(st.getString("snapshot_id", ""));
            latest_snapshot_seq =
                static_cast<uint64_t>(st.getInt("root_seq", 0));
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"latest_bundle_id\":" << quote(latest_id)
        << ",\"latest_root_seq\":" << latest_seq
        << ",\"latest_state_snapshot_id\":" << quote(latest_snapshot_id)
        << ",\"latest_state_root_seq\":" << latest_snapshot_seq
        << ",\"targets\":[";
    bool first = true;
    for (const BackupReplicaTarget &t : m_replica_targets) {
        if (!first) out << ",";
        first = false;
        const bool needs_push =
            !latest_id.empty() &&
            (t.last_bundle_id != latest_id || !t.last_error.empty());
        const bool needs_state_push =
            !latest_snapshot_id.empty() &&
            (t.last_snapshot_id != latest_snapshot_id ||
             !t.last_state_error.empty());
        out << "{\"id\":" << quote(t.id)
            << ",\"label\":" << quote(t.label)
            << ",\"url\":" << quote(t.url)
            << ",\"last_bundle_id\":" << quote(t.last_bundle_id)
            << ",\"last_root_seq\":" << t.last_root_seq
            << ",\"last_pushed_at\":" << t.last_pushed_at
            << ",\"last_attempt_at\":" << t.last_attempt_at
            << ",\"last_error\":" << quote(t.last_error)
            << ",\"needs_push\":" << (needs_push ? "true" : "false")
            << ",\"last_snapshot_id\":" << quote(t.last_snapshot_id)
            << ",\"last_snapshot_root_seq\":" << t.last_snapshot_root_seq
            << ",\"last_snapshot_pushed_at\":" << t.last_snapshot_pushed_at
            << ",\"last_state_attempt_at\":" << t.last_state_attempt_at
            << ",\"last_state_error\":" << quote(t.last_state_error)
            << ",\"needs_state_push\":" << (needs_state_push ? "true" : "false")
            << "}";
    }
    out << "]}\n";
    return out.str();
}

bool Node::pushReplicaBundleToTargets(const std::string &target_id,
                                      bool force,
                                      std::string &response_json,
                                      std::string &error)
{
    const std::string bundle = readTextFile(
        m_cfg.data_dir + "/latest_recovery_bundle.json");
    if (bundle.empty()) {
        error = "no encrypted recovery bundle has been exported yet";
        return false;
    }
    Value bv;
    const std::string trimmed_bundle = trimCopy(bundle);
    if (!peeria::json::parse(trimmed_bundle, bv) || !bv.isObject() ||
        bv.getString("format", "") != "peeria-recovery-bundle-v1") {
        error = "cached recovery bundle is invalid";
        return false;
    }
    const std::string bundle_id = lower(bv.getString("bundle_id", ""));
    const uint64_t root_seq =
        static_cast<uint64_t>(bv.getInt("root_seq", 0));
    if (bundle_id.empty()) {
        error = "cached recovery bundle has no bundle_id";
        return false;
    }
    struct Job {
        std::string id;
        std::string label;
        std::string url;
        std::string token;
    };
    std::vector<Job> jobs;
    size_t target_count = 0;
    const uint64_t now = nowUnix();
    const std::string only = lower(trimCopy(target_id));
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadReplicaTargets();
        target_count = m_replica_targets.size();
        if (!only.empty()) {
            const bool found = std::any_of(
                m_replica_targets.begin(), m_replica_targets.end(),
                [&](const BackupReplicaTarget &t) { return t.id == only; });
            if (!found) {
                error = "backup replica target not found";
                return false;
            }
        }
        for (const BackupReplicaTarget &t : m_replica_targets) {
            if (!only.empty() && t.id != only) continue;
            const bool already_ok =
                t.last_bundle_id == bundle_id && t.last_error.empty();
            if (!force && already_ok) continue;
            if (!force && t.last_attempt_at > 0 &&
                now < t.last_attempt_at + 5)
                continue;
            jobs.push_back(Job{t.id, t.label, t.url, t.token});
        }
    }
    if (jobs.empty()) {
        if (target_count == 0) {
            error = "no backup replica targets configured";
            return false;
        }
        response_json = "{\"ok\":true,\"pushed\":0,\"failed\":0,\"results\":[]}\n";
        return true;
    }
    size_t pushed = 0, failed = 0;
    std::ostringstream results;
    bool first_result = true;
    for (const Job &job : jobs) {
        int status = 0;
        std::string response;
        const bool reachable = peeriaHttpPostJson(job.url, job.token,
                                                  "/api/backup/vault/store",
                                                  trimmed_bundle, status, response);
        const bool ok = reachable && status == 200;
        const uint64_t done_at = nowUnix();
        bool announce = false;
        {
            std::lock_guard<std::mutex> lock(m_recovery_mutex);
            loadReplicaTargets();
            for (BackupReplicaTarget &t : m_replica_targets) {
                if (t.id != job.id) continue;
                const bool was_ok =
                    t.last_bundle_id == bundle_id && t.last_error.empty();
                t.last_attempt_at = done_at;
                if (ok) {
                    t.last_bundle_id = bundle_id;
                    t.last_root_seq = root_seq;
                    t.last_pushed_at = done_at;
                    t.last_error.clear();
                    announce = !was_ok;
                } else {
                    std::string detail = trimCopy(response);
                    if (detail.size() > 200) detail.resize(200);
                    t.last_error = status > 0
                        ? "HTTP " + std::to_string(status) +
                              (detail.empty() ? std::string() : ": " + detail)
                        : "backup vault unreachable";
                }
                break;
            }
            saveReplicaTargets();
        }
        if (ok) {
            ++pushed;
            if (announce)
                addActivity("backup",
                            "Replicated encrypted recovery bundle to backup server " +
                                job.label);
        } else {
            ++failed;
        }
        if (!first_result) results << ",";
        first_result = false;
        results << "{\"id\":" << quote(job.id)
                << ",\"label\":" << quote(job.label)
                << ",\"ok\":" << (ok ? "true" : "false")
                << ",\"http_status\":" << status << "}";
    }
    response_json = "{\"ok\":true,\"pushed\":" + std::to_string(pushed) +
                    ",\"failed\":" + std::to_string(failed) +
                    ",\"bundle_id\":" + quote(bundle_id) +
                    ",\"root_seq\":" + std::to_string(root_seq) +
                    ",\"results\":[" + results.str() + "]}\n";
    return true;
}

bool Node::identityReplicaPush(const std::string &target_id, bool force,
                               std::string &response_json,
                               std::string &error)
{
    return pushReplicaBundleToTargets(target_id, force, response_json, error);
}

void Node::maybeReplicateRecoveryBundles()
{
    if (!m_running.load() || m_finished.load()) return;
    std::string response, error;
    pushReplicaBundleToTargets("", false, response, error);
    pushStateSnapshotToTargets("", false, response, error);
}

bool Node::vaultStoreBackup(const std::string &bundle_json,
                            std::string &response_json, std::string &error)
{
    std::string identity_id, root_pk;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyRecoveryBundleRaw(bundle_json, identity_id, root_pk, root_seq,
                                 issued_at, directory_revision, error)) {
        error = "invalid recovery bundle: " + error;
        return false;
    }
    Value bv;
    if (!peeria::json::parse(bundle_json, bv) || !bv.isObject()) {
        error = "invalid recovery bundle JSON";
        return false;
    }
    const std::string bundle_id = lower(bv.getString("bundle_id", ""));
    if (!looksHex(bundle_id, 64)) {
        error = "recovery bundle has invalid bundle_id";
        return false;
    }
    const std::string raw = trimCopy(bundle_json);
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadVaultBackups();
        auto it = std::find_if(m_vault_backups.begin(), m_vault_backups.end(),
                               [&](const ReceivedBackupRecord &r) {
                                   return r.bundle_id == bundle_id &&
                                          r.owner_identity == identity_id;
                               });
        if (it != m_vault_backups.end()) {
            it->bundle_json = raw;
            it->received_at = nowUnix();
            it->root_seq = root_seq;
        } else {
            ReceivedBackupRecord rec;
            rec.bundle_id = bundle_id;
            rec.owner_identity = identity_id;
            rec.from_peer = "vault";
            rec.bundle_json = raw;
            rec.received_at = nowUnix();
            rec.root_seq = root_seq;
            m_vault_backups.push_back(std::move(rec));
        }
        saveVaultBackups();
    }
    addActivity("backup", "Backup vault stored encrypted recovery bundle for " +
                             identity_id.substr(0, 8));
    std::ostringstream out;
    out << "{\"ok\":true,\"stored\":true,\"encrypted\":true"
        << ",\"bundle_id\":" << quote(bundle_id)
        << ",\"owner_identity\":" << quote(identity_id)
        << ",\"root_seq\":" << root_seq << "}\n";
    response_json = out.str();
    return true;
}

std::string Node::vaultBackupsJson(const std::string &owner_hex,
                                   const std::string &bundle_id,
                                   std::string &error)
{
    error.clear();
    const std::string owner = lower(trimCopy(owner_hex));
    const std::string wanted = lower(trimCopy(bundle_id));
    if (!owner.empty() && !looksHex(owner, 64)) {
        error = "owner must be 64 hexadecimal characters";
        return std::string();
    }
    if (!wanted.empty() && !looksHex(wanted, 64)) {
        error = "bundle_id must be 64 hexadecimal characters";
        return std::string();
    }
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadVaultBackups();
    std::ostringstream out;
    out << "{\"ok\":true,\"backups\":[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_vault_backups) {
        if (!owner.empty() && r.owner_identity != owner) continue;
        if (!wanted.empty() && r.bundle_id != wanted) continue;
        if (!first) out << ",";
        first = false;
        out << "{\"bundle_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"bundle\":" << r.bundle_json << "}";
    }
    out << "]}\n";
    return out.str();
}

void Node::loadVaultStates()
{
    if (m_vault_states_loaded) return;
    m_vault_states_loaded = true;
    m_vault_states.clear();
    const std::string raw =
        readTextFile(m_cfg.data_dir + "/vault_state_snapshots.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        ReceivedBackupRecord r;
        r.bundle_id = lower(v.getString("snapshot_id", ""));
        r.owner_identity = lower(v.getString("owner_identity", ""));
        r.from_peer = "vault";
        r.bundle_json = v.getString("snapshot_json", "");
        r.received_at = static_cast<uint64_t>(v.getInt("received_at", 0));
        r.root_seq = static_cast<uint64_t>(v.getInt("root_seq", 0));
        if (!r.bundle_id.empty() && !r.bundle_json.empty())
            m_vault_states.push_back(std::move(r));
    }
}

void Node::saveVaultStates()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_vault_states) {
        if (!first) out << ",";
        first = false;
        out << "{\"snapshot_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"snapshot_json\":" << quote(r.bundle_json) << "}";
    }
    out << "]\n";
    std::string err;
    writePrivateTextFile(m_cfg.data_dir + "/vault_state_snapshots.json",
                         out.str(), err);
}

bool Node::identityStateExport(const std::string &passphrase,
                               std::string &response_json,
                               std::string &error)
{
    error.clear();
    if (!m_has_root_key || !m_daemon) {
        error = "state snapshot export requires the primary/root device";
        return false;
    }
    if (passphrase.empty()) {
        error = "state snapshot passphrase is required";
        return false;
    }
    std::string identity_hex, root_hex, directory_raw;
    std::vector<std::string> chain;
    uint64_t directory_revision = 0;
    {
        std::lock_guard<std::mutex> dlock(m_devices_mutex);
        std::lock_guard<std::mutex> slock(m_state_mutex);
        if (!m_device_directory_loaded) {
            error = "device directory unavailable";
            return false;
        }
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        chain = m_root_chain_tokens;
        directory_revision = m_device_directory.revision;
        directory_raw = buildDeviceDirectoryJson(m_device_directory);
    }
    std::string profile_name;
    p2pp_contact_t contacts[256];
    int contact_count = 0;
    bool daemon_ok = callSync([&](p2pp_daemon_t *d) {
        const char *pn = p2pp_daemon_get_profile_name(d);
        profile_name = pn ? pn : "";
        if (p2pp_daemon_list_contacts(d, contacts, 256, &contact_count) != 0)
            contact_count = 0;
    });
    if (!daemon_ok) {
        error = "daemon unavailable";
        return false;
    }
    std::vector<MessageItem> messages;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        messages = m_messages;
    }
    std::map<std::string, uint64_t> read_state;
    std::map<std::string, std::string> contact_profiles;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        read_state = m_read_state;
        contact_profiles = m_contact_profile_names;
    }
    std::vector<std::pair<std::string, std::string>> endorsements;
    {
        std::lock_guard<std::mutex> lock(m_endorsements_mutex);
        for (const auto &kv : m_endorsements) {
            if (kv.second.token.empty() && kv.second.withdrawal_token.empty())
                continue;
            endorsements.emplace_back(kv.second.token,
                                      kv.second.withdrawal_token);
        }
    }
    std::string profile_entry_id;
    bool profile_published = false;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        profile_entry_id = m_profile_entry_id;
        profile_published = m_profile_signed;
    }
    std::vector<std::string> catalog_segments;
    std::vector<std::string> catalog_collections;
    std::vector<std::string> catalog_pending;
    std::vector<std::string> catalog_pins;
    if (m_catalog) {
        std::lock_guard<std::mutex> lock(m_catalog_mutex);
        std::vector<cat::FeedHead> heads;
        std::string err;
        if (m_catalog->listFeeds(1024, heads, err)) {
            for (const cat::FeedHead &head : heads) {
                std::vector<cat::SegmentMeta> segs;
                if (!m_catalog->listSegments(head.author, segs, err))
                    continue;
                for (const cat::SegmentMeta &seg : segs) {
                    std::string raw;
                    if (m_catalog->getSegmentRaw(seg.id, raw, err))
                        catalog_segments.push_back(std::move(raw));
                }
            }
        }
        std::vector<cat::PendingEntry> pending;
        if (m_catalog->listPendingEntries(identity_hex, pending, err)) {
            for (const cat::PendingEntry &p : pending)
                if (!p.raw.empty())
                    catalog_pending.push_back(p.raw);
        }
        std::vector<cat::CollectionMeta> cols;
        if (m_catalog->listAllCollections(4096, cols, err)) {
            for (const cat::CollectionMeta &col : cols) {
                std::string raw;
                if (m_catalog->getCollectionRaw(col.id, raw, err))
                    catalog_collections.push_back(std::move(raw));
            }
        }
        m_catalog->listPinnedCollections(catalog_pins, err);
    }
    auto readSmall = [&](const std::string &path, size_t max_bytes,
                         bool at_rest = false) {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(path, ec);
        if (ec || sz > max_bytes) return std::string();
        if (!at_rest)
            return readTextFile(path);
        std::string raw;
        bool exists = false;
        std::string read_error;
        if (!peeria::readAtRestFile(path, m_cfg.seed_key_file, raw, exists,
                                    read_error, false)) {
            P2PP_WARN("state snapshot could not read %s: %s", path.c_str(),
                      read_error.c_str());
            return std::string();
        }
        if (!exists || raw.size() > max_bytes)
            return std::string();
        return raw;
    };
    const std::string mailbox_raw = readSmall(
        m_cfg.data_dir + "/companion/mailbox.json", 2 * 1024 * 1024);
    const std::string workers_raw = readSmall(
        m_cfg.data_dir + "/workers.json", 1024 * 1024, true);
    const std::string controller_raw = readSmall(
        m_cfg.data_dir + "/worker_controller.json", 4 * 1024 * 1024, true);
    const std::string contact_dirs_raw = readSmall(
        m_cfg.data_dir + "/contact_directories.json", 2 * 1024 * 1024);

    std::ostringstream plain;
    plain << "{\"v\":1,\"format\":\"peeria-state-snapshot-state-v1\""
          << ",\"captured_at\":" << nowUnix()
          << ",\"identity_id\":" << quote(identity_hex)
          << ",\"root_pk\":" << quote(root_hex)
          << ",\"root_seq\":" << chain.size()
          << ",\"profile_name\":" << quote(profile_name)
          << ",\"profile_entry_id\":" << quote(profile_entry_id)
          << ",\"profile_published\":"
          << (profile_published ? "true" : "false")
          << ",\"contacts\":[";
    bool first = true;
    for (int i = 0; i < contact_count; i++) {
        if (!first) plain << ",";
        first = false;
        const std::string pk = hexOf(contacts[i].pk, 32);
        auto pit = contact_profiles.find(pk);
        plain << "{\"pk\":" << quote(pk)
              << ",\"name\":" << quote(contacts[i].name)
              << ",\"auto_download\":"
              << (contacts[i].auto_download ? "true" : "false")
              << ",\"profile_name\":"
              << quote(pit != contact_profiles.end() ? pit->second : std::string())
              << "}";
    }
    plain << "],\"read_state\":{";
    first = true;
    for (const auto &kv : read_state) {
        if (!first) plain << ",";
        first = false;
        plain << quote(kv.first) << ":" << kv.second;
    }
    plain << "},\"messages\":[";
    first = true;
    for (const MessageItem &m : messages) {
        if (!first) plain << ",";
        first = false;
        plain << "{\"ts\":" << m.timestamp
              << ",\"peer\":" << quote(m.peer_pk_hex)
              << ",\"text\":" << quote(m.text)
              << ",\"outgoing\":" << (m.outgoing ? "true" : "false") << "}";
    }
    plain << "],\"endorsements\":[";
    first = true;
    for (const auto &rec : endorsements) {
        if (!first) plain << ",";
        first = false;
        plain << "{\"token\":" << quote(rec.first)
              << ",\"withdrawal_token\":" << quote(rec.second) << "}";
    }
    plain << "],\"catalog_segments\":[";
    first = true;
    for (const std::string &raw : catalog_segments) {
        if (!first) plain << ",";
        first = false;
        plain << quote(raw);
    }
    plain << "],\"catalog_collections\":[";
    first = true;
    for (const std::string &raw : catalog_collections) {
        if (!first) plain << ",";
        first = false;
        plain << quote(raw);
    }
    plain << "],\"catalog_pending\":[";
    first = true;
    for (const std::string &raw : catalog_pending) {
        if (!first) plain << ",";
        first = false;
        plain << quote(raw);
    }
    plain << "],\"catalog_pins\":[";
    first = true;
    for (const std::string &id : catalog_pins) {
        if (!first) plain << ",";
        first = false;
        plain << quote(id);
    }
    plain << "],\"mailbox_json\":" << quote(mailbox_raw)
          << ",\"workers_json\":" << quote(workers_raw)
          << ",\"worker_controller_json\":" << quote(controller_raw)
          << ",\"contact_directories_json\":" << quote(contact_dirs_raw)
          << "}";

    std::string ciphertext_token;
    if (!encryptStateSnapshotToken(plain.str(), passphrase,
                                   ciphertext_token, error))
        return false;
    char directory_sha[65] = {0};
    char ciphertext_sha[65] = {0};
    if (p2pp_sha256_hex(directory_raw.data(), directory_raw.size(),
                        directory_sha) != 0 ||
        p2pp_sha256_hex(ciphertext_token.data(), ciphertext_token.size(),
                        ciphertext_sha) != 0) {
        error = "failed to hash state snapshot fields";
        return false;
    }
    const std::string snapshot_id = randomHex(32);
    if (snapshot_id.empty()) {
        error = "random generation failed";
        return false;
    }
    const uint64_t issued_at = nowUnix();
    const uint64_t root_seq = chain.size();
    const std::string manifest = stateSnapshotManifestBytes(
        snapshot_id, identity_hex, root_hex, root_seq, issued_at,
        directory_revision, lower(ciphertext_sha), lower(directory_sha));
    uint8_t sig[64] = {0};
    bool signed_ok = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_sign_root(
                d, reinterpret_cast<const unsigned char *>(manifest.data()),
                manifest.size(), sig) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        error = "failed to sign state snapshot manifest";
        return false;
    }
    std::ostringstream snapshot;
    snapshot << "{\"v\":1,\"format\":\"peeria-state-snapshot-v1\""
             << ",\"snapshot_id\":" << quote(snapshot_id)
             << ",\"identity_id\":" << quote(identity_hex)
             << ",\"root_pk\":" << quote(root_hex)
             << ",\"root_seq\":" << root_seq
             << ",\"issued_at\":" << issued_at
             << ",\"device_directory_revision\":" << directory_revision
             << ",\"device_directory\":" << quote(directory_raw)
             << ",\"directory_sha256\":" << quote(lower(directory_sha))
             << ",\"root_chain\":" << stringArrayJson(chain)
             << ",\"ciphertext_token\":" << quote(ciphertext_token)
             << ",\"ciphertext_sha256\":" << quote(lower(ciphertext_sha))
             << ",\"manifest_sig_alg\":\"ed25519\""
             << ",\"manifest_sig\":" << quote(hexOf(sig, sizeof(sig)))
             << "}";
    const std::string snapshot_json = snapshot.str();
    writePrivateTextFile(m_cfg.data_dir + "/latest_state_snapshot.json",
                         snapshot_json + "\n", error);
    std::ostringstream out;
    out << "{\"ok\":true,\"snapshot_format\":\"peeria-state-snapshot-v1\""
        << ",\"snapshot_id\":" << quote(snapshot_id)
        << ",\"root_seq\":" << root_seq
        << ",\"snapshot\":" << snapshot_json << "}\n";
    response_json = out.str();
    return true;
}

bool Node::identityStateVerify(const std::string &snapshot_json,
                               std::string &response_json,
                               std::string &error)
{
    std::string identity_id, root_pk, snapshot_id;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyStateSnapshotRaw(snapshot_json, identity_id, root_pk,
                                snapshot_id, root_seq, issued_at,
                                directory_revision, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"valid\":true"
        << ",\"snapshot_format\":\"peeria-state-snapshot-v1\""
        << ",\"snapshot_id\":" << quote(snapshot_id)
        << ",\"identity_id\":" << quote(identity_id)
        << ",\"root_pk\":" << quote(root_pk)
        << ",\"root_seq\":" << root_seq
        << ",\"issued_at\":" << issued_at
        << ",\"device_directory_revision\":" << directory_revision
        << "}\n";
    response_json = out.str();
    return true;
}

bool Node::identityStateImport(const std::string &snapshot_json,
                               const std::string &passphrase,
                               std::string &response_json,
                               std::string &error)
{
    std::string identity_id, root_pk, snapshot_id;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyStateSnapshotRaw(snapshot_json, identity_id, root_pk,
                                snapshot_id, root_seq, issued_at,
                                directory_revision, error))
        return false;
    if (identity_id != lower(identityPkHex())) {
        error = "state snapshot identity does not match this node";
        return false;
    }
    Value snap;
    if (!peeria::json::parse(snapshot_json, snap) || !snap.isObject()) {
        error = "invalid state snapshot JSON";
        return false;
    }
    std::vector<std::string> snap_chain;
    if (const Value *cv = snap.get("root_chain")) {
        if (cv->isArray())
            for (const Value &tv : cv->array)
                if (tv.isString()) snap_chain.push_back(tv.string);
    }
    std::vector<std::string> current_chain;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        current_chain = m_root_chain_tokens;
    }
    if (snap_chain.size() > current_chain.size() ||
        !std::equal(snap_chain.begin(), snap_chain.end(),
                    current_chain.begin())) {
        error = "state snapshot root chain is not an ancestor of current root";
        return false;
    }
    std::string plaintext;
    if (!decryptStateSnapshotToken(snap.getString("ciphertext_token", ""),
                                   passphrase, plaintext, error))
        return false;
    Value state;
    if (!peeria::json::parse(plaintext, state) || !state.isObject() ||
        state.getInt("v", 0) != 1 ||
        state.getString("format", "") != "peeria-state-snapshot-state-v1") {
        error = "decrypted state snapshot payload is invalid";
        return false;
    }
    if (lower(state.getString("identity_id", "")) != identity_id ||
        lower(state.getString("root_pk", "")) != root_pk) {
        error = "decrypted state snapshot identity/root mismatch";
        return false;
    }

    const std::string profile_name = state.getString("profile_name", "");
    if (!profile_name.empty()) {
        callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_set_profile_name(d, profile_name.c_str());
        });
    }
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        const std::string entry_id = state.getString("profile_entry_id", "");
        if (!entry_id.empty()) {
            m_profile_entry_id = entry_id;
            m_profile_signed = true;
            std::ofstream ef(m_cfg.data_dir + "/profile_entry_id",
                             std::ios::trunc);
            if (ef) ef << entry_id << "\n";
        }
        if (state.getBool("profile_published", false))
            m_profile_signed = true;
    }

    std::vector<std::pair<std::string, std::string>> contacts_to_add;
    std::vector<std::pair<std::string, bool>> contact_prefs;
    if (const Value *contacts = state.get("contacts")) {
        if (contacts->isArray()) {
            for (const Value &cv : contacts->array) {
                if (!cv.isObject()) continue;
                const std::string pk = lower(cv.getString("pk", ""));
                uint8_t pk_bytes[32];
                if (!looksHex(pk, 64) || !parseHex(pk, pk_bytes, 32) ||
                    pk == identity_id)
                    continue;
                contacts_to_add.emplace_back(pk, cv.getString("name", ""));
                contact_prefs.emplace_back(pk, cv.getBool("auto_download", false));
                const std::string cprof = cv.getString("profile_name", "");
                if (!cprof.empty()) {
                    std::lock_guard<std::mutex> lock(m_sync_mutex);
                    m_contact_profile_names[pk] = cprof;
                }
            }
        }
    }
    if (!contacts_to_add.empty()) {
        callSync([&](p2pp_daemon_t *d) {
            for (const auto &c : contacts_to_add) {
                uint8_t pk_bytes[32];
                if (!parseHex(c.first, pk_bytes, 32)) continue;
                p2pp_daemon_add_contact(d, pk_bytes, c.second.c_str());
            }
            for (const auto &pref : contact_prefs) {
                uint8_t pk_bytes[32];
                if (!parseHex(pref.first, pk_bytes, 32)) continue;
                p2pp_daemon_set_contact_auto_download(
                    d, pk_bytes, pref.second ? 1 : 0);
            }
        });
        for (const auto &pref : contact_prefs)
            setContactAutoDownload(pref.first, pref.second);
    }

    if (const Value *rs = state.get("read_state")) {
        if (rs->isObject()) {
            bool changed = false;
            {
                std::lock_guard<std::mutex> lock(m_sync_mutex);
                for (const auto &kv : rs->object) {
                    if (!kv.second.isNumber()) continue;
                    const std::string pk = lower(kv.first);
                    if (!looksHex(pk, 64)) continue;
                    const uint64_t ts = static_cast<uint64_t>(kv.second.number);
                    auto it = m_read_state.find(pk);
                    if (it == m_read_state.end() || ts > it->second) {
                        m_read_state[pk] = ts;
                        changed = true;
                    }
                }
            }
            if (changed)
                saveReadState();
        }
    }

    size_t messages_added = 0;
    std::set<std::string> existing_messages;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        for (const MessageItem &m : m_messages) {
            existing_messages.insert(
                std::to_string(m.timestamp) + "|" + m.peer_pk_hex + "|" +
                m.text + "|" + (m.outgoing ? "1" : "0"));
        }
    }
    if (const Value *messages = state.get("messages")) {
        if (messages->isArray()) {
            for (const Value &mv : messages->array) {
                if (!mv.isObject()) continue;
                MessageItem msg;
                msg.timestamp = static_cast<uint64_t>(mv.getInt("ts", 0));
                msg.peer_pk_hex = lower(mv.getString("peer", ""));
                msg.text = mv.getString("text", "");
                msg.outgoing = mv.getBool("outgoing", false);
                if (!looksHex(msg.peer_pk_hex, 64)) continue;
                const std::string key =
                    std::to_string(msg.timestamp) + "|" + msg.peer_pk_hex +
                    "|" + msg.text + "|" + (msg.outgoing ? "1" : "0");
                if (!existing_messages.insert(key).second) continue;
                storeMessage(msg);
                ++messages_added;
            }
        }
    }

    if (const Value *endorsements = state.get("endorsements")) {
        if (endorsements->isArray()) {
            std::lock_guard<std::mutex> lock(m_endorsements_mutex);
            bool changed = false;
            for (const Value &ev : endorsements->array) {
                if (!ev.isObject()) continue;
                const std::string tok = ev.getString("token", "");
                const std::string wd = ev.getString("withdrawal_token", "");
                if (tok.empty() && wd.empty()) continue;
                bool c = false;
                if (applyEndorsementTokenLocked(tok, wd, c) && c)
                    changed = true;
            }
            if (changed)
                saveEndorsementsLocked();
        }
    }

    size_t segments_added = 0, collections_added = 0, pending_added = 0;
    if (m_catalog) {
        std::lock_guard<std::mutex> lock(m_catalog_mutex);
        const uint64_t now = nowUnix();
        std::string err;
        if (const Value *segs = state.get("catalog_segments")) {
            if (segs->isArray()) {
                for (const Value &sv : segs->array) {
                    if (!sv.isString() || sv.string.empty()) continue;
                    if (m_catalog->importSegmentRaw(sv.string, now, nullptr, err))
                        ++segments_added;
                }
            }
        }
        if (const Value *cols = state.get("catalog_collections")) {
            if (cols->isArray()) {
                for (const Value &cv : cols->array) {
                    if (!cv.isString() || cv.string.empty()) continue;
                    if (m_catalog->importCollectionRaw(cv.string, now, nullptr, err))
                        ++collections_added;
                }
            }
        }
        if (const Value *pending = state.get("catalog_pending")) {
            if (pending->isArray()) {
                for (const Value &pv : pending->array) {
                    if (!pv.isString() || pv.string.empty()) continue;
                    cat::FeedEntry entry;
                    if (cat::parseFeedEntryJson(pv.string, entry, err) &&
                        m_catalog->addPendingEntry(entry, pv.string, now, err))
                        ++pending_added;
                }
            }
        }
        if (const Value *pins = state.get("catalog_pins")) {
            if (pins->isArray()) {
                for (const Value &pv : pins->array) {
                    if (!pv.isString() || !looksHex(pv.string, 64)) continue;
                    m_catalog->setCollectionPinned(pv.string, true, now, err);
                }
            }
        }
    }

    auto restoreFile = [&](const char *field, const std::string &path,
                           bool at_rest = false) {
        const std::string raw = state.getString(field, "");
        if (raw.empty()) return;
        std::string werr;
        if (at_rest) {
            if (!peeria::writeAtRestFile(path, m_cfg.seed_key_file, raw, werr))
                P2PP_WARN("state snapshot could not restore %s: %s",
                          path.c_str(), werr.c_str());
        } else {
            writePrivateTextFile(path, raw, werr);
        }
    };
    restoreFile("mailbox_json", m_cfg.data_dir + "/companion/mailbox.json");
    restoreFile("workers_json", m_cfg.data_dir + "/workers.json", true);
    restoreFile("worker_controller_json",
                m_cfg.data_dir + "/worker_controller.json", true);
    restoreFile("contact_directories_json",
                m_cfg.data_dir + "/contact_directories.json");

    addActivity("backup", "Imported encrypted operational state snapshot (" +
                              std::to_string(contacts_to_add.size()) +
                              " contacts, " + std::to_string(messages_added) +
                              " messages, " +
                              std::to_string(segments_added) +
                              " catalog segments)");
    std::ostringstream out;
    out << "{\"ok\":true,\"imported\":true"
        << ",\"snapshot_id\":" << quote(snapshot_id)
        << ",\"identity_id\":" << quote(identity_id)
        << ",\"root_pk\":" << quote(root_pk)
        << ",\"contacts\":" << contacts_to_add.size()
        << ",\"messages\":" << messages_added
        << ",\"catalog_segments\":" << segments_added
        << ",\"catalog_pending\":" << pending_added
        << ",\"catalog_collections\":" << collections_added << "}\n";
    response_json = out.str();
    return true;
}

bool Node::vaultStoreState(const std::string &snapshot_json,
                           std::string &response_json, std::string &error)
{
    std::string identity_id, root_pk, snapshot_id;
    uint64_t root_seq = 0, issued_at = 0, directory_revision = 0;
    if (!verifyStateSnapshotRaw(snapshot_json, identity_id, root_pk,
                                snapshot_id, root_seq, issued_at,
                                directory_revision, error)) {
        error = "invalid state snapshot: " + error;
        return false;
    }
    const std::string raw = trimCopy(snapshot_json);
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadVaultStates();
        auto it = std::find_if(m_vault_states.begin(), m_vault_states.end(),
                               [&](const ReceivedBackupRecord &r) {
                                   return r.bundle_id == snapshot_id &&
                                          r.owner_identity == identity_id;
                               });
        if (it != m_vault_states.end()) {
            it->bundle_json = raw;
            it->received_at = nowUnix();
            it->root_seq = root_seq;
        } else {
            ReceivedBackupRecord rec;
            rec.bundle_id = snapshot_id;
            rec.owner_identity = identity_id;
            rec.from_peer = "vault";
            rec.bundle_json = raw;
            rec.received_at = nowUnix();
            rec.root_seq = root_seq;
            m_vault_states.push_back(std::move(rec));
        }
        saveVaultStates();
    }
    addActivity("backup",
                "Backup vault stored encrypted state snapshot for " +
                    identity_id.substr(0, 8));
    std::ostringstream out;
    out << "{\"ok\":true,\"stored\":true,\"encrypted\":true"
        << ",\"snapshot_id\":" << quote(snapshot_id)
        << ",\"owner_identity\":" << quote(identity_id)
        << ",\"root_seq\":" << root_seq << "}\n";
    response_json = out.str();
    return true;
}

std::string Node::vaultStateSnapshotsJson(const std::string &owner_hex,
                                          const std::string &snapshot_id,
                                          std::string &error)
{
    error.clear();
    const std::string owner = lower(trimCopy(owner_hex));
    const std::string wanted = lower(trimCopy(snapshot_id));
    if (!owner.empty() && !looksHex(owner, 64)) {
        error = "owner must be 64 hexadecimal characters";
        return std::string();
    }
    if (!wanted.empty() && !looksHex(wanted, 64)) {
        error = "snapshot_id must be 64 hexadecimal characters";
        return std::string();
    }
    std::lock_guard<std::mutex> lock(m_recovery_mutex);
    loadVaultStates();
    std::ostringstream out;
    out << "{\"ok\":true,\"snapshots\":[";
    bool first = true;
    for (const ReceivedBackupRecord &r : m_vault_states) {
        if (!owner.empty() && r.owner_identity != owner) continue;
        if (!wanted.empty() && r.bundle_id != wanted) continue;
        if (!first) out << ",";
        first = false;
        out << "{\"snapshot_id\":" << quote(r.bundle_id)
            << ",\"owner_identity\":" << quote(r.owner_identity)
            << ",\"received_at\":" << r.received_at
            << ",\"root_seq\":" << r.root_seq
            << ",\"snapshot\":" << r.bundle_json << "}";
    }
    out << "]}\n";
    return out.str();
}

bool Node::pushStateSnapshotToTargets(const std::string &target_id,
                                      bool force,
                                      std::string &response_json,
                                      std::string &error)
{
    const std::string snapshot = readTextFile(
        m_cfg.data_dir + "/latest_state_snapshot.json");
    if (snapshot.empty()) {
        error = "no encrypted state snapshot has been exported yet";
        return false;
    }
    Value sv;
    const std::string trimmed_snapshot = trimCopy(snapshot);
    if (!peeria::json::parse(trimmed_snapshot, sv) || !sv.isObject() ||
        sv.getString("format", "") != "peeria-state-snapshot-v1") {
        error = "cached state snapshot is invalid";
        return false;
    }
    const std::string snapshot_id = lower(sv.getString("snapshot_id", ""));
    const uint64_t root_seq =
        static_cast<uint64_t>(sv.getInt("root_seq", 0));
    if (snapshot_id.empty()) {
        error = "cached state snapshot has no snapshot_id";
        return false;
    }
    struct Job {
        std::string id;
        std::string label;
        std::string url;
        std::string token;
    };
    std::vector<Job> jobs;
    size_t target_count = 0;
    const uint64_t now = nowUnix();
    const std::string only = lower(trimCopy(target_id));
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadReplicaTargets();
        target_count = m_replica_targets.size();
        if (!only.empty()) {
            const bool found = std::any_of(
                m_replica_targets.begin(), m_replica_targets.end(),
                [&](const BackupReplicaTarget &t) { return t.id == only; });
            if (!found) {
                error = "backup replica target not found";
                return false;
            }
        }
        for (const BackupReplicaTarget &t : m_replica_targets) {
            if (!only.empty() && t.id != only) continue;
            const bool already_ok =
                t.last_snapshot_id == snapshot_id && t.last_state_error.empty();
            if (!force && already_ok) continue;
            if (!force && t.last_state_attempt_at > 0 &&
                now < t.last_state_attempt_at + 5)
                continue;
            jobs.push_back(Job{t.id, t.label, t.url, t.token});
        }
    }
    if (jobs.empty()) {
        if (target_count == 0)
            return false;
        response_json = "{\"ok\":true,\"pushed\":0,\"failed\":0,\"results\":[]}\n";
        return true;
    }
    size_t pushed = 0, failed = 0;
    std::ostringstream results;
    bool first_result = true;
    for (const Job &job : jobs) {
        int status = 0;
        std::string response;
        const bool reachable = peeriaHttpPostJson(
            job.url, job.token, "/api/backup/vault/store-state",
            trimmed_snapshot, status, response);
        const bool ok = reachable && status == 200;
        const uint64_t done_at = nowUnix();
        bool announce = false;
        {
            std::lock_guard<std::mutex> lock(m_recovery_mutex);
            loadReplicaTargets();
            for (BackupReplicaTarget &t : m_replica_targets) {
                if (t.id != job.id) continue;
                const bool was_ok =
                    t.last_snapshot_id == snapshot_id &&
                    t.last_state_error.empty();
                t.last_state_attempt_at = done_at;
                if (ok) {
                    t.last_snapshot_id = snapshot_id;
                    t.last_snapshot_root_seq = root_seq;
                    t.last_snapshot_pushed_at = done_at;
                    t.last_state_error.clear();
                    announce = !was_ok;
                } else {
                    std::string detail = trimCopy(response);
                    if (detail.size() > 200) detail.resize(200);
                    t.last_state_error = status > 0
                        ? "HTTP " + std::to_string(status) +
                              (detail.empty() ? std::string() : ": " + detail)
                        : "backup vault unreachable";
                }
                break;
            }
            saveReplicaTargets();
        }
        if (ok) {
            ++pushed;
            if (announce)
                addActivity("backup",
                            "Replicated encrypted state snapshot to backup server " +
                                job.label);
        } else {
            ++failed;
        }
        if (!first_result) results << ",";
        first_result = false;
        results << "{\"id\":" << quote(job.id)
                << ",\"label\":" << quote(job.label)
                << ",\"ok\":" << (ok ? "true" : "false")
                << ",\"http_status\":" << status << "}";
    }
    response_json = "{\"ok\":true,\"pushed\":" + std::to_string(pushed) +
                    ",\"failed\":" + std::to_string(failed) +
                    ",\"snapshot_id\":" + quote(snapshot_id) +
                    ",\"root_seq\":" + std::to_string(root_seq) +
                    ",\"results\":[" + results.str() + "]}\n";
    return true;
}

bool Node::deviceEmergencyRotate(const std::string &lost_serial,
                                 const std::string &reason,
                                 std::string &response_json,
                                 std::string &error)
{
    const std::string clean_serial = lower(trimCopy(lost_serial));
    const std::string clean_reason = trimCopy(reason.empty() ? "lost-device" : reason);
    std::string revocation_json;
    bool revoked = false;
    if (!clean_serial.empty()) {
        if (!deviceRevoke(clean_serial, revocation_json, error)) {
            error = "emergency revocation failed: " + error;
            return false;
        }
        revoked = true;
    }
    std::string rotation_json;
    if (!identityRotateRoot("emergency:" + clean_reason, rotation_json, error)) {
        error = "emergency root rotation failed: " + error;
        return false;
    }
    size_t alerts_acknowledged = 0;
    {
        std::lock_guard<std::mutex> lock(m_recovery_mutex);
        loadBackupAlerts();
        for (BackupAlertRecord &a : m_backup_alerts) {
            if (!a.acknowledged) {
                a.acknowledged = true;
                ++alerts_acknowledged;
            }
        }
        if (alerts_acknowledged > 0)
            saveBackupAlerts();
    }
    addActivity("warning", "Emergency device loss rotation completed (" +
                               clean_reason + ")");
    std::ostringstream out;
    out << "{\"ok\":true,\"emergency\":true"
        << ",\"reason\":" << quote(clean_reason)
        << ",\"lost_serial\":" << quote(clean_serial)
        << ",\"revoked\":" << (revoked ? "true" : "false")
        << ",\"alerts_acknowledged\":" << alerts_acknowledged;
    if (revoked)
        out << ",\"revocation\":" << stripTrailingJson(revocation_json);
    out << ",\"rotation\":" << stripTrailingJson(rotation_json) << "}\n";
    response_json = out.str();
    return true;
}
