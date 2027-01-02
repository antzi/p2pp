#include "node.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <netdb.h>
#include <set>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <sodium.h>

#include "json.h"
#include "hashtags.h"

extern "C" {
#include "p2pp/identity.h"
#include "p2pp/log.h"
}

namespace {

using peeria::json::quote;
using peeria::json::Value;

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

bool parseHex(const std::string &s, uint8_t *out, size_t bytes)
{
    if (s.size() != bytes * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < bytes; i++) {
        int hi = nib(s[i * 2]), lo = nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string readTextFile(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeTextFile(const std::string &path, const std::string &data)
{
    std::error_code ec;
    std::filesystem::path p(path);
    std::filesystem::create_directories(p.parent_path(), ec);
    if (ec) return false;
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

bool sealToEncPk(const std::string &enc_hex, const std::string &plaintext,
                 std::string &out_binary)
{
    if (sodium_init() < 0) return false;
    uint8_t enc_pk[crypto_box_PUBLICKEYBYTES];
    if (!parseHex(enc_hex, enc_pk, sizeof(enc_pk))) return false;
    std::vector<unsigned char> cipher(plaintext.size() + crypto_box_SEALBYTES);
    if (crypto_box_seal(cipher.data(),
                        reinterpret_cast<const unsigned char *>(plaintext.data()),
                        plaintext.size(), enc_pk) != 0)
        return false;
    out_binary.assign(reinterpret_cast<const char *>(cipher.data()),
                      cipher.size());
    return true;
}

std::string sanitizeProfileName(const std::string &raw)
{
    std::string out;
    for (unsigned char c : raw) {
        if (c < 0x20 || c == 0x7f) continue;
        out.push_back(static_cast<char>(c));
        if (out.size() >= 255) break;
    }
    return out;
}

/* Minimal HTTP/1.1 POST helper for parent -> companion directory updates. */
bool httpPostJson(const std::string &base_url, const std::string &token,
                  const std::string &path, const std::string &body,
                  int &status, std::string &response)
{
    status = 0;
    response.clear();
    if (base_url.rfind("http://", 0) != 0)
        return false;
    std::string rest = base_url.substr(7);
    std::string hostport = rest;
    size_t slash = rest.find('/');
    if (slash != std::string::npos) hostport = rest.substr(0, slash);
    std::string host = hostport;
    std::string port = "80";
    size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        host = hostport.substr(0, colon);
        port = hostport.substr(colon + 1);
    }
    if (host.empty() || port.empty())
        return false;

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res)
        return false;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return false;
    }
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        freeaddrinfo(res);
        close(fd);
        return false;
    }
    freeaddrinfo(res);

    std::ostringstream req;
    req << "POST " << path << " HTTP/1.1\r\n"
        << "Host: " << hostport << "\r\n"
        << "Connection: close\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << body.size() << "\r\n";
    if (!token.empty())
        req << "X-Peeria-Token: " << token << "\r\n";
    req << "\r\n" << body;
    const std::string raw = req.str();
    size_t sent = 0;
    while (sent < raw.size()) {
        ssize_t n = send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    std::string all;
    char buf[4096];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            all.append(buf, static_cast<size_t>(n));
            if (all.size() > 1024 * 1024) break;
        } else if (n == 0) {
            break;
        } else {
            break;
        }
    }
    close(fd);
    size_t line_end = all.find("\r\n");
    if (line_end == std::string::npos) return false;
    std::istringstream status_line(all.substr(0, line_end));
    std::string http;
    status_line >> http >> status;
    size_t hdr_end = all.find("\r\n\r\n");
    if (hdr_end == std::string::npos) return false;
    response = all.substr(hdr_end + 4);
    return status > 0;
}

std::vector<std::string> buildSyncChunks(const std::string &raw)
{
    std::vector<std::string> out;
    if (raw.size() <= 1400) {
        out.push_back(raw);
        return out;
    }
    char *encoded = p2pp_base64url_encode(
        reinterpret_cast<const uint8_t *>(raw.data()), raw.size());
    if (!encoded) {
        out.push_back(raw);
        return out;
    }
    const std::string b64(encoded);
    free(encoded);
    uint8_t idbuf[8];
    randombytes_buf(idbuf, sizeof(idbuf));
    const std::string sync_id = hexOf(idbuf, sizeof(idbuf));
    const size_t chunk_size = 1500;
    const size_t parts = (b64.size() + chunk_size - 1) / chunk_size;
    for (size_t i = 0; i < parts; i++) {
        const std::string chunk = b64.substr(i * chunk_size, chunk_size);
        std::ostringstream part;
        part << "{\"sync_chunk\":1,\"id\":" << quote(sync_id)
             << ",\"part\":" << i << ",\"parts\":" << parts
             << ",\"data\":" << quote(chunk) << "}";
        out.push_back(part.str());
    }
    return out;
}

} // namespace

bool peeriaHttpPostJson(const std::string &base_url, const std::string &token,
                        const std::string &path, const std::string &body,
                        int &status, std::string &response)
{
    return httpPostJson(base_url, token, path, body, status, response);
}

std::string Node::contactDirectoryPath() const
{
    return m_cfg.data_dir + "/contact_directories.json";
}

void Node::loadForkWarnings()
{
    std::string raw = readTextFile(m_cfg.data_dir + "/fork_warnings.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray()) return;
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    for (const Value &v : root.array) {
        if (!v.isObject()) continue;
        ForkWarningItem fw;
        fw.identity_pk = lower(v.getString("identity_pk", ""));
        if (!looksLikeHex(fw.identity_pk, 64)) continue;
        fw.message = v.getString("message", "");
        fw.detected_at = static_cast<uint64_t>(v.getInt("detected_at", 0));
        fw.existing_root = lower(v.getString("existing_root", ""));
        fw.conflicting_root = lower(v.getString("conflicting_root", ""));
        m_fork_warnings[fw.identity_pk] = std::move(fw);
    }
}

void Node::saveForkWarningsLocked()
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const auto &kv : m_fork_warnings) {
        if (!first) out << ",";
        first = false;
        const ForkWarningItem &fw = kv.second;
        out << "{\"identity_pk\":" << quote(fw.identity_pk)
            << ",\"message\":" << quote(fw.message)
            << ",\"detected_at\":" << fw.detected_at
            << ",\"existing_root\":" << quote(fw.existing_root)
            << ",\"conflicting_root\":" << quote(fw.conflicting_root)
            << "}";
    }
    out << "]\n";
    writeTextFile(m_cfg.data_dir + "/fork_warnings.json", out.str());
}

void Node::loadReadState()
{
    std::string raw = readTextFile(m_cfg.data_dir + "/read_state.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) return;
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    for (const auto &kv : root.object) {
        if (!kv.second.isNumber()) continue;
        const std::string pk = lower(kv.first);
        if (!looksLikeHex(pk, 64)) continue;
        m_read_state[pk] = static_cast<uint64_t>(kv.second.number);
    }
}

void Node::saveReadState()
{
    std::map<std::string, uint64_t> copy;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        copy = m_read_state;
    }
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto &kv : copy) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "}\n";
    writeTextFile(m_cfg.data_dir + "/read_state.json", out.str());
}

void Node::loadContactDirectories()
{
    loadForkWarnings();
    loadReadState();
    std::string raw = readTextFile(contactDirectoryPath());
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) return;
    std::map<std::string, std::string> loaded_raw;
    std::map<std::string, DeviceDirectory> loaded;
    for (const auto &kv : root.object) {
        if (!kv.second.isString()) continue;
        const std::string identity = lower(kv.first);
        if (!looksLikeHex(identity, 64)) continue;
        DeviceDirectory dir;
        std::string err;
        if (!verifyDeviceDirectoryJson(kv.second.string, identity, dir, err))
            continue;
        loaded_raw[identity] = kv.second.string;
        loaded[identity] = std::move(dir);
    }
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    for (auto &kv : loaded_raw) {
        m_contact_directory_raw[kv.first] = kv.second;
        m_contact_directories[kv.first] = loaded[kv.first];
    }
    std::string own_identity;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    auto self = m_contact_directory_raw.find(own_identity);
    if (self != m_contact_directory_raw.end() && m_own_directory_raw.empty())
        m_own_directory_raw = self->second;
}

void Node::saveContactDirectoriesLocked()
{
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto &kv : m_contact_directory_raw) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << quote(kv.second);
    }
    out << "}\n";
    writeTextFile(contactDirectoryPath(), out.str());
}

void Node::setOwnDirectoryRaw(const std::string &raw)
{
    std::string own_identity;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    DeviceDirectory dir;
    std::string err;
    if (own_identity.empty() || !verifyDeviceDirectoryJson(raw, own_identity, dir, err))
        return;
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    m_own_directory_raw = raw;
    m_contact_directory_raw[own_identity] = raw;
    m_contact_directories[own_identity] = std::move(dir);
    saveContactDirectoriesLocked();
}

std::vector<ContactDeviceItem> Node::contactDevicesFor(const std::string &identity_hex) const
{
    std::vector<ContactDeviceItem> out;
    const std::string identity = lower(identity_hex);
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    auto it = m_contact_directories.find(identity);
    if (it == m_contact_directories.end())
        return out;
    for (const DeviceDirectoryEntry &e : it->second.devices) {
        if (e.revoked) continue;
        ContactDeviceItem item;
        item.name = e.name;
        item.kind = e.kind;
        item.device_pk = e.device_pk;
        item.serial = e.serial;
        item.expires_at = e.expires_at;
        item.revoked = e.revoked;
        item.is_primary = e.device_pk == identity;
        out.push_back(std::move(item));
    }
    return out;
}

bool Node::contactDirectoryMetaFor(const std::string &identity_hex,
                                   std::string &root_pk_hex,
                                   uint64_t &revision, bool &fork) const
{
    const std::string identity = lower(identity_hex);
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    auto it = m_contact_directories.find(identity);
    root_pk_hex.clear();
    revision = 0;
    fork = m_fork_warnings.find(identity) != m_fork_warnings.end();
    if (it == m_contact_directories.end())
        return false;
    root_pk_hex = it->second.root_pk_hex;
    revision = it->second.revision;
    return true;
}

std::vector<std::string> Node::takeReceivedWitnesses()
{
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    std::vector<std::string> out = std::move(m_received_witnesses);
    m_received_witnesses.clear();
    return out;
}

bool Node::ingestContactDirectory(const std::string &expected_identity,
                                  const std::string &raw, std::string &error)
{
    const std::string identity = lower(expected_identity);
    DeviceDirectory dir;
    if (!verifyDeviceDirectoryJson(raw, identity, dir, error))
        return false;
    std::string own_identity;
    {
        std::lock_guard<std::mutex> state_lock(m_state_mutex);
        own_identity = m_identity_pk_hex;
    }
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    auto existing = m_contact_directories.find(identity);
    if (existing != m_contact_directories.end()) {
        const std::vector<std::string> &old_chain =
            existing->second.root_chain_tokens;
        const std::vector<std::string> &new_chain = dir.root_chain_tokens;
        size_t common = std::min(old_chain.size(), new_chain.size());
        bool chain_fork = false;
        for (size_t i = 0; i < common; i++) {
            if (old_chain[i] != new_chain[i]) {
                chain_fork = true;
                break;
            }
        }
        if (!chain_fork && new_chain.size() < old_chain.size())
            chain_fork = true;
        if (chain_fork) {
            ForkWarningItem fw;
            fw.identity_pk = identity;
            fw.message = "Conflicting root rotation chain detected (possible identity fork); kept previously verified directory";
            fw.detected_at = nowUnix();
            fw.existing_root = existing->second.root_pk_hex;
            fw.conflicting_root = dir.root_pk_hex;
            m_fork_warnings[identity] = std::move(fw);
            saveForkWarningsLocked();
            error = "conflicting root rotation chain (fork detected)";
            return false;
        }
        const uint64_t existing_rev = existing->second.revision;
        if (dir.revision < existing_rev) {
            error = "stale device directory (rollback rejected)";
            return false;
        }
        if (dir.revision == existing_rev) {
            auto raw_it = m_contact_directory_raw.find(identity);
            if (raw_it == m_contact_directory_raw.end() ||
                raw_it->second != raw) {
                if (deviceDirectorySigningBytes(dir) !=
                    deviceDirectorySigningBytes(existing->second)) {
                    error = "conflicting device directory at the same revision";
                    return false;
                }
            }
            return true;
        }
    }
    m_contact_directory_raw[identity] = raw;
    m_contact_directories[identity] = std::move(dir);
    if (identity == own_identity)
        m_own_directory_raw = raw;
    saveContactDirectoriesLocked();
    return true;
}

void Node::resolveContactDevices(const std::string &identity_hex,
                                 const DeviceDirectory &dir)
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    uint8_t identity_pk[32];
    if (!parseHex(lower(identity_hex), identity_pk, 32)) return;
    const uint8_t *own_device = p2pp_daemon_get_device_pk(m_daemon);
    const std::string own_device_hex = own_device ? hexOf(own_device, 32) : "";
    for (const DeviceDirectoryEntry &e : dir.devices) {
        if (e.revoked) continue;
        if (e.device_pk == own_device_hex) continue;
        uint8_t device_pk[32];
        if (!parseHex(lower(e.device_pk), device_pk, 32)) continue;
        p2pp_daemon_connect_device(m_daemon, identity_pk, device_pk);
    }
}

void Node::sendSyncToOwnDevices(const std::string &directory_raw,
                                bool exclude_self)
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    const uint8_t *device = p2pp_daemon_get_device_pk(m_daemon);
    if (!identity || !device) return;
    const std::string identity_hex = hexOf(identity, 32);
    const std::string device_hex = hexOf(device, 32);
    DeviceDirectory dir;
    std::string err;
    if (!verifyDeviceDirectoryJson(directory_raw, identity_hex, dir, err))
        return;
    char cert_token[1024] = {0};
    if (p2pp_daemon_get_device_cert_token(m_daemon, cert_token,
                                          sizeof(cert_token)) != 0)
        return;
    const std::string sync_state_json = buildSyncStateJson();
    {
        peeria::json::Value sync_check;
        if (!peeria::json::parse(sync_state_json, sync_check)) {
            P2PP_WARN("own-device sync state JSON is invalid; skipping sync");
            return;
        }
    }
    const std::vector<std::string> chunks =
        buildSyncChunks(sync_state_json);
    for (const DeviceDirectoryEntry &e : dir.devices) {
        if (e.revoked) continue;
        if (e.device_pk == device_hex) continue;
        if (exclude_self && e.device_pk == device_hex) continue;
        p2pp_device_cert_t cert;
        if (p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) != 0)
            continue;
        const std::string cert_dev = hexOf(cert.device_pk, 32);
        if (cert_dev != e.device_pk) continue;
        const std::string enc_hex = hexOf(cert.enc_pk, 32);
        for (const std::string &chunk : chunks) {
            std::string sealed;
            if (!sealToEncPk(enc_hex, chunk, sealed)) continue;
            const std::string wire = buildSignedEnvelopeJson(
                m_daemon, "sync", identity_hex, cert_token, sealed);
            if (!wire.empty())
                p2pp_send_message(m_daemon, identity, wire.data(), wire.size());
        }
    }
}

void Node::sendOwnStateSync()
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    std::string own_dir;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        own_dir = m_own_directory_raw;
    }
    if (own_dir.empty()) return;
    sendSyncToOwnDevices(own_dir, true);
}

void Node::syncOwnDevices()
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    callSync([&](p2pp_daemon_t *) { sendOwnStateSync(); }, 5000);
}

bool Node::markMessagesRead(const std::string &peer_hex, uint64_t timestamp)
{
    const std::string peer = lower(peer_hex);
    if (!looksLikeHex(peer, 64))
        return false;
    const uint64_t ts = timestamp ? timestamp : nowUnix();
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        auto it = m_read_state.find(peer);
        if (it == m_read_state.end() || ts > it->second)
            m_read_state[peer] = ts;
    }
    saveReadState();
    syncOwnDevices();
    return true;
}

std::string Node::buildSyncStateJson()
{
    if (!m_daemon) return std::string();
    const uint8_t *device = p2pp_daemon_get_device_pk(m_daemon);
    const std::string device_hex = device ? hexOf(device, 32) : "";
    const char *profile = p2pp_daemon_get_profile_name(m_daemon);
    p2pp_contact_t contacts[128];
    int contact_count = 0;
    if (p2pp_daemon_list_contacts(m_daemon, contacts, 128, &contact_count) != 0)
        contact_count = 0;
    std::vector<MessageItem> messages;
    std::map<std::string, uint64_t> read_state;
    std::map<std::string, std::string> contact_profiles;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        const size_t max_messages = 200;
        size_t start = m_messages.size() > max_messages
                           ? m_messages.size() - max_messages
                           : 0;
        messages.assign(m_messages.begin() + static_cast<long>(start),
                        m_messages.end());
    }
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        read_state = m_read_state;
        contact_profiles = m_contact_profile_names;
    }
    std::vector<std::pair<std::string, std::string>> synced_endorsements;
    {
        std::lock_guard<std::mutex> elock(m_endorsements_mutex);
        for (const auto &kv : m_endorsements) {
            if (kv.second.token.empty() && kv.second.withdrawal_token.empty())
                continue;
            synced_endorsements.emplace_back(kv.second.token,
                                             kv.second.withdrawal_token);
        }
    }
    /* The primary/root device owns the profile name; delegated devices apply
       it but do not push their local startup label back. */
    const std::string synced_profile =
        p2pp_daemon_has_root_key(m_daemon) && profile ? std::string(profile)
                                                      : std::string();
    std::ostringstream out;
    out << "{\"v\":1,\"from_device\":" << quote(device_hex)
        << ",\"generated_at\":" << nowUnix()
        << ",\"profile_name\":" << quote(synced_profile)
        << ",\"contacts\":[";
    bool first = true;
    for (int i = 0; i < contact_count; i++) {
        if (!first) out << ",";
        first = false;
        const std::string pk = hexOf(contacts[i].pk, 32);
        auto pit = contact_profiles.find(pk);
        out << "{\"pk\":" << quote(pk)
            << ",\"name\":" << quote(contacts[i].name)
            << ",\"auto_download\":"
            << (contacts[i].auto_download ? "true" : "false")
            << ",\"profile_name\":"
            << quote(pit != contact_profiles.end() ? pit->second : std::string())
            << "}";
    }
    out << "],\"read_state\":{";
    first = true;
    for (const auto &kv : read_state) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "},\"messages\":[";
    first = true;
    for (const MessageItem &m : messages) {
        if (!first) out << ",";
        first = false;
        out << "{\"ts\":" << m.timestamp
            << ",\"peer\":" << quote(m.peer_pk_hex)
            << ",\"text\":" << quote(m.text)
            << ",\"outgoing\":" << (m.outgoing ? "true" : "false") << "}";
    }
    out << "],\"endorsements\":[";
    first = true;
    for (const auto &rec : synced_endorsements) {
        if (!first) out << ",";
        first = false;
        out << "{\"token\":" << quote(rec.first)
            << ",\"withdrawal_token\":" << quote(rec.second) << "}";
    }
    std::string retention_json = retentionSettingsJson();
    while (!retention_json.empty() &&
           (retention_json.back() == '\n' || retention_json.back() == '\r'))
        retention_json.pop_back();
    std::string inventory_json = retentionInventorySyncJson();
    while (!inventory_json.empty() &&
           (inventory_json.back() == '\n' || inventory_json.back() == '\r'))
        inventory_json.pop_back();
    std::string channels_json = channelSubscriptionsJson();
    const std::string channels_prefix = "{\"ok\":true,";
    if (channels_json.rfind(channels_prefix, 0) == 0)
        channels_json = "{" + channels_json.substr(channels_prefix.size());
    out << "],\"retention\":" << retention_json
        << ",\"retention_inventory\":" << inventory_json
        << ",\"peer_policy\":" << peerPolicyStateJson()
        << ",\"channels\":" << channels_json
        << ",\"follow_records\":" << followRecordsSyncJson()
        << ",\"channel_blocks\":" << channelBlocksSyncJson();
    if (aiSyncEnabled()) {
        const std::string ai_json = aiSyncStateJson();
        if (!ai_json.empty())
            out << ",\"ai_sync\":" << ai_json;
    }
    out << "}";
    return out.str();
}

void Node::applySyncStateJson(const std::string &json)
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    Value root;
    if (!peeria::json::parse(json, root) || !root.isObject()) return;
    if (root.getInt("v", 0) != 1) return;
    const std::string from_device = lower(root.getString("from_device", ""));
    bool ai_sync_changed = false;
    if (const Value *ai = root.get("ai_sync")) {
        if (ai->isObject() && aiSyncEnabled())
            ai_sync_changed = applyAiSyncState(*ai);
    }
    if (const Value *inv = root.get("retention_inventory")) {
        if (inv->isObject() && peeria::catalog::isHex(from_device, 64)) {
            RemoteRetentionInventory item;
            item.device_pk = from_device;
            item.role = lower(inv->getString("role", "archive"));
            item.used_bytes = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("used_bytes", 0)));
            item.quota_bytes = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("quota_bytes", 0)));
            item.complete_collections = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("complete_collections", 0)));
            item.partial_collections = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("partial_collections", 0)));
            item.protected_collections = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("protected_collections", 0)));
            item.comment_only_collections = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("comment_only_collections", 0)));
            item.updated_at = static_cast<uint64_t>(
                std::max<long long>(0, inv->getInt("updated_at", 0)));
            if (const Value *arr = inv->get("retained_collections")) {
                if (arr->isArray()) {
                    for (const Value &cv : arr->array) {
                        if (cv.isString() &&
                            peeria::catalog::isHex(cv.string, 64) &&
                            item.retained_collections.size() < 512)
                            item.retained_collections.push_back(cv.string);
                    }
                }
            }
            if (const Value *arr = inv->get("complete_collection_ids")) {
                if (arr->isArray()) {
                    for (const Value &cv : arr->array) {
                        if (cv.isString() &&
                            peeria::catalog::isHex(cv.string, 64) &&
                            item.complete_collection_ids.size() < 512)
                            item.complete_collection_ids.push_back(cv.string);
                    }
                }
            }
            if (const Value *arr = inv->get("comment_only_collection_ids")) {
                if (arr->isArray()) {
                    for (const Value &cv : arr->array) {
                        if (cv.isString() &&
                            peeria::catalog::isHex(cv.string, 64) &&
                            item.comment_only_collection_ids.size() < 512)
                            item.comment_only_collection_ids.push_back(cv.string);
                    }
                }
            }
            bool changed = false;
            {
                std::lock_guard<std::mutex> lock(m_retention_mutex);
                auto it = m_remote_retention_inventories.find(from_device);
                if (it == m_remote_retention_inventories.end() ||
                    item.updated_at >= it->second.updated_at) {
                    m_remote_retention_inventories[from_device] = std::move(item);
                    saveRemoteRetentionInventoriesLocked();
                    changed = true;
                }
            }
            (void)changed;
        }
    }
    if (const Value *rv = root.get("retention")) {
        if (rv->isObject()) {
            peeria::catalog::RetentionSettings remote;
            std::string rerr;
            if (peeria::catalog::parseRetentionSettingsValue(*rv, remote, rerr)) {
                bool changed = false;
                bool conflicts_added = false;
                {
                    std::lock_guard<std::mutex> lock(m_retention_mutex);
                    const uint64_t before = m_retention_settings.updated_at;
                    peeria::catalog::mergeRetentionSettingsSync(
                        m_retention_settings, remote, m_retention_dirty,
                        nowUnix(), changed, conflicts_added);
                    if (remote.updated_at >= before)
                        m_retention_dirty = false;
                    if (changed)
                        saveRetentionSettingsLocked();
                }
                if (changed) {
                    addActivity("settings",
                                conflicts_added
                                    ? "Retention override conflict recorded; resolved by newest/deterministic rule"
                                    : "Retention policy updated by linked device");
                    sendOwnStateSync();
                }
            }
        }
    }
    const std::string profile = sanitizeProfileName(root.getString("profile_name", ""));
    if (!profile.empty())
        p2pp_daemon_set_profile_name(m_daemon, profile.c_str());
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    const std::string own_identity = identity ? hexOf(identity, 32) : "";
    if (const Value *contacts = root.get("contacts")) {
        if (contacts->isArray()) {
            for (const Value &cv : contacts->array) {
                if (!cv.isObject()) continue;
                const std::string pk = lower(cv.getString("pk", ""));
                uint8_t pk_bytes[32];
                if (!looksLikeHex(pk, 64) || !parseHex(pk, pk_bytes, 32) ||
                    pk == own_identity)
                    continue;
                const std::string name = cv.getString("name", "");
                const bool auto_dl = cv.getBool("auto_download", false) &&
                                     !m_cfg.companion_enabled;
                p2pp_daemon_add_contact(m_daemon, pk_bytes, name.c_str());
                setContactAutoDownload(pk, auto_dl);
                const std::string cprof = sanitizeProfileName(
                    cv.getString("profile_name", ""));
                if (!cprof.empty()) {
                    std::lock_guard<std::mutex> lock(m_sync_mutex);
                    m_contact_profile_names[pk] = cprof;
                }
            }
        }
    }
    if (const Value *removed = root.get("removed_contacts")) {
        if (removed->isArray()) {
            for (const Value &rv : removed->array) {
                if (!rv.isString()) continue;
                const std::string pk = lower(rv.string);
                uint8_t pk_bytes[32];
                if (!looksLikeHex(pk, 64) || !parseHex(pk, pk_bytes, 32) ||
                    pk == own_identity)
                    continue;
                p2pp_daemon_remove_contact(m_daemon, pk_bytes);
                std::lock_guard<std::mutex> lock(m_sync_mutex);
                m_contact_profile_names.erase(pk);
            }
        }
    }
    if (const Value *rs = root.get("read_state")) {
        if (rs->isObject()) {
            std::lock_guard<std::mutex> lock(m_sync_mutex);
            bool changed = false;
            for (const auto &kv : rs->object) {
                if (!kv.second.isNumber()) continue;
                const std::string pk = lower(kv.first);
                if (!looksLikeHex(pk, 64)) continue;
                const uint64_t ts = static_cast<uint64_t>(kv.second.number);
                auto it = m_read_state.find(pk);
                if (it == m_read_state.end() || ts > it->second) {
                    m_read_state[pk] = ts;
                    changed = true;
                }
            }
            if (changed) {
                std::ostringstream out;
                out << "{";
                bool first = true;
                for (const auto &kv : m_read_state) {
                    if (!first) out << ",";
                    first = false;
                    out << quote(kv.first) << ":" << kv.second;
                }
                out << "}\n";
                writeTextFile(m_cfg.data_dir + "/read_state.json", out.str());
            }
        }
    }
    std::set<std::string> existing;
    std::vector<MessageItem> existing_vec;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        existing_vec = m_messages;
        for (const MessageItem &m : m_messages) {
            existing.insert(std::to_string(m.timestamp) + "|" + m.peer_pk_hex +
                            "|" + m.text + "|" + (m.outgoing ? "1" : "0"));
        }
    }
    auto duplicateAcrossDevices = [&](const MessageItem &candidate) {
        for (const MessageItem &m : existing_vec) {
            if (m.peer_pk_hex != candidate.peer_pk_hex ||
                m.text != candidate.text ||
                m.outgoing != candidate.outgoing)
                continue;
            const uint64_t diff = m.timestamp > candidate.timestamp
                                      ? m.timestamp - candidate.timestamp
                                      : candidate.timestamp - m.timestamp;
            if (diff <= 5) return true;
        }
        return false;
    };
    if (const Value *messages = root.get("messages")) {
        if (messages->isArray()) {
            for (const Value &mv : messages->array) {
                if (!mv.isObject()) continue;
                MessageItem msg;
                msg.timestamp = static_cast<uint64_t>(mv.getInt("ts", 0));
                msg.peer_pk_hex = lower(mv.getString("peer", ""));
                msg.text = mv.getString("text", "");
                msg.outgoing = mv.getBool("outgoing", false);
                if (!looksLikeHex(msg.peer_pk_hex, 64)) continue;
                const std::string key = std::to_string(msg.timestamp) + "|" +
                                        msg.peer_pk_hex + "|" + msg.text + "|" +
                                        (msg.outgoing ? "1" : "0");
                if (existing.count(key) || duplicateAcrossDevices(msg)) continue;
                existing.insert(key);
                existing_vec.push_back(msg);
                storeMessage(msg);
            }
        }
    }
    if (const Value *endorsements = root.get("endorsements")) {
        if (endorsements->isArray()) {
            bool changed = false;
            std::lock_guard<std::mutex> elock(m_endorsements_mutex);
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
    if (const Value *pp = root.get("peer_policy")) {
        if (pp->isObject()) {
            bool apply = true;
            {
                std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
                const uint64_t remote_updated = static_cast<uint64_t>(
                    std::max<long long>(0, pp->getInt("updated_at", 0)));
                if (remote_updated <= m_peer_policy_updated_at)
                    apply = false;
            }
            if (apply) {
                peeria::peer::AudiencePolicy mp = peeria::peer::defaultMessagePolicy();
                peeria::peer::AudiencePolicy cp = peeria::peer::defaultCommentPolicy();
                std::string perr;
                if (const Value *v = pp->get("message_policy"))
                    (void)peeria::peer::parseAudiencePolicyValue(*v, mp, perr);
                if (const Value *v = pp->get("comment_policy"))
                    (void)peeria::peer::parseAudiencePolicyValue(*v, cp, perr);
                auto parseSet = [&](const char *key) {
                    std::set<std::string> out;
                    if (const Value *arr = pp->get(key)) {
                        if (arr->isArray()) {
                            for (const Value &v : arr->array) {
                                if (!v.isString())
                                    continue;
                                std::string pk = v.string;
                                std::transform(pk.begin(), pk.end(), pk.begin(),
                                               [](unsigned char c) {
                                                   return static_cast<char>(std::tolower(c));
                                               });
                                if (looksLikeHex(pk, 64))
                                    out.insert(pk);
                            }
                        }
                    }
                    return out;
                };
                std::set<std::string> allow = parseSet("allow_conversation");
                std::set<std::string> blocked = parseSet("blocked");
                std::map<std::string, uint64_t> declined;
                if (const Value *dr = pp->get("declined_requests")) {
                    if (dr->isObject()) {
                        for (const auto &kv : dr->object) {
                            if (!kv.second.isNumber())
                                continue;
                            std::string pk = kv.first;
                            std::transform(pk.begin(), pk.end(), pk.begin(),
                                           [](unsigned char c) {
                                               return static_cast<char>(std::tolower(c));
                                           });
                            if (looksLikeHex(pk, 64))
                                declined[pk] = static_cast<uint64_t>(std::max<long long>(
                                    0, static_cast<long long>(kv.second.number)));
                        }
                    }
                }
                std::set<std::string> changed_blocked;
                {
                    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
                    for (const std::string &pk : blocked)
                        if (!m_blocked_peers.count(pk))
                            changed_blocked.insert(pk);
                    for (const std::string &pk : m_blocked_peers)
                        if (!blocked.count(pk))
                            changed_blocked.insert(pk);
                    m_message_policy = mp;
                    m_comment_policy = cp;
                    m_allow_conversation = std::move(allow);
                    m_blocked_peers = std::move(blocked);
                    m_declined_requests = std::move(declined);
                    m_peer_policy_updated_at = static_cast<uint64_t>(
                        std::max<long long>(0, pp->getInt("updated_at", 0)));
                    savePeerPolicyLocked();
                }
                for (const std::string &pk : changed_blocked)
                    recordSignedUserBan(pk, blocked.count(pk) != 0, m_daemon);
                addActivity("policy", "Peer policy synced from linked device");
            }
        }
    }
    if (const Value *fr = root.get("follow_records")) {
        if (fr->isArray() && m_catalog) {
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            for (const Value &fv : fr->array) {
                std::string raw;
                if (fv.isString())
                    raw = fv.string;
                else if (fv.isObject())
                    raw = fv.getString("raw", "");
                if (raw.empty())
                    continue;
                bool changed = false;
                std::string ferr;
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                (void)m_catalog->applyFollowRecordEnvelope(raw, now, changed,
                                                           nullptr, ferr);
            }
        }
    }
    if (const Value *cb = root.get("channel_blocks")) {
        if (cb->isArray() && m_catalog) {
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            for (const Value &cv : cb->array) {
                if (!cv.isString() || cv.string.empty())
                    continue;
                bool changed = false;
                std::string berr;
                (void)m_catalog->applyChannelBlockEnvelope(cv.string, now,
                                                           changed, nullptr,
                                                           berr);
            }
        }
    }
    if (const Value *ch = root.get("channels")) {
        if (ch->isObject()) {
            if (const Value *subs = ch->get("subscriptions")) {
                if (subs->isArray()) {
                    std::map<std::string, ChannelSubscription> parsed;
                    for (const Value &sv : subs->array) {
                        if (!sv.isObject())
                            continue;
                        ChannelSubscription sub;
                        sub.tag = peeria::hashtags::canonicalize(sv.getString("tag", ""));
                        if (!peeria::hashtags::isValidCanonical(sub.tag))
                            continue;
                        sub.added_at = static_cast<uint64_t>(
                            std::max<long long>(0, sv.getInt("added_at", 0)));
                        sub.last_seen = static_cast<uint64_t>(
                            std::max<long long>(0, sv.getInt("last_seen", 0)));
                        sub.last_sync_at = static_cast<uint64_t>(
                            std::max<long long>(0, sv.getInt("last_sync_at", 0)));
                        sub.include_in_main_feed =
                            sv.getBool("include_in_main_feed", false);
                        sub.muted = sv.getBool("muted", false);
                        sub.push_enabled = sv.getBool("push", false);
                        const long long lim = sv.getInt("cache_limit", 200);
                        sub.cache_limit = static_cast<uint32_t>(
                            std::min<long long>(2000, std::max<long long>(10, lim)));
                        if (const Value *src = sv.get("sources")) {
                            if (src->isObject()) {
                                std::string raw = peeria::json::serialize(*src);
                                if (!raw.empty() && raw.size() <= 16384)
                                    sub.sources_json = raw;
                            }
                        }
                        parsed[sub.tag] = sub;
                    }
                    std::lock_guard<std::mutex> lock(m_channels_mutex);
                    m_channel_subscriptions = std::move(parsed);
                    saveChannelSubscriptionsLocked();
                }
            }
        }
    }
    if (ai_sync_changed) {
        addActivity("settings", "AI settings/history synced from linked device");
        sendOwnStateSync();
    }
    addActivity("sync", "Synced encrypted state from linked device");
}

bool Node::handleSyncEnvelope(const std::string &author_hex,
                              const std::string &sealed_payload)
{
    if (!m_daemon || m_cfg.companion_enabled) return false;
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    if (!identity) return false;
    if (lower(author_hex) != hexOf(identity, 32))
        return false;
    if (sealed_payload.empty()) return false;
    uint8_t *plain = nullptr;
    size_t plain_len = 0;
    if (p2pp_daemon_open_device_sealed(
            m_daemon,
            reinterpret_cast<const uint8_t *>(sealed_payload.data()),
            sealed_payload.size(), &plain, &plain_len) != 0)
        return false;
    std::string json(reinterpret_cast<const char *>(plain), plain_len);
    free(plain);
    Value wrapper;
    if (peeria::json::parse(json, wrapper) && wrapper.isObject() &&
        wrapper.getInt("sync_chunk", 0) == 1) {
        const std::string id = wrapper.getString("id", "");
        const int part = static_cast<int>(wrapper.getInt("part", -1));
        const int parts = static_cast<int>(wrapper.getInt("parts", 0));
        const std::string data = wrapper.getString("data", "");
        if (id.empty() || id.size() > 64 || parts < 1 || parts > 64 ||
            part < 0 || part >= parts || data.empty())
            return false;
        std::string encoded;
        {
            std::lock_guard<std::mutex> lock(m_sync_mutex);
            if (m_sync_chunks.size() > 16)
                m_sync_chunks.clear();
            auto &vec = m_sync_chunks[id];
            if (vec.size() < static_cast<size_t>(parts))
                vec.resize(static_cast<size_t>(parts));
            vec[static_cast<size_t>(part)] = data;
            bool complete = true;
            for (size_t i = 0; i < vec.size(); i++) {
                if (vec[i].empty()) {
                    complete = false;
                    break;
                }
            }
            if (!complete)
                return true;
            for (const std::string &chunk : vec)
                encoded += chunk;
            m_sync_chunks.erase(id);
        }
        uint8_t *decoded = nullptr;
        size_t decoded_len = 0;
        if (p2pp_base64url_decode(encoded.c_str(), &decoded, &decoded_len) != 0)
            return false;
        std::string full(reinterpret_cast<const char *>(decoded), decoded_len);
        free(decoded);
        applySyncStateJson(full);
        return true;
    }
    applySyncStateJson(json);
    return true;
}

bool Node::handleProfileEnvelope(const std::string &author_hex,
                                 const std::string &payload)
{
    if (!m_daemon || m_cfg.companion_enabled) return false;
    const std::string author = lower(author_hex);
    Value obj;
    if (!peeria::json::parse(payload, obj) || !obj.isObject()) return false;
    if (obj.getInt("peeria_profile", 0) != 1) return false;
    const std::string name = sanitizeProfileName(obj.getString("name", ""));
    if (name.empty()) return false;
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    const std::string own_identity = identity ? hexOf(identity, 32) : "";
    if (author == own_identity) {
        p2pp_daemon_set_profile_name(m_daemon, name.c_str());
        {
            std::lock_guard<std::mutex> lock(m_sync_mutex);
            m_contact_profile_names[author] = name;
            m_profile_signed = true;
        }
        writeTextFile(m_cfg.data_dir + "/profile_signed", "1\n");
        if (p2pp_daemon_has_root_key(m_daemon) && !m_cfg.companion_enabled)
            m_profile_republish_pending.store(true);
        addActivity("profile", "Profile updated by linked device");
        sendOwnStateSync();
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        m_contact_profile_names[author] = name;
    }
    addActivity("profile", "Contact profile updated: " + author.substr(0, 8));
    return true;
}

void Node::broadcastProfileEnvelope(const std::string &name)
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    const std::string clean = sanitizeProfileName(name);
    if (clean.empty()) return;
    const std::string payload =
        "{\"peeria_profile\":1,\"name\":" + quote(clean) +
        ",\"updated_at\":" + std::to_string(nowUnix()) + "}";
    callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) return;
        const std::string identity_hex = hexOf(identity, 32);
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0)
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, "profile", identity_hex, cert_token, payload);
        if (wire.empty()) return;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            count = 0;
        std::set<std::string> targets;
        for (int i = 0; i < count; i++)
            targets.insert(hexOf(contacts[i].pk, 32));
        targets.insert(identity_hex);
        for (const std::string &pk_hex : targets) {
            uint8_t pk[32];
            if (!parseHex(pk_hex, pk, 32)) continue;
            p2pp_send_message(d, pk, wire.data(), wire.size());
        }
    }, 10000);
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        m_contact_profile_names[m_identity_pk_hex] = clean;
        m_profile_signed = true;
    }
    writeTextFile(m_cfg.data_dir + "/profile_signed", "1\n");
}

void Node::broadcastOwnDirectory()
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    std::string own_dir;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        own_dir = m_own_directory_raw;
    }
    if (own_dir.empty()) return;
    callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) return;
        const std::string identity_hex = hexOf(identity, 32);
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0)
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, "directory", identity_hex, cert_token, own_dir);
        if (wire.empty()) return;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            count = 0;
        std::set<std::string> targets;
        for (int i = 0; i < count; i++)
            targets.insert(hexOf(contacts[i].pk, 32));
        targets.insert(identity_hex);
        for (const std::string &pk_hex : targets) {
            uint8_t pk[32];
            if (!parseHex(pk_hex, pk, 32)) continue;
            p2pp_send_message(d, pk, wire.data(), wire.size());
        }
    }, 10000);
}

bool Node::handleWitnessEnvelope(const std::string &author_hex,
                                 const std::string &witness_token)
{
    if (!m_daemon || !p2pp_daemon_has_root_key(m_daemon))
        return false;
    const std::string author = lower(author_hex);
    uint8_t author_pk[32];
    if (!looksLikeHex(author, 64) || !parseHex(author, author_pk, 32))
        return false;
    std::string last_rotation;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        if (m_root_chain_tokens.empty()) return false;
        last_rotation = m_root_chain_tokens.back();
    }
    p2pp_root_rotation_t rotation;
    p2pp_rotation_witness_t witness;
    if (p2pp_root_rotation_from_token(last_rotation.c_str(), &rotation) != 0 ||
        p2pp_rotation_witness_from_token(witness_token.c_str(), &witness) != 0)
        return false;
    if (memcmp(witness.witness_identity, author_pk, 32) != 0)
        return false;
    if (memcmp(witness.witness_root_pk, author_pk, 32) != 0) {
        /* Allow a rotated contact root if we have its verified directory. */
        DeviceDirectory contact_dir;
        bool have_dir = false;
        {
            std::lock_guard<std::mutex> sync_lock(m_sync_mutex);
            auto it = m_contact_directories.find(author);
            if (it != m_contact_directories.end()) {
                contact_dir = it->second;
                have_dir = true;
            }
        }
        uint8_t witness_root[32];
        if (!have_dir || !parseHex(contact_dir.root_pk_hex, witness_root, 32) ||
            memcmp(witness_root, witness.witness_root_pk, 32) != 0)
            return false;
    }
    const char *reason = nullptr;
    if (!p2pp_rotation_witness_verify(&witness, &rotation, nowUnix(),
                                      P2PP_CLOCK_SKEW_SECONDS, &reason))
        return false;
    std::lock_guard<std::mutex> lock(m_sync_mutex);
    if (std::find(m_received_witnesses.begin(), m_received_witnesses.end(),
                  witness_token) == m_received_witnesses.end())
        m_received_witnesses.push_back(witness_token);
    return true;
}

bool Node::handleDirectoryEnvelope(const std::string &author_hex,
                                   const std::string &directory_raw)
{
    if (!m_daemon || m_cfg.companion_enabled) return false;
    const std::string author = lower(author_hex);
    std::string error;
    if (!ingestContactDirectory(author, directory_raw, error)) {
        P2PP_WARN("directory sync from %s rejected: %s",
                  author.substr(0, 8).c_str(), error.c_str());
        if (error.find("fork") != std::string::npos)
            addActivity("warning", "Fork detected in directory for " +
                                       author.substr(0, 8) + ": " + error);
        return false;
    }
    addActivity("sync", "Synced device directory from " + author.substr(0, 8));
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    if (!identity) return true;
    const std::string own_identity = hexOf(identity, 32);
    const bool has_root = p2pp_daemon_has_root_key(m_daemon) != 0;
    if (author == own_identity) {
        if (!has_root)
            sendSyncToOwnDevices(directory_raw, true);
        return true;
    }
    DeviceDirectory dir;
    if (!verifyDeviceDirectoryJson(directory_raw, author, dir, error))
        return true;
    resolveContactDevices(author, dir);
    if (!has_root) return true;
    if (!dir.root_chain_tokens.empty()) {
        char witness_token[1024] = {0};
        if (p2pp_daemon_create_rotation_witness(
                m_daemon, dir.root_chain_tokens.back().c_str(), nowUnix(),
                witness_token, sizeof(witness_token)) == 0) {
            char cert_token[1024] = {0};
            if (p2pp_daemon_get_device_cert_token(m_daemon, cert_token,
                                                  sizeof(cert_token)) == 0) {
                const std::string wire = buildSignedEnvelopeJson(
                    m_daemon, "witness", own_identity, cert_token,
                    witness_token);
                uint8_t author_pk[32];
                if (!wire.empty() && parseHex(author, author_pk, 32)) {
                    p2pp_send_message(m_daemon, author_pk, wire.data(),
                                      wire.size());
                }
            }
        }
    }
    return true;
}

void Node::onContactOnline(const uint8_t *pk, const uint8_t *device_pk,
                           bool has_device_pk)
{
    if (!m_daemon || !pk) return;
    sendCatalogHello(m_daemon, pk);
    sendContentAvailability(m_daemon, pk);
    if (m_cfg.companion_enabled) return;
    const uint8_t *identity = p2pp_daemon_get_identity_pk(m_daemon);
    const uint8_t *own_device = p2pp_daemon_get_device_pk(m_daemon);
    if (!identity || !own_device) return;
    const std::string pk_hex = hexOf(pk, 32);
    const std::string own_identity = hexOf(identity, 32);
    const std::string own_device_hex = hexOf(own_device, 32);
    std::string own_dir;
    DeviceDirectory cached;
    bool have_cached = false;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        own_dir = m_own_directory_raw;
        auto it = m_contact_directories.find(pk_hex);
        if (it != m_contact_directories.end()) {
            cached = it->second;
            have_cached = true;
        }
    }
    if (!own_dir.empty()) {
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(m_daemon, cert_token,
                                              sizeof(cert_token)) == 0) {
            std::string wire = buildSignedEnvelopeJson(m_daemon, "directory",
                                                       own_identity,
                                                       cert_token, own_dir);
            if (!wire.empty())
                p2pp_send_message(m_daemon, pk, wire.data(), wire.size());
        }
    }
    if (have_cached)
        resolveContactDevices(pk_hex, cached);
    if (!own_dir.empty() && pk_hex == own_identity && has_device_pk &&
        device_pk) {
        const std::string remote_device = hexOf(device_pk, 32);
        if (remote_device != own_device_hex) {
            if (m_has_root_key)
                sendOwnRecoveryShareToDevice(remote_device);
            sendSyncToOwnDevices(own_dir, true);
        }
    }
    /* Directional follow relationships on this connection: pull feeds we
       follow, and push our own head only to peers that follow us. */
    bool following = false;
    bool follower = false;
    {
        std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
        following = m_known_contacts.count(pk_hex) != 0;
    }
    if (m_catalog && peeria::catalog::isHex(pk_hex, 64)) {
        std::vector<std::string> edges;
        std::string eerr;
        {
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            if (m_catalog->listFollowing(own_identity, edges, eerr)) {
                for (const std::string &pk : edges) {
                    if (lower(pk) == pk_hex) {
                        following = true;
                        break;
                    }
                }
            }
            edges.clear();
            if (m_catalog->listFollowers(own_identity, edges, eerr)) {
                for (const std::string &pk : edges) {
                    if (lower(pk) == pk_hex) {
                        follower = true;
                        break;
                    }
                }
            }
        }
    }
    if (following)
        requestCatalogAuthorFeed(m_daemon, pk_hex, pk_hex);
    if (follower)
        sendOwnCatalogHeadTo(m_daemon, pk_hex);
}

void Node::pushCompanionDirectoryLocked()
{
    if (m_cfg.companion_url.empty() || m_cfg.companion_enabled)
        return;
    if (!m_has_root_key || !m_device_directory_loaded)
        return;
    std::string base = m_cfg.companion_url;
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    if (base.empty()) return;
    const std::string raw = buildDeviceDirectoryJson(m_device_directory);
    int status = 0;
    std::string response;
    if (!httpPostJson(base, m_cfg.companion_api_token,
                      "/api/companion/directory", raw, status, response) ||
        status != 200) {
        P2PP_WARN("companion directory update failed (HTTP %d)", status);
        return;
    }
    Value body;
    if (!peeria::json::parse(response, body) || !body.isObject())
        return;
    const std::string witness = body.getString("witness", "");
    if (!witness.empty()) {
        std::string werr;
        if (!storeWitnessTokenLocked(witness, werr)) {
            P2PP_WARN("companion witness rejected: %s", werr.c_str());
        } else {
            addActivity("companion", "Companion directory and rotation witness updated");
        }
    } else {
        addActivity("companion", "Device directory uploaded to companion (rev " +
                                     std::to_string(m_device_directory.revision) + ")");
    }
}
