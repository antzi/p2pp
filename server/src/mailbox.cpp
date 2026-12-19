#include "mailbox.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#include <sodium.h>

#include "json.h"

extern "C" {
#include "p2pp/log.h"
}

namespace {

using peeria::json::quote;

uint64_t nowUnix()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

std::string toHex(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

bool parseHex(const std::string &hex, uint8_t *out, size_t bytes)
{
    if (hex.size() != bytes * 2)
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

bool sealWithCurvePk(const uint8_t curve_pk[crypto_box_PUBLICKEYBYTES],
                     const std::string &plaintext, std::string &out_b64,
                     std::string &error)
{
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    std::vector<unsigned char> cipher(plaintext.size() + crypto_box_SEALBYTES);
    if (crypto_box_seal(cipher.data(),
                        reinterpret_cast<const unsigned char *>(plaintext.data()),
                        plaintext.size(), curve_pk) != 0) {
        error = "failed to seal mailbox payload";
        return false;
    }
    const size_t b64_len = sodium_base64_ENCODED_LEN(cipher.size(),
                                                     sodium_base64_VARIANT_ORIGINAL);
    out_b64.assign(b64_len, '\0');
    sodium_bin2base64(&out_b64[0], out_b64.size(), cipher.data(), cipher.size(),
                      sodium_base64_VARIANT_ORIGINAL);
    while (!out_b64.empty() && out_b64.back() == '\0')
        out_b64.pop_back();
    return true;
}

bool sealToParent(const std::string &parent_pk_hex, const std::string &plaintext,
                  std::string &out_b64, std::string &error)
{
    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    uint8_t pk[32];
    if (!parseHex(parent_pk_hex, pk, sizeof(pk))) {
        error = "invalid parent public key";
        return false;
    }
    uint8_t curve_pk[crypto_box_PUBLICKEYBYTES];
    if (crypto_sign_ed25519_pk_to_curve25519(curve_pk, pk) != 0) {
        error = "cannot convert parent key to X25519";
        return false;
    }
    return sealWithCurvePk(curve_pk, plaintext, out_b64, error);
}

bool sealToEncPk(const std::string &enc_pk_hex, const std::string &plaintext,
                 std::string &out_b64, std::string &error)
{
    uint8_t curve_pk[crypto_box_PUBLICKEYBYTES];
    if (!parseHex(enc_pk_hex, curve_pk, sizeof(curve_pk))) {
        error = "invalid device encryption key";
        return false;
    }
    return sealWithCurvePk(curve_pk, plaintext, out_b64, error);
}

std::string dedupeHash(const std::string &key)
{
    if (key.empty())
        return std::string();
    uint8_t hash[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(hash,
                       reinterpret_cast<const unsigned char *>(key.data()),
                       key.size());
    return toHex(hash, sizeof(hash));
}

bool writeAtomic(const std::string &path, const std::string &content)
{
    std::string tmp = path + ".tmp." + std::to_string(static_cast<long long>(getpid()));
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
            return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!f) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    chmod(tmp.c_str(), 0600);
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace

Mailbox::Mailbox(const ServerConfig &cfg) : m_cfg(cfg) {}

std::string Mailbox::indexDir() const
{
    return m_cfg.data_dir + "/companion";
}

std::string Mailbox::indexPath() const
{
    return indexDir() + "/mailbox.json";
}

void Mailbox::ensureLoadedLocked()
{
    if (m_loaded)
        return;
    m_loaded = true;
    std::ifstream f(indexPath());
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return;
    const peeria::json::Value *items = root.get("items");
    if (!items || !items->isArray())
        return;
    for (const peeria::json::Value &iv : items->array) {
        if (!iv.isObject())
            continue;
        Item item;
        item.id = iv.getString("id", "");
        item.kind = iv.getString("kind", "");
        item.created_at = static_cast<uint64_t>(iv.getInt("created_at", 0));
        item.expires_at = static_cast<uint64_t>(iv.getInt("expires_at", 0));
        item.dedupe = iv.getString("dedupe", "");
        item.payload_b64 = iv.getString("payload", "");
        if (const peeria::json::Value *dp = iv.get("device_payloads")) {
            if (dp->isObject())
                for (const auto &kv : dp->object)
                    if (kv.second.isString())
                        item.device_payloads[kv.first] = kv.second.string;
        }
        if (item.id.empty() || item.payload_b64.empty())
            continue;
        m_items.push_back(std::move(item));
    }
    pruneExpiredLocked();
}

bool Mailbox::pruneExpiredLocked()
{
    const uint64_t now = nowUnix();
    bool changed = false;
    for (auto it = m_items.begin(); it != m_items.end();) {
        if (it->expires_at > 0 && it->expires_at <= now) {
            it = m_items.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    return changed;
}

bool Mailbox::saveLocked() const
{
    std::error_code ec;
    std::filesystem::create_directories(indexDir(), ec);
    std::ostringstream out;
    out << "{\"items\":[";
    bool first = true;
    for (const Item &item : m_items) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(item.id)
            << ",\"kind\":" << quote(item.kind)
            << ",\"created_at\":" << item.created_at
            << ",\"expires_at\":" << item.expires_at
            << ",\"dedupe\":" << quote(item.dedupe)
            << ",\"payload\":" << quote(item.payload_b64)
            << ",\"device_payloads\":{";
        bool dfirst = true;
        for (const auto &d : item.device_payloads) {
            if (!dfirst) out << ",";
            dfirst = false;
            out << quote(d.first) << ":" << quote(d.second);
        }
        out << "}}";
    }
    out << "]}\n";
    return writeAtomic(indexPath(), out.str());
}

bool Mailbox::enqueue(const std::string &parent_pk_hex, const std::string &kind,
                      const std::string &payload, const std::string &dedupe_key,
                      std::string &error)
{
    return enqueue(parent_pk_hex, kind, payload, dedupe_key, {}, error);
}

bool Mailbox::enqueue(const std::string &parent_pk_hex, const std::string &kind,
                      const std::string &payload, const std::string &dedupe_key,
                      const std::vector<MailboxDeviceKey> &device_keys,
                      std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    bool dirty = pruneExpiredLocked();

    const std::string dedupe = dedupeHash(dedupe_key);
    if (!dedupe.empty()) {
        for (const Item &item : m_items) {
            if (item.dedupe == dedupe) {
                if (dirty)
                    saveLocked();
                return true;
            }
        }
    }

    std::string sealed;
    if (!sealToParent(parent_pk_hex, payload, sealed, error))
        return false;
    std::map<std::string, std::string> device_payloads;
    for (const MailboxDeviceKey &dk : device_keys) {
        if (dk.device_pk_hex.empty() || dk.enc_pk_hex.empty())
            continue;
        std::string sealed_dev;
        std::string dev_error;
        if (!sealToEncPk(dk.enc_pk_hex, payload, sealed_dev, dev_error)) {
            P2PP_WARN("mailbox: skipping device recipient %s: %s",
                      dk.device_pk_hex.substr(0, 12).c_str(),
                      dev_error.c_str());
            continue;
        }
        device_payloads[dk.device_pk_hex] = std::move(sealed_dev);
    }

    const size_t max_items = static_cast<size_t>(std::max(1, m_cfg.mailbox_max_items));
    while (m_items.size() >= max_items) {
        P2PP_WARN("mailbox: quota reached, dropping oldest item");
        m_items.pop_front();
    }

    uint8_t id_bytes[16];
    randombytes_buf(id_bytes, sizeof(id_bytes));
    Item item;
    item.id = toHex(id_bytes, sizeof(id_bytes));
    item.kind = kind;
    item.created_at = nowUnix();
    item.expires_at = item.created_at +
        static_cast<uint64_t>(std::max(1, m_cfg.mailbox_ttl_hours)) * 3600ULL;
    item.dedupe = dedupe;
    item.payload_b64 = std::move(sealed);
    item.device_payloads = std::move(device_payloads);
    m_items.push_back(std::move(item));
    if (!saveLocked()) {
        P2PP_WARN("mailbox: failed to persist mailbox index");
    }
    return true;
}

std::string Mailbox::pollJson(size_t limit)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    if (pruneExpiredLocked())
        saveLocked();
    if (limit == 0)
        limit = 100;
    if (limit > 500)
        limit = 500;
    const uint64_t now = nowUnix();
    std::ostringstream out;
    out << "{\"seal\":\"libsodium-crypto_box_seal-x25519\""
        << ",\"server_time\":" << now
        << ",\"total\":" << m_items.size()
        << ",\"items\":[";
    bool first = true;
    size_t n = 0;
    for (const Item &item : m_items) {
        if (n >= limit)
            break;
        if (!first) out << ",";
        first = false;
        ++n;
        out << "{\"id\":" << quote(item.id)
            << ",\"kind\":" << quote(item.kind)
            << ",\"created_at\":" << item.created_at
            << ",\"expires_at\":" << item.expires_at
            << ",\"payload\":" << quote(item.payload_b64)
            << ",\"device_payloads\":{";
        bool dfirst = true;
        for (const auto &d : item.device_payloads) {
            if (!dfirst) out << ",";
            dfirst = false;
            out << quote(d.first) << ":" << quote(d.second);
        }
        out << "}}";
    }
    out << "],\"count\":" << n << "}";
    return out.str();
}

bool Mailbox::ack(const std::vector<std::string> &ids, size_t &acked)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    bool dirty = pruneExpiredLocked();
    acked = 0;
    for (const std::string &id : ids) {
        for (auto it = m_items.begin(); it != m_items.end(); ++it) {
            if (it->id == id) {
                m_items.erase(it);
                ++acked;
                dirty = true;
                break;
            }
        }
    }
    if (dirty)
        saveLocked();
    return true;
}

std::string Mailbox::statusJson()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    if (pruneExpiredLocked())
        saveLocked();
    uint64_t bytes = 0;
    uint64_t oldest = 0;
    uint64_t next_expiry = 0;
    for (const Item &item : m_items) {
        bytes += item.payload_b64.size() + item.id.size() + item.kind.size() + 32;
        for (const auto &d : item.device_payloads)
            bytes += d.first.size() + d.second.size();
        if (oldest == 0 || item.created_at < oldest)
            oldest = item.created_at;
        if (next_expiry == 0 || (item.expires_at > 0 && item.expires_at < next_expiry))
            next_expiry = item.expires_at;
    }
    std::ostringstream out;
    out << "{\"count\":" << m_items.size()
        << ",\"max_items\":" << m_cfg.mailbox_max_items
        << ",\"ttl_hours\":" << m_cfg.mailbox_ttl_hours
        << ",\"bytes\":" << bytes
        << ",\"oldest_created_at\":" << oldest
        << ",\"next_expires_at\":" << next_expiry
        << ",\"seal\":\"libsodium-crypto_box_seal-x25519\"}";
    return out.str();
}

size_t Mailbox::count()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    pruneExpiredLocked();
    return m_items.size();
}

void Mailbox::clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ensureLoadedLocked();
    m_items.clear();
    saveLocked();
}
