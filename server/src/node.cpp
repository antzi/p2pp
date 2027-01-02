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
#include "node_file_at_rest.h"
#include "seed_at_rest.h"
#include "server_link_preview.h"
#include "worker_controller.h"

extern "C" {
#include "p2pp/log.h"
#include "p2pp/bt_metadata.h"
#include "p2pp/identity.h"
#include "p2pp/net_addr.h"
}

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.17.0"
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

int Node::seedLoadCallback(void *userdata, const char *name, uint8_t out[32])
{
    if (!userdata)
        return -1;
    return static_cast<Node *>(userdata)->loadSeedBytes(name, out);
}

int Node::seedSaveCallback(void *userdata, const char *name,
                           const uint8_t seed[32])
{
    if (!userdata)
        return -1;
    return static_cast<Node *>(userdata)->saveSeedBytes(name, seed);
}

void Node::setSeedError(const std::string &error)
{
    std::lock_guard<std::mutex> lock(m_seed_error_mutex);
    m_seed_error = error;
}

std::string Node::seedError() const
{
    std::lock_guard<std::mutex> lock(m_seed_error_mutex);
    return m_seed_error;
}

int Node::loadSeedBytes(const char *name, uint8_t out[32])
{
    if (!name || !out)
        return -1;
    bool found = false;
    std::string error;
    if (!peeria::readSeedFile(m_cfg.data_dir, name, m_cfg.seed_key_file,
                              out, found, error)) {
        setSeedError(std::string("seed load failed for ") + name + ": " + error);
        return -1;
    }
    setSeedError("");
    return found ? 1 : 0;
}

int Node::saveSeedBytes(const char *name, const uint8_t seed[32])
{
    if (!name || !seed)
        return -1;
    std::string error;
    if (!peeria::saveSeedFile(m_cfg.data_dir, name, m_cfg.seed_key_file,
                              seed, error)) {
        setSeedError(std::string("seed save failed for ") + name + ": " + error);
        return -1;
    }
    setSeedError("");
    return 0;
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
    if (!m_cfg.seed_key_file.empty()) {
        std::string seed_error;
        if (!peeria::validateSeedKeyFile(m_cfg.seed_key_file, m_cfg.data_dir,
                                         seed_error)) {
            error = "seed key file invalid: " + seed_error;
            return false;
        }
    }

    loadMessages();
    loadPeerPolicy();
    loadChannelSubscriptions();
    loadContactAutoDownloadPrefs();
    loadRetentionSettings();
    loadAiConfig();
    loadAiSyncState();
    m_live_chunks = peeria::live::LiveChunkStore(m_cfg.data_dir);
    loadLiveSeedSettings();
    loadDirectContactShares();
    {
        bool lp_enabled = m_cfg.link_previews;
        std::ifstream lp_file(m_cfg.data_dir + "/link_previews");
        if (lp_file) {
            std::string v;
            std::getline(lp_file, v);
            lp_enabled = (v == "1" || v == "true" || v == "on");
        }
        m_link_previews = std::make_unique<LinkPreviewService>(m_cfg.data_dir,
                                                               lp_enabled);
    }
    {
        std::ifstream ar_file(m_cfg.data_dir + "/auto_rotate_on_compromise");
        if (ar_file) {
            std::string v;
            std::getline(ar_file, v);
            m_auto_rotate_on_compromise =
                (v == "1" || v == "true" || v == "on");
        }
    }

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
    pc.dht_read_only = m_cfg.dht_read_only ? 1 : 0;
    pc.utp_enabled = m_cfg.utp_enabled ? 1 : 0;
    pc.skip_lan_discovery = m_cfg.lan_discovery ? 0 : 1;
    if (!m_cfg.advertise_addrs.empty())
        std::snprintf(pc.advertise_addrs, sizeof(pc.advertise_addrs), "%s",
                      m_cfg.advertise_addrs.c_str());
    pc.seed_userdata = this;
    pc.seed_load = &Node::seedLoadCallback;
    pc.seed_save = &Node::seedSaveCallback;

    m_daemon = p2pp_daemon_create(&pc);
    if (!m_daemon) {
        error = "failed to create Peeria core daemon";
        const std::string seed_error = seedError();
        if (!seed_error.empty())
            error += ": " + seed_error;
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
        /* Retire legacy core torrent auto-download: contacts' auto-fetch
           preference now drives catalog collection caching instead. */
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
            for (int i = 0; i < count; ++i)
                p2pp_daemon_set_contact_auto_download(d, contacts[i].pk, 0);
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
    refreshKnownContactsCache();
    {
        std::set<std::string> contacts;
        {
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            contacts = m_known_contacts;
        }
        const std::string self = identityPkHex();
        for (const std::string &peer : contacts) {
            if (peer == self || !peeria::catalog::isHex(peer, 64))
                continue;
            bool found = false;
            peeria::peer::FollowRecord rec;
            std::string ferr;
            {
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                if (m_catalog)
                    m_catalog->getFollowRecord(self, peer, rec, found, ferr);
            }
            if (!found || rec.action != "follow") {
                std::string send_err;
                sendFollowRecord(peer, "follow", send_err);
            }
        }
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
        loadMirrorUnpinned();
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

bool Node::startWorkerController(std::string &error)
{
    if (!m_worker_controller)
        m_worker_controller = std::make_unique<WorkerController>(*this, m_cfg);
    return m_worker_controller->start(error);
}

void Node::stopWorkerController()
{
    if (m_worker_controller)
        m_worker_controller->stop();
}

void Node::stop()
{
    stopWorkerController();
    m_content_stop.store(true);
    m_content_cv.notify_all();
    if (m_companion)
        m_companion->stop();
    if (m_daemon && !m_finished.load())
        p2pp_daemon_stop(m_daemon);
}

std::string Node::linkPreviewJson(const std::string &url, bool fetch,
                                std::string &error, bool force)
{
    if (!m_link_previews) {
        error = "link preview service unavailable";
        return std::string();
    }
    return m_link_previews->previewJson(url, fetch, error, force);
}

bool Node::linkPreviewImage(const std::string &key, std::string &path,
                            std::string &mime, std::string &error) const
{
    if (!m_link_previews) {
        error = "link preview service unavailable";
        return false;
    }
    return m_link_previews->imageFile(key, path, mime, error);
}

bool Node::resolveVideoLink(const std::string &url, std::string &stream_url,
                            std::string &media_kind, std::string &title,
                            std::string &error)
{
    if (!m_link_previews) {
        error = "link preview service unavailable";
        return false;
    }
    return m_link_previews->resolveVideoStream(url, stream_url, media_kind,
                                               title, error);
}

bool Node::linkPreviewsEnabled() const
{
    return m_link_previews ? m_link_previews->enabled() : m_cfg.link_previews;
}

bool Node::setLinkPreviews(bool enabled, std::string &error)
{
    error.clear();
    if (!m_link_previews) {
        error = "link preview service unavailable";
        return false;
    }
    m_link_previews->setEnabled(enabled);
    std::ofstream f(m_cfg.data_dir + "/link_previews", std::ios::trunc);
    if (f) f << (enabled ? "1" : "0") << "\n";
    return true;
}

std::string Node::companionStatusJson()
{
    std::string base = m_companion
        ? m_companion->statusJson()
        : std::string("{\"enabled\":false,\"paired\":false}");
    if (!base.empty() && base.back() == '}') {
        base.pop_back();
        base += ",\"dht_assist\":" + companionDhtAssistJson() + "}";
    }
    return base;
}

std::string Node::companionDhtAssistJson() const
{
    const bool paired = !companionParentPk().empty();
    const bool capability = paired && m_companion &&
                            m_companion->hasCapability("tunnel");
    const bool active = m_cfg.companion_enabled && m_cfg.dht_assist &&
                        capability;
    uint64_t last = 0;
    uint64_t count = 0;
    std::vector<std::string> targets;
    std::string error;
    {
        std::lock_guard<std::mutex> lock(m_dht_assist_mutex);
        last = m_dht_assist_last;
        count = m_dht_assist_count;
        targets = m_dht_assist_targets;
        error = m_dht_assist_error;
    }
    std::ostringstream out;
    out << "{\"enabled\":" << (m_cfg.dht_assist ? "true" : "false")
        << ",\"active\":" << (active ? "true" : "false")
        << ",\"paired\":" << (paired ? "true" : "false")
        << ",\"port\":" << m_cfg.tunnel_port
        << ",\"host\":" << peeria::json::quote(m_cfg.public_host)
        << ",\"interval_seconds\":120"
        << ",\"last_announce_at\":" << last
        << ",\"count\":" << count
        << ",\"targets\":[";
    for (size_t i = 0; i < targets.size(); ++i) {
        if (i) out << ",";
        out << peeria::json::quote(targets[i]);
    }
    out << "],\"error\":" << peeria::json::quote(error) << "}";
    return out.str();
}

void Node::assistCompanionDht()
{
    if (!m_cfg.companion_enabled || !m_cfg.dht_assist || !m_companion)
        return;
    const std::string parent = companionParentPk();
    if (parent.empty() || !m_companion->hasCapability("tunnel"))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::vector<std::string> previous;
    uint64_t last = 0;
    {
        std::lock_guard<std::mutex> lock(m_dht_assist_mutex);
        last = m_dht_assist_last;
        previous = m_dht_assist_targets;
    }
    constexpr uint64_t kIntervalSeconds = 120;
    if (last > 0 && now < last + kIntervalSeconds)
        return;

    std::vector<std::string> targets;
    targets.push_back(lower(parent));
    {
        std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
        std::string ignored;
        if (!m_companion_directory_loaded)
            loadCompanionDirectoryLocked(ignored);
        if (m_companion_directory_loaded) {
            for (const DeviceDirectoryEntry &e : m_companion_directory.devices) {
                if (e.revoked)
                    continue;
                std::string pk = lower(e.device_pk);
                p2pp_device_cert_t cert;
                if (!e.cert_token.empty() &&
                    p2pp_device_cert_from_token(e.cert_token.c_str(), &cert) == 0) {
                    pk = toHex(cert.device_pk, 32);
                }
                if (!looksLikeHex(pk, 64))
                    continue;
                if (std::find(targets.begin(), targets.end(), pk) == targets.end())
                    targets.push_back(pk);
            }
        }
    }

    int announced = 0;
    std::string error;
    const bool ok = callSync([&](p2pp_daemon_t *d) {
        for (const std::string &pk_hex : targets) {
            std::string raw;
            if (pk_hex.size() != 64 || !fromHexString(pk_hex, raw) ||
                raw.size() != 32)
                continue;
            uint8_t pk[32];
            std::memcpy(pk, raw.data(), 32);
            if (p2pp_daemon_announce_endpoint(d, pk,
                                              static_cast<uint16_t>(m_cfg.tunnel_port)) == 0)
                announced++;
        }
    }, 10000);
    if (!ok)
        error = "daemon unavailable";
    else if (announced == 0)
        error = "no DHT announce scheduled";
    {
        std::lock_guard<std::mutex> lock(m_dht_assist_mutex);
        m_dht_assist_last = now;
        m_dht_assist_count++;
        m_dht_assist_targets = targets;
        m_dht_assist_error = error;
    }
    if (announced > 0 && targets != previous) {
        addActivity("companion",
                    "DHT assist: announced parent tunnel endpoint " +
                        m_cfg.public_host + ":" +
                        std::to_string(m_cfg.tunnel_port));
    }
}

void Node::maybeConnectParentTunnel()
{
    if (m_cfg.parent_tunnel.empty())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const uint64_t last = m_parent_tunnel_last_attempt.load();
    if (last > 0 && now < last + 15)
        return;
    m_parent_tunnel_last_attempt.store(now);

    const std::string &endpoint = m_cfg.parent_tunnel;
    char host[128];
    uint16_t port = 0;
    if (p2pp_parse_host_port(endpoint.c_str(), host, sizeof(host),
                             &port) != 0)
        return;

    bool connected = false;
    bool scheduled = false;
    const bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *self = p2pp_daemon_get_identity_pk(d);
        if (!self)
            return;
        if (p2pp_daemon_has_peer_identity(d, self)) {
            connected = true;
            return;
        }
        if (p2pp_daemon_connect_contact_addr(d, self, host, port) == 0)
            scheduled = true;
    }, 10000);
    if (!ok)
        return;
    if (connected) {
        m_parent_tunnel_last_connected.store(now);
        return;
    }
    if (scheduled) {
        const uint64_t n = ++m_parent_tunnel_attempts;
        if (n == 1)
            addActivity("companion",
                        "Reusing companion tunnel endpoint " + endpoint +
                            " to reach primary device");
    }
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
        if (m_mailbox)
            m_mailbox->clear();
        resetCompanionPresence();
        {
            std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
            clearCompanionDirectoryLocked();
        }
        {
            std::lock_guard<std::mutex> lock(m_dht_assist_mutex);
            m_dht_assist_last = 0;
            m_dht_assist_count = 0;
            m_dht_assist_targets.clear();
            m_dht_assist_error.clear();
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
        if (m_mailbox)
            m_mailbox->clear();
        resetCompanionPresence();
        {
            std::lock_guard<std::mutex> lock(m_companion_directory_mutex);
            clearCompanionDirectoryLocked();
        }
        {
            std::lock_guard<std::mutex> lock(m_dht_assist_mutex);
            m_dht_assist_last = 0;
            m_dht_assist_count = 0;
            m_dht_assist_targets.clear();
            m_dht_assist_error.clear();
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

int Node::pruneCacheOnDaemon(uint64_t *freed_out)
{
    if (freed_out) *freed_out = 0;
    uint64_t quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
    }
    if (quota == 0) return 0;
    std::vector<RetentionPostPlan> retention_posts;
    std::map<std::string, RetentionCollectionPlan> retention;
    buildRetentionPlan("", retention_posts, retention);
    uint64_t used = 0;
    struct CatalogCandidate {
        uint64_t received_at = 0;
        uint64_t size = 0;
        std::string id;
        int priority = 0;
        uint64_t retain_until = 0;
        bool stop = false;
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
                if (pinned)
                    continue;
                if (isCollectionPublicExported(entry.first))
                    continue;
                CatalogCandidate cc;
                cc.received_at = entry.second;
                cc.size = cbytes;
                cc.id = entry.first;
                auto rit = retention.find(entry.first);
                if (rit != retention.end() && rit->second.has_references) {
                    const RetentionCollectionPlan &rp = rit->second;
                    if (rp.protected_item && rp.keep)
                        continue;
                    cc.stop = rp.stop_seeding;
                    cc.priority = rp.stop_seeding ? -100000 : rp.priority;
                    cc.retain_until = rp.retain_until;
                }
                catalog_candidates.push_back(std::move(cc));
            }
        }
    }
    if (catalog_candidates.empty())
        return 0;
    std::sort(catalog_candidates.begin(), catalog_candidates.end(),
              [](const CatalogCandidate &a, const CatalogCandidate &b) {
                  if (a.stop != b.stop)
                      return a.stop > b.stop;
                  if (a.priority != b.priority)
                      return a.priority < b.priority;
                  const uint64_t au =
                      a.retain_until == 0 ? ~uint64_t(0) : a.retain_until;
                  const uint64_t bu =
                      b.retain_until == 0 ? ~uint64_t(0) : b.retain_until;
                  if (au != bu)
                      return au < bu;
                  if (a.received_at != b.received_at)
                      return a.received_at < b.received_at;
                  return a.id < b.id;
              });
    int removed = 0;
    uint64_t freed = 0;
    for (const CatalogCandidate &c : catalog_candidates) {
        if (used <= quota && !c.stop) break;
        bool in_flight = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (const auto &kv : m_pending_blocks) {
                if (kv.second.collection == c.id) {
                    in_flight = true;
                    break;
                }
            }
            if (m_active_streams.count(c.id))
                in_flight = true;
        }
        if (in_flight) continue;
        std::vector<uint64_t> dropped_blocks;
        std::string derr;
        if (m_catalog)
            m_catalog->listPresentBlocks(c.id, dropped_blocks, derr);
        std::error_code ec;
        const std::string root =
            (std::filesystem::path(m_cfg.data_dir) / "collections" / c.id)
                .string();
        std::filesystem::remove_all(root, ec);
        if (ec) continue;
        std::string cerr;
        const bool cleared = m_catalog && m_catalog->clearPresentBlocks(c.id, cerr);
        if (!dropped_blocks.empty())
            announceBlocksDropped(
                c.id, peeria::catalog::compressBlockRanges(dropped_blocks));
        if (!cleared)
            continue;
        used = used > c.size ? used - c.size : 0;
        freed += c.size;
        removed++;
    }
    if (freed_out) *freed_out = freed;
    if (removed > 0) {
        addActivity("cache", "Pruned " + std::to_string(removed) +
                                " unpinned cached collection(s)");
        std::ostringstream ev;
        ev << "{\"removed\":" << removed << ",\"freed_bytes\":" << freed << "}";
        publishStreamEvent("cache", ev.str());
    }
    return removed;
}

bool Node::pruneCache(std::string &response_json, std::string &error)
{
    uint64_t freed = 0;
    int removed = pruneCacheOnDaemon(&freed);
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

namespace {

size_t messageLogMaxBytes()
{
    constexpr size_t kDefault = 8u * 1024u * 1024u;
    const char *v = std::getenv("PEERIA_MESSAGE_LOG_MAX_BYTES");
    if (!v || !*v)
        return kDefault;
    char *end = nullptr;
    unsigned long long n = std::strtoull(v, &end, 10);
    if (!end || *end != '\0' || n < 1024)
        return kDefault;
    if (n > (1ULL << 30))
        n = (1ULL << 30);
    return static_cast<size_t>(n);
}

std::string formatMessageLogLine(const MessageItem &msg)
{
    std::ostringstream line;
    line << msg.timestamp << '\t' << (msg.outgoing ? 1 : 0) << '\t'
         << msg.peer_pk_hex << '\t' << toHexString(msg.text) << '\n';
    return line.str();
}

void parseMessageLogLine(const std::string &line, size_t max_bytes,
                         std::vector<MessageItem> &loaded)
{
    if (line.empty())
        return;
    if (line.size() > max_bytes * 4 + 256)
        return;
    /* timestamp \t outgoing \t peer_hex \t hex_text */
    size_t t1 = line.find('\t');
    size_t t2 = (t1 == std::string::npos) ? std::string::npos : line.find('\t', t1 + 1);
    size_t t3 = (t2 == std::string::npos) ? std::string::npos : line.find('\t', t2 + 1);
    if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos)
        return;
    MessageItem m;
    m.timestamp = std::strtoull(line.substr(0, t1).c_str(), nullptr, 10);
    m.outgoing = (line.substr(t1 + 1, t2 - t1 - 1) == "1");
    m.peer_pk_hex = line.substr(t2 + 1, t3 - t2 - 1);
    std::string raw;
    if (!fromHexString(line.substr(t3 + 1), raw))
        return;
    m.text = raw;
    loaded.push_back(std::move(m));
}

void loadMessageLogFile(const std::string &path, const std::string &key_file,
                        size_t max_bytes, std::vector<MessageItem> &loaded)
{
    std::string raw;
    bool exists = false;
    std::string error;
    if (!peeria::readAtRestFile(path, key_file, raw, exists, error, true)) {
        P2PP_WARN("messages log %s could not be read: %s", path.c_str(),
                  error.c_str());
        return;
    }
    if (!exists)
        return;
    if (raw.size() > max_bytes) {
        const size_t cut = raw.size() - max_bytes;
        const size_t newline = raw.find('\n', cut);
        if (newline == std::string::npos)
            raw.clear();
        else
            raw.erase(0, newline + 1);
    }
    std::istringstream in(raw);
    std::string line;
    while (std::getline(in, line))
        parseMessageLogLine(line, max_bytes, loaded);
}

} // namespace

void Node::loadMessages()
{
    const size_t max_bytes = messageLogMaxBytes();
    std::vector<MessageItem> loaded;
    const std::string base = m_cfg.data_dir + "/messages.log";
    loadMessageLogFile(base + ".1", m_cfg.seed_key_file, max_bytes, loaded);
    loadMessageLogFile(base, m_cfg.seed_key_file, max_bytes, loaded);
    if (loaded.size() > 5000)
        loaded.erase(loaded.begin(), loaded.begin() + (loaded.size() - 5000));
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_messages = std::move(loaded);
}

void Node::appendMessageFile(const MessageItem &msg)
{
    const std::string path = m_cfg.data_dir + "/messages.log";
    const size_t max_bytes = messageLogMaxBytes();
    std::error_code ec;
    uint64_t size = std::filesystem::file_size(path, ec);
    if (!m_cfg.seed_key_file.empty()) {
        std::string existing;
        bool exists = false;
        std::string error;
        if (!peeria::readAtRestFile(path, m_cfg.seed_key_file, existing,
                                    exists, error, true)) {
            P2PP_WARN("messages log %s could not be read for append: %s",
                      path.c_str(), error.c_str());
            return;
        }
        if (!ec && size >= max_bytes) {
            std::error_code rec;
            std::filesystem::rename(path, path + ".1", rec);
            if (rec)
                P2PP_WARN("messages log rotation failed: %s",
                          rec.message().c_str());
            existing.clear();
        }
        existing += formatMessageLogLine(msg);
        if (!peeria::writeAtRestFile(path, m_cfg.seed_key_file, existing,
                                     error))
            P2PP_WARN("messages log %s could not be written: %s", path.c_str(),
                      error.c_str());
        return;
    }
    if (!ec && size >= max_bytes) {
        std::error_code rec;
        std::filesystem::rename(path, path + ".1", rec);
        if (rec) {
            /* Fall back to truncating the active log if rotation failed. */
            std::ofstream trunc(path, std::ios::trunc);
        }
    }
    std::ofstream f(path, std::ios::app);
    if (!f)
        return;
    f << formatMessageLogLine(msg);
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

bool Node::allowInboundRate(const std::string &key, uint32_t limit_per_min)
{
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(m_state_mutex);
    auto it = m_inbound_rates.find(key);
    if (it == m_inbound_rates.end()) {
        if (m_inbound_rates.size() >= 4096) {
            for (auto rit = m_inbound_rates.begin();
                 rit != m_inbound_rates.end();) {
                if (now > rit->second.first + 60)
                    rit = m_inbound_rates.erase(rit);
                else
                    ++rit;
            }
            if (m_inbound_rates.size() >= 4096)
                m_inbound_rates.clear();
        }
        m_inbound_rates.emplace(key, std::make_pair(now, 1u));
        return true;
    }
    if (now > it->second.first + 60) {
        it->second.first = now;
        it->second.second = 1;
        return true;
    }
    if (it->second.second >= limit_per_min)
        return false;
    it->second.second++;
    return true;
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
    case P2PP_EVENT_MESSAGE_RECEIVED: {
        std::string sender = toHex(event->u.message.sender_pk, 32);
        if (!allowInboundRate("msg:" + sender, 300)) {
            P2PP_WARN("rate limiting inbound messages from %s",
                      sender.substr(0, 12).c_str());
            break;
        }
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
            if (parsed_env.kind == "profile")
                cap = "profile";
            else if (parsed_env.kind == "directory" || parsed_env.kind == "sync")
                cap = "sync";
            else if (parsed_env.kind == "witness" ||
                     parsed_env.kind == "backup_share" ||
                     parsed_env.kind == "backup_compromise" ||
                     parsed_env.kind == "own_share")
                cap = "control";
            else if (parsed_env.kind == "endorsement" ||
                     parsed_env.kind == "withdrawal")
                cap = "endorse";
            else if (parsed_env.kind == "contact_share")
                cap = "post";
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
            if (env.kind == "backup_share") {
                handleBackupShareEnvelope(sender, body);
                break;
            }
            if (env.kind == "backup_compromise") {
                handleBackupCompromiseEnvelope(sender, body);
                break;
            }
            if (env.kind == "own_share") {
                handleOwnDeviceShareEnvelope(sender, body);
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
            if (env.kind == "contact_share") {
                handleContactShareEnvelope(sender, body, true);
                break;
            }
            if (env.kind == "peeria-follow-v1" ||
                env.kind == "peeria-unfollow-v1") {
                handleFollowEnvelope(raw);
                break;
            }
            if (env.kind != "message")
                break;
        }
        if (body.rfind("peeria-endorsement-v1.", 0) == 0) {
            handleEndorsementEnvelope("endorsement", body, true);
            break;
        }
        if (body.rfind("peeria-endorsement-withdrawal-v1.", 0) == 0) {
            handleEndorsementEnvelope("withdrawal", body, true);
            break;
        }
        if (peerIsBlocked(sender))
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
    case P2PP_EVENT_ERROR:
        addActivity("error", std::string("Error: ") +
                    (event->u.error.error ? event->u.error.error : "unknown"));
        break;
    case P2PP_EVENT_CONTACT_ONLINE: {
        onContactOnline(event->u.contact.pk, event->u.contact.device_pk,
                        event->u.contact.has_device_pk != 0);
        const std::string self = identityPkHex();
        const std::string peer = toHex(event->u.contact.pk, 32);
        if (m_catalog && m_daemon && peer != self) {
            std::string raw;
            bool found = false;
            std::string ferr;
            peeria::peer::FollowRecord rec;
            bool is_follow = false;
            {
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                if (m_catalog->getFollowRecord(self, peer, rec, found, ferr) &&
                    found && rec.action == "follow") {
                    bool rfound = false;
                    if (m_catalog->getFollowRecordRaw(self, peer, raw, rfound,
                                                      ferr) &&
                        rfound)
                        is_follow = true;
                }
            }
            if (is_follow && !raw.empty()) {
                uint8_t pk[32];
                if (peeria::catalog::fromHex(peer, pk, 32))
                    p2pp_send_message(m_daemon, pk, raw.data(), raw.size());
            }
        }
        break;
    }
    case P2PP_EVENT_CATALOG_MESSAGE: {
        const std::string sender = toHex(event->u.catalog.sender_pk, 32);
        if (!allowInboundRate("catalog:" + sender, 6000)) {
            P2PP_WARN("rate limiting inbound catalog frames from %s",
                      sender.substr(0, 12).c_str());
            break;
        }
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
    s.seed_at_rest = !m_cfg.seed_key_file.empty();
    s.listen_port = m_cfg.listen_port;
    s.dht_port = m_cfg.dht_port;
    {
        std::lock_guard<std::mutex> plock(m_pins_mutex);
        s.cache_quota_bytes = m_cache_quota_bytes;
    }
    s.profile_entry_id = m_profile_entry_id;
    s.link_previews_enabled = linkPreviewsEnabled();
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
                c.auto_download = contactAutoDownload(c.pk_hex);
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
        {
            uint64_t catalog_bytes = 0, catalog_pinned = 0;
            std::string cerr;
            if (catalogCacheStats(catalog_bytes, catalog_pinned, cerr)) {
                s.cache_used_bytes += catalog_bytes;
                s.cache_pinned_count += static_cast<int>(catalog_pinned);
            }
        }
        s.peers = p2pp_get_peer_count(d);
    }, 30000);

    if (!ok) {
        s.error = "daemon is not available";
        s.ok = false;
    } else {
        s.ok = true;
        {
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            m_known_contacts.clear();
            for (const ContactItem &c : s.contacts)
                m_known_contacts.insert(c.pk_hex);
        }
        for (ContactItem &c : s.contacts) {
            peeria::peer::RelationState st;
            peerRelationState(c.pk_hex, st);
            c.following = true;
            c.follower = st.follower;
            c.friend_rel = st.friend_;
            std::lock_guard<std::mutex> plock(m_peer_policy_mutex);
            c.blocked = m_blocked_peers.count(c.pk_hex) != 0;
            c.allow_conversation = m_allow_conversation.count(c.pk_hex) != 0;
        }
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
        s.auto_rotate_on_compromise = m_auto_rotate_on_compromise;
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
    s.peer_policy_json = peerPolicyJson();
    s.message_requests_json = messageRequestsJson();
    s.channel_subscriptions_json = channelSubscriptionsJson();
    return s;
}

std::string Node::networkDiagnosticsJson()
{
    NodeSnapshot snap = snapshot();
    p2pp_network_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    bool have_stats = false;
    const bool synced = callSync([&](p2pp_daemon_t *d) {
        have_stats = p2pp_daemon_get_network_stats(d, &stats) == 0;
    }, 10000);
    std::ostringstream out;
    out << "{\"ok\":" << (snap.ok ? "true" : "false")
        << ",\"listen_port\":" << snap.listen_port
        << ",\"dht_port\":" << snap.dht_port
        << ",\"utp_enabled\":" << (stats.utp_enabled ? "true" : "false")
        << ",\"utp_shared_dht\":" << (stats.utp_shared_dht ? "true" : "false")
        << ",\"dht_read_only\":" << (stats.dht_read_only ? "true" : "false")
        << ",\"utp_active_links\":" << stats.utp_active_links
        << ",\"utp_connects\":" << stats.utp_connects
        << ",\"utp_accepts\":" << stats.utp_accepts
        << ",\"utp_fallbacks\":" << stats.utp_fallbacks
        << ",\"holepunch_rendezvous\":" << stats.holepunch_rendezvous
        << ",\"holepunch_connects\":" << stats.holepunch_connects
        << ",\"holepunch_errors\":" << stats.holepunch_errors
        << ",\"peers\":" << snap.peers
        << ",\"dht\":{\"good\":" << snap.dht_good
        << ",\"dubious\":" << snap.dht_dubious
        << ",\"cached\":" << snap.dht_cached
        << ",\"incoming\":" << snap.dht_incoming << "}"
        << ",\"cache\":{\"quota_bytes\":" << snap.cache_quota_bytes
        << ",\"used_bytes\":" << snap.cache_used_bytes
        << ",\"pinned_count\":" << snap.cache_pinned_count << "}"
        << ",\"public_url_configured\":"
        << (!m_cfg.public_url.empty() ? "true" : "false")
        << ",\"allow_private_relays\":"
        << (m_cfg.allow_private_relays ? "true" : "false")
        << ",\"stats_available\":" << (synced && have_stats ? "true" : "false")
        << "}\n";
    if (!snap.ok)
        out.str("");
    if (!snap.ok) {
        return std::string();
    }
    return out.str();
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

void Node::loadContactAutoDownloadPrefs()
{
    std::string raw = readTextFileLimited(
        m_cfg.data_dir + "/contact_auto_download.json", 256 * 1024);
    peeria::json::Value root;
    std::lock_guard<std::mutex> lock(m_contact_prefs_mutex);
    m_contact_auto_download.clear();
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return;
    for (const auto &kv : root.object) {
        const std::string pk = lower(kv.first);
        if (!looksLikeHex(pk, 64) || !kv.second.isBool())
            continue;
        m_contact_auto_download[pk] = kv.second.boolean;
    }
}

void Node::saveContactAutoDownloadPrefsLocked() const
{
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto &kv : m_contact_auto_download) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(kv.first) << ":"
            << (kv.second ? "true" : "false");
    }
    out << "}\n";
    std::ofstream f(m_cfg.data_dir + "/contact_auto_download.json",
                    std::ios::binary | std::ios::trunc);
    if (f)
        f << out.str();
}

bool Node::contactAutoDownload(const std::string &pk_hex) const
{
    const bool backup_default = backupAll();
    const std::string pk = lower(pk_hex);
    std::lock_guard<std::mutex> lock(m_contact_prefs_mutex);
    auto it = m_contact_auto_download.find(pk);
    if (it != m_contact_auto_download.end())
        return it->second;
    return backup_default;
}

void Node::setContactAutoDownload(const std::string &pk_hex, bool enabled)
{
    const std::string pk = lower(pk_hex);
    if (!looksLikeHex(pk, 64))
        return;
    std::lock_guard<std::mutex> lock(m_contact_prefs_mutex);
    m_contact_auto_download[pk] = enabled;
    saveContactAutoDownloadPrefsLocked();
}

void Node::removeContactAutoDownload(const std::string &pk_hex)
{
    const std::string pk = lower(pk_hex);
    std::lock_guard<std::mutex> lock(m_contact_prefs_mutex);
    if (m_contact_auto_download.erase(pk) > 0)
        saveContactAutoDownloadPrefsLocked();
}

bool Node::backupAll() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_backup_all;
}

bool Node::autoRotateOnCompromise() const
{
    std::lock_guard<std::mutex> lock(m_state_mutex);
    return m_auto_rotate_on_compromise;
}

bool Node::setAutoRotateOnCompromise(bool enabled)
{
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_auto_rotate_on_compromise = enabled;
    }
    std::ofstream f(m_cfg.data_dir + "/auto_rotate_on_compromise",
                    std::ios::trunc);
    if (f)
        f << (enabled ? "1" : "0") << '\n';
    addActivity("settings", std::string("Auto-rotate on backup compromise ") +
                                (enabled ? "enabled" : "disabled"));
    return true;
}

bool Node::setBackupAll(bool enabled)
{
    std::vector<std::string> contact_pks;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
            for (int i = 0; i < count; ++i)
                contact_pks.push_back(toHex(contacts[i].pk, 32));
        }
    }, 30000);
    if (!ok)
        return false;

    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_backup_all = enabled;
    }
    {
        std::lock_guard<std::mutex> lock(m_contact_prefs_mutex);
        for (const std::string &pk : contact_pks)
            m_contact_auto_download[pk] = enabled;
        saveContactAutoDownloadPrefsLocked();
    }
    std::ofstream f(m_cfg.data_dir + "/backup_all", std::ios::trunc);
    if (f)
        f << (enabled ? "1" : "0") << '\n';
    addActivity("settings", std::string("Backup-all ") + (enabled ? "enabled" : "disabled"));
    return true;
}
