#include "node.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

#include "media.h"

extern "C" {
#include "p2pp/log.h"
}

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.1.0"
#endif

namespace {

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

} // namespace

Node::Node(const ServerConfig &cfg) : m_cfg(cfg), m_backup_all(cfg.backup_all) {}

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
    m_lastProfileSeq.store(static_cast<uint64_t>(std::time(nullptr)));
    p2pp_daemon_set_event_cb(m_daemon, &Node::eventCallback, this);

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
        if (!m_cfg.auto_share.empty())
            p2pp_daemon_set_auto_share(d, 1, m_cfg.auto_share.c_str(),
                                       m_cfg.auto_share_recursive ? 1 : 0);
        if (m_cfg.backup_all) {
            p2pp_contact_t contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i)
                    p2pp_daemon_set_contact_auto_download(d, contacts[i].pk, 1);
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

    if (m_cfg.publish_profile) {
        std::string magnet, err;
        if (!publishProfile(magnet, err))
            addActivity("error", "Startup profile publish failed: " + err);
    }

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
    if (m_daemon && !m_finished.load())
        p2pp_daemon_stop(m_daemon);
}

void Node::join()
{
    if (m_thread.joinable())
        m_thread.join();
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
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_activity.push_back(item);
    if (m_activity.size() > 200)
        m_activity.erase(m_activity.begin(), m_activity.begin() + (m_activity.size() - 200));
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

void Node::recordOutgoingMessage(const std::string &peer_pk_hex, const std::string &text)
{
    MessageItem msg;
    msg.timestamp = static_cast<uint64_t>(std::time(nullptr));
    msg.peer_pk_hex = peer_pk_hex;
    msg.text = text;
    msg.outgoing = true;
    storeMessage(msg);
    addActivity("message", "Message to " + peer_pk_hex.substr(0, 8));
}

void Node::eventCallback(const p2pp_event_t *event, void *userdata)
{
    if (event && userdata)
        static_cast<Node *>(userdata)->onEvent(event);
}

void Node::onEvent(const p2pp_event_t *event)
{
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
    case P2PP_EVENT_DOWNLOAD_COMPLETE:
        addActivity("complete", "Download complete: " +
                    toHex(reinterpret_cast<const uint8_t *>(event->u.progress.infohash), 20));
        break;
    case P2PP_EVENT_MESSAGE_RECEIVED: {
        MessageItem msg;
        msg.timestamp = static_cast<uint64_t>(std::time(nullptr));
        msg.peer_pk_hex = toHex(event->u.message.sender_pk, 32);
        if (event->u.message.msg && event->u.message.msg_len > 0)
            msg.text.assign(event->u.message.msg, event->u.message.msg_len);
        msg.outgoing = false;
        storeMessage(msg);
        addActivity("message", "Message from " + msg.peer_pk_hex.substr(0, 8));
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
    default:
        break;
    }
}

NodeSnapshot Node::snapshot()
{
    NodeSnapshot s;
    s.identity_pk_hex = identityPkHex();
    s.listen_port = m_cfg.listen_port;
    s.dht_port = m_cfg.dht_port;

    bool ok = callSync([&](p2pp_daemon_t *d) {
        const char *pn = p2pp_daemon_get_profile_name(d);
        s.profile_name = pn ? pn : "";

        char magnet[512] = {0};
        if (p2pp_daemon_get_profile_magnet(d, magnet, sizeof(magnet)) == 0) {
            s.profile_magnet = magnet;
            s.profile_published = !s.profile_magnet.empty();
        }

        int enabled = 0, recursive = 0;
        char folder[1024] = {0};
        if (p2pp_daemon_get_auto_share(d, &enabled, folder, sizeof(folder), &recursive) == 0) {
            s.auto_share_enabled = enabled != 0;
            s.auto_share_folder = folder;
            s.auto_share_recursive = recursive != 0;
        }

        p2pp_contact_t contacts[128];
        int contact_count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &contact_count) == 0) {
            s.contacts.reserve(static_cast<size_t>(contact_count));
            for (int i = 0; i < contact_count; ++i) {
                ContactItem c;
                c.pk_hex = toHex(contacts[i].pk, 32);
                c.name = contacts[i].name;
                c.auto_download = contacts[i].auto_download != 0;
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
                t.times_completed = torrents[i].times_completed;
                t.is_seed = torrents[i].is_seed != 0;
                t.is_profile = torrents[i].is_profile != 0;
                s.torrents.push_back(std::move(t));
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
            PostItem post;
            post.descriptor_infohash = t.infohash;
            auto ai = ann_by_ih.find(t.infohash);
            std::string author = ai != ann_by_ih.end() ? ai->second->sender_pk_hex
                                                       : pp.author_pk_hex;
            if (!looksLikeHex(author, 64))
                author = s.identity_pk_hex;
            post.author_pk_hex = author;
            post.self = author == s.identity_pk_hex;
            post.author_name = name_for_pk(author);
            post.id = pp.id.empty() ? t.infohash : pp.id;
            post.timestamp = pp.timestamp ? pp.timestamp : t.added_at;
            post.text = pp.text;
            for (const MediaRef &mr : pp.media) {
                attached.insert(mr.infohash);
                post.media.push_back(make_media(mr));
                ensure_fetch(author, mr.infohash, mr.name);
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
            if (auto_fetch)
                ensure_fetch(a.sender_pk_hex, a.infohash, a.name);
            posts.push_back(std::move(post));
        }

        /* Auto-fetch media embedded in structured chat messages. */
        {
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
                for (const MediaRef &mr : refs)
                    ensure_fetch(m.peer_pk_hex, mr.infohash, mr.name);
            }
        }

        std::sort(posts.begin(), posts.end(), [](const PostItem &a, const PostItem &b) {
            if (a.timestamp != b.timestamp)
                return a.timestamp > b.timestamp;
            return a.id > b.id;
        });
        s.posts = std::move(posts);
    }, 30000);

    if (!ok) {
        s.error = "daemon is not available";
        s.ok = false;
    } else {
        s.ok = true;
    }

    std::lock_guard<std::mutex> lock(m_state_mutex);
    s.dht_good = m_dht_good;
    s.dht_dubious = m_dht_dubious;
    s.dht_cached = m_dht_cached;
    s.dht_incoming = m_dht_incoming;
    s.backup_all = m_backup_all;
    s.messages = m_messages;
    s.activity = m_activity;
    return s;
}

bool Node::publishProfile(std::string &magnet, std::string &error)
{
    bool ok = false;
    std::string failure;
    bool posted = callSync([&](p2pp_daemon_t *d) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        const uint64_t last = m_lastProfileSeq.load();
        const uint64_t seq = now > last ? now : last + 1;
        m_lastProfileSeq.store(seq);
        char buf[512] = {0};
        const int rc = p2pp_daemon_publish_profile(d, seq, buf, sizeof(buf));
        if (rc == 0 && buf[0]) {
            ok = true;
            magnet = buf;
        } else {
            failure = "failed to publish profile";
        }
    }, 30000);
    if (!posted) {
        error = "daemon is not available";
        return false;
    }
    if (!ok) {
        error = failure.empty() ? "failed to publish profile" : failure;
        return false;
    }
    addActivity("profile", "Profile published");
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
