#include "node.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include "json.h"
#include "node_file_at_rest.h"

extern "C" {
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
using peeria::json::quote;

namespace {

std::string workersPath(const ServerConfig &cfg)
{
    return cfg.data_dir + "/workers.json";
}

bool roleTokens(const std::string &roles, std::set<std::string> &out,
                std::string &error)
{
    out.clear();
    size_t start = 0;
    while (start <= roles.size()) {
        size_t comma = roles.find(',', start);
        std::string token = roles.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!token.empty() && token.front() == ' ')
            token.erase(token.begin());
        while (!token.empty() && token.back() == ' ')
            token.pop_back();
        if (token != "content" && token != "catalog") {
            error = "unsupported worker role: " + token;
            return false;
        }
        out.insert(token);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    if (out.empty()) {
        error = "worker has no roles";
        return false;
    }
    return true;
}

} // namespace

void Node::loadWorkers()
{
    std::lock_guard<std::mutex> lock(m_workers_mutex);
    m_workers.clear();
    m_worker_epoch = 0;
    m_worker_directory_raw.clear();
    m_workers_loaded = true;
    std::string raw;
    bool exists = false;
    std::string read_error;
    if (!peeria::readAtRestFile(workersPath(m_cfg), m_cfg.seed_key_file, raw,
                                exists, read_error, true)) {
        P2PP_WARN("workers file could not be read: %s", read_error.c_str());
        return;
    }
    if (!exists)
        return;
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return;
    m_worker_epoch = static_cast<uint64_t>(root.getInt("epoch", 0));
    m_worker_directory_raw = root.getString("directory_raw", "");
    const peeria::json::Value *workers = root.get("workers");
    if (!workers || !workers->isArray())
        return;
    for (const peeria::json::Value &wv : workers->array) {
        if (!wv.isObject())
            continue;
        cat::WorkerEntry w;
        w.id = wv.getString("id", "");
        w.identity_pk = wv.getString("identity_pk", "");
        w.device_pk = wv.getString("device_pk", "");
        w.device_cert = wv.getString("device_cert", "");
        if (const peeria::json::Value *eps = wv.get("endpoints")) {
            if (eps->isArray()) {
                for (const peeria::json::Value &ev : eps->array)
                    if (ev.isString())
                        w.endpoints.push_back(ev.string);
            }
        }
        w.roles = wv.getString("roles", "content");
        w.host = wv.getString("host", "");
        w.provider = wv.getString("provider", "");
        w.asn = wv.getString("asn", "");
        w.region = wv.getString("region", "");
        w.weight = 1.0;
        if (const peeria::json::Value *weight = wv.get("weight")) {
            if (weight->isNumber())
                w.weight = weight->number;
        }
        w.capacity_bytes = static_cast<uint64_t>(wv.getInt("capacity_bytes", 0));
        w.status = wv.getString("status", "online");
        m_workers.push_back(std::move(w));
    }
}

bool Node::saveWorkersLocked(std::string &error) const
{
    error.clear();
    std::ostringstream out;
    out << "{\"epoch\":" << m_worker_epoch
        << ",\"directory_raw\":" << quote(m_worker_directory_raw)
        << ",\"workers\":[";
    for (size_t i = 0; i < m_workers.size(); ++i) {
        const cat::WorkerEntry &w = m_workers[i];
        if (i) out << ",";
        out << "{\"id\":" << quote(w.id)
            << ",\"identity_pk\":" << quote(w.identity_pk)
            << ",\"device_pk\":" << quote(w.device_pk)
            << ",\"device_cert\":" << quote(w.device_cert)
            << ",\"endpoints\":[";
        for (size_t j = 0; j < w.endpoints.size(); ++j) {
            if (j) out << ",";
            out << quote(w.endpoints[j]);
        }
        out << "],\"roles\":" << quote(w.roles)
            << ",\"host\":" << quote(w.host)
            << ",\"provider\":" << quote(w.provider)
            << ",\"asn\":" << quote(w.asn)
            << ",\"region\":" << quote(w.region)
            << ",\"weight\":" << w.weight
            << ",\"capacity_bytes\":" << w.capacity_bytes
            << ",\"status\":" << quote(w.status) << "}";
    }
    out << "]}\n";
    std::string write_error;
    if (!peeria::writeAtRestFile(workersPath(m_cfg), m_cfg.seed_key_file,
                                 out.str(), write_error)) {
        error = "cannot write workers file: " + write_error;
        return false;
    }
    return true;
}

bool Node::buildWorkerDirectoryLocked(uint64_t now, std::string &error)
{
    error.clear();
    cat::WorkerDirectory dir;
    dir.version = 1;
    dir.identity = m_identity_pk_hex;
    dir.epoch = m_worker_epoch > 0 ? m_worker_epoch : 1;
    dir.updated_at = now;
    dir.workers = m_workers;
    dir.auth.root_pk = m_root_pk_hex;
    dir.auth.device_pk = m_device_pk_hex;
    dir.auth.device_cert = m_device_cert_token;
    dir.auth.root_chain = m_root_chain_tokens;
    std::string signing_bytes;
    if (!cat::prepareWorkerDirectory(dir, now, signing_bytes, error))
        return false;
    bool signed_ok = false;
    std::string sign_error = "daemon unavailable";
    bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            dir.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        } else {
            sign_error = "failed to sign worker directory";
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = sign_error;
        return false;
    }
    if (!cat::verifyWorkerDirectory(dir, now, 300, error))
        return false;
    m_worker_epoch = dir.epoch;
    m_worker_directory_raw = cat::buildWorkerDirectoryJson(dir);
    return saveWorkersLocked(error);
}

bool Node::enrollWorker(const peeria::json::Value &body,
                        std::string &response_json, std::string &error)
{
    const std::string id = body.getString("id", "");
    const std::string identity_pk = body.getString("identity_pk", "");
    const std::string supplied_cert = body.getString("device_cert", "");
    const std::string device_pk = body.getString("device_pk", "");
    const std::string roles = body.getString("roles", "content");
    if (id.empty() || id.size() > 128) {
        error = "worker id is required";
        return false;
    }
    if (!cat::isHex(device_pk, 64)) {
        error = "device_pk must be 64 hexadecimal characters";
        return false;
    }
    if (!identity_pk.empty() && !cat::isHex(identity_pk, 64)) {
        error = "identity_pk must be 64 hexadecimal characters";
        return false;
    }
    std::vector<std::string> endpoints;
    if (const peeria::json::Value *eps = body.get("endpoints")) {
        if (eps->isArray()) {
            for (const peeria::json::Value &ev : eps->array)
                if (ev.isString() && !ev.string.empty())
                    endpoints.push_back(ev.string);
        }
    }
    if (endpoints.empty()) {
        error = "at least one worker endpoint is required";
        return false;
    }
    std::set<std::string> role_set;
    if (!roleTokens(roles, role_set, error))
        return false;
    std::vector<std::string> caps;
    if (role_set.count("catalog"))
        caps.push_back("serve-catalog");
    if (role_set.count("content"))
        caps.push_back("serve-content");
    std::string cap_string;
    for (size_t i = 0; i < caps.size(); ++i) {
        if (i) cap_string += ",";
        cap_string += caps[i];
    }

    std::lock_guard<std::mutex> lock(m_workers_mutex);
    if (!m_workers_loaded)
        loadWorkers();
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    uint8_t device_pk_bytes[32];
    if (!cat::fromHex(device_pk, device_pk_bytes, 32)) {
        error = "invalid device_pk";
        return false;
    }
    char cert_token[1024] = {0};
    if (!identity_pk.empty()) {
        if (supplied_cert.empty() ||
            supplied_cert.size() >= sizeof(cert_token)) {
            error = "independent workers require device_cert";
            return false;
        }
        std::snprintf(cert_token, sizeof(cert_token), "%s",
                      supplied_cert.c_str());
    } else {
        int cert_rc = -1;
        bool synced = callSync([&](p2pp_daemon_t *d) {
            cert_rc = p2pp_daemon_sign_device_cert(
                d, device_pk_bytes, ("Worker " + id).c_str(), "content-worker",
                cap_string.c_str(), now, now + 90ULL * 86400ULL, cert_token,
                sizeof(cert_token));
        }, 10000);
        if (!synced || cert_rc != 0) {
            error = "failed to issue delegated content-worker certificate (primary root key required)";
            return false;
        }
    }
    cat::WorkerEntry entry;
    entry.id = id;
    entry.identity_pk = identity_pk;
    entry.device_pk = device_pk;
    entry.device_cert = cert_token;
    entry.endpoints = endpoints;
    entry.roles = roles;
    entry.host = body.getString("host", "");
    entry.provider = body.getString("provider", "");
    entry.asn = body.getString("asn", "");
    entry.region = body.getString("region", "");
    entry.weight = 1.0;
    if (const peeria::json::Value *weight = body.get("weight")) {
        if (weight->isNumber())
            entry.weight = weight->number;
    }
    entry.capacity_bytes =
        static_cast<uint64_t>(body.getInt("capacity_bytes", 0));
    entry.status = body.getString("status", "online");

    bool replaced = false;
    for (cat::WorkerEntry &existing : m_workers) {
        if (existing.id == id) {
            existing = entry;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        m_workers.push_back(entry);
    m_worker_epoch = std::max<uint64_t>(m_worker_epoch + 1, 1);
    if (!buildWorkerDirectoryLocked(now, error))
        return false;
    cat::WorkerDirectory dir;
    if (!cat::parseWorkerDirectoryJson(m_worker_directory_raw, dir, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"epoch\":" << dir.epoch
        << ",\"directory_hash\":" << quote(dir.hash)
        << ",\"worker\":{\"id\":" << quote(entry.id)
        << ",\"device_pk\":" << quote(entry.device_pk)
        << ",\"device_cert\":" << quote(entry.device_cert)
        << ",\"roles\":" << quote(entry.roles)
        << ",\"status\":" << quote(entry.status) << "}}\n";
    response_json = out.str();
    addActivity("workers", "Enrolled worker " + id);
    return true;
}

bool Node::removeWorker(const std::string &id, std::string &response_json,
                        std::string &error)
{
    std::lock_guard<std::mutex> lock(m_workers_mutex);
    if (!m_workers_loaded)
        loadWorkers();
    auto it = std::find_if(m_workers.begin(), m_workers.end(),
                           [&](const cat::WorkerEntry &w) {
                               return w.id == id;
                           });
    if (it == m_workers.end()) {
        error = "worker not found";
        return false;
    }
    m_workers.erase(it);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    m_worker_epoch = std::max<uint64_t>(m_worker_epoch + 1, 1);
    if (!buildWorkerDirectoryLocked(now, error))
        return false;
    cat::WorkerDirectory dir;
    if (!cat::parseWorkerDirectoryJson(m_worker_directory_raw, dir, error))
        return false;
    response_json = "{\"ok\":true,\"epoch\":" + std::to_string(dir.epoch) +
                    ",\"directory_hash\":" + quote(dir.hash) + "}\n";
    addActivity("workers", "Removed worker " + id);
    return true;
}

bool Node::workersStatusJson(std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_workers_mutex);
    if (!m_workers_loaded)
        loadWorkers();
    cat::WorkerDirectory dir;
    std::string parse_error;
    bool have_dir = false;
    if (!m_worker_directory_raw.empty() &&
        cat::parseWorkerDirectoryJson(m_worker_directory_raw, dir, parse_error))
        have_dir = true;
    std::ostringstream out;
    out << "{\"ok\":true,\"epoch\":" << m_worker_epoch
        << ",\"directory_hash\":"
        << quote(have_dir ? dir.hash : std::string()) << ",\"workers\":[";
    for (size_t i = 0; i < m_workers.size(); ++i) {
        const cat::WorkerEntry &w = m_workers[i];
        if (i) out << ",";
        out << "{\"id\":" << quote(w.id)
            << ",\"identity_pk\":" << quote(w.identity_pk)
            << ",\"device_pk\":" << quote(w.device_pk)
            << ",\"roles\":" << quote(w.roles)
            << ",\"status\":" << quote(w.status)
            << ",\"failure_domain\":" << quote(
                   [&]() {
                       cat::WorkerInfo info;
                       info.id = w.id;
                       info.host = w.host;
                       info.provider = w.provider;
                       info.asn = w.asn;
                       info.region = w.region;
                       return info.failureDomain();
                   }())
            << ",\"endpoints\":[";
        for (size_t j = 0; j < w.endpoints.size(); ++j) {
            if (j) out << ",";
            out << quote(w.endpoints[j]);
        }
        out << "],\"weight\":" << w.weight
            << ",\"capacity_bytes\":" << w.capacity_bytes << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::workerDirectoryJson(std::string &response_json,
                               std::string &error)
{
    std::lock_guard<std::mutex> lock(m_workers_mutex);
    if (!m_workers_loaded)
        loadWorkers();
    if (m_worker_directory_raw.empty()) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        m_worker_epoch = std::max<uint64_t>(m_worker_epoch, 1);
        if (!buildWorkerDirectoryLocked(now, error))
            return false;
    }
    response_json = "{\"ok\":true,\"directory\":";
    std::string raw = m_worker_directory_raw;
    while (!raw.empty() && (raw.back() == '\n' || raw.back() == '\r'))
        raw.pop_back();
    response_json += raw;
    response_json += "}\n";
    return true;
}

bool Node::collectionPlacementJson(const std::string &id, size_t replicas,
                                   std::string &response_json,
                                   std::string &error)
{
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_workers_mutex);
    if (!m_workers_loaded)
        loadWorkers();
    if (m_workers.empty()) {
        error = "no workers enrolled";
        return false;
    }
    cat::WorkerDirectory dir;
    dir.workers = m_workers;
    const auto infos = cat::workerDirectoryToPlacement(dir);
    const size_t wanted = replicas > 0 ? replicas : 2;
    const auto selected = cat::selectReplicas(id, infos, wanted, true, "content");
    if (selected.empty()) {
        error = "no healthy content workers available";
        return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"collection\":" << quote(id)
        << ",\"replicas\":[";
    for (size_t i = 0; i < selected.size(); ++i) {
        const cat::WorkerEntry &w = m_workers[selected[i].worker_index];
        if (i) out << ",";
        out << "{\"worker\":" << quote(w.id)
            << ",\"failure_domain\":" << quote(selected[i].failure_domain)
            << ",\"score\":" << selected[i].score
            << ",\"endpoints\":[";
        for (size_t j = 0; j < w.endpoints.size(); ++j) {
            if (j) out << ",";
            out << quote(w.endpoints[j]);
        }
        out << "]}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}
bool Node::workerAutoscalePlanJson(int collections_per_worker, int min_workers,
                                   int max_workers, std::string &response_json,
                                   std::string &error)
{
    error.clear();
    if (collections_per_worker < 1) {
        error = "collections_per_worker must be >= 1";
        return false;
    }
    if (min_workers < 0 || max_workers < 1 || max_workers < min_workers) {
        error = "invalid worker bounds";
        return false;
    }
    uint64_t collections = 0;
    if (!m_catalog || !m_catalog->countCollections(collections, error))
        return false;
    size_t current = 0;
    size_t online = 0;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(m_workers_mutex);
        if (!m_workers_loaded)
            loadWorkers();
        current = m_workers.size();
        epoch = m_worker_epoch;
        for (const cat::WorkerEntry &w : m_workers)
            if (w.status == "online")
                ++online;
    }
    uint64_t desired = collections == 0
        ? static_cast<uint64_t>(min_workers)
        : (collections + static_cast<uint64_t>(collections_per_worker) - 1) /
              static_cast<uint64_t>(collections_per_worker);
    desired = std::max<uint64_t>(static_cast<uint64_t>(min_workers), desired);
    desired = std::min<uint64_t>(static_cast<uint64_t>(max_workers), desired);
    const char *action = "none";
    if (desired > current)
        action = "scale_up";
    else if (desired < current)
        action = "scale_down";
    std::ostringstream out;
    out << "{\"ok\":true,\"collections\":" << collections
        << ",\"collections_per_worker\":" << collections_per_worker
        << ",\"min_workers\":" << min_workers
        << ",\"max_workers\":" << max_workers
        << ",\"current_workers\":" << current
        << ",\"online_workers\":" << online
        << ",\"desired_workers\":" << desired
        << ",\"epoch\":" << epoch
        << ",\"action\":" << quote(action) << "}\n";
    response_json = out.str();
    return true;
}
