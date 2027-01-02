#include "worker_controller.h"

#include "node.h"
#include "p2pp/net_addr.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include <curl/curl.h>

#include "json.h"
#include "node_file_at_rest.h"
#include "catalog_protocol.h"

extern "C" {
#include "p2pp/log.h"
}

using peeria::json::Value;
using peeria::json::quote;

namespace {

int64_t nowSec()
{
    return static_cast<int64_t>(std::time(nullptr));
}

std::string utcDay()
{
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}

std::string trim(std::string s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool validProviderId(const std::string &id)
{
    if (id.empty() || id.size() > 64)
        return false;
    for (unsigned char c : id) {
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.'))
            return false;
    }
    return true;
}

std::string redactTokenFields(std::string text)
{
    const std::string key = "\"worker_api_token\"";
    size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string::npos) {
        size_t colon = pos + key.size();
        while (colon < text.size() &&
               std::isspace(static_cast<unsigned char>(text[colon])))
            ++colon;
        if (colon >= text.size() || text[colon] != ':')
            break;
        ++colon;
        while (colon < text.size() &&
               std::isspace(static_cast<unsigned char>(text[colon])))
            ++colon;
        if (colon >= text.size() || text[colon] != '"')
            break;
        size_t end = colon + 1;
        while (end < text.size()) {
            if (text[end] == '\\' && end + 1 < text.size()) {
                end += 2;
                continue;
            }
            if (text[end] == '"')
                break;
            ++end;
        }
        if (end >= text.size())
            break;
        text.replace(colon + 1, end - colon - 1, "[redacted]");
        pos = colon + 1 + std::string("[redacted]").size();
    }
    return text;
}

std::string jsonString(const Value &v)
{
    switch (v.type) {
    case peeria::json::Type::Null: return "null";
    case peeria::json::Type::Bool: return v.boolean ? "true" : "false";
    case peeria::json::Type::Number: {
        if (std::floor(v.number) == v.number &&
            std::fabs(v.number) < 1e15)
            return std::to_string(static_cast<long long>(v.number));
        std::ostringstream os;
        os << std::setprecision(15) << v.number;
        return os.str();
    }
    case peeria::json::Type::String: return quote(v.string);
    case peeria::json::Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < v.array.size(); ++i) {
            if (i) out += ",";
            out += jsonString(v.array[i]);
        }
        out += "]";
        return out;
    }
    case peeria::json::Type::Object: {
        std::string out = "{";
        bool first = true;
        for (const auto &kv : v.object) {
            if (!first) out += ",";
            first = false;
            out += quote(kv.first) + ":" + jsonString(kv.second);
        }
        out += "}";
        return out;
    }
    }
    return "null";
}

Value stringArrayValue(const std::vector<std::string> &items)
{
    Value v;
    v.type = peeria::json::Type::Array;
    for (const std::string &s : items) {
        Value e;
        e.type = peeria::json::Type::String;
        e.string = s;
        v.array.push_back(std::move(e));
    }
    return v;
}

Value objectValue()
{
    Value v;
    v.type = peeria::json::Type::Object;
    return v;
}

Value stringValue(const std::string &s)
{
    Value v;
    v.type = peeria::json::Type::String;
    v.string = s;
    return v;
}

Value numberValue(double n)
{
    Value v;
    v.type = peeria::json::Type::Number;
    v.number = n;
    return v;
}

Value boolValue(bool b)
{
    Value v;
    v.type = peeria::json::Type::Bool;
    v.boolean = b;
    return v;
}

void setField(Value &obj, const std::string &key, const Value &value)
{
    if (!obj.isObject())
        obj = objectValue();
    obj.object[key] = value;
}

void setString(Value &obj, const std::string &key, const std::string &value)
{
    setField(obj, key, stringValue(value));
}

void setNumber(Value &obj, const std::string &key, double value)
{
    setField(obj, key, numberValue(value));
}

void setBool(Value &obj, const std::string &key, bool value)
{
    setField(obj, key, boolValue(value));
}

std::string getStr(const Value &obj, const std::string &key,
                   const std::string &def = "")
{
    return obj.getString(key, def);
}

long long getInt(const Value &obj, const std::string &key, long long def = 0)
{
    return obj.getInt(key, def);
}

const Value *getObj(const Value &obj, const std::string &key)
{
    return obj.get(key);
}

std::string readFileText(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeFileAtomic(const std::string &path, const std::string &data)
{
    /* State and budget files may contain worker API tokens: create the
       temporary file mode 0600 from the start and require 0600 for the
       final file as well. */
    const std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(tmp.c_str());
        return false;
    }
    size_t offset = 0;
    while (offset < data.size()) {
        ssize_t n = write(fd, data.data() + offset, data.size() - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    (void)fsync(fd);
    if (close(fd) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    (void)chmod(path.c_str(), 0600);
    return true;
}

bool generateWorkerToken(std::string &token)
{
    unsigned char bytes[32];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t offset = 0;
    while (offset < sizeof(bytes)) {
        ssize_t n = read(fd, bytes + offset, sizeof(bytes) - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) {
            close(fd);
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    close(fd);
    static const char hex[] = "0123456789abcdef";
    token.clear();
    token.reserve(sizeof(bytes) * 2);
    for (unsigned char b : bytes) {
        token.push_back(hex[b >> 4]);
        token.push_back(hex[b & 0x0f]);
    }
    return true;
}

void stripSensitiveInstanceFields(Value &v)
{
    if (v.isObject()) {
        v.object.erase("worker_api_token");
        v.object.erase("worker_token");
        v.object.erase("api_token");
        for (auto &kv : v.object)
            stripSensitiveInstanceFields(kv.second);
    } else if (v.isArray()) {
        for (Value &item : v.array)
            stripSensitiveInstanceFields(item);
    }
}

bool readEnvFile(const std::string &path, std::map<std::string, std::string> &out,
                 std::string &error)
{
    out.clear();
    if (path.empty())
        return true;
    std::ifstream f(path);
    if (!f) {
        error = "worker provisioner env file not found: " + path;
        return false;
    }
    std::string line;
    while (std::getline(f, line)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == '#')
            continue;
        if (s.rfind("export ", 0) == 0)
            s = trim(s.substr(7));
        const size_t eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = trim(s.substr(0, eq));
        std::string value = trim(s.substr(eq + 1));
        if (value.size() >= 2 &&
            ((value.front() == '\'' && value.back() == '\'') ||
             (value.front() == '"' && value.back() == '"')))
            value = value.substr(1, value.size() - 2);
        if (!key.empty())
            out[key] = value;
    }
    return true;
}

size_t curlWrite(char *ptr, size_t size, size_t nmemb, void *ud)
{
    auto *out = static_cast<std::string *>(ud);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

bool httpRequest(const std::string &method, const std::string &url,
                 const std::string &body, const std::string &token,
                 long &status, std::string &response, std::string &error,
                 long timeout_sec = 30)
{
    error.clear();
    status = 0;
    response.clear();
    CURL *curl = curl_easy_init();
    if (!curl) {
        error = "curl initialization failed";
        return false;
    }
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (!token.empty())
        headers = curl_slist_append(headers,
            ("X-Peeria-Token: " + token).c_str());
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWrite);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT,
                     std::min<long>(10L, std::max<long>(1L, timeout_sec)));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec);
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    if (method != "GET" && method != "HEAD") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                         static_cast<long>(body.size()));
    }
    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        error = curl_easy_strerror(rc);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return false;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return true;
}

std::string selfExePath()
{
#ifdef __linux__
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return buf;
    }
#endif
    return "p2ppd";
}

std::string hostnameString()
{
    char buf[256];
    if (gethostname(buf, sizeof(buf)) == 0) {
        buf[sizeof(buf) - 1] = '\0';
        return buf;
    }
    return "local";
}

bool waitUntil(const std::function<bool()> &pred, int timeout_ms,
               int interval_ms = 200,
               const std::atomic<bool> *stop = nullptr)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (stop && stop->load())
            return false;
        if (pred())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
    }
    return !(stop && stop->load()) && pred();
}

} // namespace

WorkerController::WorkerController(Node &node, const ServerConfig &cfg)
    : m_node(node), m_cfg(cfg)
{
    m_state_path = cfg.data_dir + "/worker_controller.json";
    m_audit_path = cfg.data_dir + "/worker_audit.jsonl";

    Provider local;
    local.id = "local";
    local.builtin_local = true;
    m_providers.push_back(local);
    for (const auto &entry : cfg.worker_providers) {
        if (!validProviderId(entry.first))
            continue;
        if (entry.first == "local")
            continue;
        Provider p;
        p.id = entry.first;
        p.command = entry.second;
        m_providers.push_back(std::move(p));
    }
}

WorkerController::~WorkerController()
{
    stop();
}

bool WorkerController::start(std::string &error)
{
    error.clear();
    if (m_started)
        return true;
    for (const auto &entry : m_cfg.worker_providers) {
        if (!validProviderId(entry.first)) {
            error = "invalid worker provider id: " + entry.first;
            return false;
        }
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    loadState();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (Job &job : m_state.jobs) {
            if (job.status == "running" || job.status == "queued") {
                if (job.status == "running") {
                    job.status = "failed";
                    job.error = "controller restarted while job was running";
                    job.updated_at = nowSec();
                }
            }
        }
        for (Instance &inst : m_state.instances) {
            if (inst.state == "provisioning" || inst.state == "connecting")
                inst.state = "unknown";
        }
        saveStateLocked();
    }
    m_stop.store(false);
    m_thread = std::thread(&WorkerController::run, this);
    m_started = true;
    appendAudit("controller_start");
    return true;
}

void WorkerController::stop()
{
    if (!m_started)
        return;
    m_stop.store(true);
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    m_started = false;
    appendAudit("controller_stop");
}

void WorkerController::loadState()
{
    m_state = State();
    std::string raw;
    bool exists = false;
    std::string read_error;
    if (!peeria::readAtRestFile(m_state_path, m_cfg.seed_key_file, raw,
                                exists, read_error, true)) {
        P2PP_WARN("worker controller state could not be read: %s",
                  read_error.c_str());
        return;
    }
    if (!exists)
        return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return;
    m_state.next_worker_index = static_cast<uint64_t>(
        std::max<long long>(1, root.getInt("next_worker_index", 1)));
    m_state.next_job_index = static_cast<uint64_t>(
        std::max<long long>(1, root.getInt("next_job_index", 1)));
    m_state.auto_scale = root.getBool("auto_scale", false);
    m_state.min_workers = static_cast<int>(root.getInt("min_workers", 1));
    m_state.max_workers = static_cast<int>(root.getInt("max_workers", 4));
    m_state.collections_per_worker = static_cast<int>(
        root.getInt("collections_per_worker", 4));
    m_state.replicas = static_cast<int>(root.getInt("replicas", 1));
    if (m_state.min_workers < 0) m_state.min_workers = 0;
    if (m_state.max_workers < 1) m_state.max_workers = 1;
    if (m_state.max_workers < m_state.min_workers)
        m_state.max_workers = m_state.min_workers;
    if (m_state.collections_per_worker < 1) m_state.collections_per_worker = 1;
    if (m_state.replicas < 1) m_state.replicas = 1;
    if (const Value *arr = root.get("instances")) {
        if (arr->isArray()) {
            for (const Value &iv : arr->array) {
                if (!iv.isObject()) continue;
                Instance inst;
                inst.id = getStr(iv, "id");
                inst.provider = getStr(iv, "provider");
                inst.placement_provider = getStr(iv, "placement_provider", inst.provider);
                inst.state = getStr(iv, "state");
                inst.http_url = getStr(iv, "http_url");
                inst.endpoint = getStr(iv, "endpoint");
                inst.worker_api_token = getStr(iv, "worker_api_token");
                inst.identity_pk = getStr(iv, "identity_pk");
                inst.device_pk = getStr(iv, "device_pk");
                inst.device_cert = getStr(iv, "device_cert");
                inst.host = getStr(iv, "host");
                inst.region = getStr(iv, "region");
                inst.asn = getStr(iv, "asn");
                inst.job_id = getStr(iv, "job_id");
                inst.pid = iv.getInt("pid", 0);
                inst.created_at = iv.getInt("created_at", 0);
                inst.updated_at = iv.getInt("updated_at", 0);
                inst.last_health_at = iv.getInt("last_health_at", 0);
                if (const Value *pi = iv.get("instance")) {
                    inst.provider_instance = *pi;
                    stripSensitiveInstanceFields(inst.provider_instance);
                }
                if (inst.id.empty() || inst.provider.empty())
                    continue;
                m_state.instances.push_back(std::move(inst));
            }
        }
    }
    if (const Value *arr = root.get("jobs")) {
        if (arr->isArray()) {
            for (const Value &jv : arr->array) {
                if (!jv.isObject()) continue;
                Job job;
                job.id = getStr(jv, "id");
                job.action = getStr(jv, "action");
                job.provider = getStr(jv, "provider");
                job.name_prefix = getStr(jv, "name_prefix");
                job.status = getStr(jv, "status");
                job.error = getStr(jv, "error");
                job.requested = static_cast<int>(jv.getInt("requested", 0));
                job.completed = static_cast<int>(jv.getInt("completed", 0));
                job.target = static_cast<int>(jv.getInt("target", 0));
                job.created_at = jv.getInt("created_at", 0);
                job.updated_at = jv.getInt("updated_at", 0);
                if (const Value *ids = jv.get("worker_ids")) {
                    if (ids->isArray())
                        for (const Value &id : ids->array)
                            if (id.isString()) job.worker_ids.push_back(id.string);
                }
                if (const Value *rids = jv.get("removed_ids")) {
                    if (rids->isArray())
                        for (const Value &id : rids->array)
                            if (id.isString()) job.removed_ids.push_back(id.string);
                }
                if (const Value *opts = jv.get("options"))
                    job.options = *opts;
                if (!job.id.empty())
                    m_state.jobs.push_back(std::move(job));
            }
        }
    }
    if (const Value *as = root.get("assignments")) {
        if (as->isObject()) {
            for (const auto &kv : as->object) {
                if (!kv.second.isArray()) continue;
                std::vector<std::string> ids;
                for (const Value &v : kv.second.array)
                    if (v.isString()) ids.push_back(v.string);
                m_state.assignments[kv.first] = std::move(ids);
            }
        }
    }
    /* Keep the jobs list bounded. */
    const size_t kMaxJobs = 200;
    if (m_state.jobs.size() > kMaxJobs)
        m_state.jobs.erase(m_state.jobs.begin(),
                           m_state.jobs.begin() + (m_state.jobs.size() - kMaxJobs));
}

void WorkerController::saveStateLocked() const
{
    Value root = objectValue();
    setNumber(root, "next_worker_index", static_cast<double>(m_state.next_worker_index));
    setNumber(root, "next_job_index", static_cast<double>(m_state.next_job_index));
    setBool(root, "auto_scale", m_state.auto_scale);
    setNumber(root, "min_workers", m_state.min_workers);
    setNumber(root, "max_workers", m_state.max_workers);
    setNumber(root, "collections_per_worker", m_state.collections_per_worker);
    setNumber(root, "replicas", m_state.replicas);

    Value instances = Value{};
    instances.type = peeria::json::Type::Array;
    for (const Instance &inst : m_state.instances) {
        Value iv = objectValue();
        setString(iv, "id", inst.id);
        setString(iv, "provider", inst.provider);
        setString(iv, "placement_provider", inst.placement_provider);
        setString(iv, "state", inst.state);
        setString(iv, "http_url", inst.http_url);
        setString(iv, "endpoint", inst.endpoint);
        if (!inst.worker_api_token.empty())
            setString(iv, "worker_api_token", inst.worker_api_token);
        setString(iv, "identity_pk", inst.identity_pk);
        setString(iv, "device_pk", inst.device_pk);
        setString(iv, "device_cert", inst.device_cert);
        setString(iv, "host", inst.host);
        setString(iv, "region", inst.region);
        setString(iv, "asn", inst.asn);
        setString(iv, "job_id", inst.job_id);
        setNumber(iv, "pid", static_cast<double>(inst.pid));
        setNumber(iv, "created_at", static_cast<double>(inst.created_at));
        setNumber(iv, "updated_at", static_cast<double>(inst.updated_at));
        setNumber(iv, "last_health_at", static_cast<double>(inst.last_health_at));
        setField(iv, "instance", inst.provider_instance);
        instances.array.push_back(std::move(iv));
    }
    setField(root, "instances", instances);

    Value jobs = Value{};
    jobs.type = peeria::json::Type::Array;
    for (const Job &job : m_state.jobs) {
        Value jv = objectValue();
        setString(jv, "id", job.id);
        setString(jv, "action", job.action);
        setString(jv, "provider", job.provider);
        setString(jv, "name_prefix", job.name_prefix);
        setString(jv, "status", job.status);
        setString(jv, "error", job.error);
        setNumber(jv, "requested", job.requested);
        setNumber(jv, "completed", job.completed);
        setNumber(jv, "target", job.target);
        setNumber(jv, "created_at", static_cast<double>(job.created_at));
        setNumber(jv, "updated_at", static_cast<double>(job.updated_at));
        setField(jv, "worker_ids", stringArrayValue(job.worker_ids));
        setField(jv, "removed_ids", stringArrayValue(job.removed_ids));
        setField(jv, "options", job.options);
        jobs.array.push_back(std::move(jv));
    }
    setField(root, "jobs", jobs);

    Value assigns = objectValue();
    for (const auto &kv : m_state.assignments) {
        assigns.object[kv.first] = stringArrayValue(kv.second);
    }
    setField(root, "assignments", assigns);

    std::string write_error;
    if (!peeria::writeAtRestFile(m_state_path, m_cfg.seed_key_file,
                                 jsonString(root) + "\n", write_error))
        P2PP_WARN("worker controller state could not be written: %s",
                  write_error.c_str());
}

void WorkerController::appendAudit(const std::string &event,
                                   const std::map<std::string, std::string> &fields)
{
    static std::mutex audit_mutex;
    std::lock_guard<std::mutex> alock(audit_mutex);
    std::error_code ec;
    std::filesystem::create_directories(m_cfg.data_dir, ec);
    std::ofstream f(m_audit_path, std::ios::binary | std::ios::app);
    if (!f)
        return;
    f << "{\"ts\":" << nowSec() << ",\"event\":" << quote(event);
    for (const auto &kv : fields) {
        if (kv.first == "ts" || kv.first == "event") continue;
        f << "," << quote(kv.first) << ":" << quote(kv.second);
    }
    f << "}\n";
}

std::string WorkerController::primaryUrl(const std::string &path) const
{
    std::string host = m_cfg.http_bind;
    if (host.empty() || host == "0.0.0.0" || host == "::" || host == "[::]")
        host = "127.0.0.1";
    if (host.find(':') != std::string::npos && host.front() != '[')
        host = "[" + host + "]";
    return "http://" + host + ":" + std::to_string(m_cfg.http_port) + path;
}

std::string WorkerController::primaryConnectHost() const
{
    if (!m_cfg.worker_primary_host.empty())
        return m_cfg.worker_primary_host;
    if (!m_cfg.advertise_addrs.empty()) {
        const size_t comma = m_cfg.advertise_addrs.find(',');
        std::string first = comma == std::string::npos
            ? m_cfg.advertise_addrs : m_cfg.advertise_addrs.substr(0, comma);
        char host[128];
        uint16_t port = 0;
        if (p2pp_parse_host_port(first.c_str(), host, sizeof(host),
                                 &port) == 0)
            return std::string(host);
        if (!first.empty())
            return first;
    }
    return "127.0.0.1";
}

int WorkerController::primaryConnectPort() const
{
    if (!m_cfg.advertise_addrs.empty()) {
        const size_t comma = m_cfg.advertise_addrs.find(',');
        std::string first = comma == std::string::npos
            ? m_cfg.advertise_addrs : m_cfg.advertise_addrs.substr(0, comma);
        char host[128];
        uint16_t port = 0;
        if (p2pp_parse_host_port(first.c_str(), host, sizeof(host),
                                 &port) == 0)
            return static_cast<int>(port);
    }
    return m_cfg.listen_port;
}

bool WorkerController::primaryGet(const std::string &path, Value &out,
                                  std::string &error) const
{
    long status = 0;
    std::string response;
    if (!httpRequest("GET", primaryUrl(path), "", m_cfg.api_token,
                     status, response, error))
        return false;
    if (status < 200 || status >= 300) {
        error = "primary API HTTP " + std::to_string(status) + ": " +
                response.substr(0, 300);
        return false;
    }
    if (!peeria::json::parse(response, out, &error))
        return false;
    return true;
}

bool WorkerController::primaryPost(const std::string &path, const Value &body,
                                   Value &out, std::string &error) const
{
    long status = 0;
    std::string response;
    if (!httpRequest("POST", primaryUrl(path), jsonString(body),
                     m_cfg.api_token, status, response, error))
        return false;
    if (status < 200 || status >= 300) {
        error = "primary API HTTP " + std::to_string(status) + ": " +
                response.substr(0, 300);
        return false;
    }
    if (!peeria::json::parse(response, out, &error))
        return false;
    if (!out.getBool("ok", true)) {
        error = out.getString("error", "primary API error");
        return false;
    }
    return true;
}

bool WorkerController::runProvider(const Provider &provider,
                                   const Value &payload, Value &result,
                                   std::string &error)
{
    error.clear();
    std::map<std::string, std::string> env;
    if (!readEnvFile(m_cfg.worker_provisioner_env_file, env, error))
        return false;

    const std::string input = jsonString(payload);
    int in_pipe[2], out_pipe[2], err_pipe[2];
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        error = "cannot create provider pipes";
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        error = "cannot fork worker provider command";
        return false;
    }
    if (pid == 0) {
        close(in_pipe[1]); close(out_pipe[0]); close(err_pipe[0]);
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(in_pipe[0]); close(out_pipe[1]); close(err_pipe[1]);
        for (const auto &kv : env)
            setenv(kv.first.c_str(), kv.second.c_str(), 1);
        execl("/bin/sh", "sh", "-c", provider.command.c_str(),
              static_cast<char *>(nullptr));
        _exit(127);
    }
    close(in_pipe[0]); close(out_pipe[1]); close(err_pipe[1]);
    std::string stderr_text;
    std::string stdout_text;
    size_t offset = 0;
    while (offset < input.size()) {
        ssize_t n = write(in_pipe[1], input.data() + offset,
                          input.size() - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        offset += static_cast<size_t>(n);
    }
    close(in_pipe[1]);

    auto setNonBlock = [](int fd) {
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    };
    setNonBlock(out_pipe[0]);
    setNonBlock(err_pipe[0]);
    bool out_eof = false, err_eof = false;
    bool exited = false;
    int wait_status = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(120);
    while ((!out_eof || !err_eof) &&
           std::chrono::steady_clock::now() < deadline && !m_stop.load()) {
        struct pollfd pfds[2];
        pfds[0].fd = out_eof ? -1 : out_pipe[0];
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = err_eof ? -1 : err_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        poll(pfds, 2, 100);
        char buf[4096];
        if (!out_eof && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(out_pipe[0], buf, sizeof(buf));
            if (n > 0) {
                if (stdout_text.size() < 512 * 1024)
                    stdout_text.append(buf, static_cast<size_t>(n));
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                out_eof = true;
            }
        }
        if (!err_eof && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(err_pipe[0], buf, sizeof(buf));
            if (n > 0) {
                if (stderr_text.size() < 64 * 1024)
                    stderr_text.append(buf, static_cast<size_t>(n));
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                err_eof = true;
            }
        }
        if (!exited) {
            pid_t r = waitpid(pid, &wait_status, WNOHANG);
            if (r == pid) exited = true;
        }
    }
    if (!exited) {
        int r = waitpid(pid, &wait_status, 0);
        if (r == pid) exited = true;
    }
    if (std::chrono::steady_clock::now() >= deadline || m_stop.load()) {
        if (!exited) {
            kill(pid, SIGKILL);
            waitpid(pid, &wait_status, 0);
        }
        close(out_pipe[0]);
        close(err_pipe[0]);
        error = m_stop.load() ? "controller stopping" : "provider command timed out";
        return false;
    }
    close(out_pipe[0]);
    close(err_pipe[0]);
    if (!exited || !WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0) {
        const int code = exited && WIFEXITED(wait_status)
            ? WEXITSTATUS(wait_status) : -1;
        error = "provisioner command failed (" + std::to_string(code) + "): " +
                redactTokenFields(stderr_text.substr(0, 400));
        return false;
    }
    std::string parse_error;
    if (!peeria::json::parse(stdout_text, result, &parse_error) ||
        !result.isObject()) {
        error = "provisioner returned invalid JSON: " +
                redactTokenFields(stdout_text.substr(0, 300));
        return false;
    }
    if (result.has("ok") && !result.getBool("ok", false)) {
        error = redactTokenFields(
            result.getString("error", "provisioner returned ok=false"));
        return false;
    }
    return true;
}

bool WorkerController::allocatePort(bool udp, int &port, std::string &error) const
{
    error.clear();
    for (int attempt = 0; attempt < 100; ++attempt) {
        int fd = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
        if (fd < 0) {
            error = "cannot create socket for port allocation";
            return false;
        }
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0) {
            socklen_t len = sizeof(addr);
            if (getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &len) == 0) {
                port = ntohs(addr.sin_port);
                close(fd);
                if (port > 1024 && port != m_cfg.http_port &&
                    port != m_cfg.listen_port &&
                    port != m_cfg.dht_port &&
                    port != m_cfg.ssh_port &&
                    port != m_cfg.tunnel_port)
                    return true;
            }
        }
        close(fd);
    }
    error = "could not allocate a free port";
    return false;
}

bool WorkerController::provisionLocal(const std::string &worker_id,
                                      int listen_port, int dht_port,
                                      int http_port, const std::string &name,
                                      Value &result, std::string &error)
{
    error.clear();
    const std::string base = m_cfg.data_dir + "/worker-nodes/" + worker_id;
    const std::string data_dir = base + "/data";
    const std::string log_path = base + "/p2ppd.log";
    std::error_code ec;
    std::filesystem::create_directories(data_dir, ec);
    if (ec) {
        error = "cannot create local worker data dir: " + ec.message();
        return false;
    }
    const std::string exe = selfExePath();
    std::string worker_token;
    if (!generateWorkerToken(worker_token)) {
        error = "cannot generate local worker API token";
        return false;
    }
    int log_fd = open(log_path.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0644);
    if (log_fd < 0) {
        error = "cannot open local worker log";
        return false;
    }
    std::vector<std::string> args = {
        exe, "--data-dir", data_dir,
        "--listen-port", std::to_string(listen_port),
        "--dht-port", std::to_string(dht_port),
        "--http-bind", "127.0.0.1",
        "--http-port", std::to_string(http_port),
        "--name", name,
        "--log-level", "info",
        "--no-upnp", "--no-lan-discovery"
    };
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (std::string &a : args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0) {
        close(log_fd);
        error = "cannot fork local worker";
        return false;
    }
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(log_fd, STDOUT_FILENO);
        dup2(log_fd, STDERR_FILENO);
        if (log_fd > 2) close(log_fd);
        /* Pass the per-worker API token through the environment, never argv. */
        setenv("PEERIA_API_TOKEN", worker_token.c_str(), 1);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    close(log_fd);
    result = objectValue();
    setBool(result, "ok", true);
    setString(result, "worker_api_token", worker_token);
    setString(result, "http_url", "http://127.0.0.1:" + std::to_string(http_port));
    setString(result, "endpoint", "tcp://127.0.0.1:" + std::to_string(listen_port));
    Value inst = objectValue();
    setString(inst, "worker_id", worker_id);
    setNumber(inst, "pid", pid);
    setBool(inst, "local", true);
    setField(result, "instance", inst);
    Value placement = objectValue();
    setString(placement, "provider", "local");
    setString(placement, "host", hostnameString());
    setString(placement, "region", "local");
    setField(result, "placement", placement);
    return true;
}

bool WorkerController::provisionOne(const Job &job, const std::string &worker_id,
                                    Instance &out, std::string &error)
{
    error.clear();
    const Provider *provider = nullptr;
    for (const Provider &p : m_providers)
        if (p.id == job.provider)
            provider = &p;
    if (!provider) {
        error = "unknown worker provider: " + job.provider;
        return false;
    }
    int listen_port = 0, dht_port = 0, http_port = 0;
    if (!allocatePort(false, listen_port, error) ||
        !allocatePort(true, dht_port, error) ||
        !allocatePort(false, http_port, error))
        return false;

    const std::string worker_name = "Peeria Worker " + worker_id;
    const std::string worker_dir = m_cfg.data_dir + "/worker-nodes/" + worker_id;
    Value result;
    try {
        std::filesystem::create_directories(worker_dir);
    } catch (...) {}
    if (provider->builtin_local) {
        if (!provisionLocal(worker_id, listen_port, dht_port, http_port,
                            worker_name, result, error))
            return false;
    } else {
        Value spec = objectValue();
        setString(spec, "worker_id", worker_id);
        setString(spec, "p2ppd", selfExePath());
        setString(spec, "data_dir", worker_dir + "/data");
        setString(spec, "log_path", worker_dir + "/p2ppd.log");
        setNumber(spec, "listen_port", listen_port);
        setNumber(spec, "dht_port", dht_port);
        setNumber(spec, "http_port", http_port);
        setString(spec, "name", worker_name);
        if (job.options.isObject()) {
            for (const auto &kv : job.options.object) {
                if (kv.first == "worker_id" || kv.first == "p2ppd" ||
                    kv.first == "http_port" || kv.first == "listen_port" ||
                    kv.first == "dht_port" || kv.first == "data_dir" ||
                    kv.first == "log_path")
                    continue;
                spec.object[kv.first] = kv.second;
            }
        }
        Value payload = objectValue();
        setString(payload, "action", "provision");
        setField(payload, "spec", spec);
        if (!runProvider(*provider, payload, result, error))
            return false;
    }

    out.id = worker_id;
    out.provider = job.provider;
    out.state = "provisioning";
    out.http_url = result.getString("http_url", "");
    out.endpoint = result.getString("endpoint", "");
    out.worker_api_token = result.getString("worker_api_token", "");
    if (out.http_url.empty())
        out.http_url = "http://127.0.0.1:" + std::to_string(http_port);
    if (out.endpoint.empty()) {
        const bool embedded = result.getInt("listen_port", 0) > 0;
        out.endpoint = "tcp://127.0.0.1:" +
            std::to_string(embedded ? result.getInt("listen_port") : listen_port);
    }
    if (const Value *inst = result.get("instance")) {
        out.provider_instance = *inst;
        /* Tokens are stored internally on the instance, never forwarded back
           to providers in destroy payloads or persisted as provider metadata. */
        stripSensitiveInstanceFields(out.provider_instance);
    }
    if (out.provider_instance.isObject()) {
        if (const Value *pid = out.provider_instance.get("pid"))
            if (pid->isNumber()) out.pid = static_cast<int64_t>(pid->number);
    }
    if (out.provider_instance.isObject()) {
        if (out.host.empty()) out.host = out.provider_instance.getString("host", "");
        if (out.region.empty())
            out.region = out.provider_instance.getString("region", "");
    }
    out.placement_provider = out.provider;
    if (const Value *pl = result.get("placement")) {
        if (pl->isObject()) {
            out.host = pl->getString("host", out.host);
            out.placement_provider = pl->getString("provider", out.placement_provider);
            out.region = pl->getString("region", out.region);
            out.asn = pl->getString("asn", out.asn);
        }
    }
    if (out.host.empty()) out.host = out.provider + "-" + worker_id;
    out.job_id = job.id;
    out.created_at = nowSec();
    out.updated_at = out.created_at;

    appendAudit("provisioned", {
        {"worker_id", worker_id}, {"provider", job.provider},
        {"endpoint", out.endpoint}, {"http_url", out.http_url}});

    return prepareWorkerEndpoint(out, error);
}

bool WorkerController::prepareWorkerEndpoint(Instance &inst, std::string &error)
{
    error.clear();
    /* Wait for worker health and collect its independent identity. */
    Value state;
    bool healthy = waitUntil([&]() {
        long status = 0;
        std::string response, herr;
        if (!httpRequest("GET", inst.http_url + "/api/health", "",
                         inst.worker_api_token, status, response, herr, 5))
            return false;
        if (status < 200 || status >= 300)
            return false;
        Value health;
        return peeria::json::parse(response, health) &&
               health.getBool("ok", false);
    }, 45000, 250, &m_stop);
    if (!healthy) {
        error = "worker health check timed out";
        return false;
    }
    {
        long status = 0;
        std::string response, herr;
        if (!httpRequest("GET", inst.http_url + "/api/state", "",
                         inst.worker_api_token, status, response, herr, 10) ||
            status < 200 || status >= 300 ||
            !peeria::json::parse(response, state)) {
            error = "cannot read worker state";
            return false;
        }
    }
    inst.identity_pk = state.getString("identity_pk", "");
    inst.device_pk = state.getString("device_pk", "");
    inst.device_cert = state.getString("device_cert", "");
    if (inst.identity_pk.empty() || inst.device_pk.empty()) {
        error = "worker state has no identity";
        return false;
    }
    inst.state = "connecting";
    return true;
}

bool WorkerController::connectOne(Instance &inst, std::string &error)
{
    error.clear();
    Value primary_state;
    if (!primaryGet("/api/state", primary_state, error))
        return false;
    const std::string primary_pk = primary_state.getString("identity_pk", "");
    if (primary_pk.empty()) {
        error = "primary identity unavailable";
        return false;
    }
    Value body = objectValue();
    setString(body, "id", inst.id);
    setString(body, "identity_pk", inst.identity_pk);
    setString(body, "device_pk", inst.device_pk);
    setString(body, "device_cert", inst.device_cert);
    Value eps = Value{};
    eps.type = peeria::json::Type::Array;
    eps.array.push_back(stringValue(inst.endpoint));
    setField(body, "endpoints", eps);
    setString(body, "roles", "content");
    setString(body, "host", inst.host);
    setString(body, "provider", inst.provider);
    setString(body, "asn", inst.asn);
    setString(body, "region", inst.region);
    Value enroll;
    if (!primaryPost("/api/workers", body, enroll, error))
        return false;
    appendAudit("enrolled", {{"worker_id", inst.id},
                             {"identity_pk", inst.identity_pk}});

    auto workerPost = [&](const std::string &path, const Value &payload,
                          Value &out) -> bool {
        long status = 0;
        std::string response, werr;
        if (!httpRequest("POST", inst.http_url + path, jsonString(payload),
                         inst.worker_api_token, status, response, werr, 15) ||
            status < 200 || status >= 300 ||
            !peeria::json::parse(response, out)) {
            error = "worker API " + path + " failed: " +
                    (werr.empty() ? response.substr(0, 200) : werr);
            return false;
        }
        return true;
    };

    {
        Value c = objectValue();
        setString(c, "pk", primary_pk);
        setString(c, "name", "Primary");
        setBool(c, "auto_download", false);
        Value out;
        if (!workerPost("/api/contacts", c, out))
            return false;
    }
    {
        Value c = objectValue();
        setString(c, "pk", inst.identity_pk);
        setString(c, "name", inst.id);
        setBool(c, "auto_download", false);
        Value out;
        if (!primaryPost("/api/contacts", c, out, error))
            return false;
    }
    {
        Value c = objectValue();
        setString(c, "pk", primary_pk);
        setString(c, "host", primaryConnectHost());
        setNumber(c, "port", primaryConnectPort());
        Value out;
        if (!workerPost("/api/peers/connect", c, out))
            return false;
    }
    const bool connected = waitUntil([&]() {
        long status = 0;
        std::string response, werr;
        if (!httpRequest("GET", inst.http_url + "/api/state", "",
                         inst.worker_api_token, status, response, werr, 5) ||
            status < 200 || status >= 300)
            return false;
        Value st;
        if (!peeria::json::parse(response, st))
            return false;
        if (const Value *net = st.get("network")) {
            if (net->isObject() && net->getInt("peers", 0) >= 1)
                return true;
        }
        return false;
    }, 30000, 250, &m_stop);
    if (!connected) {
        error = "worker did not connect to primary";
        return false;
    }
    appendAudit("connected", {{"worker_id", inst.id}});
    inst.state = "ready";
    inst.updated_at = nowSec();
    return true;
}

bool WorkerController::destroyLocal(const Instance &inst, std::string &error)
{
    error.clear();
    int64_t pid = inst.pid;
    if (pid <= 0 && inst.provider_instance.isObject())
        pid = inst.provider_instance.getInt("pid", 0);
    if (pid <= 0)
        return true;
    const pid_t child = static_cast<pid_t>(pid);
    auto process_gone = [&]() -> bool {
        int wait_status = 0;
        const pid_t reaped = waitpid(child, &wait_status, WNOHANG);
        if (reaped == child)
            return true;
        if (kill(child, 0) != 0)
            return true;
        /* A direct child that exited but was not reaped yet (or a zombie
           orphan) is effectively gone for cleanup purposes. */
        std::ifstream stat_file("/proc/" + std::to_string(child) + "/stat");
        std::string stat_line;
        if (!std::getline(stat_file, stat_line))
            return true;
        const size_t rparen = stat_line.rfind(')');
        if (rparen != std::string::npos && rparen + 2 < stat_line.size() &&
            stat_line[rparen + 2] == 'Z')
            return true;
        return false;
    };
    if (process_gone())
        return true;
    kill(child, SIGTERM);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
        if (process_gone())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    kill(child, SIGKILL);
    process_gone();
    return true;
}

bool WorkerController::destroyProvider(const Instance &inst, std::string &error)
{
    error.clear();
    if (inst.provider == "local")
        return destroyLocal(inst, error);
    /* BYO-VM workers are installed by the parent app over SSH and owned by the
       user. Removing them from the pool only detaches/unregisters the worker;
       the VM and its systemd service are deliberately left untouched. */
    if (inst.provider == "byo-vm") {
        appendAudit("byo_vm_detached", {{"worker_id", inst.id},
                                        {"provider", inst.provider}});
        return true;
    }
    const Provider *provider = nullptr;
    for (const Provider &p : m_providers)
        if (p.id == inst.provider)
            provider = &p;
    if (!provider) {
        error = "worker provider is not configured: " + inst.provider;
        return false;
    }
    Value payload = objectValue();
    setString(payload, "action", "destroy");
    Value instance = inst.provider_instance.isObject()
        ? inst.provider_instance : objectValue();
    stripSensitiveInstanceFields(instance);
    setField(payload, "instance", instance);
    Value result;
    if (!runProvider(*provider, payload, result, error))
        return false;
    appendAudit("provider_destroyed", {{"worker_id", inst.id},
                                       {"provider", inst.provider}});
    return true;
}

std::string WorkerController::nextWorkerIdLocked()
{
    while (true) {
        const std::string id = "worker-" + std::to_string(m_state.next_worker_index++);
        bool exists = false;
        for (const Instance &inst : m_state.instances)
            if (inst.id == id) { exists = true; break; }
        if (!exists)
            return id;
    }
}

WorkerController::Job *WorkerController::findJobLocked(const std::string &id)
{
    for (Job &j : m_state.jobs)
        if (j.id == id) return &j;
    return nullptr;
}

WorkerController::Instance *WorkerController::findInstanceLocked(const std::string &id)
{
    for (Instance &i : m_state.instances)
        if (i.id == id) return &i;
    return nullptr;
}

const WorkerController::Instance *WorkerController::findInstanceLocked(
    const std::string &id) const
{
    for (const Instance &i : m_state.instances)
        if (i.id == id) return &i;
    return nullptr;
}

bool WorkerController::processDeployJob(const std::string &job_id)
{
    Job job;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job *jp = findJobLocked(job_id);
        if (!jp) return false;
        jp->status = "running";
        jp->updated_at = nowSec();
        job = *jp;
        saveStateLocked();
    }
    appendAudit("job_started", {{"job_id", job.id}, {"action", job.action},
                                {"provider", job.provider}});

    std::vector<std::string> worker_ids;
    std::string error;
    int completed = 0;
    for (int i = 0; i < job.requested && !m_stop.load(); ++i) {
        if (m_cfg.worker_daily_provision_limit > 0) {
            int count = 0;
            const std::string bpath = m_cfg.data_dir + "/worker_provision_budget.json";
            Value bv;
            if (peeria::json::parse(readFileText(bpath), bv) &&
                bv.getString("day", "") == utcDay())
                count = static_cast<int>(bv.getInt("provisions", 0));
            if (count >= m_cfg.worker_daily_provision_limit) {
                error = "daily worker provision budget exhausted";
                appendAudit("budget_blocked", {
                    {"job_id", job.id},
                    {"daily_limit", std::to_string(m_cfg.worker_daily_provision_limit)},
                    {"provisions_today", std::to_string(count)}});
                break;
            }
        }
        std::string wid;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            wid = nextWorkerIdLocked();
            saveStateLocked();
        }
        Instance inst;
        std::string perr;
        if (!provisionOne(job, wid, inst, perr)) {
            error = "provision " + wid + ": " + perr;
            appendAudit("provision_failed", {{"job_id", job.id},
                                             {"worker_id", wid},
                                             {"error", perr.substr(0, 300)}});
            if (!inst.http_url.empty()) {
                (void)destroyProvider(inst, perr);
            }
            break;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state.instances.push_back(inst);
            Job *jp = findJobLocked(job.id);
            if (jp) {
                jp->worker_ids.push_back(wid);
                jp->updated_at = nowSec();
            }
            saveStateLocked();
        }
        {
            std::string berr;
            std::string bpath = m_cfg.data_dir + "/worker_provision_budget.json";
            Value bv = objectValue();
            int count = 0;
            if (peeria::json::parse(readFileText(bpath), bv) &&
                bv.getString("day", "") == utcDay())
                count = static_cast<int>(bv.getInt("provisions", 0));
            Value nb = objectValue();
            setString(nb, "day", utcDay());
            setNumber(nb, "provisions", count + 1);
            (void)writeFileAtomic(bpath, jsonString(nb) + "\n");
            (void)berr;
        }
        std::string cerr;
        if (!connectOne(inst, cerr)) {
            error = "connect " + wid + ": " + cerr;
            appendAudit("connect_failed", {{"job_id", job.id},
                                           {"worker_id", wid},
                                           {"error", cerr.substr(0, 300)}});
            std::string derr;
            (void)destroyProvider(inst, derr);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                Instance *cur = findInstanceLocked(wid);
                if (cur) {
                    const std::string iid = cur->id;
                    m_state.instances.erase(
                        std::remove_if(m_state.instances.begin(), m_state.instances.end(),
                                       [&](const Instance &x) { return x.id == iid; }),
                        m_state.instances.end());
                }
                Job *jp = findJobLocked(job.id);
                if (jp) {
                    jp->updated_at = nowSec();
                    jp->error = error;
                }
                saveStateLocked();
            }
            break;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (Instance *cur = findInstanceLocked(wid))
                *cur = inst;
            Job *jp = findJobLocked(job.id);
            if (jp) {
                jp->completed = ++completed;
                jp->updated_at = nowSec();
            }
            saveStateLocked();
        }
        worker_ids.push_back(wid);
    }

    if (!m_stop.load() && error.empty())
        syncAndAssign(worker_ids);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job *jp = findJobLocked(job.id);
        if (jp) {
            jp->completed = completed;
            jp->status = error.empty() && !m_stop.load() ? "completed" : "failed";
            jp->error = error.empty() && m_stop.load()
                ? "controller stopping" : error;
            jp->updated_at = nowSec();
            saveStateLocked();
        }
    }
    appendAudit(error.empty() ? "job_completed" : "job_failed", {
        {"job_id", job.id}, {"action", job.action},
        {"completed", std::to_string(completed)},
        {"requested", std::to_string(job.requested)},
        {"error", error.substr(0, 300)}});
    return error.empty();
}

bool WorkerController::processScaleJob(const std::string &job_id)
{
    Job job;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job *jp = findJobLocked(job_id);
        if (!jp) return false;
        jp->status = "running";
        jp->updated_at = nowSec();
        job = *jp;
        saveStateLocked();
    }
    appendAudit("job_started", {{"job_id", job.id}, {"action", "scale"}});
    std::string error;
    std::vector<std::string> added;
    std::vector<std::string> removed;
    std::vector<std::string> reduce_ids;
    int current = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        current = static_cast<int>(m_state.instances.size());
        if (job.target < current) {
            std::vector<std::pair<int, std::string>> load;
            for (const Instance &inst : m_state.instances) {
                int cnt = 0;
                for (const auto &kv : m_state.assignments)
                    for (const std::string &wid : kv.second)
                        if (wid == inst.id) ++cnt;
                load.emplace_back(cnt, inst.id);
            }
            std::sort(load.begin(), load.end());
            for (int i = 0; i < current - job.target && i < (int)load.size(); ++i)
                reduce_ids.push_back(load[i].second);
        }
    }
    if (job.target > current) {
        Job deploy_job = job;
        deploy_job.requested = job.target - current;
        deploy_job.action = "deploy";
        for (int i = 0; i < deploy_job.requested && !m_stop.load(); ++i) {
            if (m_cfg.worker_daily_provision_limit > 0) {
                const std::string bpath = m_cfg.data_dir + "/worker_provision_budget.json";
                Value bv;
                int count = 0;
                if (peeria::json::parse(readFileText(bpath), bv) &&
                    bv.getString("day", "") == utcDay())
                    count = static_cast<int>(bv.getInt("provisions", 0));
                if (count >= m_cfg.worker_daily_provision_limit) {
                    error = "daily worker provision budget exhausted";
                    appendAudit("budget_blocked", {
                        {"job_id", job.id},
                        {"daily_limit", std::to_string(m_cfg.worker_daily_provision_limit)},
                        {"provisions_today", std::to_string(count)}});
                    break;
                }
            }
            std::string wid;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                wid = nextWorkerIdLocked();
                saveStateLocked();
            }
            Instance inst;
            std::string perr;
            if (!provisionOne(deploy_job, wid, inst, perr)) {
                error = "provision " + wid + ": " + perr;
                if (!inst.http_url.empty()) (void)destroyProvider(inst, perr);
                break;
            }
            {
                const std::string bpath = m_cfg.data_dir + "/worker_provision_budget.json";
                Value bv;
                int count = 0;
                if (peeria::json::parse(readFileText(bpath), bv) &&
                    bv.getString("day", "") == utcDay())
                    count = static_cast<int>(bv.getInt("provisions", 0));
                Value nb = objectValue();
                setString(nb, "day", utcDay());
                setNumber(nb, "provisions", count + 1);
                (void)writeFileAtomic(bpath, jsonString(nb) + "\n");
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_state.instances.push_back(inst);
                saveStateLocked();
            }
            if (!connectOne(inst, perr)) {
                error = "connect " + wid + ": " + perr;
                std::string derr;
                (void)destroyProvider(inst, derr);
                std::lock_guard<std::mutex> lock(m_mutex);
                m_state.instances.erase(
                    std::remove_if(m_state.instances.begin(), m_state.instances.end(),
                                   [&](const Instance &x) { return x.id == wid; }),
                    m_state.instances.end());
                saveStateLocked();
                break;
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (Instance *cur = findInstanceLocked(wid))
                    *cur = inst;
                saveStateLocked();
            }
            added.push_back(wid);
        }
    } else if (job.target < current) {
        for (const std::string &wid : reduce_ids) {
            if (m_stop.load()) break;
            std::string rerr;
            if (!removeInstance(wid, false, rerr)) {
                error = "remove " + wid + ": " + rerr;
                break;
            }
            removed.push_back(wid);
        }
    }
    if (!m_stop.load() && error.empty())
        syncAndAssign(added);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job *jp = findJobLocked(job.id);
        if (jp) {
            jp->worker_ids = added;
            jp->removed_ids = removed;
            jp->completed = static_cast<int>(added.size() + removed.size());
            jp->status = error.empty() && !m_stop.load() ? "completed" : "failed";
            jp->error = error.empty() && m_stop.load()
                ? "controller stopping" : error;
            jp->updated_at = nowSec();
            saveStateLocked();
        }
    }
    appendAudit(error.empty() ? "scale_completed" : "job_failed", {
        {"job_id", job.id}, {"target", std::to_string(job.target)},
        {"added", std::to_string(added.size())},
        {"removed", std::to_string(removed.size())},
        {"error", error.substr(0, 300)}});
    return error.empty();
}

bool WorkerController::processByoJob(const std::string &job_id)
{
    Job job;
    Instance inst;
    std::string error;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Job *jp = findJobLocked(job_id);
        if (!jp) return false;
        jp->status = "running";
        jp->updated_at = nowSec();
        job = *jp;
        const std::string wid = job.options.isObject()
            ? job.options.getString("worker_id", "") : "";
        Instance *ip = wid.empty() ? nullptr : findInstanceLocked(wid);
        if (!ip) {
            error = "BYO-VM registration is missing its pending instance";
            jp->status = "failed";
            jp->error = error;
            jp->updated_at = nowSec();
            saveStateLocked();
        } else {
            inst = *ip;
        }
        saveStateLocked();
    }
    if (!error.empty()) {
        appendAudit("job_failed", {{"job_id", job.id}, {"action", job.action},
                                   {"error", error}});
        return false;
    }
    appendAudit("job_started", {{"job_id", job.id}, {"action", job.action},
                                {"provider", job.provider}});

    bool healthy = prepareWorkerEndpoint(inst, error);
    if (healthy) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (Instance *cur = findInstanceLocked(inst.id))
                *cur = inst;
            saveStateLocked();
        }
        if (!connectOne(inst, error)) {
            std::string ierr;
            Value remove_req = objectValue();
            setString(remove_req, "id", inst.id);
            Value ignored;
            (void)primaryPost("/api/workers/remove", remove_req, ignored, ierr);
            appendAudit("connect_failed", {
                {"job_id", job.id}, {"worker_id", inst.id},
                {"error", error.substr(0, 300)}});
        } else {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (Instance *cur = findInstanceLocked(inst.id))
                    *cur = inst;
                Job *jp = findJobLocked(job.id);
                if (jp) {
                    jp->completed = 1;
                    jp->worker_ids.clear();
                    jp->worker_ids.push_back(inst.id);
                    jp->status = "completed";
                    jp->error.clear();
                    jp->updated_at = nowSec();
                }
                saveStateLocked();
            }
            if (!m_stop.load())
                syncAndAssign({inst.id});
            appendAudit("job_completed", {
                {"job_id", job.id}, {"action", job.action},
                {"completed", "1"}, {"requested", "1"},
                {"worker_id", inst.id}});
            return true;
        }
    }

    /* Failed adoption: remove the pending instance and drop its token from
       controller state. The user-owned VM is never destroyed automatically. */
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::string iid = inst.id;
        m_state.instances.erase(
            std::remove_if(m_state.instances.begin(), m_state.instances.end(),
                           [&](const Instance &x) { return x.id == iid; }),
            m_state.instances.end());
        for (auto it = m_state.assignments.begin();
             it != m_state.assignments.end();) {
            auto &ids = it->second;
            ids.erase(std::remove(ids.begin(), ids.end(), iid), ids.end());
            if (ids.empty()) it = m_state.assignments.erase(it);
            else ++it;
        }
        Job *jp = findJobLocked(job.id);
        if (jp) {
            jp->status = "failed";
            jp->error = error.substr(0, 300);
            jp->updated_at = nowSec();
        }
        saveStateLocked();
    }
    appendAudit("job_failed", {{"job_id", job.id}, {"action", job.action},
                               {"completed", "0"}, {"requested", "1"},
                               {"error", error.substr(0, 300)}});
    return false;
}

void WorkerController::syncAndAssign(const std::vector<std::string> &worker_ids)
{
    if (worker_ids.empty() || m_stop.load())
        return;
    Value primary_state;
    std::string error;
    if (!primaryGet("/api/state", primary_state, error))
        return;
    const std::string primary_pk = primary_state.getString("identity_pk", "");
    int64_t seq = 0;
    Value feed;
    if (primaryGet("/api/catalog/feed?limit=1", feed, error)) {
        if (const Value *heads = feed.get("heads")) {
            if (heads->isArray()) {
                for (const Value &h : heads->array) {
                    if (h.getString("author", "") == primary_pk)
                        seq = std::max<int64_t>(seq, h.getInt("head_seq", 0));
                }
            }
        }
    }
    if (seq > 0) {
        for (const std::string &wid : worker_ids) {
            if (m_stop.load()) return;
            Instance inst;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                const Instance *p = findInstanceLocked(wid);
                if (!p) continue;
                inst = *p;
            }
            if (inst.http_url.empty()) continue;
            waitUntil([&]() {
                long status = 0;
                std::string response, werr;
                if (!httpRequest("GET", inst.http_url + "/api/catalog/feed?limit=1",
                                 "", inst.worker_api_token,
                                 status, response, werr, 5) ||
                    status < 200 || status >= 300)
                    return false;
                Value f;
                if (!peeria::json::parse(response, f)) return false;
                if (const Value *heads = f.get("heads")) {
                    if (heads->isArray()) {
                        for (const Value &h : heads->array) {
                            if (h.getString("author", "") == primary_pk &&
                                h.getInt("head_seq", 0) >= seq)
                                return true;
                        }
                    }
                }
                return false;
            }, 20000, 250, &m_stop);
        }
    }
    std::vector<std::string> collections;
    Value feed200;
    if (primaryGet("/api/catalog/feed?limit=200", feed200, error)) {
        if (const Value *entries = feed200.get("entries")) {
            if (entries->isArray()) {
                for (const Value &e : entries->array) {
                    if (const Value *media = e.get("media")) {
                        if (media->isArray()) {
                            for (const Value &m : media->array) {
                                std::string cid = m.getString("collection", "");
                                if (cid.size() == 64 && peeria::catalog::isHex(cid, 64) &&
                                    std::find(collections.begin(), collections.end(), cid) ==
                                        collections.end())
                                    collections.push_back(cid);
                            }
                        }
                    }
                }
            }
        }
    }
    if (collections.empty())
        return;
    int replicas = 1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        replicas = std::max(1, m_state.replicas);
    }
    std::map<std::string, std::vector<std::string>> assignments;
    for (const std::string &cid : collections) {
        if (m_stop.load()) break;
        Value placement;
        if (!primaryGet("/api/catalog/collections/" + cid +
                        "/placement?replicas=" + std::to_string(replicas),
                        placement, error))
            continue;
        std::vector<std::string> selected;
        if (const Value *reps = placement.get("replicas")) {
            if (reps->isArray()) {
                for (const Value &r : reps->array) {
                    const std::string wid = r.getString("worker", "");
                    bool managed = false;
                    {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        const Instance *inst = findInstanceLocked(wid);
                        managed = inst && inst->state == "ready";
                    }
                    if (managed && !wid.empty())
                        selected.push_back(wid);
                }
            }
        }
        if (selected.empty())
            continue;
        assignments[cid] = selected;
        for (const std::string &wid : selected) {
            Instance inst;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                const Instance *p = findInstanceLocked(wid);
                if (!p) continue;
                inst = *p;
            }
            /* The feed head sequence can update as soon as catalog segments
               are imported, before the worker has fetched the referenced
               collection manifest and block index in the follow-up sync
               exchange.  Wait for those before asking the worker to fetch
               content, otherwise the request races catalog sync and the
               collection is never replicated. */
            const bool metadata_ready = waitUntil([&]() {
                long status = 0;
                std::string response, werr;
                if (!httpRequest("GET",
                        inst.http_url + "/api/catalog/collections/" + cid,
                        "", inst.worker_api_token, status, response, werr, 5) ||
                    status < 200 || status >= 300)
                    return false;
                Value info;
                return peeria::json::parse(response, info) &&
                       info.getBool("blocks_known", false);
            }, 15000, 250, &m_stop);
            if (!metadata_ready) {
                appendAudit("assign_failed", {
                    {"collection", cid}, {"worker_id", wid},
                    {"error", "worker collection metadata not ready"}});
                continue;
            }
            Value body = objectValue();
            bool assigned = false;
            long status = 0;
            std::string response, werr;
            for (int attempt = 0; attempt < 3 && !m_stop.load(); ++attempt) {
                status = 0;
                response.clear();
                werr.clear();
                if (httpRequest("POST",
                        inst.http_url + "/api/catalog/collections/" + cid +
                            "/fetch", jsonString(body), inst.worker_api_token,
                        status, response, werr, 30) &&
                    status >= 200 && status < 300) {
                    assigned = true;
                    break;
                }
                if (attempt + 1 < 3)
                    std::this_thread::sleep_for(std::chrono::milliseconds(300));
            }
            if (assigned) {
                appendAudit("assigned", {{"collection", cid}, {"worker_id", wid}});
            } else {
                const std::string fetch_error = werr.empty()
                    ? "worker fetch HTTP " + std::to_string(status)
                    : werr;
                appendAudit("assign_failed", {
                    {"collection", cid}, {"worker_id", wid},
                    {"error", fetch_error.substr(0, 200)}});
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.assignments = assignments;
        saveStateLocked();
    }
}

void WorkerController::maybeAutoScale()
{
    bool auto_scale = false;
    int min_w = 1, max_w = 4, cpw = 4;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto_scale = m_state.auto_scale;
        min_w = m_state.min_workers;
        max_w = m_state.max_workers;
        cpw = m_state.collections_per_worker;
        const int64_t now = nowSec();
        for (const Job &j : m_state.jobs) {
            if (j.status == "queued" || j.status == "running")
                return;
            if (j.action == "scale" && j.status == "failed" &&
                j.updated_at > 0 && now - j.updated_at < 30)
                return;
        }
    }
    if (!auto_scale || m_stop.load())
        return;
    Value plan;
    std::string error;
    if (!primaryGet("/api/workers/autoscale-plan?collections_per_worker=" +
                    std::to_string(cpw) + "&min_workers=" +
                    std::to_string(min_w) + "&max_workers=" +
                    std::to_string(max_w), plan, error))
        return;
    const int desired = static_cast<int>(plan.getInt("desired_workers", 0));
    int current = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        current = static_cast<int>(m_state.instances.size());
        if (desired <= 0 || desired == current)
            return;
        Job job;
        job.id = "job-" + std::to_string(m_state.next_job_index++);
        job.action = "scale";
        job.provider = "local";
        for (const Provider &p : m_providers) {
            if (!p.builtin_local) { job.provider = p.id; break; }
        }
        job.status = "queued";
        job.target = desired;
        job.created_at = nowSec();
        job.updated_at = job.created_at;
        job.options = objectValue();
        m_state.jobs.push_back(job);
        saveStateLocked();
        m_wake = true;
        m_cv.notify_all();
    }
}

bool WorkerController::removeInstance(const std::string &id, bool drain_only,
                                      std::string &error)
{
    error.clear();
    Instance inst;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Instance *p = findInstanceLocked(id);
        if (!p) {
            error = "instance not found";
            return false;
        }
        inst = *p;
        found = true;
    }
    (void)found;
    if (drain_only) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (Instance *cur = findInstanceLocked(id)) {
                cur->state = "draining";
                cur->updated_at = nowSec();
            }
            for (auto it = m_state.assignments.begin();
                 it != m_state.assignments.end();) {
                auto &ids = it->second;
                ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
                if (ids.empty()) it = m_state.assignments.erase(it);
                else ++it;
            }
            saveStateLocked();
        }
        Value req = objectValue();
        setString(req, "id", id);
        Value out;
        std::string aerr;
        (void)primaryPost("/api/workers/remove", req, out, aerr);
        appendAudit("drained", {{"worker_id", id}});
        return true;
    }
    std::string derr;
    if (!destroyProvider(inst, derr)) {
        error = derr;
        return false;
    }
    Value req = objectValue();
    setString(req, "id", id);
    Value out;
    std::string aerr;
    (void)primaryPost("/api/workers/remove", req, out, aerr);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state.instances.erase(
            std::remove_if(m_state.instances.begin(), m_state.instances.end(),
                           [&](const Instance &x) { return x.id == id; }),
            m_state.instances.end());
        for (auto it = m_state.assignments.begin();
             it != m_state.assignments.end();) {
            auto &ids = it->second;
            ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
            if (ids.empty()) it = m_state.assignments.erase(it);
            else ++it;
        }
        saveStateLocked();
    }
    appendAudit("worker_destroyed", {{"worker_id", id},
                                     {"provider", inst.provider}});
    return true;
}

bool WorkerController::probeWorkerHealth(const Instance &inst,
                                         std::string &error) const
{
    error.clear();
    if (inst.http_url.empty()) {
        error = "instance has no http_url";
        return false;
    }
    long status = 0;
    std::string response;
    if (!httpRequest("GET", inst.http_url + "/api/health", "",
                     inst.worker_api_token, status, response, error, 2))
        return false;
    if (status < 200 || status >= 300) {
        error = "health HTTP " + std::to_string(status);
        return false;
    }
    Value health;
    if (!peeria::json::parse(response, health) ||
        !health.getBool("ok", false)) {
        error = "invalid health response";
        return false;
    }
    return true;
}

void WorkerController::healthCheckTick()
{
    if (m_stop.load())
        return;
    Instance target;
    bool have_target = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<Instance> candidates;
        for (const Instance &inst : m_state.instances) {
            if ((inst.state == "ready" || inst.state == "unreachable") &&
                !inst.http_url.empty())
                candidates.push_back(inst);
        }
        if (candidates.empty()) {
            m_health_cursor = 0;
            return;
        }
        if (m_health_cursor >= candidates.size())
            m_health_cursor = 0;
        target = candidates[m_health_cursor];
        m_health_cursor = (m_health_cursor + 1) % candidates.size();
        have_target = true;
    }
    if (!have_target)
        return;
    std::string health_error;
    const bool healthy = probeWorkerHealth(target, health_error);
    if (m_stop.load())
        return;
    bool became_unreachable = false;
    bool became_ready = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Instance *cur = findInstanceLocked(target.id);
        if (!cur)
            return;
        if (cur->state != "ready" && cur->state != "unreachable")
            return;
        const int64_t now = nowSec();
        cur->last_health_at = now;
        if (!healthy && cur->state == "ready") {
            cur->state = "unreachable";
            cur->updated_at = now;
            became_unreachable = true;
        } else if (healthy && cur->state == "unreachable") {
            cur->state = "ready";
            cur->updated_at = now;
            became_ready = true;
        }
        if (became_unreachable || became_ready)
            saveStateLocked();
    }
    if (became_unreachable) {
        appendAudit("worker_unreachable", {
            {"worker_id", target.id},
            {"error", health_error.substr(0, 200)}});
    } else if (became_ready) {
        appendAudit("worker_recovered", {{"worker_id", target.id}});
        if (!m_stop.load())
            syncAndAssign({target.id});
    }
}

void WorkerController::run()
{
    auto next_autoscale = std::chrono::steady_clock::now() +
                          std::chrono::seconds(2);
    auto next_health = std::chrono::steady_clock::now();
    while (!m_stop.load()) {
        std::string job_id;
        std::string action;
        bool run_housekeeping = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            Job *found = nullptr;
            for (Job &j : m_state.jobs) {
                if (j.status == "queued") {
                    found = &j;
                    break;
                }
            }
            if (found) {
                found->status = "running";
                found->updated_at = nowSec();
                job_id = found->id;
                action = found->action;
                saveStateLocked();
            } else {
                m_cv.wait_for(lock, std::chrono::milliseconds(300),
                              [&]() { return m_stop.load() || m_wake; });
                m_wake = false;
                bool busy = false;
                for (const Job &j : m_state.jobs) {
                    if (j.status == "queued" || j.status == "running") {
                        busy = true;
                        break;
                    }
                }
                run_housekeeping = !busy;
            }
        }
        if (!job_id.empty()) {
            if (action == "scale")
                processScaleJob(job_id);
            else if (action == "byo")
                processByoJob(job_id);
            else
                processDeployJob(job_id);
            continue;
        }
        if (!run_housekeeping)
            continue;
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_autoscale) {
            next_autoscale = now + std::chrono::seconds(2);
            maybeAutoScale();
        }
        if (!m_stop.load() && now >= next_health) {
            next_health = now + std::chrono::seconds(2);
            healthCheckTick();
        }
    }
}

std::string WorkerController::providersJson() const
{
    std::string out = "{\"ok\":true,\"providers\":[";
    bool first = true;
    for (const Provider &p : m_providers) {
        if (!first) out += ",";
        first = false;
        out += "{\"id\":" + quote(p.id) +
               ",\"builtin\":" + (p.builtin_local ? "true" : "false") +
               ",\"ready\":true" +
               ",\"credential_env_file_configured\":" +
               (m_cfg.worker_provisioner_env_file.empty() ? "false" : "true") +
               "}";
    }
    out += "],\"primary_host\":" + quote(primaryConnectHost()) +
           ",\"primary_port\":" + std::to_string(primaryConnectPort()) +
           ",\"daily_provision_limit\":" +
           std::to_string(m_cfg.worker_daily_provision_limit) + "}\n";
    return out;
}

bool WorkerController::instancesJson(std::string &response_json,
                                     std::string &error) const
{
    error.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    Value root = objectValue();
    setBool(root, "ok", true);
    setBool(root, "auto_scale", m_state.auto_scale);
    setNumber(root, "min_workers", m_state.min_workers);
    setNumber(root, "max_workers", m_state.max_workers);
    setNumber(root, "collections_per_worker", m_state.collections_per_worker);
    setNumber(root, "replicas", m_state.replicas);
    Value instances = Value{};
    instances.type = peeria::json::Type::Array;
    for (const Instance &inst : m_state.instances) {
        Value iv = objectValue();
        setString(iv, "id", inst.id);
        setString(iv, "provider", inst.provider);
        setString(iv, "placement_provider", inst.placement_provider);
        setString(iv, "state", inst.state);
        setString(iv, "http_url", inst.http_url);
        setString(iv, "endpoint", inst.endpoint);
        setString(iv, "identity_pk", inst.identity_pk);
        setString(iv, "device_pk", inst.device_pk);
        setString(iv, "host", inst.host);
        setString(iv, "region", inst.region);
        setString(iv, "asn", inst.asn);
        setString(iv, "job_id", inst.job_id);
        setNumber(iv, "created_at", static_cast<double>(inst.created_at));
        setNumber(iv, "updated_at", static_cast<double>(inst.updated_at));
        setNumber(iv, "last_health_at", static_cast<double>(inst.last_health_at));
        std::vector<std::string> assigned;
        for (const auto &kv : m_state.assignments) {
            if (std::find(kv.second.begin(), kv.second.end(), inst.id) !=
                kv.second.end())
                assigned.push_back(kv.first);
        }
        setField(iv, "assigned_collections", stringArrayValue(assigned));
        instances.array.push_back(std::move(iv));
    }
    setField(root, "instances", instances);
    Value assigns = objectValue();
    for (const auto &kv : m_state.assignments)
        assigns.object[kv.first] = stringArrayValue(kv.second);
    setField(root, "assignments", assigns);
    response_json = jsonString(root) + "\n";
    return true;
}

bool WorkerController::jobJson(const std::string &id, std::string &response_json,
                               std::string &error) const
{
    error.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    const Job *job = nullptr;
    for (const Job &j : m_state.jobs)
        if (j.id == id) { job = &j; break; }
    if (!job) {
        error = "job not found";
        return false;
    }
    Value root = objectValue();
    setBool(root, "ok", true);
    Value jv = objectValue();
    setString(jv, "id", job->id);
    setString(jv, "action", job->action);
    setString(jv, "provider", job->provider);
    setString(jv, "name_prefix", job->name_prefix);
    setString(jv, "status", job->status);
    setString(jv, "error", job->error);
    setNumber(jv, "requested", job->requested);
    setNumber(jv, "completed", job->completed);
    setNumber(jv, "target", job->target);
    setNumber(jv, "created_at", static_cast<double>(job->created_at));
    setNumber(jv, "updated_at", static_cast<double>(job->updated_at));
    setField(jv, "worker_ids", stringArrayValue(job->worker_ids));
    setField(jv, "removed_ids", stringArrayValue(job->removed_ids));
    setField(root, "job", jv);
    response_json = jsonString(root) + "\n";
    return true;
}

bool WorkerController::auditJson(size_t limit, std::string &response_json,
                                 std::string &error) const
{
    error.clear();
    if (limit == 0) limit = 100;
    if (limit > 1000) limit = 1000;
    std::ifstream f(m_audit_path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(f, line)) {
        if (!trim(line).empty())
            lines.push_back(line);
    }
    if (lines.size() > limit)
        lines.erase(lines.begin(), lines.begin() + (lines.size() - limit));
    response_json = "{\"ok\":true,\"events\":[";
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) response_json += ",";
        response_json += lines[i];
    }
    response_json += "]}\n";
    return true;
}

bool WorkerController::deploy(const Value &body, std::string &response_json,
                              std::string &error)
{
    error.clear();
    const std::string provider_id = body.getString("provider", "local");
    const Provider *provider = nullptr;
    for (const Provider &p : m_providers)
        if (p.id == provider_id) provider = &p;
    if (!provider) {
        error = "unknown worker provider: " + provider_id;
        return false;
    }
    int count = static_cast<int>(body.getInt("count", 1));
    if (count < 1 || count > 32) {
        error = "count must be between 1 and 32";
        return false;
    }
    bool dry_run = body.getBool("dry_run", false);
    Job job;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        job.id = "job-" + std::to_string(m_state.next_job_index++);
        job.action = "deploy";
        job.provider = provider_id;
        job.name_prefix = body.getString("name_prefix", "worker-");
        job.requested = count;
        job.status = dry_run ? "completed" : "queued";
        job.created_at = nowSec();
        job.updated_at = job.created_at;
        if (const Value *opts = body.get("options"))
            job.options = *opts;
        else
            job.options = objectValue();
        m_state.jobs.push_back(job);
        saveStateLocked();
        if (!dry_run) {
            m_wake = true;
            m_cv.notify_all();
        }
    }
    appendAudit(dry_run ? "deploy_dry_run" : "deploy_requested", {
        {"job_id", job.id}, {"provider", provider_id},
        {"count", std::to_string(count)}});
    Value root = objectValue();
    setBool(root, "ok", true);
    setBool(root, "dry_run", dry_run);
    if (dry_run) setNumber(root, "would_deploy", count);
    Value jv = objectValue();
    setString(jv, "id", job.id);
    setString(jv, "action", job.action);
    setString(jv, "provider", job.provider);
    setString(jv, "status", job.status);
    setNumber(jv, "requested", job.requested);
    setNumber(jv, "completed", job.completed);
    setNumber(jv, "created_at", static_cast<double>(job.created_at));
    setField(root, "job", jv);
    response_json = jsonString(root) + "\n";
    return true;
}

bool WorkerController::registerByo(const Value &body, std::string &response_json,
                                   std::string &error)
{
    error.clear();
    auto trimValue = [](std::string s) {
        size_t a = 0, b = s.size();
        while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    };
    const std::string host = trimValue(body.getString("host", ""));
    std::string http_url = trimValue(body.getString("http_url", ""));
    const std::string endpoint = trimValue(body.getString("endpoint", ""));
    const std::string token = body.getString("worker_api_token", "");
    if (host.empty() || host.size() > 255 ||
        host.find_first_of(" \t\r\n") != std::string::npos) {
        error = "host is required";
        return false;
    }
    while (http_url.size() > 1 && http_url.back() == '/')
        http_url.pop_back();
    if (http_url.rfind("http://", 0) != 0 && http_url.rfind("https://", 0) != 0) {
        error = "http_url must start with http:// or https://";
        return false;
    }
    if (http_url.find_first_of(" \t\r\n") != std::string::npos ||
        endpoint.empty() || endpoint.size() > 255 ||
        endpoint.find_first_of(" \t\r\n") != std::string::npos) {
        error = "endpoint and http_url must be valid single-line endpoints";
        return false;
    }
    if (token.empty() || token.size() > 256 ||
        token.find_first_of(" \t\r\n") != std::string::npos) {
        error = "worker_api_token is required";
        return false;
    }
    std::string placement_provider = "byo-vm";
    std::string region;
    std::string asn;
    if (const Value *pl = body.get("placement")) {
        if (pl->isObject()) {
            placement_provider = trimValue(
                pl->getString("provider", placement_provider));
            region = trimValue(pl->getString("region", ""));
            asn = trimValue(pl->getString("asn", ""));
        }
    }
    if (placement_provider.empty()) placement_provider = "byo-vm";

    std::string requested_id = trimValue(body.getString("worker_id", ""));
    if (!requested_id.empty()) {
        if (requested_id.size() > 64)
            { error = "worker_id is too long"; return false; }
        for (unsigned char c : requested_id) {
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) {
                error = "worker_id contains invalid characters";
                return false;
            }
        }
    }

    Job job;
    std::string worker_id;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!requested_id.empty()) {
            worker_id = requested_id;
            if (findInstanceLocked(worker_id)) {
                error = "worker instance already exists";
                return false;
            }
        } else {
            worker_id = nextWorkerIdLocked();
        }
        for (const Instance &existing : m_state.instances) {
            if (existing.http_url == http_url || existing.host == host) {
                error = "a worker for this host or endpoint is already registered";
                return false;
            }
        }
        job.id = "job-" + std::to_string(m_state.next_job_index++);
        job.action = "byo";
        job.provider = "byo-vm";
        job.name_prefix = body.getString("name_prefix", "worker-");
        job.requested = 1;
        job.status = "queued";
        job.created_at = nowSec();
        job.updated_at = job.created_at;
        job.options = objectValue();
        setString(job.options, "worker_id", worker_id);
        setString(job.options, "host", host);

        Instance inst;
        inst.id = worker_id;
        inst.provider = "byo-vm";
        inst.placement_provider = placement_provider;
        inst.state = "registering";
        inst.http_url = http_url;
        inst.endpoint = endpoint;
        inst.worker_api_token = token;
        inst.host = host;
        inst.region = region;
        inst.asn = asn;
        inst.job_id = job.id;
        inst.created_at = job.created_at;
        inst.updated_at = job.created_at;
        inst.provider_instance = objectValue();
        setString(inst.provider_instance, "provider", "byo-vm");
        setString(inst.provider_instance, "host", host);
        setString(inst.provider_instance, "endpoint", endpoint);
        setString(inst.provider_instance, "http_url", http_url);

        m_state.jobs.push_back(job);
        m_state.instances.push_back(inst);
        saveStateLocked();
        m_wake = true;
        m_cv.notify_all();
    }
    appendAudit("byo_register_requested", {
        {"job_id", job.id}, {"worker_id", worker_id},
        {"provider", "byo-vm"}, {"host", host}});

    Value root = objectValue();
    setBool(root, "ok", true);
    Value jv = objectValue();
    setString(jv, "id", job.id);
    setString(jv, "action", job.action);
    setString(jv, "provider", job.provider);
    setString(jv, "status", job.status);
    setNumber(jv, "requested", job.requested);
    setNumber(jv, "completed", job.completed);
    setNumber(jv, "created_at", static_cast<double>(job.created_at));
    setField(root, "job", jv);
    setString(root, "worker_id", worker_id);
    response_json = jsonString(root) + "\n";
    return true;
}

bool WorkerController::scale(const Value &body, std::string &response_json,
                             std::string &error)
{
    error.clear();
    bool have_count = body.has("count");
    int target = have_count ? static_cast<int>(body.getInt("count", 0)) : 0;
    if (have_count && (target < 0 || target > 64)) {
        error = "count must be between 0 and 64";
        return false;
    }
    if (!have_count) {
        int cpw = m_state.collections_per_worker;
        int min_w = m_state.min_workers;
        int max_w = m_state.max_workers;
        if (body.has("collections_per_worker"))
            cpw = static_cast<int>(body.getInt("collections_per_worker", cpw));
        if (body.has("min_workers"))
            min_w = static_cast<int>(body.getInt("min_workers", min_w));
        if (body.has("max_workers"))
            max_w = static_cast<int>(body.getInt("max_workers", max_w));
        Value plan;
        std::string perr;
        if (!primaryGet("/api/workers/autoscale-plan?collections_per_worker=" +
                        std::to_string(std::max(1, cpw)) + "&min_workers=" +
                        std::to_string(std::max(0, min_w)) + "&max_workers=" +
                        std::to_string(std::max(1, max_w)), plan, perr)) {
            error = perr;
            return false;
        }
        target = static_cast<int>(plan.getInt("desired_workers", min_w));
    }
    Job job;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (body.has("auto_scale"))
            m_state.auto_scale = body.getBool("auto_scale", m_state.auto_scale);
        if (body.has("min_workers"))
            m_state.min_workers = std::max(0, static_cast<int>(body.getInt("min_workers", m_state.min_workers)));
        if (body.has("max_workers"))
            m_state.max_workers = std::max(1, static_cast<int>(body.getInt("max_workers", m_state.max_workers)));
        if (body.has("collections_per_worker"))
            m_state.collections_per_worker = std::max(1, static_cast<int>(body.getInt("collections_per_worker", m_state.collections_per_worker)));
        if (body.has("replicas"))
            m_state.replicas = std::max(1, static_cast<int>(body.getInt("replicas", m_state.replicas)));
        if (m_state.max_workers < m_state.min_workers)
            m_state.max_workers = m_state.min_workers;
        job.id = "job-" + std::to_string(m_state.next_job_index++);
        job.action = "scale";
        job.provider = body.getString("provider", "local");
        if (!body.has("provider")) {
            for (const Provider &p : m_providers) {
                if (!p.builtin_local) { job.provider = p.id; break; }
            }
        }
        job.status = "queued";
        job.target = std::max(0, target);
        job.created_at = nowSec();
        job.updated_at = job.created_at;
        job.options = objectValue();
        m_state.jobs.push_back(job);
        saveStateLocked();
        m_wake = true;
        m_cv.notify_all();
    }
    appendAudit("scale_requested", {{"job_id", job.id},
                                    {"target", std::to_string(job.target)}});
    Value root = objectValue();
    setBool(root, "ok", true);
    Value jv = objectValue();
    setString(jv, "id", job.id);
    setString(jv, "action", job.action);
    setString(jv, "status", job.status);
    setNumber(jv, "target", job.target);
    setField(root, "job", jv);
    response_json = jsonString(root) + "\n";
    return true;
}

bool WorkerController::drain(const std::string &id, std::string &response_json,
                             std::string &error)
{
    if (!removeInstance(id, true, error))
        return false;
    response_json = "{\"ok\":true,\"id\":" + quote(id) +
                    ",\"state\":\"draining\"}\n";
    return true;
}

bool WorkerController::remove(const std::string &id, std::string &response_json,
                              std::string &error)
{
    if (!removeInstance(id, false, error))
        return false;
    response_json = "{\"ok\":true,\"id\":" + quote(id) + "}\n";
    return true;
}
