#include "node.h"

#include "ai_assist.h"
#include "catalog_store.h"
#include "json.h"
#include "post_activity.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>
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
    std::ifstream f(m_cfg.data_dir + "/ai_config.json");
    if (f) {
        std::ostringstream buf;
        buf << f.rdbuf();
        const std::string raw = buf.str();
        if (!trimCopy(raw).empty()) {
            std::string error;
            ai::AiConfig loaded;
            if (ai::parseAiConfigJson(raw, loaded, error))
                config = std::move(loaded);
            else
                P2PP_WARN("ai: ignoring invalid ai_config.json: %s",
                          error.c_str());
        }
    }
    std::lock_guard<std::mutex> lock(m_ai_mutex);
    m_ai_config = std::move(config);
}

std::string Node::aiConfigStatusJson() const
{
    std::lock_guard<std::mutex> lock(m_ai_mutex);
    return ai::aiConfigStatusJson(m_ai_config);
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
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        next = m_ai_config;
    }
    if (root.has("enabled"))
        next.enabled = root.getBool("enabled", next.enabled);
    if (root.has("allow_remote"))
        next.allow_remote = root.getBool("allow_remote", next.allow_remote);
    if (root.has("endpoint"))
        next.endpoint = trimCopy(root.getString("endpoint", next.endpoint));
    if (root.has("model"))
        next.model = trimCopy(root.getString("model", next.model));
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
    {
        std::lock_guard<std::mutex> lock(m_ai_mutex);
        m_ai_config = next;
    }
    const std::string path = m_cfg.data_dir + "/ai_config.json";
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write AI config";
        return false;
    }
    out << ai::aiConfigToStorageJson(next);
    out.close();
    if (!out) {
        error = "failed writing AI config";
        return false;
    }
    ::chmod(path.c_str(), 0600);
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
    auto loadComments = [&](const std::string &post_id,
                            std::vector<std::string> &out) {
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
            if (text.empty())
                continue;
            if (text.size() > 4000)
                text = text.substr(0, 4000) + "…";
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
        loadComments(post_id, input.comments);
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
            loadComments(post_id, input.comments);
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
                loadComments(context_post_id, comments);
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
        quote(ai::aiTaskName(task)) +
        ",\"label\":\"AI-generated draft\"}";
    (void)writeSse(writer, "done", done_json);
}
