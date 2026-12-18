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

#include "companion.h"
#include "json.h"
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
    loadPostStats();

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

    m_companion = std::make_unique<Companion>(m_cfg, identityPkHex());
    if (!m_companion->start(error)) {
        stop();
        join();
        m_companion.reset();
        return false;
    }
    if (m_cfg.companion_enabled)
        addActivity("companion", "Companion gateway enabled");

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
    if (ok)
        addActivity("companion", "Parent paired for SSH gateway");
    return ok;
}

bool Node::companionUnpair(std::string &error)
{
    if (!m_companion) {
        error = "companion not initialized";
        return false;
    }
    bool ok = m_companion->unpair(error);
    if (ok)
        addActivity("companion", "Parent unpaired; tunnel access revoked");
    return ok;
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
    p2pp_send_message(d, pk, event_json.data(), event_json.size());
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
        if (author != m_identity_pk_hex)
            return true;
        PostStatsRecord &rec = m_postStats[post_id];
        rec.author_pk = author;
        if (rec.infohash.empty())
            rec.infohash = obj.getString("post_infohash", "");
        std::string activity;
        if (event == "post_seen") {
            rec.seen.insert(sender_pk_hex);
            activity = "Post seen by " + sender_pk_hex.substr(0, 8);
        } else if (event == "post_reaction") {
            const std::string reaction = obj.getString("reaction", "");
            if (obj.getBool("remove", false) || reaction.empty()) {
                rec.reactions.erase(sender_pk_hex);
                activity = "Reaction removed by " + sender_pk_hex.substr(0, 8);
            } else {
                rec.reactions[sender_pk_hex] = reaction;
                activity = "New reaction " + reaction + " from " + sender_pk_hex.substr(0, 8);
            }
        } else {
            rec.reshares.insert(sender_pk_hex);
            activity = "Post re-shared by " + sender_pk_hex.substr(0, 8);
        }
        savePostStats();
        broadcastPostStats(m_daemon, post_id);
        addActivity("post", activity);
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
    if (ok)
        addActivity("post", "Post shared as a new post");
    return ok;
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
        const std::string sender = toHex(event->u.message.sender_pk, 32);
        std::string raw;
        if (event->u.message.msg && event->u.message.msg_len > 0)
            raw.assign(event->u.message.msg, event->u.message.msg_len);
        if (handlePostEvent(sender, raw))
            break;
        MessageItem msg;
        msg.timestamp = static_cast<uint64_t>(std::time(nullptr));
        msg.peer_pk_hex = sender;
        msg.text = raw;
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
            post.id = pp.id.empty() ? t.infohash : pp.id;
            post.timestamp = pp.timestamp ? pp.timestamp : t.added_at;
            post.text = pp.text;
            post.repost_of = pp.repost_of;
            post.repost_infohash = pp.repost_infohash;
            for (const MediaRef &mr : pp.media) {
                attached.insert(mr.infohash);
                post.media.push_back(make_media(mr));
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
                    ensure_fetch(emb.author_pk_hex, mr.infohash, mr.name);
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
