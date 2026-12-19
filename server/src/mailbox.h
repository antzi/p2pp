#ifndef PEERIA_SERVER_MAILBOX_H
#define PEERIA_SERVER_MAILBOX_H

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"

struct MailboxDeviceKey {
    std::string device_pk_hex;
    std::string enc_pk_hex;
};

/* Encrypted store-and-forward mailbox for the paired parent.
   Every payload is sealed with libsodium crypto_box_seal to the parent's
   Ed25519 public key (converted to X25519); the node stores only the sealed
   envelope and cannot read queued content. */
class Mailbox {
public:
    explicit Mailbox(const ServerConfig &cfg);

    bool enqueue(const std::string &parent_pk_hex, const std::string &kind,
                 const std::string &payload, const std::string &dedupe_key,
                 std::string &error);
    bool enqueue(const std::string &parent_pk_hex, const std::string &kind,
                 const std::string &payload, const std::string &dedupe_key,
                 const std::vector<MailboxDeviceKey> &device_keys,
                 std::string &error);
    std::string pollJson(size_t limit);
    bool ack(const std::vector<std::string> &ids, size_t &acked);
    std::string statusJson();
    size_t count();
    void clear();

private:
    struct Item {
        std::string id;
        std::string kind;
        uint64_t created_at = 0;
        uint64_t expires_at = 0;
        std::string dedupe; /* hex sha256 of dedupe key, empty = none */
        std::string payload_b64;
        std::map<std::string, std::string> device_payloads; /* device_pk -> sealed b64 */
    };

    std::string indexDir() const;
    std::string indexPath() const;
    void ensureLoadedLocked();
    bool pruneExpiredLocked();
    bool saveLocked() const;

    ServerConfig m_cfg;
    mutable std::mutex m_mutex;
    bool m_loaded = false;
    std::deque<Item> m_items;
};

#endif
