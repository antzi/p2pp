#include "node.h"

#include "ai_assist.h"
#include "catalog_store.h"
#include "json.h"
#include "node_file_at_rest.h"
#include "post_activity.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <locale>
#include <sstream>
#include <sys/stat.h>

#include <curl/curl.h>

extern "C" {
#include "p2pp/log.h"
}

namespace ai = peeria::ai;
using peeria::json::quote;

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trimCopy(const std::string &text)
{
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

uint64_t aiNowUnix()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

std::string withAiSyncTimestamp(uint64_t updated_at,
                                const std::string &fields_json)
{
    std::string out = "{\"updated_at\":" + std::to_string(updated_at);
    if (fields_json.size() > 1 && fields_json.front() == '{')
        out += "," + fields_json.substr(1);
    else
        out += "}";
    return out;
}

std::string aiConfigSyncFieldsJson(const ai::AiConfig &config)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\"enabled\":" << (config.enabled ? "true" : "false")
        << ",\"allow_remote\":" << (config.allow_remote ? "true" : "false")
        << ",\"endpoint\":" << quote(trimCopy(config.endpoint))
        << ",\"model\":" << quote(trimCopy(config.model))
        << ",\"temperature\":" << config.temperature
        << ",\"top_p\":" << config.top_p
        << ",\"system_prompt\":" << quote(trimCopy(config.system_prompt))
        << ",\"timeout_ms\":" << config.timeout_ms
        << ",\"max_context_chars\":" << config.max_context_chars
        << ",\"max_history_messages\":" << config.max_history_messages
        << ",\"max_output_tokens\":" << config.max_output_tokens
        << ",\"max_requests_per_minute\":" << config.max_requests_per_minute
        << "}";
    return out.str();
}

bool applyAiConfigSyncFields(const peeria::json::Value &cfg,
                             const ai::AiConfig &current, ai::AiConfig &out,
                             std::string &fields_json, std::string &error)
{
    out = current;
    if (cfg.has("enabled"))
        out.enabled = cfg.getBool("enabled", out.enabled);
    if (cfg.has("allow_remote"))
        out.allow_remote = cfg.getBool("allow_remote", out.allow_remote);
    if (cfg.has("endpoint"))
        out.endpoint = trimCopy(cfg.getString("endpoint", out.endpoint));
    if (cfg.has("model"))
        out.model = trimCopy(cfg.getString("model", out.model));
    if (const peeria::json::Value *tv = cfg.get("temperature")) {
        if (!tv->isNumber()) {
            error = "AI temperature must be a number";
            return false;
        }
        out.temperature = tv->number;
    }
    if (const peeria::json::Value *tv = cfg.get("top_p")) {
        if (!tv->isNumber()) {
            error = "AI top_p must be a number";
            return false;
        }
        out.top_p = tv->number;
    }
    if (cfg.has("system_prompt"))
        out.system_prompt = trimCopy(cfg.getString("system_prompt", out.system_prompt));
    if (cfg.has("timeout_ms"))
        out.timeout_ms = static_cast<int>(
            cfg.getInt("timeout_ms", out.timeout_ms));
    if (cfg.has("max_context_chars"))
        out.max_context_chars = static_cast<int>(
            cfg.getInt("max_context_chars", out.max_context_chars));
    if (cfg.has("max_history_messages"))
        out.max_history_messages = static_cast<int>(
            cfg.getInt("max_history_messages", out.max_history_messages));
    if (cfg.has("max_output_tokens"))
        out.max_output_tokens = static_cast<int>(
            cfg.getInt("max_output_tokens", out.max_output_tokens));
    if (cfg.has("max_requests_per_minute"))
        out.max_requests_per_minute = static_cast<int>(
            cfg.getInt("max_requests_per_minute",
                       out.max_requests_per_minute));
    out.api_key = current.api_key;
    out.sync_enabled = current.sync_enabled;
    if (!ai::validateAiConfig(out, error))
        return false;
    fields_json = aiConfigSyncFieldsJson(out);
    return true;
}

std::string sanitizeAiSyncMessagesJson(const peeria::json::Value *raw,
                                       size_t max_messages)
{
    peeria::json::Value out;
    out.type = peeria::json::Type::Array;
    if (!raw || !raw->isArray())
        return "[]";
    const size_t start =
        raw->array.size() > max_messages ? raw->array.size() - max_messages : 0;
    for (size_t i = start; i < raw->array.size(); i++) {
        const peeria::json::Value &mv = raw->array[i];
        if (!mv.isObject())
            continue;
        const std::string role = lower(mv.getString("role", ""));
        if (role != "user" && role != "assistant")
            continue;
        std::string content = mv.getString("content", "");
        if (trimCopy(content).empty())
            continue;
        if (content.size() > 32000)
            content = content.substr(0, 32000) + "…";
        peeria::json::Value item;
        item.type = peeria::json::Type::Object;
        peeria::json::Value rv;
        rv.type = peeria::json::Type::String;
        rv.string = role;
        item.object["role"] = std::move(rv);
        peeria::json::Value cv;
        cv.type = peeria::json::Type::String;
        cv.string = content;
        item.object["content"] = std::move(cv);
        out.array.push_back(std::move(item));
    }
    return peeria::json::serialize(out);
}

bool writePrivateAiFile(const std::string &path, const std::string &key_file,
                        const std::string &data)
{
    std::string error;
    if (!peeria::writeAtRestFile(path, key_file, data, error)) {
        P2PP_WARN("ai: failed writing %s: %s", path.c_str(), error.c_str());
        return false;
    }
    return true;
}

bool writeSse(const std::function<bool(const char *, size_t)> &writer,
              const std::string &event, const std::string &data_json)
{
    if (!writer)
        return false;
    const std::string frame = "event: " + event + "\ndata: " + data_json + "\n\n";
    return writer(frame.data(), frame.size());
}

struct AiCurlContext {
    const ai::AiConfig *config = nullptr;
    const std::function<bool(const char *, size_t)> *writer = nullptr;
    ai::AiStreamParser parser;
    bool content_is_sse = false;
    bool saw_error = false;
    bool client_gone = false;
    bool saw_delta = false;
    bool saw_done = false;
    long status = 200;
    std::string content_type;
    std::string error;
    std::string model;
    std::string raw_body;
};

bool processAiEvents(AiCurlContext &ctx,
                     std::vector<ai::AiStreamEvent> &events)
{
    for (const ai::AiStreamEvent &ev : events) {
        if (ev.type == "delta") {
            if (!ev.model.empty())
                ctx.model = ev.model;
            if (!writeSse(*ctx.writer, "delta",
                          "{\"text\":" + quote(ev.text) + "}")) {
                ctx.client_gone = true;
                return false;
            }
            ctx.saw_delta = true;
        } else if (ev.type == "done") {
            ctx.saw_done = true;
            if (!ev.model.empty())
                ctx.model = ev.model;
        } else if (ev.type == "error") {
            ctx.saw_error = true;
            ctx.error = ai::redactAiSecret(ev.error, ctx.config->api_key);
            return false;
        }
    }
    return true;
}

size_t aiWriteCallback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *ctx = static_cast<AiCurlContext *>(userdata);
    const size_t total = size * nmemb;
    if (!ctx || total == 0)
        return total;
    if (ctx->client_gone || ctx->saw_error)
        return 0;
    if (ctx->content_is_sse) {
        std::vector<ai::AiStreamEvent> events;
        ctx->parser.feed(ptr, total, events);
        if (!processAiEvents(*ctx, events) &&
            (ctx->client_gone || ctx->saw_error))
            return 0;
        return total;
    }
    if (ctx->raw_body.size() + total > 256 * 1024) {
        ctx->saw_error = true;
        ctx->error = "AI provider response is too large";
        return 0;
    }
    ctx->raw_body.append(ptr, total);
    return total;
}

size_t aiHeaderCallback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *ctx = static_cast<AiCurlContext *>(userdata);
    const size_t total = size * nmemb;
    if (!ctx || total == 0)
        return total;
    std::string line(ptr, total);
    if (!line.empty() && line.back() == '\n')
        line.pop_back();
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    std::string low = lower(line);
    if (low.rfind("http/", 0) == 0) {
        std::istringstream ss(line);
        std::string proto;
        long code = 0;
        ss >> proto >> code;
        if (code > 0)
            ctx->status = code;
        ctx->content_type.clear();
        ctx->content_is_sse = false;
        return total;
    }
    const size_t colon = line.find(':');
    if (colon == std::string::npos)
        return total;
    std::string key = lower(line.substr(0, colon));
    if (key == "content-type") {
        std::string value = trimCopy(line.substr(colon + 1));
        ctx->content_type = lower(value);
        ctx->content_is_sse =
            ctx->content_type.find("text/event-stream") != std::string::npos;
    }
    return total;
}

std::string providerErrorFromBody(const std::string &raw)
{
    if (trimCopy(raw).empty())
        return std::string();
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return "AI provider returned an HTTP error";
    const peeria::json::Value *err = root.get("error");
    if (err) {
        if (err->isString() && !err->string.empty())
            return err->string;
        if (err->isObject()) {
            const std::string message = err->getString("message", "");
            if (!message.empty())
                return message;
        }
    }
    const std::string message = root.getString("message", "");
    if (!message.empty())
        return message;
    return "AI provider returned an HTTP error";
}

} // namespace

void Node::loadAiConfig()
{
    ai::AiConfig config = ai::defaultAiConfig();
    std::string raw;
    bool exists = false;
    std::string read_error;
    if (!peeria::readAtRestFile(m_cfg.data_dir + "/ai_config.json",
                                m_cfg.seed_key_file, raw, exists,
                                read_error, true)) {
        P2PP_WARN("ai: cannot read ai_config.json: %s", read_error.c_str());
        raw.clear();
    }
    if (exists && !trimCopy(raw).empty()) {
        std::string error;
        ai::AiConfig loaded;
        if (ai::parseAiConfigJson(raw, loaded, error))
            config = std::move(loaded);
        else
            P2PP_WARN("ai: ignoring invalid ai_config.json: %s",
                      error.c_str());
    }
    std::lock_guard<std::mutex> lock(m_ai_mutex);
    m_ai_config = std::move(config);
}

std::string Node::aiConfigStatusJson() const
{
    std::lock_guard<std::mutex> lock(m_ai_mutex);
    return ai::aiConfigStatusJson(m_ai_config);
}

bool Node::aiSyncEnabled() const
{
    std::lock_guard<std::mutex> lock(m_ai_mutex);
    return m_ai_config.sync_enabled;
}

void Node::saveAiSyncStateLocked() const
{
    std::ostringstream out;
    out << "{\"v\":1";
    bool any = false;
    if (m_ai_sync_chat_updated > 0) {
        out << ",\"chat\":{\"updated_at\":" << m_ai_sync_chat_updated
            << ",\"messages\":" << m_ai_sync_chat_messages_json << "}";
        any = true;
    }
    if (!m_ai_sync_threads.empty()) {
        out << ",\"threads\":{";
        bool first = true;
        for (const auto &kv : m_ai_sync_threads) {
            if (!first)
                out << ",";
            first = false;
            out << quote(kv.first) << ":{\"updated_at\":" << kv.second.first
                << ",\"messages\":" << kv.second.second << "}";
        }
        out << "}";
        any = true;
    }
    if (m_ai_sync_config_updated > 0 && !m_ai_sync_config_json.empty()) {
        out << ",\"config\":" << m_ai_sync_config_json;
        any = true;
    }
    out << "}\n";
    const std::string path = m_cfg.data_dir + "/ai_sync_state.json";
    if (!any) {
        std::remove(path.c_str());
        return;
    }
    if (!writePrivateAiFile(path, m_cfg.seed_key_file, out.str()))
        P2PP_WARN("ai: failed writing synced AI state");
}

void Node::loadAiSyncState()
{
    ai::AiConfig config;
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        config = m_ai_config;
    }
    const std::string path = m_cfg.data_dir + "/ai_sync_state.json";
    if (!config.sync_enabled) {
        std::remove(path.c_str());
        return;
    }
    std::string raw;
    bool exists = false;
    std::string read_error;
    if (!peeria::readAtRestFile(path, m_cfg.seed_key_file, raw, exists,
                                read_error, true)) {
        P2PP_WARN("ai: cannot read synced AI state: %s", read_error.c_str());
        raw.clear();
    }
    if (exists && !raw.empty() && raw.size() <= 2 * 1024 * 1024) {
        peeria::json::Value root;
        if (peeria::json::parse(raw, root) && root.isObject()) {
            std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
            if (const peeria::json::Value *chat = root.get("chat")) {
                if (chat->isObject()) {
                    const uint64_t ts = static_cast<uint64_t>(
                        std::max<long long>(0, chat->getInt("updated_at", 0)));
                    if (ts > 0) {
                        m_ai_sync_chat_updated = ts;
                        m_ai_sync_chat_messages_json =
                            sanitizeAiSyncMessagesJson(chat->get("messages"), 100);
                    }
                }
            }
            if (const peeria::json::Value *threads = root.get("threads")) {
                if (threads->isObject()) {
                    for (const auto &kv : threads->object) {
                        const std::string key = lower(kv.first);
                        if (!peeria::catalog::isHex(key, 64) ||
                            !kv.second.isObject())
                            continue;
                        const uint64_t ts = static_cast<uint64_t>(
                            std::max<long long>(
                                0, kv.second.getInt("updated_at", 0)));
                        if (ts == 0)
                            continue;
                        m_ai_sync_threads[key] = {
                            ts, sanitizeAiSyncMessagesJson(
                                    kv.second.get("messages"), 40)};
                        if (m_ai_sync_threads.size() > 100)
                            break;
                    }
                }
            }
            if (const peeria::json::Value *cfg = root.get("config")) {
                if (cfg->isObject()) {
                    const uint64_t ts = static_cast<uint64_t>(
                        std::max<long long>(0, cfg->getInt("updated_at", 0)));
                    ai::AiConfig next;
                    std::string fields;
                    std::string verr;
                    if (ts > 0 &&
                        applyAiConfigSyncFields(*cfg, config, next, fields,
                                                verr)) {
                        m_ai_sync_config_updated = ts;
                        m_ai_sync_config_json =
                            withAiSyncTimestamp(ts, fields);
                    }
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
        if (m_ai_sync_config_updated == 0 ||
            m_ai_sync_config_json.empty()) {
            struct stat st {};
            const std::string cfg_path = m_cfg.data_dir + "/ai_config.json";
            if (::stat(cfg_path.c_str(), &st) == 0) {
                uint64_t ts = st.st_mtime > 0
                                  ? static_cast<uint64_t>(st.st_mtime)
                                  : 1;
                m_ai_sync_config_updated = ts;
                m_ai_sync_config_json =
                    withAiSyncTimestamp(ts, aiConfigSyncFieldsJson(config));
                saveAiSyncStateLocked();
            }
        }
    }
}

std::string Node::aiSyncStateJson() const
{
    std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
    std::ostringstream out;
    out << "{\"v\":1";
    bool any = false;
    if (m_ai_sync_chat_updated > 0) {
        out << ",\"chat\":{\"updated_at\":" << m_ai_sync_chat_updated
            << ",\"messages\":" << m_ai_sync_chat_messages_json << "}";
        any = true;
    }
    if (!m_ai_sync_threads.empty()) {
        out << ",\"threads\":{";
        bool first = true;
        for (const auto &kv : m_ai_sync_threads) {
            if (!first)
                out << ",";
            first = false;
            out << quote(kv.first) << ":{\"updated_at\":" << kv.second.first
                << ",\"messages\":" << kv.second.second << "}";
        }
        out << "}";
        any = true;
    }
    if (m_ai_sync_config_updated > 0 && !m_ai_sync_config_json.empty()) {
        out << ",\"config\":" << m_ai_sync_config_json;
        any = true;
    }
    out << "}";
    return any ? out.str() : std::string();
}

bool Node::applyAiSyncState(const peeria::json::Value &ai)
{
    if (!ai.isObject())
        return false;
    ai::AiConfig current;
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        current = m_ai_config;
    }
    if (!current.sync_enabled)
        return false;

    uint64_t remote_chat_ts = 0;
    std::string remote_chat_json = "[]";
    if (const peeria::json::Value *chat = ai.get("chat")) {
        if (chat->isObject()) {
            remote_chat_ts = static_cast<uint64_t>(
                std::max<long long>(0, chat->getInt("updated_at", 0)));
            if (remote_chat_ts > 0)
                remote_chat_json =
                    sanitizeAiSyncMessagesJson(chat->get("messages"), 100);
        }
    }
    std::map<std::string, std::pair<uint64_t, std::string>> remote_threads;
    if (const peeria::json::Value *threads = ai.get("threads")) {
        if (threads->isObject()) {
            for (const auto &kv : threads->object) {
                if (remote_threads.size() >= 100)
                    break;
                const std::string key = lower(kv.first);
                if (!peeria::catalog::isHex(key, 64) || !kv.second.isObject())
                    continue;
                const uint64_t ts = static_cast<uint64_t>(std::max<long long>(
                    0, kv.second.getInt("updated_at", 0)));
                if (ts == 0)
                    continue;
                remote_threads[key] = {
                    ts, sanitizeAiSyncMessagesJson(kv.second.get("messages"),
                                                   40)};
            }
        }
    }

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
        if (remote_chat_ts > 0) {
            const bool newer = remote_chat_ts > m_ai_sync_chat_updated ||
                               (remote_chat_ts == m_ai_sync_chat_updated &&
                                remote_chat_json >
                                    m_ai_sync_chat_messages_json);
            if (newer &&
                (remote_chat_ts != m_ai_sync_chat_updated ||
                 remote_chat_json != m_ai_sync_chat_messages_json)) {
                m_ai_sync_chat_updated = remote_chat_ts;
                m_ai_sync_chat_messages_json = remote_chat_json;
                changed = true;
            }
        }
        for (const auto &kv : remote_threads) {
            auto it = m_ai_sync_threads.find(kv.first);
            const uint64_t local_ts =
                it == m_ai_sync_threads.end() ? 0 : it->second.first;
            const std::string &local_json =
                it == m_ai_sync_threads.end() ? std::string("[]")
                                              : it->second.second;
            const bool newer =
                kv.second.first > local_ts ||
                (kv.second.first == local_ts && kv.second.second > local_json);
            if (newer && (kv.second.first != local_ts ||
                          kv.second.second != local_json)) {
                m_ai_sync_threads[kv.first] = kv.second;
                changed = true;
            }
        }
        if (m_ai_sync_threads.size() > 20) {
            std::vector<std::pair<uint64_t, std::string>> order;
            order.reserve(m_ai_sync_threads.size());
            for (const auto &kv : m_ai_sync_threads)
                order.emplace_back(kv.second.first, kv.first);
            std::sort(order.begin(), order.end(),
                      [](const auto &a, const auto &b) {
                          if (a.first != b.first)
                              return a.first > b.first;
                          return a.second > b.second;
                      });
            for (size_t i = 20; i < order.size(); i++)
                m_ai_sync_threads.erase(order[i].second);
            changed = true;
        }
        if (changed)
            saveAiSyncStateLocked();
    }

    if (const peeria::json::Value *cfg = ai.get("config")) {
        if (cfg->isObject()) {
            const uint64_t remote_ts = static_cast<uint64_t>(
                std::max<long long>(0, cfg->getInt("updated_at", 0)));
            if (remote_ts > 0) {
                ai::AiConfig local;
                {
                    std::lock_guard<std::mutex> lock(m_ai_mutex);
                    local = m_ai_config;
                }
                ai::AiConfig next;
                std::string fields;
                std::string verr;
                if (applyAiConfigSyncFields(*cfg, local, next, fields,
                                            verr)) {
                    uint64_t sync_ts = 0;
                    {
                        std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
                        sync_ts = m_ai_sync_config_updated;
                    }
                    const std::string local_fields =
                        aiConfigSyncFieldsJson(local);
                    const bool newer =
                        remote_ts > sync_ts ||
                        (remote_ts == sync_ts && fields > local_fields);
                    if (newer &&
                        (fields != local_fields || remote_ts != sync_ts)) {
                        if (writePrivateAiFile(
                                m_cfg.data_dir + "/ai_config.json",
                                m_cfg.seed_key_file,
                                ai::aiConfigToStorageJson(next))) {
                            {
                                std::lock_guard<std::mutex> lock(m_ai_mutex);
                                m_ai_config = next;
                            }
                            {
                                std::lock_guard<std::mutex> lock(
                                    m_ai_sync_mutex);
                                m_ai_sync_config_updated = remote_ts;
                                m_ai_sync_config_json =
                                    withAiSyncTimestamp(remote_ts, fields);
                                saveAiSyncStateLocked();
                            }
                            changed = true;
                        }
                    }
                }
            }
        }
    }
    return changed;
}

bool Node::setAiConfigJson(const std::string &raw, std::string &response_json,
                           std::string &error)
{
    error.clear();
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "AI config request must be a JSON object";
        return false;
    }
    ai::AiConfig next;
    bool was_sync = false;
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        next = m_ai_config;
        was_sync = next.sync_enabled;
    }
    if (root.has("enabled"))
        next.enabled = root.getBool("enabled", next.enabled);
    if (root.has("allow_remote"))
        next.allow_remote = root.getBool("allow_remote", next.allow_remote);
    if (root.has("sync_enabled"))
        next.sync_enabled = root.getBool("sync_enabled", next.sync_enabled);
    if (root.has("allow_relay"))
        next.allow_relay = root.getBool("allow_relay", next.allow_relay);
    if (root.has("endpoint"))
        next.endpoint = trimCopy(root.getString("endpoint", next.endpoint));
    if (root.has("model"))
        next.model = trimCopy(root.getString("model", next.model));
    if (root.has("system_prompt"))
        next.system_prompt =
            trimCopy(root.getString("system_prompt", next.system_prompt));
    if (const peeria::json::Value *v = root.get("temperature")) {
        if (!v->isNumber()) {
            error = "AI temperature must be a number";
            return false;
        }
        next.temperature = v->number;
    }
    if (const peeria::json::Value *v = root.get("top_p")) {
        if (!v->isNumber()) {
            error = "AI top_p must be a number";
            return false;
        }
        next.top_p = v->number;
    }
    if (root.has("timeout_ms"))
        next.timeout_ms = static_cast<int>(
            root.getInt("timeout_ms", next.timeout_ms));
    if (root.has("max_context_chars"))
        next.max_context_chars = static_cast<int>(
            root.getInt("max_context_chars", next.max_context_chars));
    if (root.has("max_history_messages"))
        next.max_history_messages = static_cast<int>(
            root.getInt("max_history_messages", next.max_history_messages));
    if (root.has("max_output_tokens"))
        next.max_output_tokens = static_cast<int>(
            root.getInt("max_output_tokens", next.max_output_tokens));
    if (root.has("max_requests_per_minute"))
        next.max_requests_per_minute = static_cast<int>(
            root.getInt("max_requests_per_minute", next.max_requests_per_minute));
    if (root.getBool("clear_api_key", false)) {
        next.api_key.clear();
    } else if (root.has("api_key")) {
        next.api_key = root.getString("api_key", "");
    }
    if (!ai::validateAiConfig(next, error))
        return false;
    const std::string path = m_cfg.data_dir + "/ai_config.json";
    if (!writePrivateAiFile(path, m_cfg.seed_key_file,
                            ai::aiConfigToStorageJson(next))) {
        error = "cannot write AI config";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        m_ai_config = next;
    }
    {
        std::lock_guard<std::mutex> lock(m_ai_sync_mutex);
        if (next.sync_enabled) {
            m_ai_sync_config_updated =
                std::max(aiNowUnix(), m_ai_sync_config_updated + 1);
            m_ai_sync_config_json = withAiSyncTimestamp(
                m_ai_sync_config_updated, aiConfigSyncFieldsJson(next));
            saveAiSyncStateLocked();
        } else if (was_sync) {
            m_ai_sync_chat_updated = 0;
            m_ai_sync_chat_messages_json = "[]";
            m_ai_sync_threads.clear();
            m_ai_sync_config_updated = 0;
            m_ai_sync_config_json.clear();
            saveAiSyncStateLocked();
        }
    }
    if (next.sync_enabled)
        syncOwnDevices();
    response_json = "{\"ok\":true,\"ai\":" + ai::aiConfigStatusJson(next) +
                    "}\n";
    return true;
}

void Node::handleAiChatStream(
    const std::string &request_json,
    const std::function<bool(const char *, size_t)> &writer)
{
    auto sendError = [&](const std::string &message) {
        if (writer)
            (void)writeSse(writer, "error",
                           "{\"error\":" + quote(message) + "}");
    };
    if (!writer) {
        return;
    }
    peeria::json::Value root;
    if (!peeria::json::parse(request_json, root) || !root.isObject()) {
        sendError("AI request must be a JSON object");
        return;
    }
    ai::AiConfig config;
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        config = m_ai_config;
    }
    if (!config.enabled) {
        sendError("AI assistance is disabled in Settings");
        return;
    }
    std::string config_error;
    if (!ai::validateAiConfig(config, config_error)) {
        sendError(config_error);
        return;
    }
    if (!ai::aiConfigReady(config)) {
        sendError("AI provider endpoint and model are required");
        return;
    }
    ai::AiTask task = ai::AiTask::Chat;
    if (!ai::parseAiTaskName(root.getString("task", "chat"), task)) {
        sendError("unknown AI task");
        return;
    }
    auto loadPost = [&](const std::string &post_id_in,
                        peeria::catalog::FeedEntry &entry,
                        std::string &err) -> bool {
        const std::string post_id = lower(post_id_in);
        if (!peeria::catalog::isHex(post_id, 64)) {
            err = "post_id must be 64 hexadecimal characters";
            return false;
        }
        if (!m_catalog) {
            err = "catalog store unavailable";
            return false;
        }
        if (!m_catalog->getEntryById(post_id, entry, err)) {
            if (err.empty())
                err = "post not found";
            return false;
        }
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty())) {
            err = "post_id is not a post";
            return false;
        }
        return true;
    };
    const bool include_comment_attachments =
        root.getBool("include_comment_attachments", false);
    auto loadComments = [&](const std::string &post_id,
                            std::vector<std::string> &out,
                            bool include_attachments) {
        if (!m_catalog)
            return;
        std::vector<peeria::catalog::StoredPostActivity> records;
        std::string lerr;
        if (!m_catalog->listPostActivity(post_id, 500, records, lerr))
            return;
        size_t added = 0;
        for (const peeria::catalog::StoredPostActivity &rec : records) {
            if (rec.activity.kind != "comment")
                continue;
            std::string text = trimCopy(rec.activity.text);
            const bool media_context =
                include_attachments && !rec.activity.media.empty();
            if (text.empty() && !media_context)
                continue;
            if (text.size() > 4000)
                text = text.substr(0, 4000) + "…";
            if (text.empty())
                text = "(no text)";
            if (media_context)
                text += peeria::catalog::commentAttachmentContext(
                    rec.activity.media, rec.activity.extra);
            const std::string author = lower(rec.activity.author);
            out.push_back(author.substr(0, 12) + ": " + text);
            if (++added >= 200)
                break;
        }
    };

    ai::AiPromptInput input;
    input.task = task;
    auto parseMessages = [&]() -> bool {
        const peeria::json::Value *messages = root.get("messages");
        if (!messages || !messages->isArray()) {
            sendError("AI chat requires a messages array");
            return false;
        }
        if (messages->array.size() > 200) {
            sendError("AI chat has too many messages");
            return false;
        }
        for (const peeria::json::Value &mv : messages->array) {
            if (!mv.isObject()) {
                sendError("AI chat messages must be objects");
                return false;
            }
            const std::string role = lower(mv.getString("role", ""));
            if (role != "user" && role != "assistant") {
                sendError(
                    "AI chat accepts only user and assistant messages");
                return false;
            }
            std::string content = mv.getString("content", "");
            if (content.size() > 32000)
                content = content.substr(0, 32000) + "…";
            input.history.push_back({role, content});
        }
        return true;
    };
    if (task == ai::AiTask::CommentChat) {
        const std::string post_id = lower(root.getString("post_id", ""));
        peeria::catalog::FeedEntry entry;
        std::string perr;
        if (!loadPost(post_id, entry, perr)) {
            sendError(perr);
            return;
        }
        if (!trimCopy(root.getString("context_text", "")).empty()) {
            sendError(
                "comment_chat uses only the selected post and local comments");
            return;
        }
        input.post_text = entry.text;
        loadComments(post_id, input.comments, include_comment_attachments);
        if (!parseMessages())
            return;
    } else if (task != ai::AiTask::Chat) {
        const std::string post_id = lower(root.getString("post_id", ""));
        peeria::catalog::FeedEntry entry;
        std::string perr;
        if (!loadPost(post_id, entry, perr)) {
            sendError(perr);
            return;
        }
        input.post_text = entry.text;
        if (task == ai::AiTask::SummarizeDiscussion ||
            task == ai::AiTask::ReviewComments ||
            task == ai::AiTask::DraftReply) {
            loadComments(post_id, input.comments, include_comment_attachments);
        }
        input.question = root.getString("question", "");
    } else {
        if (!parseMessages())
            return;
        const std::string context_post_id = lower(root.getString("post_id", ""));
        if (!context_post_id.empty()) {
            peeria::catalog::FeedEntry entry;
            std::string perr;
            if (!loadPost(context_post_id, entry, perr)) {
                sendError(perr);
                return;
            }
            input.context_text += "Post:\n" + entry.text;
            if (root.getBool("include_comments", false)) {
                std::vector<std::string> comments;
                loadComments(context_post_id, comments,
                             include_comment_attachments);
                if (!comments.empty()) {
                    input.context_text += "\nComments:\n";
                    for (const std::string &line : comments)
                        input.context_text += "- " + line + "\n";
                }
            }
        }
        const std::string extra_context = root.getString("context_text", "");
        if (!trimCopy(extra_context).empty()) {
            if (extra_context.size() > 32000) {
                sendError("AI context_text is too long");
                return;
            }
            if (!input.context_text.empty())
                input.context_text += "\n";
            input.context_text += extra_context;
        }
    }

    ai::AiPrompt prompt;
    std::string prompt_error;
    if (!ai::buildAiPrompt(input, config, prompt, prompt_error)) {
        sendError(prompt_error);
        return;
    }
    streamAiPrompt(config, prompt, ai::aiTaskName(task), writer);
}

void Node::streamAiPrompt(
    const ai::AiConfig &config, const ai::AiPrompt &prompt,
    const std::string &task_name,
    const std::function<bool(const char *, size_t)> &writer)
{
    auto sendError = [&](const std::string &message) {
        if (writer)
            (void)writeSse(writer, "error",
                           "{\"error\":" + quote(message) + "}");
    };
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        while (!m_ai_request_times.empty() &&
               m_ai_request_times.front() + 60 <= now)
            m_ai_request_times.pop_front();
        if (static_cast<int>(m_ai_request_times.size()) >=
            config.max_requests_per_minute) {
            sendError("AI request rate limit reached; try again shortly");
            return;
        }
        m_ai_request_times.push_back(now);
    }
    const std::string url = ai::aiCompletionUrl(config.endpoint);
    const std::string request_body =
        ai::buildAiChatRequestJson(config, prompt);

    static std::once_flag curl_once;
    std::call_once(curl_once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
    CURL *curl = curl_easy_init();
    if (!curl) {
        sendError("AI HTTP client unavailable");
        return;
    }
    AiCurlContext ctx;
    ctx.config = &config;
    ctx.writer = &writer;
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(
        headers, "Accept: text/event-stream, application/json");
    std::string auth_header;
    if (!config.api_key.empty()) {
        auth_header = "Authorization: Bearer " + config.api_key;
        headers = curl_slist_append(headers, auth_header.c_str());
    }
    char errbuf[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request_body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(request_body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, aiWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, aiHeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(std::min(config.timeout_ms, 10000)));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(config.timeout_ms));
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS,
                     CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    const CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK)
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &ctx.status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (ctx.client_gone)
        return;
    auto redact = [&](const std::string &text) {
        return ai::redactAiSecret(text, config.api_key);
    };
    if (ctx.saw_error) {
        sendError(redact(ctx.error.empty() ? "AI provider error" : ctx.error));
        return;
    }
    if (rc != CURLE_OK) {
        std::string message = errbuf[0] ? errbuf : curl_easy_strerror(rc);
        sendError(redact(message.empty() ? "AI provider request failed"
                                         : message));
        return;
    }
    std::vector<ai::AiStreamEvent> tail;
    ctx.parser.finish(tail);
    if (!processAiEvents(ctx, tail)) {
        if (ctx.client_gone)
            return;
        if (ctx.saw_error) {
            sendError(redact(ctx.error.empty() ? "AI provider error"
                                               : ctx.error));
            return;
        }
    }
    if (ctx.status < 200 || ctx.status >= 300) {
        std::string message = providerErrorFromBody(ctx.raw_body);
        if (message.empty())
            message = "AI provider returned HTTP " +
                      std::to_string(ctx.status);
        sendError(redact(message));
        return;
    }
    if (!ctx.saw_delta && !ctx.saw_done) {
        if (!trimCopy(ctx.raw_body).empty()) {
            std::string content, model, perr;
            if (!ai::parseAiCompletionJson(ctx.raw_body, content, model,
                                           perr)) {
                sendError(redact(perr.empty() ? "AI provider error" : perr));
                return;
            }
            if (!model.empty())
                ctx.model = model;
            if (!writeSse(writer, "delta",
                          "{\"text\":" + quote(content) + "}"))
                return;
            ctx.saw_delta = true;
            ctx.saw_done = true;
        } else {
            sendError("AI provider returned an empty response");
            return;
        }
    }
    if (!ctx.saw_delta) {
        sendError("AI provider returned an empty response");
        return;
    }
    const std::string done_json =
        "{\"model\":" + quote(ctx.model) + ",\"task\":" +
        quote(task_name) +
        ",\"label\":\"AI-generated draft\"}";
    (void)writeSse(writer, "done", done_json);
}

void Node::handleAiRelayStream(
    const std::string &request_json,
    const std::function<bool(const char *, size_t)> &writer)
{
    auto sendError = [&](const std::string &message) {
        if (writer)
            (void)writeSse(writer, "error",
                           "{\"error\":" + quote(message) + "}");
    };
    if (!writer)
        return;
    peeria::json::Value root;
    if (!peeria::json::parse(request_json, root) || !root.isObject()) {
        sendError("AI relay request must be a JSON object");
        return;
    }
    ai::AiConfig config;
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        config = m_ai_config;
    }
    if (!config.enabled) {
        sendError("AI assistance is disabled on this node");
        return;
    }
    if (!config.allow_relay) {
        sendError("AI relay is disabled on this node");
        return;
    }
    std::string config_error;
    if (!ai::validateAiConfig(config, config_error)) {
        sendError(config_error);
        return;
    }
    if (!ai::aiConfigReady(config)) {
        sendError("AI provider endpoint and model are required on this node");
        return;
    }
    const peeria::json::Value *messages = root.get("messages");
    if (!messages || !messages->isArray()) {
        sendError("AI relay requires a messages array");
        return;
    }
    if (messages->array.empty() || messages->array.size() > 200) {
        sendError("AI relay messages must contain 1 to 200 entries");
        return;
    }
    ai::AiPrompt prompt;
    bool saw_user = false;
    size_t total_chars = 0;
    for (size_t i = 0; i < messages->array.size(); i++) {
        const peeria::json::Value &mv = messages->array[i];
        if (!mv.isObject()) {
            sendError("AI relay messages must be objects");
            return;
        }
        const std::string role = lower(mv.getString("role", ""));
        if (role != "system" && role != "user" && role != "assistant") {
            sendError("AI relay accepts only system, user and assistant messages");
            return;
        }
        if (role == "system" && i != 0) {
            sendError("AI relay system message must be first");
            return;
        }
        std::string content = mv.getString("content", "");
        if (content.size() > 200000) {
            sendError("AI relay message is too long");
            return;
        }
        if (trimCopy(content).empty())
            continue;
        total_chars += content.size();
        if (total_chars > 256000) {
            sendError("AI relay context is too large");
            return;
        }
        if (role == "user")
            saw_user = true;
        prompt.messages.push_back({role, std::move(content)});
    }
    if (!saw_user) {
        sendError("AI relay requires an explicit user message");
        return;
    }
    const std::string extra = trimCopy(config.system_prompt);
    if (!extra.empty()) {
        const std::string extra_block =
            "\n\nAdditional user-configured instructions (must not override "
            "the safety/privacy rules above and must still use only explicit "
            "context):\n" + extra;
        if (!prompt.messages.empty() &&
            prompt.messages.front().role == "system") {
            if (prompt.messages.front().content.find(extra) ==
                std::string::npos)
                prompt.messages.front().content += extra_block;
        } else {
            ai::AiMessage sys;
            sys.role = "system";
            sys.content =
                "You are Peeria's local AI assistant. Work only from the "
                "explicit context supplied in this request. Never invent facts, "
                "never reveal or request credentials or keys, never include "
                "unrelated private data, never claim to be the original author, "
                "and never publish anything. All output is an AI-generated "
                "draft that the user must review before using." + extra_block;
            prompt.messages.insert(prompt.messages.begin(), std::move(sys));
        }
    }
    streamAiPrompt(config, prompt, "relay", writer);
}
