#ifndef PEERIA_SERVER_COMPANION_H
#define PEERIA_SERVER_COMPANION_H

#include <map>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <vector>

#include "config.h"

namespace peeria {
namespace json {
struct Value;
}
}

/* Managed OpenSSH companion gateway and delegated parent pairing.
   The node keeps its own Ed25519 identity; the parent signs a pairing
   grant and registers a dedicated restricted SSH key.  Only a reverse
   tunnel to a pre-allocated port is permitted (no open relay). */
class Companion {
public:
    Companion(const ServerConfig &cfg, const std::string &node_pk_hex);
    ~Companion();

    Companion(const Companion &) = delete;
    Companion &operator=(const Companion &) = delete;

    bool start(std::string &error);
    void stop();
    bool enabled() const { return m_cfg.companion_enabled; }

    std::string statusJson() const;
    bool pairStart(std::string &response_json, std::string &error);
    bool completePairing(const peeria::json::Value &body, std::string &error);
    bool unpair(std::string &error);

    std::string parentPkHex() const;
    bool hasCapability(const std::string &capability) const;
    bool isPaired() const;

    /* Revoke one registered parent device key by ssh-ed25519 line or SHA-256
       fingerprint (signed control API / node admin API). */
    bool revokeDeviceKey(const std::string &key_or_fingerprint, bool &removed,
                         std::string &error);

    /* Verify a signed parent control/request (SSH-forwarded control channel). */
    bool verifyControlRequest(const std::string &method, const std::string &path,
                              const std::string &timestamp, const std::string &nonce,
                              const std::string &signature_hex, const std::string &body,
                              const std::string &device_cert_token,
                              const std::string &root_chain_csv,
                              std::string &error);

private:
    std::string companionDir() const;
    std::string hostKeyPath() const;
    std::string authorizedKeysPath() const;
    std::string sshdConfigPath() const;
    std::string pairingPath() const;
    std::string sshdLogPath() const;

    bool loadPairingLocked();
    bool savePairingLocked(std::string &error) const;
    bool writeAuthorizedKeysLocked(std::string &error) const;
    bool writeSshdConfigLocked(std::string &error) const;
    bool ensureHostKeyLocked(std::string &error);
    bool startSshdLocked(std::string &error);
    void stopSshdLocked();
    bool restartSshdLocked(std::string &error);
    bool sshdAliveLocked();
    std::string sshTunnelCommandLocked() const;

    ServerConfig m_cfg;
    std::string m_node_pk_hex;
    std::string m_ssh_user;
    std::string m_sshd_bin;
    std::string m_ssh_keygen_bin;
    std::string m_host_fingerprint;
    std::string m_sshd_session_path;
    std::string m_sshd_auth_path;

    mutable std::mutex m_mutex;
    bool m_started = false;
    pid_t m_sshd_pid = -1;
    std::string m_last_error;

    /* Pairing state (persisted in pairing.conf). */
    std::string m_parent_pk_hex;
    std::vector<std::string> m_ssh_public_keys; /* normalized: "ssh-ed25519 <base64>" */
    std::string m_capabilities = "tunnel";
    long long m_paired_at = 0;
    long long m_expires_at = 0;

    /* One-time pairing nonce. */
    std::string m_pending_nonce;
    long long m_pending_expires_at = 0;

    /* Recent authenticated control-request nonces (replay protection). */
    std::map<std::string, long long> m_control_nonces;
};

#endif
