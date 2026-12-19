#include "node.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

#include "companion.h"
#include "json.h"
#include "mailbox.h"
#include "media.h"

extern "C" {
#include "p2pp/log.h"
#include "p2pp/bt_metadata.h"
#include "p2pp/identity.h"
}

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.1.0"
#endif

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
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

std::string toHexString(const std::string &raw)
{
    return toHex(reinterpret_cast<const uint8_t *>(raw.data()), raw.size());
}

bool fromHexString(const std::string &hex, std::string &raw)
{
    if (hex.size() % 2 != 0)
        return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    raw.clear();
    raw.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        raw.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string boundedString(const char *buf, size_t max_len)
{
    if (!buf)
        return std::string();
    size_t n = 0;
    while (n < max_len && buf[n] != '\0')
        ++n;
    return std::string(buf, n);
}

bool parseHexBytes(const std::string &hex, uint8_t *out, size_t bytes)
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

std::string urlEncode(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

bool isSafeMirrorName(const std::string &name)
{
    if (name.empty() || name.size() > 200 || name[0] == '.')
        return false;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20 || c == 0x7f)
            return false;
    }
    return name != "." && name != "..";
}

bool isSafeMirrorId(const std::string &id)
{
    if (id.empty() || id.size() > 128 || id[0] == '.')
        return false;
    for (unsigned char c : id) {
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
            return false;
    }
    return id.find("..") == std::string::npos;
}

bool regularFileExists(const std::string &path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

bool writeMirrorFile(const std::string &path, const std::string &data,
                     std::string &error)
{
    std::error_code ec;
    std::filesystem::path p(path);
    std::filesystem::create_directories(p.parent_path(), ec);
    if (ec) {
        error = "cannot create mirror directory: " + ec.message();
        return false;
    }
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            error = "cannot write mirror file: " + path;
            return false;
        }
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) {
            error = "cannot write mirror file: " + path;
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        error = "cannot finalize mirror file: " + ec.message();
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace

Node::Node(const ServerConfig &cfg)
    : m_cfg(cfg),
      m_backup_all(cfg.companion_enabled ? false : cfg.backup_all),
      m_mirror_quota_bytes(static_cast<uint64_t>(cfg.mirror_quota_mb) * 1024ULL * 1024ULL),
      m_mailbox(std::make_unique<Mailbox>(cfg)) {
    m_cache_quota_bytes = static_cast<uint64_t>(cfg.cache_quota_mb) * 1024ULL * 1024ULL;
}

Node::~Node()
{
    stop();
    join();
}

std::string Node::identityPkHex() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_identity_pk_hex;
}

void Node::taskTrampoline(void *userdata)
{
    auto *holder = static_cast<std::shared_ptr<Task> *>(userdata);
    std::shared_ptr<Task> task = *holder;
    delete holder;
    task->fn();
    {
        std::lock_guard<std::mutex> lock(task->mutex);
        task->done = true;
    }
    task->cv.notify_all();
}

bool Node::callSync(const std::function<void(p2pp_daemon_t *)> &fn, int timeout_ms)
{
    if (!m_daemon || m_finished.load())
        return false;

    auto task = std::make_shared<Task>();
    p2pp_daemon_t *daemon = m_daemon;
    task->fn = [daemon, fn]() { fn(daemon); };
    auto *holder = new std::shared_ptr<Task>(task);
    if (p2pp_daemon_post(daemon, &Node::taskTrampoline, holder) != 0) {
        delete holder;
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(task->mutex);
    while (!task->done && !m_finished.load()) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        const auto step = std::min<long long>(remaining, 100);
        task->cv.wait_for(lock, std::chrono::milliseconds(step),
                          [&]() { return task->done || m_finished.load(); });
    }
    return task->done;
}

bool Node::start(std::string &error)
{
    std::error_code ec;
    std::filesystem::create_directories(m_cfg.data_dir, ec);
    if (ec) {
        error = "cannot create data directory " + m_cfg.data_dir + ": " + ec.message();
        return false;
    }

    loadMessages();
    loadPostStats();

    m_catalog = std::make_unique<peeria::catalog::CatalogStore>(
        m_cfg.data_dir + "/catalog.db");
    if (!m_catalog->ok()) {
        error = "cannot open catalog database: " + m_catalog->error();
        m_catalog.reset();
        return false;
    }
    m_catalog_sync = std::make_unique<peeria::catalog::CatalogSyncSession>(
        *m_catalog);

    p2pp_config_t *def = p2pp_config_default();
    if (!def) {
        error = "failed to allocate daemon config";
        return false;
    }
    p2pp_config_t pc = *def;
    std::free(def);

    const std::string db_path = m_cfg.data_dir + "/state.db";
    const std::string log_path = m_cfg.data_dir + "/peeria.log";
    std::snprintf(pc.data_dir, sizeof(pc.data_dir), "%s", m_cfg.data_dir.c_str());
    std::snprintf(pc.db_path, sizeof(pc.db_path), "%s", db_path.c_str());
    std::snprintf(pc.log_file, sizeof(pc.log_file), "%s", log_path.c_str());
    pc.listen_port = m_cfg.listen_port;
    pc.dht_port = m_cfg.dht_port;
    pc.log_level = m_cfg.log_level;
    pc.skip_upnp = m_cfg.skip_upnp ? 1 : 0;
    pc.skip_lan_discovery = m_cfg.lan_discovery ? 0 : 1;
    if (!m_cfg.advertise_addrs.empty())
        std::snprintf(pc.advertise_addrs, sizeof(pc.advertise_addrs), "%s",
                      m_cfg.advertise_addrs.c_str());

    m_daemon = p2pp_daemon_create(&pc);
    if (!m_daemon) {
        error = "failed to create Peeria core daemon";
        return false;
    }

    const uint8_t *pk = p2pp_daemon_get_identity_pk(m_daemon);
    if (pk) {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_identity_pk_hex = toHex(pk, 32);
    }
    {
        const uint8_t *root = p2pp_daemon_get_root_pk(m_daemon);
        if (root)
            m_root_pk_hex = toHex(root, 32);
        const uint8_t *dev = p2pp_daemon_get_device_pk(m_daemon);
        if (dev)
            m_device_pk_hex = toHex(dev, 32);
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(m_daemon, cert_token,
                                              sizeof(cert_token)) == 0)
            m_device_cert_token = cert_token;
        m_delegated_device = p2pp_daemon_is_delegated_device(m_daemon) != 0;
        m_root_chain_tokens.clear();
        const size_t chain_count = p2pp_daemon_root_chain_count(m_daemon);
        for (size_t i = 0; i < chain_count; i++) {
            char tok[1024] = {0};
            if (p2pp_daemon_root_chain_token(m_daemon, i, tok, sizeof(tok)) == 0)
                m_root_chain_tokens.emplace_back(tok);
        }
    }
    m_lastProfileSeq.store(static_cast<uint64_t>(std::time(nullptr)));
    p2pp_daemon_set_event_cb(m_daemon, &Node::eventCallback, this);

    loadAutoShare();
    int legacy_auto_enabled = 0;
    int legacy_auto_recursive = 0;
    std::string legacy_auto_folder;

    m_running.store(true);
    m_finished.store(false);
    m_result.store(0);
    m_thread = std::thread(&Node::threadMain, this);

    /* Apply startup configuration on the daemon thread. */
    bool startup_ok = false;
    callSync([&](p2pp_daemon_t *d) {
        if (!m_cfg.name.empty()) {
            p2pp_daemon_set_profile_name(d, m_cfg.name.c_str());
        } else {
            const char *cur = p2pp_daemon_get_profile_name(d);
            if (!cur || !cur[0])
                p2pp_daemon_set_profile_name(d, "Peeria Node");
        }
        {
            int cur_en = 0, cur_rec = 0;
            char cur_folder[1024] = {0};
            if (p2pp_daemon_get_auto_share(d, &cur_en, cur_folder,
                                           sizeof(cur_folder), &cur_rec) == 0) {
                legacy_auto_enabled = cur_en;
                legacy_auto_recursive = cur_rec;
                legacy_auto_folder = cur_folder;
            }
            /* Retire legacy core torrent auto-share; server publishes signed
               catalog collections + feed posts instead. */
            p2pp_daemon_set_auto_share(d, 0, "", 0);
        }
        if (m_cfg.companion_enabled) {
            /* Companion nodes mirror only signed posts from their paired
               parent: disable general auto-share/backup-all/auto-download. */
            p2pp_contact_t contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i)
                    p2pp_daemon_set_contact_auto_download(d, contacts[i].pk, 0);
            }
        } else {
            if (m_cfg.backup_all) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i)
                        p2pp_daemon_set_contact_auto_download(d, contacts[i].pk, 1);
                }
            }
        }
        startup_ok = true;
    }, 30000);

    if (!startup_ok) {
        error = "daemon failed to start (check ports " +
                std::to_string(m_cfg.listen_port) + "/" +
                std::to_string(m_cfg.dht_port) + " and " + log_path + ")";
        stop();
        join();
        return false;
    }

    {
        std::lock_guard<std::mutex> alock(m_auto_share_mutex);
        if (m_cfg.companion_enabled) {
            m_auto_share_enabled = false;
            m_auto_share_folder.clear();
            m_auto_share_recursive = false;
        } else {
            if (!m_auto_share_loaded && legacy_auto_enabled) {
                m_auto_share_enabled = true;
                m_auto_share_folder = legacy_auto_folder;
                m_auto_share_recursive = legacy_auto_recursive != 0;
                m_auto_share_loaded = true;
            }
            if (!m_cfg.auto_share.empty()) {
                m_auto_share_enabled = true;
                m_auto_share_folder = m_cfg.auto_share;
                m_auto_share_recursive = m_cfg.auto_share_recursive;
                m_auto_share_loaded = true;
            }
        }
    }
    saveAutoShare();

    {
        std::string device_error;
        if (!initDeviceState(device_error))
            P2PP_WARN("device directory initialization failed: %s",
                      device_error.c_str());
    }
    loadPins();
    {
        std::ifstream qf(m_cfg.data_dir + "/cache_quota_mb");
        int quota = -1;
        if (qf >> quota && quota >= 0) {
            std::lock_guard<std::mutex> lock(m_pins_mutex);
            if (m_cache_quota_bytes == 0)
                m_cache_quota_bytes = static_cast<uint64_t>(quota) * 1024ULL * 1024ULL;
        }
    }
    {
        std::ifstream pf(m_cfg.data_dir + "/profile_signed");
        if (pf && pf.peek() != std::ifstream::traits_type::eof())
            m_profile_signed = true;
    }
    {
        std::ifstream ef(m_cfg.data_dir + "/profile_entry_id");
        if (ef)
            std::getline(ef, m_profile_entry_id);
        if (!m_profile_entry_id.empty())
            m_profile_signed = true;
    }

    if (m_cfg.publish_profile) {
        std::string entry_id, err;
        if (!publishProfile(entry_id, err))
            addActivity("error", "Startup profile publish failed: " + err);
    }

    m_companion = std::make_unique<Companion>(m_cfg, identityPkHex());
    if (!m_companion->start(error)) {
        stop();
        join();
        m_companion.reset();
        return false;
    }
    if (m_cfg.companion_enabled) {
        addActivity("companion", "Companion gateway enabled");
        {
            std::lock_guard<std::mutex> lock(m_mirror_mutex);
            loadMirrorLocked();
        }
        ensureMirrorSeeded();
        applyCompanionPostFilter();
        if (m_cfg.backup_all)
            addActivity("companion", "Companion mode: backup-all disabled");
    }

    loadWorkers();
    m_content_stop.store(false);
    m_content_thread = std::thread(&Node::contentMaintenanceLoop, this);
    scanAutoShareFolder();
    addActivity("system", "Peeria Node started");
    return true;
}

void Node::threadMain()
{
    int rc = p2pp_daemon_run(m_daemon);
    m_result.store(rc);
    m_running.store(false);
    m_finished.store(true);
}

void Node::stop()
{
    m_content_stop.store(true);
    m_content_cv.notify_all();
    if (m_companion)
        m_companion->stop();
    if (m_daemon && !m_finished.load())
        p2pp_daemon_stop(m_daemon);
}

std::string Node::companionStatusJson()
{
    if (!m_companion)
        return std::string("{\"enabled\":false,\"paired\":false}");
    return m_companion->statusJson();
}

std::string Node::companionParentPk() const
{
    if (!m_companion)
        return std::string();
    return m_companion->parentPkHex();
}

bool Node::companionPairStart(std::string &response_json, std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    return m_companion->pairStart(response_json, error);
}

bool Node::companionCompletePairing(const peeria::json::Value &body,
                                    std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    bool ok = m_companion->completePairing(body, error);
    if (ok) {
        addActivity("companion", "Parent paired for SSH gateway");
        applyCompanionPostFilter();
        if (m_mailbox)
            m_mailbox->clear();
        resetCompanionPresence();
        {
            std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
            clearCompanionDirectoryLocked();
        }
    }
    return ok;
}

bool Node::companionUnpair(std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    bool ok = m_companion->unpair(error);
    if (ok) {
        addActivity("companion", "Parent unpaired; tunnel access revoked");
        applyCompanionPostFilter();
        if (m_mailbox)
            m_mailbox->clear();
        resetCompanionPresence();
        {
            std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
            clearCompanionDirectoryLocked();
        }
    }
    return ok;
}

bool Node::companionControlVerify(const std::string &method, const std::string &path,
                                  const std::string &timestamp, const std::string &nonce,
                                  const std::string &signature, const std::string &body,
                                  const std::string &device_cert_token,
                                  const std::string &root_chain_csv,
                                  std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    if (!device_cert_token.empty()) {
        std::string dir_error;
        if (companionDirectoryRejectsCert(device_cert_token, dir_error)) {
            error = dir_error.empty() ? "device certificate rejected"
                                      : dir_error;
            return false;
        }
    }
    if (!m_companion->verifyControlRequest(method, path, timestamp, nonce,
                                           signature, body,
                                           device_cert_token, root_chain_csv,
                                           error))
        return false;
    std::lock_guard<std::mutex> lock(m_presence_mutex);
    m_parent_last_seen = static_cast<uint64_t>(std::time(nullptr));
    return true;
}

void Node::companionRecordHeartbeat()
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(m_presence_mutex);
    m_parent_last_seen = now;
    m_parent_last_heartbeat = now;
}

void Node::resetCompanionPresence()
{
    std::lock_guard<std::mutex> lock(m_presence_mutex);
    m_parent_last_seen = 0;
    m_parent_last_heartbeat = 0;
}

bool Node::companionRevokeDevice(const std::string &key_or_fingerprint,
                                 bool &removed, std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    bool ok = m_companion->revokeDeviceKey(key_or_fingerprint, removed, error);
    if (ok && removed)
        addActivity("companion", "Parent device SSH key revoked");
    return ok;
}

std::string Node::companionPresenceJson()
{
    std::lock_guard<std::mutex> lock(m_presence_mutex);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const bool online = m_parent_last_seen > 0 &&
                        now <= m_parent_last_seen + 90;
    std::ostringstream out;
    out << "{\"online\":" << (online ? "true" : "false")
        << ",\"last_seen\":" << m_parent_last_seen
        << ",\"last_heartbeat\":" << m_parent_last_heartbeat
        << ",\"heartbeat_interval\":30"
        << ",\"timeout_seconds\":90}";
    return out.str();
}

std::string Node::mailboxStatusJson()
{
    if (!m_mailbox)
        return std::string("{\"count\":0}");
    return m_mailbox->statusJson();
}

std::string Node::mailboxPollJson(size_t limit)
{
    if (!m_mailbox)
        return std::string("{\"items\":[],\"count\":0}");
    return m_mailbox->pollJson(limit);
}

bool Node::mailboxAck(const std::vector<std::string> &ids, size_t &acked)
{
    if (!m_mailbox) {
        acked = 0;
        return false;
    }
    return m_mailbox->ack(ids, acked);
}

void Node::enqueueMailbox(const std::string &kind, const std::string &payload,
                          const std::string &dedupe_key)
{
    if (!m_mailbox || !m_companion || !m_cfg.companion_enabled)
        return;
    const std::string parent_pk = m_companion->parentPkHex();
    if (parent_pk.empty() || !m_companion->hasCapability("mailbox"))
        return;
    std::vector<MailboxDeviceKey> device_keys;
    {
        std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
        std::string ignored;
        loadCompanionDirectoryLocked(ignored);
        if (m_companion_directory_loaded) {
            for (const DeviceDirectoryEntry &e : m_companion_directory.devices) {
                if (e.revoked) continue;
                p2pp_device_cert_t cert;
                if (p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) != 0)
                    continue;
                MailboxDeviceKey dk;
                dk.device_pk_hex = toHex(cert.device_pk, 32);
                dk.enc_pk_hex = toHex(cert.enc_pk, 32);
                device_keys.push_back(std::move(dk));
            }
        }
    }
    std::string error;
    if (!m_mailbox->enqueue(parent_pk, kind, payload, dedupe_key,
                            device_keys, error)) {
        P2PP_WARN("mailbox: enqueue failed: %s", error.c_str());
    }
}

/* ---- Parent-only companion mirror store -------------------------------- */

std::string Node::mirrorDir() const
{
    return m_cfg.data_dir + "/companion/mirror";
}

std::string Node::mirrorPostsDir() const
{
    return mirrorDir() + "/posts";
}

std::string Node::mirrorMediaDir() const
{
    return mirrorDir() + "/media";
}

std::string Node::mirrorPostPath(const std::string &id) const
{
    return mirrorPostsDir() + "/peeria-post-" + id + ".json";
}

std::string Node::mirrorMediaPath(const std::string &infohash,
                                  const std::string &name) const
{
    return mirrorMediaDir() + "/" + infohash + "/" + name;
}

bool Node::loadMirrorLocked()
{
    m_mirror_posts.clear();
    m_mirror_media.clear();
    m_mirror_loaded = true;
    std::ifstream f(mirrorDir() + "/mirror.json");
    if (!f)
        return true;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return false;
    const peeria::json::Value *media = root.get("media");
    if (media && media->isObject()) {
        for (const auto &kv : media->object) {
            if (!kv.second.isObject())
                continue;
            const std::string ih = kv.first;
            if (!looksLikeHex(ih, 40))
                continue;
            const std::string name = kv.second.getString("name", "");
            if (!isSafeMirrorName(name))
                continue;
            const std::string path = mirrorMediaPath(ih, name);
            if (!regularFileExists(path))
                continue;
            MirrorMediaRecord rec;
            rec.infohash = ih;
            rec.name = name;
            rec.size = static_cast<uint64_t>(kv.second.getInt("size", 0));
            rec.added_at = static_cast<uint64_t>(kv.second.getInt("added_at", 0));
            m_mirror_media[ih] = rec;
        }
    }
    const peeria::json::Value *posts = root.get("posts");
    if (posts && posts->isObject()) {
        for (const auto &kv : posts->object) {
            if (!kv.second.isObject())
                continue;
            const std::string id = kv.first;
            if (!isSafeMirrorId(id))
                continue;
            const std::string path = mirrorPostPath(id);
            if (!regularFileExists(path))
                continue;
            MirrorPostRecord rec;
            rec.id = id;
            rec.infohash = kv.second.getString("infohash", "");
            rec.author_pk = kv.second.getString("author_pk", "");
            rec.timestamp = static_cast<uint64_t>(kv.second.getInt("timestamp", 0));
            rec.size = static_cast<uint64_t>(kv.second.getInt("size", 0));
            const peeria::json::Value *marr = kv.second.get("media");
            if (marr && marr->isArray()) {
                for (const auto &mv : marr->array) {
                    if (mv.isString() && looksLikeHex(mv.string, 40))
                        rec.media_ihs.push_back(mv.string);
                }
            }
            m_mirror_posts[id] = std::move(rec);
        }
    }
    return true;
}

void Node::saveMirrorLocked() const
{
    std::error_code ec;
    std::filesystem::create_directories(mirrorDir(), ec);
    std::ostringstream out;
    out << "{\"posts\":{";
    bool first = true;
    for (const auto &kv : m_mirror_posts) {
        if (!first) out << ",";
        first = false;
        const MirrorPostRecord &p = kv.second;
        out << peeria::json::quote(p.id) << ":{\"infohash\":"
            << peeria::json::quote(p.infohash)
            << ",\"author_pk\":" << peeria::json::quote(p.author_pk)
            << ",\"timestamp\":" << p.timestamp
            << ",\"size\":" << p.size << ",\"media\":[";
        bool mfirst = true;
        for (const std::string &ih : p.media_ihs) {
            if (!mfirst) out << ",";
            mfirst = false;
            out << peeria::json::quote(ih);
        }
        out << "]}";
    }
    out << "},\"media\":{";
    first = true;
    for (const auto &kv : m_mirror_media) {
        if (!first) out << ",";
        first = false;
        const MirrorMediaRecord &m = kv.second;
        out << peeria::json::quote(m.infohash) << ":{\"name\":"
            << peeria::json::quote(m.name)
            << ",\"size\":" << m.size
            << ",\"added_at\":" << m.added_at << "}";
    }
    out << "}}\n";
    std::string err;
    writeMirrorFile(mirrorDir() + "/mirror.json", out.str(), err);
}

uint64_t Node::mirrorUsedBytesLocked() const
{
    uint64_t total = 0;
    for (const auto &kv : m_mirror_posts)
        total += kv.second.size;
    for (const auto &kv : m_mirror_media)
        total += kv.second.size;
    return total;
}

bool Node::mirrorParentAllowedLocked(std::string &parent_pk, std::string &error) const
{
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    parent_pk = m_companion->parentPkHex();
    if (parent_pk.empty()) {
        error = "companion node is not paired with a parent";
        return false;
    }
    if (!m_companion->hasCapability("mirror")) {
        error = "paired parent grant does not include the mirror capability";
        return false;
    }
    return true;
}

void Node::ensureMirrorSeeded()
{
    struct SeedItem {
        std::string infohash;
        std::string path;
        std::string name;
    };
    std::vector<SeedItem> items;
    {
        std::lock_guard<std::mutex> lock(m_mirror_mutex);
        for (const auto &kv : m_mirror_media) {
            const MirrorMediaRecord &m = kv.second;
            std::string path = mirrorMediaPath(m.infohash, m.name);
            if (regularFileExists(path))
                items.push_back({m.infohash, path, m.name});
        }
        for (const auto &kv : m_mirror_posts) {
            const MirrorPostRecord &p = kv.second;
            std::string path = mirrorPostPath(p.id);
            if (regularFileExists(path))
                items.push_back({p.infohash, path, "peeria-post-" + p.id + ".json"});
        }
    }
    if (items.empty())
        return;
    callSync([&](p2pp_daemon_t *d) {
        std::set<std::string> active;
        p2pp_torrent_info_t tors[128];
        int count = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &count) == 0) {
            for (int i = 0; i < count; ++i)
                if (tors[i].active)
                    active.insert(toHex(tors[i].infohash, 20));
        }
        for (const SeedItem &item : items) {
            if (active.count(item.infohash))
                continue;
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, item.path.c_str(), item.name.c_str(),
                                    magnet, sizeof(magnet)) != 0)
                P2PP_WARN("mirror: failed to re-seed %s", item.path.c_str());
        }
    }, 30000);
}

void Node::applyCompanionPostFilter()
{
    if (!m_cfg.companion_enabled) {
        callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_set_parent_post_filter(d, nullptr, 0);
        });
        return;
    }
    const std::string pk_hex = companionParentPk();
    uint8_t pk[32] = {0};
    if (looksLikeHex(pk_hex, 64))
        parseHexBytes(pk_hex, pk, 32);
    callSync([&](p2pp_daemon_t *d) {
        p2pp_daemon_set_parent_post_filter(d, pk, 1);
    });
}

std::string Node::mirrorStatusJson()
{
    const std::string parent_pk = companionParentPk();
    std::lock_guard<std::mutex> lock(m_mirror_mutex);
    std::ostringstream out;
    out << "{\"parent_pk\":" << peeria::json::quote(parent_pk)
        << ",\"quota_bytes\":" << m_mirror_quota_bytes
        << ",\"bytes_used\":" << mirrorUsedBytesLocked()
        << ",\"posts\":[";
    bool first = true;
    for (const auto &kv : m_mirror_posts) {
        if (!first) out << ",";
        first = false;
        const MirrorPostRecord &p = kv.second;
        out << "{\"id\":" << peeria::json::quote(p.id)
            << ",\"infohash\":" << peeria::json::quote(p.infohash)
            << ",\"author_pk\":" << peeria::json::quote(p.author_pk)
            << ",\"timestamp\":" << p.timestamp
            << ",\"size\":" << p.size
            << ",\"media\":[";
        bool mfirst = true;
        for (const std::string &ih : p.media_ihs) {
            if (!mfirst) out << ",";
            mfirst = false;
            out << peeria::json::quote(ih);
        }
        out << "]}";
    }
    out << "],\"media\":[";
    first = true;
    for (const auto &kv : m_mirror_media) {
        if (!first) out << ",";
        first = false;
        const MirrorMediaRecord &m = kv.second;
        out << "{\"infohash\":" << peeria::json::quote(m.infohash)
            << ",\"name\":" << peeria::json::quote(m.name)
            << ",\"size\":" << m.size
            << ",\"added_at\":" << m.added_at << "}";
    }
    out << "]}";
    return out.str();
}

bool Node::mirrorUploadMedia(const std::string &infohash, const std::string &name,
                             const std::string &data, std::string &response_fields,
                             std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mirror_mutex);
    std::string parent_pk;
    if (!mirrorParentAllowedLocked(parent_pk, error))
        return false;
    const std::string ih = lower(infohash);
    if (!looksLikeHex(ih, 40)) {
        error = "infohash must be 40 hexadecimal characters";
        return false;
    }
    if (!isSafeMirrorName(name)) {
        error = "invalid media filename";
        return false;
    }
    if (!m_mirror_loaded)
        loadMirrorLocked();

    auto existing = m_mirror_media.find(ih);
    if (existing != m_mirror_media.end()) {
        const MirrorMediaRecord &m = existing->second;
        if (regularFileExists(mirrorMediaPath(m.infohash, m.name))) {
            response_fields = "\"infohash\":" + peeria::json::quote(m.infohash) +
                              ",\"name\":" + peeria::json::quote(m.name) +
                              ",\"size\":" + std::to_string(m.size);
            return true;
        }
    }

    const uint64_t used = mirrorUsedBytesLocked();
    if (m_mirror_quota_bytes > 0 &&
        used + static_cast<uint64_t>(data.size()) > m_mirror_quota_bytes) {
        error = "mirror storage quota exceeded";
        return false;
    }

    const std::string path = mirrorMediaPath(ih, name);
    if (!writeMirrorFile(path, data, error))
        return false;

    bool seeded = false;
    std::string seed_error;
    const bool posted = callSync([&](p2pp_daemon_t *d) {
        p2pp_torrent_info_t tors[128];
        int nt = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &nt) == 0) {
            for (int i = 0; i < nt; ++i) {
                if (toHex(tors[i].infohash, 20) == ih)
                    p2pp_daemon_remove_torrent(d, tors[i].infohash, 0);
            }
        }
        char magnet[512] = {0};
        if (p2pp_torrent_create(d, path.c_str(), name.c_str(),
                                magnet, sizeof(magnet)) != 0 || !magnet[0]) {
            seed_error = "failed to seed mirrored media";
            return;
        }
        uint8_t got[20] = {0};
        char pname[256] = {0};
        if (p2pp_parse_magnet(magnet, got, pname, sizeof(pname)) != 0) {
            seed_error = "invalid media magnet generated";
            return;
        }
        const std::string got_hex = toHex(got, 20);
        if (got_hex != ih) {
            p2pp_daemon_remove_torrent(d, got, 0);
            seed_error = "uploaded media does not match infohash (got " + got_hex + ")";
            return;
        }
        seeded = true;
    }, 30000);
    if (!posted)
        seed_error = "daemon unavailable";
    if (!seeded) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        error = seed_error.empty() ? "failed to seed mirrored media" : seed_error;
        return false;
    }

    MirrorMediaRecord rec;
    rec.infohash = ih;
    rec.name = name;
    rec.size = static_cast<uint64_t>(data.size());
    rec.added_at = static_cast<uint64_t>(std::time(nullptr));
    m_mirror_media[ih] = rec;
    saveMirrorLocked();
    addActivity("mirror", "Mirrored parent media: " + name);
    response_fields = "\"infohash\":" + peeria::json::quote(ih) +
                      ",\"name\":" + peeria::json::quote(name) +
                      ",\"size\":" + std::to_string(rec.size);
    return true;
}

bool Node::mirrorUploadPost(const std::string &descriptor_raw,
                            std::string &response_fields, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mirror_mutex);
    std::string parent_pk;
    if (!mirrorParentAllowedLocked(parent_pk, error))
        return false;
    if (!m_mirror_loaded)
        loadMirrorLocked();

    ParsedPost pp;
    if (!parsePostJson(descriptor_raw, pp)) {
        error = "invalid post descriptor JSON";
        return false;
    }
    if (pp.version < 3 || pp.sig_hex.empty()) {
        error = "post descriptor must be signed v3 or v4";
        return false;
    }
    if (!verifyPostSignature(pp)) {
        error = "invalid post signature";
        return false;
    }
    if (lower(pp.author_pk_hex) != parent_pk) {
        error = "post author is not the paired parent";
        return false;
    }
    if (!pp.device_cert_token.empty()) {
        std::string cert_error;
        if (companionDirectoryRejectsCert(pp.device_cert_token, cert_error)) {
            error = cert_error.empty() ? "device certificate rejected by parent directory"
                                       : cert_error;
            return false;
        }
    }
    if (!isSafeMirrorId(pp.id)) {
        error = "invalid post id";
        return false;
    }

    std::vector<std::string> media_ihs;
    auto collect_media = [&](const std::vector<MediaRef> &refs) -> bool {
        for (const MediaRef &mr : refs) {
            const std::string ih = lower(mr.infohash);
            auto it = m_mirror_media.find(ih);
            if (it == m_mirror_media.end() ||
                !regularFileExists(mirrorMediaPath(it->second.infohash, it->second.name))) {
                error = "post references media that has not been mirrored: " + ih;
                return false;
            }
            if (std::find(media_ihs.begin(), media_ihs.end(), ih) == media_ihs.end())
                media_ihs.push_back(ih);
        }
        return true;
    };
    if (!collect_media(pp.media))
        return false;
    for (const EmbeddedPostRef &er : pp.embedded) {
        if (!collect_media(er.media))
            return false;
    }

    const std::string filename = "peeria-post-" + pp.id + ".json";
    const std::string path = mirrorPostPath(pp.id);
    auto existing = m_mirror_posts.find(pp.id);
    if (existing != m_mirror_posts.end()) {
        const std::string old_raw = readTextFileLimited(path, 512 * 1024);
        if (old_raw == descriptor_raw) {
            response_fields = "\"id\":" + peeria::json::quote(existing->second.id) +
                              ",\"infohash\":" + peeria::json::quote(existing->second.infohash) +
                              ",\"author_pk\":" + peeria::json::quote(parent_pk) +
                              ",\"size\":" + std::to_string(existing->second.size);
            return true;
        }
        error = "post already mirrored with different content; unpin it first";
        return false;
    }

    const uint64_t used = mirrorUsedBytesLocked();
    if (m_mirror_quota_bytes > 0 &&
        used + static_cast<uint64_t>(descriptor_raw.size()) > m_mirror_quota_bytes) {
        error = "mirror storage quota exceeded";
        return false;
    }

    if (!writeMirrorFile(path, descriptor_raw, error))
        return false;

    bool seeded = false;
    std::string seed_error;
    std::string descriptor_infohash;
    const bool posted = callSync([&](p2pp_daemon_t *d) {
        p2pp_torrent_info_t tors[128];
        int nt = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &nt) == 0) {
            for (int i = 0; i < nt; ++i) {
                if (filename == tors[i].name)
                    p2pp_daemon_remove_torrent(d, tors[i].infohash, 0);
            }
        }
        char magnet[512] = {0};
        if (p2pp_torrent_create(d, path.c_str(), filename.c_str(),
                                magnet, sizeof(magnet)) != 0 || !magnet[0]) {
            seed_error = "failed to seed mirrored post descriptor";
            return;
        }
        uint8_t got[20] = {0};
        char pname[256] = {0};
        if (p2pp_parse_magnet(magnet, got, pname, sizeof(pname)) != 0) {
            seed_error = "invalid post magnet generated";
            return;
        }
        descriptor_infohash = toHex(got, 20);
        seeded = true;
    }, 30000);
    if (!posted)
        seed_error = "daemon unavailable";
    if (!seeded) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        error = seed_error.empty() ? "failed to seed mirrored post" : seed_error;
        return false;
    }

    MirrorPostRecord rec;
    rec.id = pp.id;
    rec.infohash = descriptor_infohash;
    rec.author_pk = parent_pk;
    rec.timestamp = pp.timestamp;
    rec.size = static_cast<uint64_t>(descriptor_raw.size());
    rec.media_ihs = media_ihs;
    m_mirror_posts[pp.id] = rec;
    saveMirrorLocked();
    addActivity("mirror", "Mirrored parent post " + pp.id +
                         (pp.repost_of.empty() ? "" : " (re-share)"));
    response_fields = "\"id\":" + peeria::json::quote(rec.id) +
                      ",\"infohash\":" + peeria::json::quote(rec.infohash) +
                      ",\"author_pk\":" + peeria::json::quote(parent_pk) +
                      ",\"size\":" + std::to_string(rec.size);
    return true;
}

bool Node::mirrorUnpin(const std::string &post_id, const std::string &infohash,
                       bool all, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mirror_mutex);
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    if (!m_mirror_loaded)
        loadMirrorLocked();
    const std::string ih_ref = lower(infohash);

    std::vector<std::string> target_posts;
    if (all) {
        for (const auto &kv : m_mirror_posts)
            target_posts.push_back(kv.first);
    } else {
        if (!post_id.empty() && m_mirror_posts.count(post_id)) {
            target_posts.push_back(post_id);
        } else {
            for (const auto &kv : m_mirror_posts) {
                if ((!post_id.empty() && kv.second.id == post_id) ||
                    (!ih_ref.empty() && kv.second.infohash == ih_ref)) {
                    target_posts.push_back(kv.first);
                    break;
                }
            }
        }
        if (target_posts.empty()) {
            error = "mirrored post not found";
            return false;
        }
    }

    std::vector<std::string> post_ihs, post_ids;
    for (const std::string &id : target_posts) {
        auto it = m_mirror_posts.find(id);
        if (it == m_mirror_posts.end())
            continue;
        post_ihs.push_back(it->second.infohash);
        post_ids.push_back(id);
        m_mirror_posts.erase(it);
    }

    std::set<std::string> referenced;
    for (const auto &kv : m_mirror_posts)
        for (const std::string &mih : kv.second.media_ihs)
            referenced.insert(mih);

    std::vector<std::string> media_ihs, media_names;
    for (auto it = m_mirror_media.begin(); it != m_mirror_media.end();) {
        const bool remove = all || !referenced.count(it->first);
        if (remove) {
            media_ihs.push_back(it->first);
            media_names.push_back(it->second.name);
            it = m_mirror_media.erase(it);
        } else {
            ++it;
        }
    }

    if (!post_ihs.empty() || !media_ihs.empty()) {
        callSync([&](p2pp_daemon_t *d) {
            for (const std::string &ih : post_ihs) {
                uint8_t bin[20];
                if (parseHexBytes(ih, bin, 20))
                    p2pp_daemon_remove_torrent(d, bin, 1);
            }
            for (const std::string &ih : media_ihs) {
                uint8_t bin[20];
                if (parseHexBytes(ih, bin, 20))
                    p2pp_daemon_remove_torrent(d, bin, 1);
            }
        }, 30000);
    }

    std::error_code ec;
    for (const std::string &id : post_ids)
        std::filesystem::remove(mirrorPostPath(id), ec);
    for (size_t i = 0; i < media_ihs.size(); ++i) {
        std::filesystem::remove(mirrorMediaPath(media_ihs[i], media_names[i]), ec);
        std::filesystem::remove(mirrorMediaDir() + "/" + media_ihs[i], ec);
    }
    saveMirrorLocked();
    addActivity("mirror", all ? "Unpinned all mirrored parent content"
                              : "Unpinned mirrored content");
    return true;
}

void Node::join()
{
    if (m_thread.joinable())
        m_thread.join();
    if (m_content_thread.joinable())
        m_content_thread.join();
    if (m_daemon) {
        p2pp_daemon_destroy(m_daemon);
        m_daemon = nullptr;
    }
}

void Node::addActivity(const std::string &type, const std::string &text)
{
    ActivityItem item;
    item.timestamp = static_cast<uint64_t>(std::time(nullptr));
    item.type = type;
    item.text = text;
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_activity.push_back(item);
        if (m_activity.size() > 200)
            m_activity.erase(m_activity.begin(), m_activity.begin() + (m_activity.size() - 200));
    }
    std::ostringstream ev;
    ev << "{\"timestamp\":" << item.timestamp
       << ",\"type\":" << peeria::json::quote(item.type)
       << ",\"text\":" << peeria::json::quote(item.text) << "}";
    publishStreamEvent("activity", ev.str());
}

uint64_t Node::streamSeq() const
{
    std::lock_guard<std::mutex> lock(m_stream_mutex);
    return m_stream_seq;
}

void Node::publishStreamEvent(const std::string &type,
                              const std::string &data_json)
{
    {
        std::lock_guard<std::mutex> lock(m_stream_mutex);
        StreamEvent ev;
        ev.seq = ++m_stream_seq;
        ev.type = type.empty() ? std::string("message") : type;
        ev.data = data_json;
        m_stream_events.push_back(std::move(ev));
        while (m_stream_events.size() > 256)
            m_stream_events.pop_front();
    }
    m_stream_cv.notify_all();
}

std::vector<StreamEvent> Node::waitStreamEvents(uint64_t since, int timeout_ms,
                                                uint64_t &current_seq)
{
    std::unique_lock<std::mutex> lock(m_stream_mutex);
    m_stream_cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() {
        return m_stream_seq > since;
    });
    std::vector<StreamEvent> out;
    for (const StreamEvent &ev : m_stream_events) {
        if (ev.seq > since)
            out.push_back(ev);
    }
    current_seq = m_stream_seq;
    return out;
}

void Node::loadPins()
{
    std::string raw = readTextFileLimited(m_cfg.data_dir + "/pins.json", 1024 * 1024);
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isArray())
        return;
    std::lock_guard<std::mutex> lock(m_pins_mutex);
    for (const peeria::json::Value &v : root.array) {
        if (!v.isString()) continue;
        const std::string ih = lower(v.string);
        if (looksLikeHex(ih, 40))
            m_pins.insert(ih);
    }
}

void Node::savePinsLocked() const
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const std::string &ih : m_pins) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(ih);
    }
    out << "]\n";
    std::ofstream f(m_cfg.data_dir + "/pins.json", std::ios::binary | std::ios::trunc);
    if (f) f << out.str();
}

bool Node::isPinned(const std::string &infohash) const
{
    std::lock_guard<std::mutex> lock(m_pins_mutex);
    return m_pins.count(infohash) > 0;
}

std::string Node::pinsJson() const
{
    std::lock_guard<std::mutex> lock(m_pins_mutex);
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const std::string &ih : m_pins) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(ih);
    }
    out << "]";
    return out.str();
}

bool Node::isTorrentPinned(const std::string &infohash) const
{
    return isPinned(lower(infohash));
}

bool Node::setTorrentPinned(const std::string &infohash, bool pinned,
                            std::string &response_json, std::string &error)
{
    const std::string ih = lower(infohash);
    if (!looksLikeHex(ih, 40)) {
        error = "infohash must be 40 hexadecimal characters";
        return false;
    }
    bool exists = false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        p2pp_torrent_info_t tors[128];
        int n = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &n) != 0)
            return;
        for (int i = 0; i < n; i++) {
            if (toHex(tors[i].infohash, 20) == ih) {
                exists = true;
                break;
            }
        }
    }, 5000);
    if (!ok) {
        error = "daemon unavailable";
        return false;
    }
    if (!exists) {
        error = "torrent not found";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        if (pinned) m_pins.insert(ih);
        else m_pins.erase(ih);
        savePinsLocked();
    }
    addActivity("cache", std::string(pinned ? "Pinned " : "Unpinned ") + ih.substr(0, 12));
    response_json = "{\"ok\":true,\"infohash\":" + peeria::json::quote(ih) +
                    ",\"pinned\":" + (pinned ? "true" : "false") + "}\n";
    return true;
}

bool Node::setCacheQuotaMb(int quota_mb, std::string &error)
{
    if (quota_mb < 0) {
        error = "cache quota must not be negative";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        m_cache_quota_bytes = static_cast<uint64_t>(quota_mb) * 1024ULL * 1024ULL;
    }
    std::ofstream f(m_cfg.data_dir + "/cache_quota_mb", std::ios::trunc);
    if (f) f << quota_mb << "\n";
    return true;
}

int Node::pruneCacheOnDaemon(p2pp_daemon_t *d, uint64_t *freed_out)
{
    if (freed_out) *freed_out = 0;
    if (!d) return -1;
    uint64_t quota = 0;
    std::set<std::string> pins;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
        pins = m_pins;
    }
    if (quota == 0) return 0;
    p2pp_torrent_info_t tors[128];
    int nt = 0;
    if (p2pp_daemon_list_torrents(d, tors, 128, &nt) != 0)
        return -1;
    uint64_t used = 0;
    struct Candidate {
        uint64_t added_at;
        uint64_t size;
        char name[256];
        uint8_t ih[20];
    };
    std::vector<Candidate> candidates;
    const std::string data_prefix = m_cfg.data_dir + "/";
    for (int i = 0; i < nt; i++) {
        used += tors[i].total_size;
        if (!tors[i].is_seed || tors[i].total_size == 0) continue;
        const std::string ih = toHex(tors[i].infohash, 20);
        if (pins.count(ih)) continue;
        const std::string path = tors[i].filepath ? tors[i].filepath : "";
        if (path.rfind(data_prefix, 0) != 0) continue;
        const std::string rel = path.substr(data_prefix.size());
        if (rel.rfind("posts/", 0) == 0 || rel.rfind("profiles/", 0) == 0 ||
            rel == "profile.dat" || rel == "state.db" || rel == "messages.log")
            continue;
        if (tors[i].is_profile || strcmp(tors[i].name, "profile") == 0) continue;
        Candidate c;
        c.added_at = tors[i].added_at;
        c.size = tors[i].total_size;
        snprintf(c.name, sizeof(c.name), "%s", tors[i].name);
        memcpy(c.ih, tors[i].infohash, 20);
        candidates.push_back(c);
    }
    struct CatalogCandidate {
        uint64_t received_at;
        uint64_t size;
        std::string id;
    };
    std::vector<CatalogCandidate> catalog_candidates;
    if (m_catalog) {
        std::vector<std::pair<std::string, uint64_t>> downloaded;
        std::string cerr;
        if (m_catalog->listDownloadedCollectionsWithBlocks(downloaded, cerr)) {
            for (const auto &entry : downloaded) {
                uint64_t cbytes = 0;
                peeria::catalog::CollectionManifest manifest;
                if (!m_catalog->getCollection(entry.first, manifest, cerr) ||
                    manifest.block_size == 0 ||
                    manifest.total_size == 0)
                    continue;
                std::vector<uint64_t> blocks;
                if (!m_catalog->listPresentBlocks(entry.first, blocks, cerr))
                    continue;
                const uint64_t block_count =
                    (manifest.total_size + manifest.block_size - 1) /
                    manifest.block_size;
                for (uint64_t block : blocks) {
                    if (block >= block_count)
                        continue;
                    const uint64_t start = block * manifest.block_size;
                    cbytes += std::min<uint64_t>(
                        manifest.block_size, manifest.total_size - start);
                }
                if (cbytes == 0)
                    continue;
                used += cbytes;
                bool pinned = false;
                if (!m_catalog->isCollectionPinned(entry.first, pinned, cerr))
                    continue;
                if (!pinned) {
                    CatalogCandidate cc;
                    cc.received_at = entry.second;
                    cc.size = cbytes;
                    cc.id = entry.first;
                    catalog_candidates.push_back(std::move(cc));
                }
            }
        }
    }
    if (used <= quota) return 0;
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) {
                  if (a.added_at != b.added_at) return a.added_at < b.added_at;
                  return strcmp(a.name, b.name) < 0;
              });
    int removed = 0;
    uint64_t freed = 0;
    for (const Candidate &c : candidates) {
        if (used <= quota) break;
        if (p2pp_daemon_remove_torrent(d, c.ih, 1) == 0) {
            used = used > c.size ? used - c.size : 0;
            freed += c.size;
            removed++;
        }
    }
    std::sort(catalog_candidates.begin(), catalog_candidates.end(),
              [](const CatalogCandidate &a, const CatalogCandidate &b) {
                  if (a.received_at != b.received_at)
                      return a.received_at < b.received_at;
                  return a.id < b.id;
              });
    for (const CatalogCandidate &c : catalog_candidates) {
        if (used <= quota) break;
        bool in_flight = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (const auto &kv : m_pending_blocks) {
                if (kv.second.collection == c.id) {
                    in_flight = true;
                    break;
                }
            }
        }
        if (in_flight) continue;
        std::error_code ec;
        const std::string root =
            (std::filesystem::path(m_cfg.data_dir) / "collections" / c.id)
                .string();
        std::filesystem::remove_all(root, ec);
        if (ec) continue;
        std::string cerr;
        if (m_catalog && !m_catalog->clearPresentBlocks(c.id, cerr))
            continue;
        used = used > c.size ? used - c.size : 0;
        freed += c.size;
        removed++;
    }
    if (freed_out) *freed_out = freed;
    if (removed > 0) {
        addActivity("cache", "Pruned " + std::to_string(removed) +
                                " unpinned cached item(s)");
        std::ostringstream ev;
        ev << "{\"removed\":" << removed << ",\"freed_bytes\":" << freed << "}";
        publishStreamEvent("cache", ev.str());
    }
    return removed;
}

bool Node::pruneCache(std::string &response_json, std::string &error)
{
    uint64_t freed = 0;
    int removed = -1;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        removed = pruneCacheOnDaemon(d, &freed);
    }, 10000);
    if (!ok) {
        error = "daemon unavailable";
        return false;
    }
    if (removed < 0) {
        error = "cache prune failed";
        return false;
    }
    uint64_t quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
    }
    std::ostringstream fields;
    fields << "\"removed\":" << removed
           << ",\"freed_bytes\":" << freed
           << ",\"quota_bytes\":" << quota;
    response_json = "{\"ok\":true," + fields.str() + "}\n";
    return true;
}

void Node::loadMessages()
{
    std::ifstream f(m_cfg.data_dir + "/messages.log");
    if (!f)
        return;
    std::vector<MessageItem> loaded;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty())
            continue;
        /* timestamp \t outgoing \t peer_hex \t hex_text */
        size_t t1 = line.find('\t');
        size_t t2 = (t1 == std::string::npos) ? std::string::npos : line.find('\t', t1 + 1);
        size_t t3 = (t2 == std::string::npos) ? std::string::npos : line.find('\t', t2 + 1);
        if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos)
            continue;
        MessageItem m;
        m.timestamp = std::strtoull(line.substr(0, t1).c_str(), nullptr, 10);
        m.outgoing = (line.substr(t1 + 1, t2 - t1 - 1) == "1");
        m.peer_pk_hex = line.substr(t2 + 1, t3 - t2 - 1);
        std::string raw;
        if (!fromHexString(line.substr(t3 + 1), raw))
            continue;
        m.text = raw;
        loaded.push_back(std::move(m));
    }
    if (loaded.size() > 5000)
        loaded.erase(loaded.begin(), loaded.begin() + (loaded.size() - 5000));
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_messages = std::move(loaded);
}

void Node::appendMessageFile(const MessageItem &msg)
{
    std::ofstream f(m_cfg.data_dir + "/messages.log", std::ios::app);
    if (!f)
        return;
    f << msg.timestamp << '\t' << (msg.outgoing ? 1 : 0) << '\t'
      << msg.peer_pk_hex << '\t' << toHexString(msg.text) << '\n';
}

void Node::storeMessage(const MessageItem &msg)
{
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_messages.push_back(msg);
        if (m_messages.size() > 5000)
            m_messages.erase(m_messages.begin(), m_messages.begin() + (m_messages.size() - 5000));
    }
    appendMessageFile(msg);
}

bool Node::hasRecentIncomingMessage(const std::string &peer_pk_hex,
                                    const std::string &text,
                                    uint64_t timestamp) const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    for (const MessageItem &m : m_messages) {
        if (m.outgoing || m.peer_pk_hex != peer_pk_hex || m.text != text)
            continue;
        const uint64_t diff = m.timestamp > timestamp ? m.timestamp - timestamp
                                                      : timestamp - m.timestamp;
        if (diff <= 10) return true;
    }
    return false;
}

void Node::recordOutgoingMessage(const std::string &peer_pk_hex, const std::string &text)
{
    MessageItem msg;
    msg.timestamp = static_cast<uint64_t>(std::time(nullptr));
    msg.peer_pk_hex = peer_pk_hex;
    msg.text = text;
    msg.outgoing = true;
    storeMessage(msg);
    addActivity("message", "Message to " + peer_pk_hex.substr(0, 8));
    syncOwnDevices();
}

void Node::loadPostStats()
{
    std::ifstream f(m_cfg.data_dir + "/post_stats.json");
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return;
    const peeria::json::Value *posts = root.get("posts");
    if (!posts || !posts->isObject())
        return;
    for (const auto &kv : posts->object) {
        if (!kv.second.isObject())
            continue;
        const peeria::json::Value &o = kv.second;
        PostStatsRecord rec;
        rec.author_pk = o.getString("author", "");
        rec.infohash = o.getString("infohash", "");
        if (const peeria::json::Value *arr = o.get("seen")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString()) rec.seen.insert(v.string);
        }
        if (const peeria::json::Value *r = o.get("reactions")) {
            if (r->isObject())
                for (const auto &rv : r->object)
                    if (rv.second.isString())
                        rec.reactions[rv.first] = rv.second.string;
        }
        if (const peeria::json::Value *arr = o.get("reshares")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString()) rec.reshares.insert(v.string);
        }
        rec.has_remote = o.getBool("has_remote", false);
        if (const peeria::json::Value *rem = o.get("remote")) {
            if (rem->isObject()) {
                rec.remote_seen = static_cast<int>(rem->getInt("seen", 0));
                rec.remote_reacted = static_cast<int>(rem->getInt("reacted", 0));
                rec.remote_reshares = static_cast<int>(rem->getInt("reshares", 0));
                if (const peeria::json::Value *rr = rem->get("reactions")) {
                    if (rr->isObject())
                        for (const auto &rv : rr->object)
                            if (rv.second.isNumber())
                                rec.remote_reactions[rv.first] =
                                    static_cast<int>(rv.second.number);
                }
            }
        }
        rec.my_reaction = o.getString("my_reaction", "");
        rec.seen_sent = o.getBool("seen_sent", false);
        rec.reshared_by_me = o.getBool("reshared_by_me", false);
        m_postStats[kv.first] = std::move(rec);
    }
}

void Node::savePostStats() const
{
    std::ostringstream out;
    out << "{\"posts\":{";
    bool first = true;
    for (const auto &kv : m_postStats) {
        if (!first) out << ",";
        first = false;
        const PostStatsRecord &rec = kv.second;
        out << peeria::json::quote(kv.first) << ":{"
            << "\"author\":" << peeria::json::quote(rec.author_pk)
            << ",\"infohash\":" << peeria::json::quote(rec.infohash)
            << ",\"seen\":[";
        bool f2 = true;
        for (const std::string &pk : rec.seen) {
            if (!f2) out << ",";
            f2 = false;
            out << peeria::json::quote(pk);
        }
        out << "],\"reactions\":{";
        f2 = true;
        for (const auto &r : rec.reactions) {
            if (!f2) out << ",";
            f2 = false;
            out << peeria::json::quote(r.first) << ":" << peeria::json::quote(r.second);
        }
        out << "},\"reshares\":[";
        f2 = true;
        for (const std::string &pk : rec.reshares) {
            if (!f2) out << ",";
            f2 = false;
            out << peeria::json::quote(pk);
        }
        out << "],\"has_remote\":" << (rec.has_remote ? "true" : "false")
            << ",\"remote\":{\"seen\":" << rec.remote_seen
            << ",\"reacted\":" << rec.remote_reacted
            << ",\"reshares\":" << rec.remote_reshares
            << ",\"reactions\":{";
        f2 = true;
        for (const auto &r : rec.remote_reactions) {
            if (!f2) out << ",";
            f2 = false;
            out << peeria::json::quote(r.first) << ":" << r.second;
        }
        out << "}},\"my_reaction\":" << peeria::json::quote(rec.my_reaction)
            << ",\"seen_sent\":" << (rec.seen_sent ? "true" : "false")
            << ",\"reshared_by_me\":" << (rec.reshared_by_me ? "true" : "false")
            << "}";
    }
    out << "}}\n";
    std::ofstream f(m_cfg.data_dir + "/post_stats.json", std::ios::binary | std::ios::trunc);
    if (f)
        f << out.str();
}

std::string Node::statsBroadcastJson(const std::string &post_id) const
{
    auto it = m_postStats.find(post_id);
    if (it == m_postStats.end())
        return std::string();
    const PostStatsRecord &rec = it->second;
    std::map<std::string, int> counts;
    for (const auto &r : rec.reactions)
        counts[r.second]++;
    std::ostringstream out;
    out << "{\"peeria_event\":1,\"event\":\"post_stats\""
        << ",\"post_id\":" << peeria::json::quote(post_id)
        << ",\"post_infohash\":" << peeria::json::quote(rec.infohash)
        << ",\"author\":" << peeria::json::quote(rec.author_pk)
        << ",\"seen\":" << rec.seen.size()
        << ",\"reacted\":" << rec.reactions.size()
        << ",\"reshares\":" << rec.reshares.size()
        << ",\"reactions\":{";
    bool first = true;
    for (const auto &c : counts) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(c.first) << ":" << c.second;
    }
    out << "}}";
    return out.str();
}

void Node::sendEventTo(p2pp_daemon_t *d, const std::string &peer_pk_hex,
                       const std::string &event_json)
{
    if (!d || !looksLikeHex(peer_pk_hex, 64) || event_json.empty())
        return;
    uint8_t pk[32];
    if (!parseHexBytes(peer_pk_hex, pk, 32))
        return;
    std::string wire = event_json;
    if (p2pp_daemon_should_sign_v4(d)) {
        if (m_device_cert_token.empty())
            return;
        wire = buildSignedEnvelopeJson(d, "event", m_identity_pk_hex,
                                       m_device_cert_token, event_json);
        if (wire.empty())
            return;
    }
    p2pp_send_message(d, pk, wire.data(), wire.size());
}

void Node::broadcastPostStats(p2pp_daemon_t *d, const std::string &post_id)
{
    if (!d)
        return;
    const std::string json = statsBroadcastJson(post_id);
    if (json.empty())
        return;
    p2pp_contact_t contacts[128];
    int count = 0;
    if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
        return;
    for (int i = 0; i < count; ++i) {
        const std::string pk = toHex(contacts[i].pk, 32);
        if (pk != m_identity_pk_hex)
            sendEventTo(d, pk, json);
    }
}

void Node::fillPostStats(PostItem &post, p2pp_daemon_t *d)
{
    const std::string key = post.id.empty() ? post.descriptor_infohash : post.id;
    if (key.empty())
        return;
    PostStatsRecord &rec = m_postStats[key];
    if (!post.author_pk_hex.empty())
        rec.author_pk = post.author_pk_hex;
    if (!post.descriptor_infohash.empty())
        rec.infohash = post.descriptor_infohash;
    if (post.self) {
        post.stats.seen = static_cast<int>(rec.seen.size());
        post.stats.reacted = static_cast<int>(rec.reactions.size());
        post.stats.reshares = static_cast<int>(rec.reshares.size());
        post.stats.reactions.clear();
        for (const auto &r : rec.reactions)
            post.stats.reactions[r.second]++;
    } else if (rec.has_remote) {
        post.stats.seen = rec.remote_seen;
        post.stats.reacted = rec.remote_reacted;
        post.stats.reshares = rec.remote_reshares;
        post.stats.reactions = rec.remote_reactions;
    }
    post.stats.my_reaction = rec.my_reaction;
    post.stats.reshared_by_me = rec.reshared_by_me;

    /* Notify the original author that this user has seen the post (once). */
    if (!post.self && looksLikeHex(post.author_pk_hex, 64) &&
        post.author_pk_hex != m_identity_pk_hex && !rec.seen_sent) {
        rec.seen_sent = true;
        std::ostringstream ev;
        ev << "{\"peeria_event\":1,\"event\":\"post_seen\""
           << ",\"post_id\":" << peeria::json::quote(key)
           << ",\"post_infohash\":" << peeria::json::quote(post.descriptor_infohash)
           << ",\"author\":" << peeria::json::quote(post.author_pk_hex) << "}";
        sendEventTo(d, post.author_pk_hex, ev.str());
        savePostStats();
    }
}

bool Node::handlePostEvent(const std::string &sender_pk_hex, const std::string &raw)
{
    if (raw.empty() || raw[0] != '{')
        return false;
    peeria::json::Value obj;
    if (!peeria::json::parse(raw, obj) || !obj.isObject())
        return false;
    const peeria::json::Value *evv = obj.get("peeria_event");
    if (!evv || !evv->isNumber() || evv->number != 1)
        return false;
    const std::string event = obj.getString("event", "");
    const std::string post_id = obj.getString("post_id", "");
    const std::string author = obj.getString("author", "");
    if (post_id.empty())
        return true;

    if (event == "post_seen" || event == "post_reaction" || event == "post_reshare") {
        const std::string mailbox_parent = companionParentPk();
        const bool self_author = author == m_identity_pk_hex;
        const bool parent_mailbox_author =
            m_cfg.companion_enabled && !mailbox_parent.empty() &&
            author == mailbox_parent && m_companion &&
            m_companion->hasCapability("mailbox");
        if (!self_author && !parent_mailbox_author)
            return true;
        PostStatsRecord &rec = m_postStats[post_id];
        rec.author_pk = author;
        if (rec.infohash.empty())
            rec.infohash = obj.getString("post_infohash", "");
        std::string activity;
        std::string reaction_value;
        bool remove_value = false;
        if (event == "post_seen") {
            rec.seen.insert(sender_pk_hex);
            activity = "Post seen by " + sender_pk_hex.substr(0, 8);
        } else if (event == "post_reaction") {
            reaction_value = obj.getString("reaction", "");
            remove_value = obj.getBool("remove", false);
            if (remove_value || reaction_value.empty()) {
                rec.reactions.erase(sender_pk_hex);
                activity = "Reaction removed by " + sender_pk_hex.substr(0, 8);
            } else {
                rec.reactions[sender_pk_hex] = reaction_value;
                activity = "New reaction " + reaction_value + " from " + sender_pk_hex.substr(0, 8);
            }
        } else {
            rec.reshares.insert(sender_pk_hex);
            activity = "Post re-shared by " + sender_pk_hex.substr(0, 8);
        }
        savePostStats();
        broadcastPostStats(m_daemon, post_id);
        addActivity("post", activity);
        if (parent_mailbox_author) {
            std::ostringstream payload;
            payload << "{\"kind\":\"post_event\",\"event\":" << peeria::json::quote(event)
                    << ",\"sender_pk\":" << peeria::json::quote(sender_pk_hex)
                    << ",\"post_id\":" << peeria::json::quote(post_id)
                    << ",\"post_infohash\":" << peeria::json::quote(rec.infohash)
                    << ",\"author\":" << peeria::json::quote(author)
                    << ",\"reaction\":" << peeria::json::quote(reaction_value)
                    << ",\"remove\":" << (remove_value ? "true" : "false")
                    << ",\"timestamp\":" << static_cast<uint64_t>(std::time(nullptr))
                    << ",\"stats\":{\"seen\":" << rec.seen.size()
                    << ",\"reacted\":" << rec.reactions.size()
                    << ",\"reshares\":" << rec.reshares.size() << "}}";
            const std::string dedupe = "post_event|" + event + "|" + post_id +
                                       "|" + sender_pk_hex + "|" + reaction_value +
                                       "|" + (remove_value ? "1" : "0");
            enqueueMailbox(event, payload.str(), dedupe);
        }
        return true;
    }

    if (event == "post_stats") {
        if (sender_pk_hex != author || author == m_identity_pk_hex)
            return true;
        {
            auto existing = m_postStats.find(post_id);
            if (existing != m_postStats.end() && !existing->second.author_pk.empty() &&
                existing->second.author_pk != author)
                return true;
        }
        PostStatsRecord &rec = m_postStats[post_id];
        rec.author_pk = author;
        if (rec.infohash.empty())
            rec.infohash = obj.getString("post_infohash", "");
        rec.has_remote = true;
        rec.remote_seen = static_cast<int>(obj.getInt("seen", 0));
        rec.remote_reacted = static_cast<int>(obj.getInt("reacted", 0));
        rec.remote_reshares = static_cast<int>(obj.getInt("reshares", 0));
        rec.remote_reactions.clear();
        if (const peeria::json::Value *rr = obj.get("reactions")) {
            if (rr->isObject())
                for (const auto &rv : rr->object)
                    if (rv.second.isNumber())
                        rec.remote_reactions[rv.first] =
                            static_cast<int>(rv.second.number);
        }
        savePostStats();
        return true;
    }
    return true; /* unknown protocol event: never show as chat */
}

bool Node::reactToPost(const std::string &post_id, const std::string &post_author_pk,
                       const std::string &reaction, bool remove, std::string &error)
{
    if (post_id.empty()) {
        error = "post_id is required";
        return false;
    }
    const std::string emoji = reaction.empty() ? std::string("\xE2\x9D\xA4\xEF\xB8\x8F") /* heart */
                                              : reaction;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        PostStatsRecord &rec = m_postStats[post_id];
        if (!post_author_pk.empty())
            rec.author_pk = post_author_pk;
        const bool is_own = post_author_pk == m_identity_pk_hex ||
                            (post_author_pk.empty() && rec.author_pk == m_identity_pk_hex);
        if (is_own) {
            if (remove) {
                rec.reactions.erase(m_identity_pk_hex);
                rec.my_reaction.clear();
            } else {
                rec.reactions[m_identity_pk_hex] = emoji;
                rec.my_reaction = emoji;
            }
            savePostStats();
            broadcastPostStats(d, post_id);
        } else {
            const bool had = !rec.my_reaction.empty();
            const std::string old = rec.my_reaction;
            if (remove) {
                if (had) {
                    rec.my_reaction.clear();
                    if (rec.has_remote) {
                        if (rec.remote_reacted > 0) rec.remote_reacted--;
                        auto it = rec.remote_reactions.find(old);
                        if (it != rec.remote_reactions.end() && --it->second <= 0)
                            rec.remote_reactions.erase(it);
                    }
                }
            } else {
                if (had && old != emoji && rec.has_remote) {
                    auto it = rec.remote_reactions.find(old);
                    if (it != rec.remote_reactions.end() && --it->second <= 0)
                        rec.remote_reactions.erase(it);
                } else if (!had && rec.has_remote) {
                    rec.remote_reacted++;
                }
                if (rec.has_remote)
                    rec.remote_reactions[emoji]++;
                rec.my_reaction = emoji;
            }
            savePostStats();
            std::ostringstream ev;
            ev << "{\"peeria_event\":1,\"event\":\"post_reaction\""
               << ",\"post_id\":" << peeria::json::quote(post_id)
               << ",\"author\":" << peeria::json::quote(rec.author_pk)
               << ",\"reaction\":" << peeria::json::quote(emoji)
               << ",\"remove\":" << (remove ? "true" : "false") << "}";
            sendEventTo(d, rec.author_pk, ev.str());
        }
    });
    if (!ok) {
        error = "daemon unavailable";
        return false;
    }
    addActivity("post", remove ? "Reaction removed" : "Reacted to a post");
    syncOwnDevices();
    return true;
}

bool Node::notePostReshare(const std::string &post_id, const std::string &post_author_pk,
                           const std::string &new_post_infohash)
{
    if (post_id.empty())
        return false;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        PostStatsRecord &rec = m_postStats[post_id];
        if (!post_author_pk.empty())
            rec.author_pk = post_author_pk;
        const bool is_own = post_author_pk == m_identity_pk_hex ||
                            (post_author_pk.empty() && rec.author_pk == m_identity_pk_hex);
        if (rec.reshared_by_me)
            return;
        rec.reshared_by_me = true;
        if (is_own) {
            rec.reshares.insert(m_identity_pk_hex);
            savePostStats();
            broadcastPostStats(d, post_id);
        } else {
            if (rec.has_remote)
                rec.remote_reshares++;
            savePostStats();
            std::ostringstream ev;
            ev << "{\"peeria_event\":1,\"event\":\"post_reshare\""
               << ",\"post_id\":" << peeria::json::quote(post_id)
               << ",\"post_infohash\":" << peeria::json::quote(rec.infohash)
               << ",\"author\":" << peeria::json::quote(rec.author_pk)
               << ",\"new_post_infohash\":" << peeria::json::quote(new_post_infohash)
               << "}";
            sendEventTo(d, rec.author_pk, ev.str());
        }
    });
    if (ok) {
        addActivity("post", "Post shared as a new post");
        syncOwnDevices();
    }
    return ok;
}

void Node::eventCallback(const p2pp_event_t *event, void *userdata)
{
    if (event && userdata)
        static_cast<Node *>(userdata)->onEvent(event);
}

void Node::onEvent(const p2pp_event_t *event)
{
    if (event->type == P2PP_EVENT_PEER_CONNECTED) {
        const std::string pid = boundedString(event->u.peer.peer_id, sizeof(event->u.peer.peer_id));
        publishStreamEvent("peer", "{\"state\":\"connected\",\"peer_id\":" +
                                       peeria::json::quote(pid) + "}");
    } else if (event->type == P2PP_EVENT_PEER_DISCONNECTED) {
        const std::string pid = boundedString(event->u.peer.peer_id, sizeof(event->u.peer.peer_id));
        publishStreamEvent("peer", "{\"state\":\"disconnected\",\"peer_id\":" +
                                       peeria::json::quote(pid) + "}");
    }
    switch (event->type) {
    case P2PP_EVENT_DHT_STATS: {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_dht_good = event->u.dht.good;
        m_dht_dubious = event->u.dht.dubious;
        m_dht_cached = event->u.dht.cached;
        m_dht_incoming = event->u.dht.incoming;
        break;
    }
    case P2PP_EVENT_DOWNLOAD_STARTED: {
        std::string name = boundedString(event->u.dl.name, sizeof(event->u.dl.name));
        std::string ih = boundedString(event->u.dl.infohash, sizeof(event->u.dl.infohash));
        addActivity("download", "Download started: " + (name.empty() ? ih.substr(0, 12) : name));
        break;
    }
    case P2PP_EVENT_DOWNLOAD_COMPLETE: {
        const std::string ih = toHex(reinterpret_cast<const uint8_t *>(event->u.progress.infohash), 20);
        addActivity("complete", "Download complete: " + ih);
        std::ostringstream ev;
        ev << "{\"infohash\":" << peeria::json::quote(ih) << "}";
        publishStreamEvent("download", ev.str());
        if (m_daemon) {
            bool has_quota = false;
            {
                std::lock_guard<std::mutex> plock(m_pins_mutex);
                has_quota = m_cache_quota_bytes > 0;
            }
            if (has_quota)
                pruneCacheOnDaemon(m_daemon, nullptr);
        }
        break;
    }
    case P2PP_EVENT_MESSAGE_RECEIVED: {
        std::string sender = toHex(event->u.message.sender_pk, 32);
        std::string raw;
        if (event->u.message.msg && event->u.message.msg_len > 0)
            raw.assign(event->u.message.msg, event->u.message.msg_len);
        std::string body = raw;
        if (raw.find("\"peeria_envelope\"") != std::string::npos) {
            SignedEnvelope parsed_env;
            if (!parseSignedEnvelopeJson(raw, parsed_env)) {
                P2PP_WARN("ignoring malformed signed envelope from %s",
                          sender.c_str());
                break;
            }
            const char *cap = "message";
            if (parsed_env.kind == "event")
                cap = "react";
            else if (parsed_env.kind == "profile")
                cap = "profile";
            else if (parsed_env.kind == "directory" || parsed_env.kind == "sync")
                cap = "sync";
            else if (parsed_env.kind == "witness")
                cap = "control";
            else if (parsed_env.kind == "endorsement" ||
                     parsed_env.kind == "withdrawal")
                cap = "endorse";
            SignedEnvelope env;
            std::string verify_error;
            if (!verifySignedEnvelopeJson(raw, parsed_env.kind, cap, env,
                                          verify_error)) {
                P2PP_WARN("rejecting signed envelope from %s: %s",
                          sender.c_str(), verify_error.c_str());
                break;
            }
            if (env.author_hex != sender) {
                P2PP_WARN("ignoring signed envelope with mismatched transport identity from %s",
                          sender.c_str());
                break;
            }
            sender = env.author_hex;
            body = env.payload;
            if (env.kind == "event") {
                handlePostEvent(sender, body);
                break;
            }
            if (env.kind == "directory") {
                handleDirectoryEnvelope(sender, body);
                break;
            }
            if (env.kind == "witness") {
                handleWitnessEnvelope(sender, body);
                break;
            }
            if (env.kind == "sync") {
                handleSyncEnvelope(sender, body);
                break;
            }
            if (env.kind == "profile") {
                handleProfileEnvelope(sender, body);
                break;
            }
            if (env.kind == "endorsement" || env.kind == "withdrawal") {
                handleEndorsementEnvelope(env.kind, body, true);
                break;
            }
            if (env.kind != "message")
                break;
        }
        if (raw.rfind("peeria-endorsement-v1.", 0) == 0) {
            handleEndorsementEnvelope("endorsement", raw, true);
            break;
        }
        if (raw.rfind("peeria-endorsement-withdrawal-v1.", 0) == 0) {
            handleEndorsementEnvelope("withdrawal", raw, true);
            break;
        }
        if (handlePostEvent(sender, body))
            break;
        MessageItem msg;
        msg.timestamp = static_cast<uint64_t>(std::time(nullptr));
        msg.peer_pk_hex = sender;
        msg.text = body;
        msg.outgoing = false;
        if (hasRecentIncomingMessage(msg.peer_pk_hex, msg.text, msg.timestamp))
            break;
        storeMessage(msg);
        enqueueMessageMediaFetch(msg.peer_pk_hex, msg.text);
        addActivity("message", "Message from " + msg.peer_pk_hex.substr(0, 8));
        if (!m_cfg.companion_enabled)
            sendOwnStateSync();
        if (m_cfg.companion_enabled && m_companion) {
            const std::string parent_pk = m_companion->parentPkHex();
            if (!parent_pk.empty() && sender != parent_pk &&
                m_companion->hasCapability("mailbox")) {
                std::ostringstream payload;
                payload << "{\"kind\":\"message\",\"sender_pk\":"
                        << peeria::json::quote(sender)
                        << ",\"timestamp\":" << msg.timestamp
                        << ",\"text\":" << peeria::json::quote(body) << "}";
                enqueueMailbox("message", payload.str(), "");
            }
        }
        break;
    }
    case P2PP_EVENT_TORRENT_ANNOUNCED: {
        std::string name = boundedString(event->u.announced.name, sizeof(event->u.announced.name));
        std::string ih = toHex(event->u.announced.infohash, 20);
        addActivity("announce", "Contact shared: " +
                    (name.empty() ? ih.substr(0, 12) : name));
        break;
    }
    case P2PP_EVENT_TORRENT_REMOVED: {
        const std::string ih = boundedString(event->u.removed.infohash,
                                             sizeof(event->u.removed.infohash));
        m_requested_media.erase(ih);
        addActivity("removed", "Torrent removed: " + ih.substr(0, 12));
        break;
    }
    case P2PP_EVENT_ERROR:
        addActivity("error", std::string("Error: ") +
                    (event->u.error.error ? event->u.error.error : "unknown"));
        break;
    case P2PP_EVENT_CONTACT_ONLINE:
        onContactOnline(event->u.contact.pk, event->u.contact.device_pk,
                        event->u.contact.has_device_pk != 0);
        break;
    case P2PP_EVENT_CATALOG_MESSAGE: {
        const std::string sender = toHex(event->u.catalog.sender_pk, 32);
        std::string raw;
        if (event->u.catalog.data && event->u.catalog.len > 0)
            raw.assign(event->u.catalog.data, event->u.catalog.len);
        handleCatalogMessage(sender, raw);
        break;
    }
    case P2PP_EVENT_CONTENT_MESSAGE: {
        const std::string sender = toHex(event->u.content.sender_pk, 32);
        std::string raw;
        if (event->u.content.data && event->u.content.len > 0)
            raw.assign(event->u.content.data, event->u.content.len);
        handleContentMessage(sender, raw);
        break;
    }
    default:
        break;
    }
}

NodeSnapshot Node::snapshot()
{
    NodeSnapshot s;
    s.identity_pk_hex = identityPkHex();
    s.root_pk_hex = m_root_pk_hex;
    s.device_pk_hex = m_device_pk_hex;
    s.device_cert_token = m_device_cert_token;
    s.root_chain_tokens = m_root_chain_tokens;
    s.delegated_device = m_delegated_device;
    s.listen_port = m_cfg.listen_port;
    s.dht_port = m_cfg.dht_port;
    {
        std::lock_guard<std::mutex> plock(m_pins_mutex);
        s.cache_quota_bytes = m_cache_quota_bytes;
    }
    const bool companion_mode = m_cfg.companion_enabled;
    const std::string mirror_parent_pk = companionParentPk();
    s.profile_entry_id = m_profile_entry_id;
    {
        std::lock_guard<std::mutex> alock(m_auto_share_mutex);
        s.auto_share_enabled = m_auto_share_enabled;
        s.auto_share_folder = m_auto_share_folder;
        s.auto_share_recursive = m_auto_share_recursive;
    }

    bool ok = callSync([&](p2pp_daemon_t *d) {
        const char *pn = p2pp_daemon_get_profile_name(d);
        s.profile_name = pn ? pn : "";

        p2pp_contact_t contacts[128];
        int contact_count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &contact_count) == 0) {
            s.contacts.reserve(static_cast<size_t>(contact_count));
            for (int i = 0; i < contact_count; ++i) {
                ContactItem c;
                c.pk_hex = toHex(contacts[i].pk, 32);
                c.name = contacts[i].name;
                c.auto_download = contacts[i].auto_download != 0;
                c.devices = contactDevicesFor(c.pk_hex);
                contactDirectoryMetaFor(c.pk_hex, c.root_pk_hex,
                                        c.directory_revision, c.fork_warning);
                {
                    std::lock_guard<std::mutex> slock(m_sync_mutex);
                    auto pit = m_contact_profile_names.find(c.pk_hex);
                    if (pit != m_contact_profile_names.end())
                        c.profile_name = pit->second;
                }
                s.contacts.push_back(std::move(c));
            }
        }
        p2pp_announced_t announced[256];
        int announced_count = 0;
        if (p2pp_daemon_list_announced(d, announced, 256, &announced_count) == 0) {
            s.announced.reserve(static_cast<size_t>(announced_count));
            for (int i = 0; i < announced_count; ++i) {
                AnnouncedItem a;
                a.infohash = toHex(announced[i].infohash, 20);
                a.name = announced[i].name;
                a.sender_pk_hex = toHex(announced[i].contact_pk, 32);
                a.size = announced[i].size;
                a.last_seen = announced[i].last_seen;
                s.announced.push_back(std::move(a));
            }
        }

        p2pp_torrent_info_t torrents[128];
        int torrent_count = 0;
        if (p2pp_daemon_list_torrents(d, torrents, 128, &torrent_count) == 0) {
            s.torrents.reserve(static_cast<size_t>(torrent_count));
            for (int i = 0; i < torrent_count; ++i) {
                TorrentItem t;
                t.infohash = toHex(torrents[i].infohash, 20);
                t.name = torrents[i].name;
                t.filepath = torrents[i].filepath;
                t.total_size = torrents[i].total_size;
                t.downloaded = torrents[i].downloaded;
                t.bytes_served = torrents[i].bytes_served;
                t.added_at = torrents[i].added_at;
                t.num_pieces = torrents[i].num_pieces;
                t.connected_peers = torrents[i].connected_peers;
                t.availability = torrents[i].availability;
                t.times_completed = torrents[i].times_completed;
                t.is_seed = torrents[i].is_seed != 0;
                t.is_profile = torrents[i].is_profile != 0;
                t.pinned = isPinned(t.infohash);
                s.cache_used_bytes += t.total_size;
                if (t.pinned) s.cache_pinned_count++;
                s.torrents.push_back(std::move(t));
            }
        }

        {
            uint64_t catalog_bytes = 0, catalog_pinned = 0;
            std::string cerr;
            if (catalogCacheStats(catalog_bytes, catalog_pinned, cerr)) {
                s.cache_used_bytes += catalog_bytes;
                s.cache_pinned_count += static_cast<int>(catalog_pinned);
            }
        }
        s.peers = p2pp_get_peer_count(d);

        /* Build the social feed as posts with embedded media. Posts are
           descriptor torrents named peeria-post-*.json; raw shares that are
           not referenced by a post are treated as standalone posts. */
        std::unordered_map<std::string, const TorrentItem *> by_ih;
        for (const TorrentItem &t : s.torrents)
            by_ih[t.infohash] = &t;
        std::unordered_map<std::string, const AnnouncedItem *> ann_by_ih;
        for (const AnnouncedItem &a : s.announced)
            ann_by_ih[a.infohash] = &a;
        std::unordered_map<std::string, std::string> contact_names;
        for (const ContactItem &c : s.contacts)
            contact_names[c.pk_hex] = c.name;

        auto name_for_pk = [&](const std::string &pk) -> std::string {
            if (pk == s.identity_pk_hex)
                return "You";
            auto it = contact_names.find(pk);
            if (it != contact_names.end() && !it->second.empty())
                return it->second;
            return pk.substr(0, 8);
        };

        auto make_media = [&](const MediaRef &mr) {
            MediaItem mi;
            mi.infohash = mr.infohash;
            mi.name = mr.name.empty() ? mr.infohash.substr(0, 12) : mr.name;
            mi.mime = mr.mime.empty() ? mediaMime(mi.name) : mr.mime;
            mi.kind = mr.kind.empty() ? mediaKind(mi.name) : mr.kind;
            mi.size = mr.size;
            auto it = by_ih.find(mr.infohash);
            if (it != by_ih.end() && it->second) {
                const TorrentItem &t = *it->second;
                mi.available = t.is_seed;
                mi.downloaded = t.downloaded;
                if (mi.size == 0)
                    mi.size = t.total_size;
                mi.progress = t.is_seed
                    ? 1.0
                    : (t.total_size > 0
                           ? std::min(1.0, static_cast<double>(t.downloaded) /
                                               static_cast<double>(t.total_size))
                           : 0.0);
                if (t.is_seed && mi.kind == "text" && !t.filepath.empty())
                    mi.text_preview = readTextFileLimited(t.filepath, 8192);
            }
            return mi;
        };

        auto ensure_fetch = [&](const std::string &sender_hex,
                                const std::string &ih,
                                const std::string &name) {
            if (!looksLikeHex(ih, 40) || !looksLikeHex(sender_hex, 64))
                return;
            if (sender_hex == s.identity_pk_hex)
                return;
            if (by_ih.find(ih) != by_ih.end())
                return;
            if (!m_requested_media.insert(ih).second)
                return;
            uint8_t pk[32];
            if (!parseHexBytes(sender_hex, pk, 32))
                return;
            std::string magnet = "magnet:?xt=urn:btih:" + ih;
            if (!name.empty())
                magnet += "&dn=" + urlEncode(name);
            P2PP_INFO("feed: fetching media %s from %s", ih.substr(0, 12).c_str(),
                      sender_hex.substr(0, 8).c_str());
            p2pp_download_from(d, pk, magnet.c_str(), nullptr, nullptr);
        };

        std::vector<PostItem> posts;
        std::unordered_set<std::string> attached;
        std::unordered_set<std::string> descriptor_ihs;

        /* Parsed post descriptors (own + contacts', once downloaded). */
        for (const TorrentItem &t : s.torrents) {
            if (t.name.rfind("peeria-post-", 0) != 0)
                continue;
            descriptor_ihs.insert(t.infohash);
            if (t.filepath.empty())
                continue;
            const std::string raw = readTextFileLimited(t.filepath, 262144);
            ParsedPost pp;
            if (!parsePostJson(raw, pp))
                continue;
            bool verified = false;
            if (!pp.sig_hex.empty()) {
                verified = verifyPostSignature(pp);
                if (!verified) {
                    P2PP_WARN("ignoring post descriptor with invalid signature: %s",
                              t.name.c_str());
                    continue;
                }
            }
            PostItem post;
            post.descriptor_infohash = t.infohash;
            /* The descriptor carries the original author. Announcement sender
               may be a reposter/cache (including other peers re-announcing our
               own posts), so only fall back to it if the descriptor is missing
               a valid author key. */
            std::string author = pp.author_pk_hex;
            if (!looksLikeHex(author, 64)) {
                auto ai = ann_by_ih.find(t.infohash);
                author = ai != ann_by_ih.end() ? ai->second->sender_pk_hex
                                               : s.identity_pk_hex;
            }
            if (!looksLikeHex(author, 64))
                author = s.identity_pk_hex;
            post.author_pk_hex = author;
            post.self = author == s.identity_pk_hex;
            post.author_name = name_for_pk(author);
            post.verified = verified;
            post.id = pp.id.empty() ? t.infohash : pp.id;
            post.timestamp = pp.timestamp ? pp.timestamp : t.added_at;
            post.text = pp.text;
            post.repost_of = pp.repost_of;
            post.repost_infohash = pp.repost_infohash;
            const bool allow_fetch = !companion_mode ||
                (verified && author == mirror_parent_pk);
            for (const MediaRef &mr : pp.media) {
                attached.insert(mr.infohash);
                post.media.push_back(make_media(mr));
                if (allow_fetch)
                    ensure_fetch(author, mr.infohash, mr.name);
            }
            for (const EmbeddedPostRef &er : pp.embedded) {
                EmbeddedPostItem emb;
                emb.id = er.id;
                emb.infohash = er.infohash;
                emb.author_pk_hex = looksLikeHex(er.author_pk_hex, 64)
                                        ? er.author_pk_hex
                                        : author;
                emb.author_name = er.author_name;
                if (emb.author_pk_hex == s.identity_pk_hex)
                    emb.author_name = "You";
                else if (emb.author_name.empty() || emb.author_name == "You")
                    emb.author_name = name_for_pk(emb.author_pk_hex);
                emb.timestamp = er.timestamp;
                emb.text = er.text;
                for (const MediaRef &mr : er.media) {
                    attached.insert(mr.infohash);
                    emb.media.push_back(make_media(mr));
                    if (allow_fetch)
                        ensure_fetch(companion_mode ? mirror_parent_pk
                                                    : emb.author_pk_hex,
                                     mr.infohash, mr.name);
                }
                post.embedded.push_back(std::move(emb));
            }
            posts.push_back(std::move(post));
        }

        /* Raw contact shares that are not attachments of a post. */
        for (const AnnouncedItem &a : s.announced) {
            if (descriptor_ihs.count(a.infohash))
                continue;
            if (a.name.rfind("peeria-post-", 0) == 0)
                continue;
            if (attached.count(a.infohash))
                continue;
            if (a.name == "profile" || a.name == "contact")
                continue;

            PostItem post;
            post.id = a.infohash;
            post.author_pk_hex = a.sender_pk_hex;
            post.self = false;
            post.author_name = name_for_pk(a.sender_pk_hex);
            post.timestamp = a.last_seen;
            const std::string kind = mediaKind(a.name);
            MediaRef mr;
            mr.infohash = a.infohash;
            mr.name = a.name;
            mr.size = a.size;
            mr.mime = mediaMime(a.name);
            mr.kind = kind;
            MediaItem mi = make_media(mr);
            if (kind == "text" && mi.available) {
                auto it = by_ih.find(a.infohash);
                if (it != by_ih.end() && it->second && !it->second->filepath.empty())
                    post.text = readTextFileLimited(it->second->filepath, 16384);
            }
            post.title = a.name;
            post.media.push_back(std::move(mi));
            const bool auto_fetch = (kind == "image" || kind == "video" ||
                                     kind == "audio") ||
                                    (kind == "text" && a.size <= 512 * 1024);
            if (auto_fetch && !companion_mode)
                ensure_fetch(a.sender_pk_hex, a.infohash, a.name);
            posts.push_back(std::move(post));
        }

        /* Auto-fetch media embedded in structured chat messages (not in
           companion mode, which only stores parent post content). */
        if (!companion_mode) {
            std::vector<MessageItem> msgs_copy;
            {
                std::lock_guard<std::mutex> lk(m_state_mutex);
                msgs_copy = m_messages;
            }
            for (const MessageItem &m : msgs_copy) {
                std::string msg_text;
                std::vector<MediaRef> refs;
                if (!parseMessagePayload(m.text, msg_text, refs))
                    continue;
                for (const MediaRef &mr : refs) {
                    if (!mr.collection.empty() && !mr.path.empty())
                        continue;
                    ensure_fetch(m.peer_pk_hex, mr.infohash, mr.name);
                }
            }
        }

        std::sort(posts.begin(), posts.end(), [](const PostItem &a, const PostItem &b) {
            if (a.timestamp != b.timestamp)
                return a.timestamp > b.timestamp;
            return a.id > b.id;
        });
        for (PostItem &post : posts)
            fillPostStats(post, d);
        s.posts = std::move(posts);
    }, 30000);

    if (!ok) {
        s.error = "daemon is not available";
        s.ok = false;
    } else {
        s.ok = true;
    }

    if (m_profile_signed)
        s.profile_published = true;
    {
        std::lock_guard<std::mutex> slock(m_sync_mutex);
        s.read_state = m_read_state;
        for (const auto &kv : m_fork_warnings)
            s.fork_warnings.push_back(kv.second);
    }
    fillEndorsementSnapshot(s);
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        s.dht_good = m_dht_good;
        s.dht_dubious = m_dht_dubious;
        s.dht_cached = m_dht_cached;
        s.dht_incoming = m_dht_incoming;
        s.backup_all = m_backup_all;
        s.messages = m_messages;
        s.activity = m_activity;
    }
    if (m_catalog) {
        for (const MessageItem &m : s.messages) {
            std::string text;
            std::vector<MediaRef> refs;
            if (!parseMessagePayload(m.text, text, refs))
                continue;
            for (const MediaRef &ref : refs) {
                if (!peeria::catalog::isHex(ref.collection, 64) ||
                    ref.path.empty())
                    continue;
                const std::string key = ref.collection + ":" + ref.path;
                CatalogMediaStatus st;
                peeria::catalog::CollectionManifest manifest;
                std::string cerr;
                if (m_catalog->getCollection(ref.collection, manifest,
                                             cerr)) {
                    st.known = true;
                    bool have_hashes = false;
                    m_catalog->hasCollectionBlockHashes(
                        ref.collection, have_hashes, cerr);
                    if (have_hashes) {
                        st.block_count = manifest.block_size > 0
                            ? (manifest.total_size + manifest.block_size - 1) /
                                  manifest.block_size
                            : 0;
                        m_catalog->countPresentBlocks(ref.collection,
                                                      st.blocks_present, cerr);
                    }
                    std::string local, mime;
                    uint64_t size = 0;
                    if (catalogCollectionFileInfo(ref.collection, ref.path,
                                                  local, mime, size, cerr)) {
                        st.available = true;
                        st.size = size;
                        st.mime = mime;
                        const std::string kind = ref.kind.empty()
                            ? mediaKind(ref.name)
                            : ref.kind;
                        if (kind == "text")
                            st.text_preview = readTextFileLimited(local, 8192);
                    } else {
                        st.size = ref.size;
                        st.mime = ref.mime;
                    }
                }
                s.catalog_media[key] = std::move(st);
            }
        }
    }
    return s;
}

bool Node::publishProfile(std::string &entry_id, std::string &error)
{
    entry_id.clear();
    error.clear();
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::string profile_name;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        const char *pn = p2pp_daemon_get_profile_name(d);
        profile_name = pn ? pn : "";
    }, 10000);
    if (!synced) {
        error = "daemon is not available";
        return false;
    }
    std::string clean;
    for (unsigned char c : profile_name) {
        if (c < 0x20 || c == 0x7f)
            continue;
        clean.push_back(static_cast<char>(c));
        if (clean.size() >= 128)
            break;
    }
    if (clean.empty())
        clean = m_cfg.name.empty() ? "Peeria Node" : m_cfg.name;
    if (clean.empty())
        clean = "Peeria Node";
    std::string response;
    if (!publishCatalogProfile(clean, response, error))
        return false;
    flushPendingCatalog();
    peeria::json::Value parsed;
    if (peeria::json::parse(response, parsed) && parsed.isObject()) {
        entry_id = parsed.getString("id", "");
        if (!entry_id.empty()) {
            m_profile_entry_id = entry_id;
            m_profile_signed = true;
            std::ofstream ef(m_cfg.data_dir + "/profile_entry_id",
                             std::ios::trunc);
            if (ef)
                ef << entry_id << '\n';
        }
    }
    broadcastProfileEnvelope(clean);
    addActivity("profile", "Profile published");
    return true;
}

void Node::enqueueMessageMediaFetch(const std::string &sender_pk_hex,
                                    const std::string &raw_message)
{
    std::string text;
    std::vector<MediaRef> refs;
    if (!parseMessagePayload(raw_message, text, refs))
        return;
    if (m_cfg.companion_enabled) {
        const std::string parent = companionParentPk();
        if (!parent.empty() && sender_pk_hex != parent)
            return;
    }
    std::lock_guard<std::mutex> lock(m_message_media_mutex);
    for (const MediaRef &ref : refs) {
        if (!peeria::catalog::isHex(ref.collection, 64) || ref.path.empty())
            continue;
        bool exists = false;
        for (const PendingMessageMedia &p : m_pending_message_media) {
            if (p.collection == ref.collection && p.path == ref.path) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            PendingMessageMedia pending;
            pending.sender_pk = sender_pk_hex;
            pending.collection = ref.collection;
            pending.path = ref.path;
            m_pending_message_media.push_back(std::move(pending));
        }
    }
}

void Node::processPendingMessageMediaFetches()
{
    if (!m_catalog || !m_catalog_sync)
        return;
    std::vector<PendingMessageMedia> items;
    {
        std::lock_guard<std::mutex> lock(m_message_media_mutex);
        if (m_pending_message_media.empty())
            return;
        items.swap(m_pending_message_media);
    }
    const std::string parent_pk = companionParentPk();
    for (PendingMessageMedia &item : items) {
        if (m_cfg.companion_enabled && !parent_pk.empty() &&
            item.sender_pk != parent_pk)
            continue;
        std::string err;
        bool exists = false;
        m_catalog->hasCollection(item.collection, exists, err);
        if (!exists) {
            requestCatalogCollectionMessage(item.sender_pk, item.collection, false);
            if (++item.attempts < 120) {
                std::lock_guard<std::mutex> lock(m_message_media_mutex);
                m_pending_message_media.push_back(std::move(item));
            }
            continue;
        }
        bool have_hashes = false;
        m_catalog->hasCollectionBlockHashes(item.collection, have_hashes, err);
        if (!have_hashes) {
            requestCatalogCollectionMessage(item.sender_pk, item.collection, true);
            if (++item.attempts < 120) {
                std::lock_guard<std::mutex> lock(m_message_media_mutex);
                m_pending_message_media.push_back(std::move(item));
            }
            continue;
        }
        std::string response;
        fetchCatalogCollectionContent(item.collection, {item.path}, response, err);
        std::string local_path, mime;
        uint64_t file_size = 0;
        if (catalogCollectionFileInfo(item.collection, item.path, local_path,
                                      mime, file_size, err))
            continue;
        /* Keep the request queued until verified blocks are actually present
           (transport sessions can be busy/lost and pending blocks can time out). */
        if (++item.attempts < 120) {
            std::lock_guard<std::mutex> lock(m_message_media_mutex);
            m_pending_message_media.push_back(std::move(item));
        }
    }
}

void Node::loadAutoShare()
{
    std::ifstream f(m_cfg.data_dir + "/autoshare.json");
    if (!f)
        return;
    std::ostringstream ss;
    ss << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(ss.str(), root) || !root.isObject())
        return;
    std::lock_guard<std::mutex> lock(m_auto_share_mutex);
    m_auto_share_enabled = root.getBool("enabled", false);
    m_auto_share_folder = root.getString("folder", "");
    m_auto_share_recursive = root.getBool("recursive", false);
    m_auto_share_published.clear();
    if (const peeria::json::Value *pv = root.get("published")) {
        if (pv->isArray()) {
            for (const peeria::json::Value &entry : pv->array)
                if (entry.isString() && !entry.string.empty())
                    m_auto_share_published.insert(entry.string);
        }
    }
    m_auto_share_loaded = true;
}

void Node::saveAutoShare() const
{
    bool enabled = false;
    bool recursive = false;
    std::string folder;
    std::set<std::string> published;
    {
        std::lock_guard<std::mutex> lock(m_auto_share_mutex);
        enabled = m_auto_share_enabled;
        recursive = m_auto_share_recursive;
        folder = m_auto_share_folder;
        published = m_auto_share_published;
    }
    std::ostringstream out;
    out << "{\"enabled\":" << (enabled ? "true" : "false")
        << ",\"folder\":" << peeria::json::quote(folder)
        << ",\"recursive\":" << (recursive ? "true" : "false")
        << ",\"published\":[";
    bool first = true;
    for (const std::string &key : published) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(key);
    }
    out << "]}\n";
    const std::string path = m_cfg.data_dir + "/autoshare.json";
    const std::string tmp = path + ".tmp";
    std::ofstream f(tmp, std::ios::trunc);
    if (!f)
        return;
    f << out.str();
    f.close();
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
}

void Node::scanAutoShareFolder()
{
    if (m_auto_share_scanning.exchange(true))
        return;
    struct ScanGuard {
        std::atomic<bool> &flag;
        ~ScanGuard() { flag.store(false); }
    } guard{m_auto_share_scanning};
    if (!m_catalog || !m_catalog_sync || !m_running.load() || m_finished.load())
        return;
    bool enabled = false;
    bool recursive = false;
    std::string folder;
    std::set<std::string> published;
    {
        std::lock_guard<std::mutex> lock(m_auto_share_mutex);
        enabled = m_auto_share_enabled;
        recursive = m_auto_share_recursive;
        folder = m_auto_share_folder;
        published = m_auto_share_published;
    }
    if (!enabled || folder.empty())
        return;
    const uint64_t now_sec = static_cast<uint64_t>(std::time(nullptr));
    {
        std::lock_guard<std::mutex> lock(m_auto_share_mutex);
        if (m_auto_share_last_scan != 0 &&
            now_sec - m_auto_share_last_scan < 15)
            return;
        m_auto_share_last_scan = now_sec;
    }
    std::error_code ec;
    const std::filesystem::path root =
        std::filesystem::weakly_canonical(folder, ec);
    if (ec || !std::filesystem::is_directory(root, ec) || ec)
        return;
    const std::filesystem::path data_root =
        std::filesystem::weakly_canonical(m_cfg.data_dir, ec);
    struct Candidate {
        std::string path;
        std::string rel;
        std::string name;
        std::string key;
        std::string mime;
        std::string kind;
        uint64_t size = 0;
    };
    std::vector<Candidate> candidates;
    auto consider = [&](const std::filesystem::directory_entry &entry) {
        std::error_code sec;
        if (!entry.is_regular_file(sec) || sec)
            return;
        const std::filesystem::path p =
            std::filesystem::weakly_canonical(entry.path(), sec);
        if (sec)
            return;
        if (!data_root.empty()) {
            auto it = data_root.begin();
            auto pit = p.begin();
            bool inside = true;
            for (; it != data_root.end(); ++it, ++pit) {
                if (it->empty())
                    continue;
                if (pit == p.end() || *pit != *it) {
                    inside = false;
                    break;
                }
            }
            if (inside)
                return;
        }
        const std::filesystem::path relp =
            std::filesystem::relative(p, root, sec);
        if (sec || relp.empty())
            return;
        const std::string rel = relp.generic_string();
        if (rel.empty() || rel[0] == '/' ||
            rel.find('\\') != std::string::npos)
            return;
        size_t start = 0;
        while (start <= rel.size()) {
            size_t slash = rel.find('/', start);
            const std::string part = rel.substr(
                start, slash == std::string::npos ? std::string::npos
                                                  : slash - start);
            if (part.empty() || part[0] == '.')
                return;
            if (slash == std::string::npos)
                break;
            start = slash + 1;
        }
        const uint64_t size =
            static_cast<uint64_t>(std::filesystem::file_size(p, sec));
        if (sec || size == 0)
            return;
        std::error_code tec;
        const auto mtime = std::filesystem::last_write_time(p, tec);
        const long long mcount = tec
            ? 0
            : static_cast<long long>(mtime.time_since_epoch().count());
        const std::string name = p.filename().string();
        const std::string key = rel + "|" + std::to_string(size) + "|" +
                                std::to_string(mcount);
        if (published.count(key))
            return;
        Candidate c;
        c.path = p.string();
        c.rel = rel;
        c.name = name;
        c.key = key;
        c.mime = mediaMime(name);
        c.kind = mediaKind(name);
        c.size = size;
        candidates.push_back(std::move(c));
    };
    if (recursive) {
        for (std::filesystem::recursive_directory_iterator it(root, ec), end;
             !ec && it != end && candidates.size() < 64; it.increment(ec))
            consider(*it);
    } else {
        for (std::filesystem::directory_iterator it(root, ec), end;
             !ec && it != end && candidates.size() < 64; it.increment(ec))
            consider(*it);
    }
    if (ec || candidates.empty())
        return;

    std::vector<std::string> newly_published;
    for (const Candidate &c : candidates) {
        peeria::catalog::ContentFileSource src;
        src.path = c.rel;
        src.source_path = c.path;
        src.mime = c.mime;
        src.kind = c.kind;
        std::string response;
        std::string err;
        if (!publishCatalogCollectionLocal(c.rel, {src}, response, err))
            continue;
        peeria::json::Value parsed;
        if (!peeria::json::parse(response, parsed) || !parsed.isObject())
            continue;
        const std::string collection_id = parsed.getString("id", "");
        if (!peeria::catalog::isHex(collection_id, 64))
            continue;
        peeria::catalog::FeedMediaRef ref;
        ref.collection = collection_id;
        ref.path = c.rel;
        ref.name = c.name;
        ref.size = c.size;
        ref.mime = c.mime;
        ref.kind = c.kind;
        if (!publishCatalogEntry("post", "", {ref}, "", "", response, err))
            continue;
        newly_published.push_back(c.key);
    }
    if (newly_published.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(m_auto_share_mutex);
        for (const std::string &key : newly_published)
            m_auto_share_published.insert(key);
    }
    saveAutoShare();
    flushPendingCatalog();
    addActivity("catalog", "Auto-shared " +
                               std::to_string(newly_published.size()) +
                               " file(s) from auto-share folder");
}

bool Node::setAutoShare(bool enabled, const std::string &folder,
                        bool recursive, std::string &error)
{
    if (m_cfg.companion_enabled) {
        error = "auto-share is disabled in companion mode";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_auto_share_mutex);
        m_auto_share_enabled = enabled;
        m_auto_share_folder = folder;
        m_auto_share_recursive = recursive;
        m_auto_share_loaded = true;
        m_auto_share_last_scan = 0;
    }
    saveAutoShare();
    if (enabled)
        scanAutoShareFolder();
    return true;
}

bool Node::backupAll()
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_backup_all;
}

bool Node::setBackupAll(bool enabled)
{
    bool ok = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
            for (int i = 0; i < count; ++i)
                p2pp_daemon_set_contact_auto_download(d, contacts[i].pk, enabled ? 1 : 0);
        }
    }, 30000);
    if (!ok)
        return false;

    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_backup_all = enabled;
    }
    std::ofstream f(m_cfg.data_dir + "/backup_all", std::ios::trunc);
    if (f)
        f << (enabled ? "1" : "0") << '\n';
    addActivity("settings", std::string("Backup-all ") + (enabled ? "enabled" : "disabled"));
    return true;
}
