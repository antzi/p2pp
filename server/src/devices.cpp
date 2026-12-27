#include "node.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <sodium.h>

#include "json.h"

extern "C" {
#include "p2pp/identity.h"
#include "p2pp/log.h"
}

namespace {

using peeria::json::quote;
using peeria::json::Value;

constexpr uint64_t kDeviceCertDefaultLifetime = 540ULL * 86400ULL;
constexpr int kDeviceCertDefaultDays = 540;
constexpr int kDeviceCertMaxDays = 730;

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

std::string makeOkFields(const std::string &fields)
{
    return fields.empty() ? std::string("{\"ok\":true}\n")
                          : std::string("{\"ok\":true,") + fields + "}\n";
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

bool writeTextFile(const std::string &path, const std::string &data,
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
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "cannot finalize file: " + ec.message();
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

bool parseCertEntry(const std::string &token, DeviceDirectoryEntry &entry)
{
    p2pp_device_cert_t cert;
    if (token.empty() || p2pp_device_cert_from_token(token.c_str(), &cert) != 0)
        return false;
    entry.cert_token = token;
    entry.name = cert.name;
    entry.kind = cert.kind;
    entry.device_pk = hexOf(cert.device_pk, 32);
    entry.serial = lower(cert.serial);
    entry.issued_at = cert.issued_at;
    entry.expires_at = cert.expires_at;
    return true;
}

std::string certCapabilities(const std::string &token)
{
    p2pp_device_cert_t cert;
    if (p2pp_device_cert_from_token(token.c_str(), &cert) == 0 &&
        cert.capabilities[0])
        return cert.capabilities;
    return "control,endorse,message,post,profile,react,sync,live";
}

std::string jsonStringArray(const std::vector<std::string> &items)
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

std::string entryJson(const DeviceDirectoryEntry &e, bool is_primary,
                      bool is_this, uint64_t now)
{
    int64_t days_left = 0;
    if (e.expires_at > now)
        days_left = static_cast<int64_t>((e.expires_at - now + 86399ULL) / 86400ULL);
    const bool expiring = !e.revoked && e.expires_at > 0 &&
                          e.expires_at <= now + 90ULL * 86400ULL;
    std::ostringstream out;
    out << "{\"cert\":" << quote(e.cert_token)
        << ",\"serial\":" << quote(e.serial)
        << ",\"name\":" << quote(e.name)
        << ",\"kind\":" << quote(e.kind)
        << ",\"device_pk\":" << quote(e.device_pk)
        << ",\"issued_at\":" << e.issued_at
        << ",\"expires_at\":" << e.expires_at
        << ",\"revoked\":" << (e.revoked ? "true" : "false")
        << ",\"revoked_at\":" << e.revoked_at
        << ",\"is_primary\":" << (is_primary ? "true" : "false")
        << ",\"is_this_device\":" << (is_this ? "true" : "false")
        << ",\"expiring_soon\":" << (expiring ? "true" : "false")
        << ",\"days_left\":" << days_left << "}";
    return out.str();
}

std::string sanitizeName(const std::string &raw)
{
    std::string out;
    for (unsigned char c : raw) {
        if (c < 0x20 || c == 0x7f) continue;
        out.push_back(static_cast<char>(c));
        if (out.size() >= 64) break;
    }
    while (!out.empty() && (out.front() == ' ' || out.back() == ' '))
        out.erase(out.begin() + (out.back() == ' ' ? static_cast<long>(out.size()) - 1 : 0));
    if (out.empty()) out = "Peeria device";
    return out;
}

std::string sanitizeKind(const std::string &raw)
{
    std::string out = lower(raw);
    if (out.empty() || out.size() > 31) return "desktop";
    for (unsigned char c : out) {
        if (!(std::isalnum(c) || c == '_' || c == '-'))
            return "desktop";
    }
    return out;
}

bool safeId(const std::string &s)
{
    if (s.empty() || s.size() > 64) return false;
    for (unsigned char c : s)
        if (!(std::isxdigit(c) || c == '-')) return false;
    return true;
}

} // namespace

/* ---- Identity cache / device directory persistence ---------------------- */

std::string Node::deviceDirectoryPath() const
{
    return m_cfg.data_dir + "/devices.json";
}

std::string Node::companionDirectoryPath() const
{
    return m_cfg.data_dir + "/companion/parent_directory.json";
}

bool Node::refreshIdentityCache(std::string &error)
{
    std::string identity_hex, root_hex, device_hex, cert_token, delegated;
    bool has_root = false;
    std::vector<std::string> chain;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *ipk = p2pp_daemon_get_identity_pk(d);
        const uint8_t *rpk = p2pp_daemon_get_root_pk(d);
        const uint8_t *dpk = p2pp_daemon_get_device_pk(d);
        if (!ipk || !rpk || !dpk) return;
        identity_hex = hexOf(ipk, 32);
        root_hex = hexOf(rpk, 32);
        device_hex = hexOf(dpk, 32);
        char token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, token, sizeof(token)) == 0)
            cert_token = token;
        has_root = p2pp_daemon_has_root_key(d) != 0;
        delegated = "";
        const size_t count = p2pp_daemon_root_chain_count(d);
        chain.clear();
        for (size_t i = 0; i < count; i++) {
            char tok[1024] = {0};
            if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
                chain.emplace_back(tok);
        }
    });
    if (!ok) {
        error = "daemon unavailable";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_state_mutex);
    if (!identity_hex.empty()) m_identity_pk_hex = identity_hex;
    m_root_pk_hex = root_hex;
    m_device_pk_hex = device_hex;
    m_device_cert_token = cert_token;
    m_root_chain_tokens = chain;
    m_has_root_key = has_root;
    m_delegated_device = p2pp_daemon_is_delegated_device(m_daemon) != 0;
    return true;
}

bool Node::rebuildDeviceDirectoryLocked(std::string &error)
{
    std::string identity_hex, root_hex, device_hex, cert_token;
    std::vector<std::string> chain;
    bool has_root = false;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        device_hex = m_device_pk_hex;
        cert_token = m_device_cert_token;
        chain = m_root_chain_tokens;
        has_root = m_has_root_key;
    }
    (void)device_hex;
    (void)cert_token;
    if (!has_root) {
        error = "device directory requires the root key on the primary device";
        return false;
    }
    DeviceDirectory dir = m_device_directory;
    dir.version = 1;
    dir.identity_pk_hex = identity_hex;
    dir.root_pk_hex = root_hex;
    dir.root_chain_tokens = chain;
    dir.issued_at = nowUnix();
    dir.sig_alg = "ed25519";
    dir.sig_hex.clear();
    const std::string bytes = deviceDirectorySigningBytes(dir);
    uint8_t sig[64] = {0};
    bool signed_ok = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_sign_root(
                d, reinterpret_cast<const unsigned char *>(bytes.data()),
                bytes.size(), sig) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        error = "failed to sign device directory";
        return false;
    }
    dir.sig_hex = hexOf(sig, sizeof(sig));
    const std::string raw = buildDeviceDirectoryJson(dir);
    if (!writeTextFile(deviceDirectoryPath(), raw, error))
        return false;
    m_device_directory = std::move(dir);
    m_device_directory_loaded = true;
    setOwnDirectoryRaw(raw);
    broadcastOwnDirectory();
    pushCompanionDirectoryLocked();
    return true;
}

bool Node::initDeviceState(std::string &error)
{
    if (!refreshIdentityCache(error))
        return false;
    loadContactDirectories();
    loadEndorsements();
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    loadRootWitnesses();
    const std::string raw = readTextFile(deviceDirectoryPath());
    if (!raw.empty()) {
        DeviceDirectory parsed;
        std::string verify_error;
        if (verifyDeviceDirectoryJson(raw, m_identity_pk_hex, parsed,
                                      verify_error)) {
            m_device_directory = std::move(parsed);
            m_device_directory_loaded = true;
            setOwnDirectoryRaw(raw);
            if (m_has_root_key) {
                DeviceDirectoryEntry primary;
                if (parseCertEntry(m_device_cert_token, primary)) {
                    bool found = false;
                    for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
                        if (e.device_pk == m_identity_pk_hex &&
                            e.cert_token == m_device_cert_token) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        for (DeviceDirectoryEntry &e : m_device_directory.devices) {
                            if (e.device_pk == m_identity_pk_hex) {
                                const uint64_t revoked_at = e.revoked_at;
                                const bool revoked = e.revoked;
                                e = primary;
                                e.revoked = revoked;
                                e.revoked_at = revoked_at;
                                found = true;
                                break;
                            }
                        }
                        if (!found) m_device_directory.devices.push_back(primary);
                        m_device_directory.revision++;
                        std::string err;
                        rebuildDeviceDirectoryLocked(err);
                    }
                }
            }
            return true;
        }
        P2PP_WARN("ignoring invalid devices.json: %s", verify_error.c_str());
    }

    m_device_directory = DeviceDirectory();
    m_device_directory_loaded = false;
    if (!m_has_root_key)
        return true;
    DeviceDirectoryEntry primary;
    if (!parseCertEntry(m_device_cert_token, primary)) {
        error = "primary device certificate unavailable";
        return false;
    }
    m_device_directory.identity_pk_hex = m_identity_pk_hex;
    m_device_directory.root_pk_hex = m_root_pk_hex;
    m_device_directory.root_chain_tokens = m_root_chain_tokens;
    m_device_directory.revision = 0;
    m_device_directory.issued_at = nowUnix();
    m_device_directory.devices.push_back(primary);
    return rebuildDeviceDirectoryLocked(error);
}

std::string Node::devicesStatusJson()
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    {
        std::vector<std::string> received = takeReceivedWitnesses();
        bool changed = false;
        for (const std::string &tok : received) {
            if (std::find(m_root_witnesses.begin(), m_root_witnesses.end(),
                          tok) == m_root_witnesses.end()) {
                m_root_witnesses.push_back(tok);
                changed = true;
            }
        }
        if (changed)
            saveRootWitnesses();
    }
    std::string identity_hex, root_hex, device_hex, cert_token;
    std::vector<std::string> chain;
    bool has_root = false;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        device_hex = m_device_pk_hex;
        cert_token = m_device_cert_token;
        chain = m_root_chain_tokens;
        has_root = m_has_root_key;
    }
    const uint64_t now = nowUnix();
    std::ostringstream out;
    out << "{\"can_manage\":" << (has_root ? "true" : "false")
        << ",\"identity_pk\":" << quote(identity_hex)
        << ",\"root_pk\":" << quote(root_hex)
        << ",\"device_pk\":" << quote(device_hex)
        << ",\"device_cert\":" << quote(cert_token)
        << ",\"root_chain\":" << jsonStringArray(chain)
        << ",\"delegated_device\":" << (!has_root ? "true" : "false")
        << ",\"directory_revision\":"
        << (m_device_directory_loaded ? m_device_directory.revision : 0)
        << ",\"root_witness_count\":" << m_root_witnesses.size()
        << ",\"own_certificate\":{\"valid\":"
        << (cert_token.empty() ? "false" : "true");
    DeviceDirectoryEntry own;
    if (parseCertEntry(cert_token, own)) {
        out << ",\"serial\":" << quote(own.serial)
            << ",\"name\":" << quote(own.name)
            << ",\"kind\":" << quote(own.kind)
            << ",\"device_pk\":" << quote(own.device_pk)
            << ",\"issued_at\":" << own.issued_at
            << ",\"expires_at\":" << own.expires_at
            << ",\"days_left\":"
            << (own.expires_at > now
                    ? static_cast<int64_t>((own.expires_at - now + 86399ULL) / 86400ULL)
                    : 0)
            << ",\"expiring_soon\":"
            << (own.expires_at > 0 && own.expires_at <= now + 90ULL * 86400ULL
                    ? "true" : "false");
    }
    out << "},\"devices\":[";
    bool first = true;
    if (m_device_directory_loaded && !m_device_directory.devices.empty()) {
        for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
            if (!first) out << ",";
            first = false;
            const bool is_primary = e.device_pk == identity_hex;
            const bool is_this = e.device_pk == device_hex &&
                                 e.cert_token == cert_token;
            out << entryJson(e, is_primary, is_this, now);
        }
    } else if (!cert_token.empty() && parseCertEntry(cert_token, own)) {
        out << entryJson(own, false, true, now);
        first = false;
    }
    (void)first;
    out << "],\"pending_requests\":[";
    first = true;
    for (const PairingRequest &r : m_pair_requests) {
        if (r.status != "pending" || r.expires_at <= now) continue;
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(r.id)
            << ",\"device_pk\":" << quote(r.device_pk)
            << ",\"name\":" << quote(r.name)
            << ",\"kind\":" << quote(r.kind)
            << ",\"created_at\":" << r.created_at
            << ",\"expires_at\":" << r.expires_at << "}";
    }
    out << "]}";
    return out.str();
}

bool Node::deviceDirectoryJson(std::string &directory_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key || !m_device_directory_loaded) {
        error = "device directory is only available on the primary device";
        return false;
    }
    directory_json = buildDeviceDirectoryJson(m_device_directory);
    return true;
}

/* ---- Pairing / renewal / revocation / rotation -------------------------- */

bool Node::devicePairStart(std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key) {
        error = "device linking is managed by the primary/root device";
        return false;
    }
    const uint64_t now = nowUnix();
    m_pair_sessions.erase(
        std::remove_if(m_pair_sessions.begin(), m_pair_sessions.end(),
                       [&](const PairingSession &s) { return s.expires_at <= now; }),
        m_pair_sessions.end());
    m_pair_requests.erase(
        std::remove_if(m_pair_requests.begin(), m_pair_requests.end(),
                       [&](const PairingRequest &r) {
                           return r.expires_at <= now && r.status == "pending";
                       }),
        m_pair_requests.end());
    PairingSession session;
    session.id = randomHex(8);
    session.code = randomHex(4);
    session.secret = randomHex(16);
    session.created_at = now;
    session.expires_at = now + 600;
    if (session.id.empty() || session.code.empty() || session.secret.empty()) {
        error = "random generation failed";
        return false;
    }
    m_pair_sessions.push_back(session);
    std::ostringstream fields;
    fields << "\"id\":" << quote(session.id)
           << ",\"code\":" << quote(session.code)
           << ",\"expires_at\":" << session.expires_at
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"pairing_uri\":" << quote("peeria-pair:" + session.code +
                                           "?identity=" + m_identity_pk_hex +
                                           "&secret=" + session.secret);
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::devicePairRequest(const std::string &code,
                             const std::string &device_pk,
                             const std::string &name, const std::string &kind,
                             std::string &response_json, std::string &error,
                             const std::string &secret, bool require_secret)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key) {
        error = "device linking is managed by the primary/root device";
        return false;
    }
    const uint64_t now = nowUnix();
    const std::string clean_code = lower(code);
    const std::string clean_pk = lower(device_pk);
    const std::string clean_secret = lower(secret);
    if (!looksLikeHex(clean_pk, 64)) {
        error = "device_pk must be 64 hexadecimal characters";
        return false;
    }
    if (!m_device_directory_loaded) {
        error = "device directory unavailable";
        return false;
    }
    for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
        if (!e.revoked && e.device_pk == clean_pk) {
            error = "device key is already linked";
            return false;
        }
    }
    auto sit = std::find_if(m_pair_sessions.begin(), m_pair_sessions.end(),
                            [&](const PairingSession &s) {
                                return s.code == clean_code && s.expires_at > now;
                            });
    if (sit == m_pair_sessions.end()) {
        error = "pairing code is invalid or expired";
        return false;
    }
    if ((require_secret || !clean_secret.empty()) &&
        (clean_secret.empty() || sit->secret != clean_secret)) {
        error = "pairing code is invalid or expired";
        return false;
    }
    PairingRequest req;
    req.id = randomHex(8);
    req.code = sit->code;
    req.secret = sit->secret;
    req.device_pk = clean_pk;
    req.name = sanitizeName(name);
    req.kind = sanitizeKind(kind);
    req.status = "pending";
    req.created_at = now;
    req.expires_at = now + 600;
    if (req.id.empty()) {
        error = "random generation failed";
        return false;
    }
    m_pair_requests.push_back(req);
    std::ostringstream fields;
    fields << "\"request_id\":" << quote(req.id)
           << ",\"status\":\"pending\""
           << ",\"expires_at\":" << req.expires_at
           << ",\"identity_pk\":" << quote(m_identity_pk_hex);
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::devicePairApprove(const std::string &request_id,
                             std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key) {
        error = "device linking is managed by the primary/root device";
        return false;
    }
    const uint64_t now = nowUnix();
    auto rit = std::find_if(m_pair_requests.begin(), m_pair_requests.end(),
                            [&](const PairingRequest &r) {
                                return r.id == request_id && r.status == "pending";
                            });
    if (rit == m_pair_requests.end()) {
        error = "pairing request not found";
        return false;
    }
    if (rit->expires_at <= now) {
        error = "pairing request expired";
        return false;
    }
    char cert_token[1024] = {0};
    bool signed_ok = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        uint8_t device_pk[32];
        if (p2pp_hex_to_bytes(rit->device_pk.c_str(), device_pk, 32) != 0)
            return;
        if (p2pp_daemon_sign_device_cert(
                d, device_pk, rit->name.c_str(), rit->kind.c_str(),
                "control,endorse,message,post,profile,react,sync,live", now,
                now + kDeviceCertDefaultLifetime, cert_token,
                sizeof(cert_token)) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        error = "failed to issue device certificate";
        return false;
    }
    DeviceDirectoryEntry entry;
    if (!parseCertEntry(cert_token, entry)) {
        error = "failed to parse issued device certificate";
        return false;
    }
    m_device_directory.devices.push_back(entry);
    m_device_directory.revision++;
    if (!rebuildDeviceDirectoryLocked(error))
        return false;
    rit->status = "approved";
    rit->cert_token = cert_token;
    rit->serial = entry.serial;
    rit->cert_expires_at = entry.expires_at;
    m_pair_sessions.erase(
        std::remove_if(m_pair_sessions.begin(), m_pair_sessions.end(),
                       [&](const PairingSession &s) { return s.code == rit->code; }),
        m_pair_sessions.end());
    addActivity("devices", "Linked device: " + entry.name);
    std::ostringstream fields;
    fields << "\"request_id\":" << quote(rit->id)
           << ",\"status\":\"approved\""
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"listen_port\":" << m_cfg.listen_port
           << ",\"root_chain\":" << jsonStringArray(m_root_chain_tokens)
           << ",\"device\":" << entryJson(entry, false, false, now)
           << ",\"directory_revision\":" << m_device_directory.revision;
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::devicePairReject(const std::string &request_id,
                            std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    auto rit = std::find_if(m_pair_requests.begin(), m_pair_requests.end(),
                            [&](const PairingRequest &r) {
                                return r.id == request_id && r.status == "pending";
                            });
    if (rit == m_pair_requests.end()) {
        error = "pairing request not found";
        return false;
    }
    rit->status = "rejected";
    m_pair_sessions.erase(
        std::remove_if(m_pair_sessions.begin(), m_pair_sessions.end(),
                       [&](const PairingSession &s) { return s.code == rit->code; }),
        m_pair_sessions.end());
    response_json = makeOkFields("\"request_id\":" + quote(rit->id) +
                                 ",\"status\":\"rejected\"");
    return true;
}

bool Node::devicePairRequestStatus(const std::string &request_id,
                                   std::string &response_json,
                                   std::string &error,
                                   const std::string &secret,
                                   bool require_secret)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    auto rit = std::find_if(m_pair_requests.begin(), m_pair_requests.end(),
                            [&](const PairingRequest &r) {
                                return r.id == request_id;
                            });
    if (rit == m_pair_requests.end()) {
        error = "pairing request not found";
        return false;
    }
    if (require_secret) {
        const std::string clean_secret = lower(secret);
        if (clean_secret.empty() || rit->secret != clean_secret) {
            error = "pairing request not found";
            return false;
        }
    }
    std::ostringstream fields;
    fields << "\"request_id\":" << quote(rit->id)
           << ",\"status\":" << quote(rit->status)
           << ",\"expires_at\":" << rit->expires_at
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"listen_port\":" << m_cfg.listen_port;
    if (rit->status == "approved" && !rit->cert_token.empty()) {
        DeviceDirectoryEntry entry;
        if (parseCertEntry(rit->cert_token, entry)) {
            fields << ",\"root_chain\":" << jsonStringArray(m_root_chain_tokens)
                   << ",\"device\":" << entryJson(entry, false, false, nowUnix());
        }
    }
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::deviceRenew(const std::string &serial, int expires_days,
                       std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key || !m_device_directory_loaded) {
        error = "device management requires the primary/root device";
        return false;
    }
    const std::string clean_serial = lower(serial);
    auto it = std::find_if(m_device_directory.devices.begin(),
                           m_device_directory.devices.end(),
                           [&](const DeviceDirectoryEntry &e) {
                               return e.serial == clean_serial;
                           });
    if (it == m_device_directory.devices.end()) {
        error = "device serial not found";
        return false;
    }
    if (it->device_pk == m_identity_pk_hex) {
        error = "the primary device certificate is managed by root rotation";
        return false;
    }
    if (it->revoked) {
        error = "revoked device cannot be renewed";
        return false;
    }
    int days = expires_days > 0 ? expires_days : kDeviceCertDefaultDays;
    if (days > kDeviceCertMaxDays) days = kDeviceCertMaxDays;
    const uint64_t now = nowUnix();
    const std::string caps = certCapabilities(it->cert_token);
    char cert_token[1024] = {0};
    bool signed_ok = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        uint8_t device_pk[32];
        if (p2pp_hex_to_bytes(it->device_pk.c_str(), device_pk, 32) != 0)
            return;
        if (p2pp_daemon_sign_device_cert(
                d, device_pk, it->name.c_str(), it->kind.c_str(),
                caps.c_str(), now,
                now + static_cast<uint64_t>(days) * 86400ULL,
                cert_token, sizeof(cert_token)) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        error = "failed to renew device certificate";
        return false;
    }
    DeviceDirectoryEntry updated;
    if (!parseCertEntry(cert_token, updated)) {
        error = "failed to parse renewed certificate";
        return false;
    }
    *it = updated;
    m_device_directory.revision++;
    if (!rebuildDeviceDirectoryLocked(error))
        return false;
    addActivity("devices", "Renewed device certificate: " + updated.name);
    std::ostringstream fields;
    fields << "\"device\":" << entryJson(updated, false, false, now)
           << ",\"directory_revision\":" << m_device_directory.revision;
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::deviceRevoke(const std::string &serial, std::string &response_json,
                        std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key || !m_device_directory_loaded) {
        error = "device management requires the primary/root device";
        return false;
    }
    const std::string clean_serial = lower(serial);
    auto it = std::find_if(m_device_directory.devices.begin(),
                           m_device_directory.devices.end(),
                           [&](const DeviceDirectoryEntry &e) {
                               return e.serial == clean_serial;
                           });
    if (it == m_device_directory.devices.end()) {
        error = "device serial not found";
        return false;
    }
    if (it->device_pk == m_identity_pk_hex) {
        error = "the primary device cannot be revoked; rotate/unpair instead";
        return false;
    }
    DeviceDirectoryEntry updated = *it;
    if (!updated.revoked) {
        updated.revoked = true;
        updated.revoked_at = nowUnix();
        if (std::find(m_device_directory.revoked_serials.begin(),
                      m_device_directory.revoked_serials.end(),
                      clean_serial) == m_device_directory.revoked_serials.end())
            m_device_directory.revoked_serials.push_back(clean_serial);
        *it = updated;
        m_device_directory.revision++;
        if (!rebuildDeviceDirectoryLocked(error))
            return false;
        addActivity("devices", "Revoked device certificate: " + updated.name);
    }
    std::ostringstream fields;
    fields << "\"device\":" << entryJson(updated, false, false, nowUnix())
           << ",\"directory_revision\":" << m_device_directory.revision;
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::deviceRotate(const std::string &serial,
                        const std::string &new_device_pk,
                        std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key || !m_device_directory_loaded) {
        error = "device management requires the primary/root device";
        return false;
    }
    const std::string clean_serial = lower(serial);
    const std::string clean_new_pk = lower(new_device_pk);
    if (!looksLikeHex(clean_new_pk, 64)) {
        error = "new device_pk must be 64 hexadecimal characters";
        return false;
    }
    auto it = std::find_if(m_device_directory.devices.begin(),
                           m_device_directory.devices.end(),
                           [&](const DeviceDirectoryEntry &e) {
                               return e.serial == clean_serial;
                           });
    if (it == m_device_directory.devices.end()) {
        error = "device serial not found";
        return false;
    }
    if (it->device_pk == m_identity_pk_hex) {
        error = "the primary device key is rotated with the root";
        return false;
    }
    if (it->revoked) {
        error = "revoked device cannot be rotated";
        return false;
    }
    for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
        if (!e.revoked && e.device_pk == clean_new_pk) {
            error = "new device key is already linked";
            return false;
        }
    }
    const uint64_t now = nowUnix();
    const std::string caps = certCapabilities(it->cert_token);
    char cert_token[1024] = {0};
    bool signed_ok = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        uint8_t device_pk[32];
        if (p2pp_hex_to_bytes(clean_new_pk.c_str(), device_pk, 32) != 0)
            return;
        if (p2pp_daemon_sign_device_cert(
                d, device_pk, it->name.c_str(), it->kind.c_str(),
                caps.c_str(), now, now + kDeviceCertDefaultLifetime,
                cert_token, sizeof(cert_token)) == 0)
            signed_ok = true;
    });
    if (!ok || !signed_ok) {
        error = "failed to issue replacement device certificate";
        return false;
    }
    DeviceDirectoryEntry replacement;
    if (!parseCertEntry(cert_token, replacement)) {
        error = "failed to parse replacement certificate";
        return false;
    }
    const std::string old_serial = it->serial;
    const std::string old_name = it->name;
    it->revoked = true;
    it->revoked_at = now;
    if (std::find(m_device_directory.revoked_serials.begin(),
                  m_device_directory.revoked_serials.end(),
                  old_serial) == m_device_directory.revoked_serials.end())
        m_device_directory.revoked_serials.push_back(old_serial);
    m_device_directory.devices.push_back(replacement);
    m_device_directory.revision++;
    if (!rebuildDeviceDirectoryLocked(error))
        return false;
    addActivity("devices", "Rotated device key: " + old_name);
    std::ostringstream fields;
    fields << "\"device\":" << entryJson(replacement, false, false, now)
           << ",\"revoked_serial\":" << quote(old_serial)
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"root_chain\":" << jsonStringArray(m_root_chain_tokens)
           << ",\"directory_revision\":" << m_device_directory.revision;
    response_json = makeOkFields(fields.str());
    return true;
}

/* ---- Root rotation, witnesses and recovery backup ----------------------- */

void Node::saveRootWitnesses()
{
    std::string path = m_cfg.data_dir + "/root_witnesses.json";
    std::string data = "[" + [&]() {
        std::ostringstream o;
        bool first = true;
        for (const std::string &w : m_root_witnesses) {
            if (!first) o << ",";
            first = false;
            o << quote(w);
        }
        return o.str();
    }() + "]\n";
    std::string err;
    writeTextFile(path, data, err);
}

void Node::loadRootWitnesses()
{
    m_root_witnesses.clear();
    std::string raw = readTextFile(m_cfg.data_dir + "/root_witnesses.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    for (const Value &v : root.array)
        if (v.isString() && !v.string.empty())
            m_root_witnesses.push_back(v.string);
}

bool Node::storeWitnessTokenLocked(const std::string &witness_token,
                                   std::string &error)
{
    if (!m_has_root_key) {
        error = "witnesses are accepted on the primary/root device";
        return false;
    }
    std::string last_rotation;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        if (m_root_chain_tokens.empty()) {
            error = "no root rotation available to witness";
            return false;
        }
        last_rotation = m_root_chain_tokens.back();
    }
    p2pp_root_rotation_t rotation;
    p2pp_rotation_witness_t witness;
    if (p2pp_root_rotation_from_token(last_rotation.c_str(), &rotation) != 0) {
        error = "invalid latest root rotation token";
        return false;
    }
    if (p2pp_rotation_witness_from_token(witness_token.c_str(), &witness) != 0) {
        error = "invalid rotation witness token";
        return false;
    }
    const char *reason = nullptr;
    if (!p2pp_rotation_witness_verify(&witness, &rotation, nowUnix(),
                                      P2PP_CLOCK_SKEW_SECONDS, &reason)) {
        error = reason ? reason : "invalid rotation witness";
        return false;
    }
    if (std::find(m_root_witnesses.begin(), m_root_witnesses.end(),
                  witness_token) == m_root_witnesses.end()) {
        m_root_witnesses.push_back(witness_token);
        saveRootWitnesses();
    }
    return true;
}

bool Node::identityRootStatus(std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    std::string identity_hex, root_hex;
    std::vector<std::string> chain;
    bool has_root = false;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        identity_hex = m_identity_pk_hex;
        root_hex = m_root_pk_hex;
        chain = m_root_chain_tokens;
        has_root = m_has_root_key;
    }
    (void)error;
    {
        std::vector<std::string> received = takeReceivedWitnesses();
        bool witness_changed = false;
        for (const std::string &tok : received) {
            if (std::find(m_root_witnesses.begin(), m_root_witnesses.end(),
                          tok) == m_root_witnesses.end()) {
                m_root_witnesses.push_back(tok);
                witness_changed = true;
            }
        }
        if (witness_changed)
            saveRootWitnesses();
    }
    std::ostringstream fields;
    fields << "\"identity_pk\":" << quote(identity_hex)
           << ",\"root_pk\":" << quote(root_hex)
           << ",\"root_chain\":" << jsonStringArray(chain)
           << ",\"rotation_count\":" << chain.size()
           << ",\"witnesses\":" << jsonStringArray(m_root_witnesses)
           << ",\"can_manage\":" << (has_root ? "true" : "false");
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::identityAddWitness(const std::string &witness_token,
                              std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key) {
        error = "witnesses are accepted on the primary/root device";
        return false;
    }
    char last_token[1024] = {0};
    bool have_chain = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const size_t count = p2pp_daemon_root_chain_count(d);
        if (count > 0 &&
            p2pp_daemon_root_chain_token(d, count - 1, last_token,
                                         sizeof(last_token)) == 0)
            have_chain = true;
    });
    if (!ok || !have_chain) {
        error = "no root rotation available to witness";
        return false;
    }
    p2pp_root_rotation_t rotation;
    p2pp_rotation_witness_t witness;
    if (p2pp_root_rotation_from_token(last_token, &rotation) != 0) {
        error = "invalid latest root rotation token";
        return false;
    }
    if (p2pp_rotation_witness_from_token(witness_token.c_str(), &witness) != 0) {
        error = "invalid rotation witness token";
        return false;
    }
    const char *reason = nullptr;
    const uint64_t now = nowUnix();
    if (!p2pp_rotation_witness_verify(&witness, &rotation, now,
                                      P2PP_CLOCK_SKEW_SECONDS, &reason)) {
        error = reason ? reason : "invalid rotation witness";
        return false;
    }
    if (std::find(m_root_witnesses.begin(), m_root_witnesses.end(),
                  witness_token) == m_root_witnesses.end())
        m_root_witnesses.push_back(witness_token);
    saveRootWitnesses();
    std::ostringstream fields;
    fields << "\"accepted\":true"
           << ",\"witness_count\":" << m_root_witnesses.size()
           << ",\"rotation_seq\":" << rotation.seq;
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::identityRotateRoot(const std::string &reason,
                              std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_devices_mutex);
    if (!m_has_root_key || !m_device_directory_loaded) {
        error = "root rotation requires the primary/root device";
        return false;
    }
    const uint64_t now = nowUnix();
    const std::string clean_reason = reason.empty() ? "planned" : reason;
    char rot_token[1024] = {0};
    char primary_cert[1024] = {0};
    uint8_t new_root_pk[32] = {0};
    std::vector<std::string> new_chain;
    struct Reissue {
        size_t index = 0;
        std::string token;
        bool ok = false;
    };
    std::vector<Reissue> reissues;
    for (size_t i = 0; i < m_device_directory.devices.size(); i++) {
        const DeviceDirectoryEntry &e = m_device_directory.devices[i];
        if (e.revoked || e.device_pk == m_identity_pk_hex) continue;
        Reissue r;
        r.index = i;
        reissues.push_back(r);
    }
    bool rotated = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_rotate_root(d, now, clean_reason.c_str(), rot_token,
                                    sizeof(rot_token)) != 0)
            return;
        const uint8_t *rp = p2pp_daemon_get_root_pk(d);
        if (!rp) return;
        memcpy(new_root_pk, rp, 32);
        if (p2pp_daemon_get_device_cert_token(d, primary_cert,
                                              sizeof(primary_cert)) != 0)
            return;
        const size_t count = p2pp_daemon_root_chain_count(d);
        new_chain.clear();
        for (size_t i = 0; i < count; i++) {
            char tok[1024] = {0};
            if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
                new_chain.emplace_back(tok);
        }
        for (Reissue &r : reissues) {
            const DeviceDirectoryEntry &e = m_device_directory.devices[r.index];
            uint8_t dpk[32];
            if (p2pp_hex_to_bytes(e.device_pk.c_str(), dpk, 32) != 0) continue;
            const std::string caps = certCapabilities(e.cert_token);
            char tok[1024] = {0};
            if (p2pp_daemon_sign_device_cert(
                    d, dpk, e.name.c_str(), e.kind.c_str(), caps.c_str(),
                    now, now + kDeviceCertDefaultLifetime, tok, sizeof(tok)) == 0) {
                r.token = tok;
                r.ok = true;
            }
        }
        rotated = true;
    });
    if (!ok || !rotated) {
        error = "failed to rotate root key";
        return false;
    }
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        m_root_pk_hex = hexOf(new_root_pk, 32);
        m_device_cert_token = primary_cert;
        m_root_chain_tokens = new_chain;
    }
    DeviceDirectoryEntry primary_entry;
    if (parseCertEntry(primary_cert, primary_entry)) {
        for (DeviceDirectoryEntry &e : m_device_directory.devices) {
            if (e.device_pk == m_identity_pk_hex) {
                e = primary_entry;
                break;
            }
        }
    }
    std::ostringstream new_devices;
    new_devices << "[";
    bool first = true;
    for (Reissue &r : reissues) {
        if (!r.ok) continue;
        DeviceDirectoryEntry e;
        if (!parseCertEntry(r.token, e)) continue;
        const std::string old_name = m_device_directory.devices[r.index].name;
        e.name = old_name;
        e.revoked = m_device_directory.devices[r.index].revoked;
        e.revoked_at = m_device_directory.devices[r.index].revoked_at;
        m_device_directory.devices[r.index] = e;
    }
    /* Drop revoked entries whose certificates were signed by the retired root;
       their serials remain in revoked_serials. */
    {
        std::vector<DeviceDirectoryEntry> active;
        for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
            if (!e.revoked) active.push_back(e);
        }
        m_device_directory.devices = std::move(active);
    }
    m_device_directory.revision++;
    m_root_witnesses.clear();
    saveRootWitnesses();
    if (!rebuildDeviceDirectoryLocked(error))
        return false;
    const uint64_t now2 = nowUnix();
    for (const DeviceDirectoryEntry &e : m_device_directory.devices) {
        if (e.revoked) continue;
        if (!first) new_devices << ",";
        first = false;
        new_devices << entryJson(e, e.device_pk == m_identity_pk_hex,
                                 e.device_pk == m_device_pk_hex &&
                                     e.cert_token == primary_cert, now2);
    }
    new_devices << "]";
    addActivity("identity", "Root key rotated (seq " +
                                std::to_string(new_chain.size()) + ")");
    std::ostringstream fields;
    fields << "\"rotation\":" << quote(rot_token)
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"root_chain\":" << jsonStringArray(new_chain)
           << ",\"devices\":" << new_devices.str()
           << ",\"directory_revision\":" << m_device_directory.revision;
    response_json = makeOkFields(fields.str());
    return true;
}

bool Node::identityBackup(const std::string &passphrase,
                          std::string &response_json, std::string &error)
{
    if (!m_has_root_key) {
        error = "recovery backup requires the primary/root device";
        return false;
    }
    if (passphrase.empty()) {
        error = "backup passphrase is required";
        return false;
    }
    char token[2048] = {0};
    bool exported = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        if (p2pp_daemon_export_identity_backup(d, passphrase.c_str(), token,
                                               sizeof(token)) == 0)
            exported = true;
    });
    if (!ok || !exported) {
        error = "failed to export identity backup";
        return false;
    }
    std::lock_guard<std::mutex> state_lock(m_state_mutex);
    std::ostringstream fields;
    fields << "\"format\":\"peeria-identity-backup-v1\""
           << ",\"backup_token\":" << quote(token)
           << ",\"identity_pk\":" << quote(m_identity_pk_hex)
           << ",\"root_pk\":" << quote(m_root_pk_hex)
           << ",\"root_chain\":" << jsonStringArray(m_root_chain_tokens);
    response_json = makeOkFields(fields.str());
    return true;
}

/* ---- Companion parent device directory / revocation --------------------- */

void Node::clearCompanionDirectoryLocked()
{
    m_companion_directory = DeviceDirectory();
    m_companion_directory_loaded = false;
    m_companion_witness_token.clear();
    std::error_code ec;
    std::filesystem::remove(companionDirectoryPath(), ec);
    std::filesystem::remove(m_cfg.data_dir + "/companion/parent_witness.json", ec);
}

bool Node::loadCompanionDirectoryLocked(std::string &error)
{
    if (m_companion_directory_loaded) return true;
    const std::string parent = companionParentPk();
    if (parent.empty()) return true;
    const std::string raw = readTextFile(companionDirectoryPath());
    if (raw.empty()) return true;
    DeviceDirectory dir;
    std::string verr;
    if (!verifyDeviceDirectoryJson(raw, parent, dir, verr)) {
        error = verr.empty() ? "invalid stored parent directory" : verr;
        return false;
    }
    m_companion_directory = std::move(dir);
    m_companion_directory_loaded = true;
    return true;
}

bool Node::companionAcceptDirectory(const std::string &raw,
                                    std::string &response_json,
                                    std::string &error)
{
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    const std::string parent = companionParentPk();
    if (parent.empty()) {
        error = "companion node is not paired with a parent";
        return false;
    }
    DeviceDirectory dir;
    if (!verifyDeviceDirectoryJson(raw, parent, dir, error))
        return false;
    std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
    std::string load_error;
    if (!loadCompanionDirectoryLocked(load_error)) {
        P2PP_WARN("companion: ignoring stored parent directory: %s",
                  load_error.c_str());
        clearCompanionDirectoryLocked();
    }
    const std::string existing_raw = readTextFile(companionDirectoryPath());
    if (m_companion_directory_loaded) {
        if (dir.revision < m_companion_directory.revision) {
            error = "stale device directory (rollback rejected)";
            return false;
        }
        if (dir.revision == m_companion_directory.revision) {
            if (raw != existing_raw &&
                deviceDirectorySigningBytes(dir) !=
                    deviceDirectorySigningBytes(m_companion_directory)) {
                error = "conflicting device directory at the same revision";
                return false;
            }
        }
    }
    std::string write_error;
    if (!writeTextFile(companionDirectoryPath(), raw, write_error)) {
        error = write_error;
        return false;
    }
    m_companion_directory = std::move(dir);
    m_companion_directory_loaded = true;
    m_companion_witness_token.clear();
    {
        std::lock_guard<std::mutex> assist_lock(m_dht_assist_mutex);
        m_dht_assist_last = 0;
    }
    const std::string witness_path =
        m_cfg.data_dir + "/companion/parent_witness.json";
    if (!m_companion_directory.root_chain_tokens.empty()) {
        char witness_buf[1024] = {0};
        bool created = false;
        const std::string last_rotation =
            m_companion_directory.root_chain_tokens.back();
        bool daemon_ok = callSync([&](p2pp_daemon_t *d) {
            if (p2pp_daemon_create_rotation_witness(
                    d, last_rotation.c_str(), nowUnix(), witness_buf,
                    sizeof(witness_buf)) == 0)
                created = true;
        });
        if (daemon_ok && created && witness_buf[0]) {
            m_companion_witness_token = witness_buf;
            std::string err;
            writeTextFile(witness_path,
                          "{\"token\":" + quote(m_companion_witness_token) +
                              "}\n",
                          err);
        }
    } else {
        std::error_code wec;
        std::filesystem::remove(witness_path, wec);
    }
    addActivity("companion", "Parent device directory updated (rev " +
                                 std::to_string(m_companion_directory.revision) + ")");
    std::ostringstream fields;
    fields << "\"revision\":" << m_companion_directory.revision
           << ",\"devices\":" << m_companion_directory.devices.size()
           << ",\"revoked\":" << m_companion_directory.revoked_serials.size()
           << ",\"identity_pk\":" << quote(m_companion_directory.identity_pk_hex)
           << ",\"root_pk\":" << quote(m_companion_directory.root_pk_hex)
           << ",\"witness\":" << quote(m_companion_witness_token);
    response_json = makeOkFields(fields.str());
    return true;
}

std::string Node::companionDirectoryStatusJson()
{
    std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
    std::string ignored;
    if (!m_companion_directory_loaded)
        loadCompanionDirectoryLocked(ignored);
    if (m_companion_witness_token.empty() && m_companion_directory_loaded) {
        std::string raw = readTextFile(m_cfg.data_dir + "/companion/parent_witness.json");
        Value obj;
        if (!raw.empty() && peeria::json::parse(raw, obj) && obj.isObject()) {
            const std::string tok = obj.getString("token", "");
            if (!tok.empty()) m_companion_witness_token = tok;
        }
    }
    std::ostringstream out;
    out << "{\"loaded\":" << (m_companion_directory_loaded ? "true" : "false")
        << ",\"revision\":"
        << (m_companion_directory_loaded ? m_companion_directory.revision : 0)
        << ",\"devices\":"
        << (m_companion_directory_loaded ? m_companion_directory.devices.size() : 0)
        << ",\"revoked\":"
        << (m_companion_directory_loaded
                ? m_companion_directory.revoked_serials.size()
                : 0)
        << ",\"root_pk\":"
        << quote(m_companion_directory_loaded
                     ? m_companion_directory.root_pk_hex
                     : std::string())
        << ",\"witness\":" << quote(m_companion_witness_token)
        << "}";
    return out.str();
}

bool Node::companionDirectoryRejectsCertLocked(const std::string &cert_token,
                                               std::string &error)
{
    std::string load_error;
    if (!loadCompanionDirectoryLocked(load_error)) {
        error = load_error;
        return true;
    }
    if (!m_companion_directory_loaded)
        return false;
    p2pp_device_cert_t cert;
    if (cert_token.empty() ||
        p2pp_device_cert_from_token(cert_token.c_str(), &cert) != 0) {
        error = "invalid device certificate";
        return true;
    }
    if (deviceDirectoryRejectsSerial(m_companion_directory, cert.serial)) {
        error = "device certificate has been revoked by the parent";
        return true;
    }
    return false;
}

bool Node::companionDirectoryRejectsCert(const std::string &cert_token,
                                         std::string &error)
{
    std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
    return companionDirectoryRejectsCertLocked(cert_token, error);
}
