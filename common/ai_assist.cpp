#include "ai_assist.h"

#include "json.h"
#include "link_preview.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <locale>
#include <sstream>

namespace peeria {
namespace ai {

namespace {

std::string trim(const std::string &text)
{
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

bool hasControlChars(const std::string &text)
{
    for (unsigned char c : text)
        if (c < 0x20 || c == 0x7f)
            return true;
    return false;
}

bool hasUnsafePromptChars(const std::string &text)
{
    for (unsigned char c : text) {
        if (c == '\n' || c == '\r' || c == '\t')
            continue;
        if (c < 0x20 || c == 0x7f)
            return true;
    }
    return false;
}

std::string formatJsonNumber(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << value;
    return out.str();
}

bool isLoopbackHost(const std::string &host_in)
{
    std::string host = host_in;
    for (char &c : host)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    if (host == "localhost")
        return true;
    struct in_addr v4;
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1) {
        const uint32_t addr = ntohl(v4.s_addr);
        return ((addr >> 24) & 0xff) == 127;
    }
    struct in6_addr v6;
    if (inet_pton(AF_INET6, host.c_str(), &v6) == 1)
        return IN6_IS_ADDR_LOOPBACK(&v6);
    return false;
}

std::string truncateUtf8(const std::string &text, size_t max_chars)
{
    if (text.size() <= max_chars)
        return text;
    if (max_chars <= 16)
        return text.substr(0, max_chars);
    std::string marker = "\n[context truncated]";
    return text.substr(0, max_chars - marker.size()) + marker;
}

std::string jsonString(const std::string &value)
{
    return json::quote(value);
}

void addMessageJson(json::Value &messages, const std::string &role,
                    const std::string &content)
{
    json::Value item;
    item.type = json::Type::Object;
    json::Value r;
    r.type = json::Type::String;
    r.string = role;
    item.object["role"] = std::move(r);
    json::Value c;
    c.type = json::Type::String;
    c.string = content;
    item.object["content"] = std::move(c);
    messages.array.push_back(std::move(item));
}

} // namespace

AiConfig defaultAiConfig()
{
    return AiConfig();
}

bool validateAiConfig(const AiConfig &config, std::string &error)
{
    error.clear();
    if (config.timeout_ms < 1000 || config.timeout_ms > 300000) {
        error = "AI timeout_ms must be between 1000 and 300000";
        return false;
    }
    if (config.max_context_chars < 500 || config.max_context_chars > 200000) {
        error = "AI max_context_chars must be between 500 and 200000";
        return false;
    }
    if (config.max_history_messages < 0 || config.max_history_messages > 200) {
        error = "AI max_history_messages must be between 0 and 200";
        return false;
    }
    if (config.max_output_tokens < 1 || config.max_output_tokens > 8192) {
        error = "AI max_output_tokens must be between 1 and 8192";
        return false;
    }
    if (config.max_requests_per_minute < 1 ||
        config.max_requests_per_minute > 600) {
        error = "AI max_requests_per_minute must be between 1 and 600";
        return false;
    }
    if (config.model.size() > 200 || hasControlChars(config.model)) {
        error = "AI model name is invalid";
        return false;
    }
    if (config.model.empty() && config.enabled && !config.use_relay) {
        error = "AI model is required when AI assistance is enabled";
        return false;
    }
    if (config.api_key.size() > 4096 || hasControlChars(config.api_key)) {
        error = "AI API key is invalid";
        return false;
    }
    if (!std::isfinite(config.temperature) || config.temperature < 0.0 ||
        config.temperature > 2.0) {
        error = "AI temperature must be between 0.0 and 2.0";
        return false;
    }
    if (!std::isfinite(config.top_p) || config.top_p < 0.0 ||
        config.top_p > 1.0) {
        error = "AI top_p must be between 0.0 and 1.0";
        return false;
    }
    if (config.system_prompt.size() > 4000 ||
        hasUnsafePromptChars(config.system_prompt)) {
        error = "AI system_prompt is invalid (max 4000 characters; control characters are not allowed)";
        return false;
    }
    const std::string endpoint = trim(config.endpoint);
    if (endpoint.empty()) {
        if (config.enabled && !config.use_relay) {
            error = "AI provider endpoint is required when AI assistance is enabled";
            return false;
        }
        return true;
    }
    if (endpoint.size() > 2048 || hasControlChars(endpoint)) {
        error = "AI provider endpoint is invalid";
        return false;
    }
    links::UrlParts parts;
    std::string perr;
    if (!links::parseUrl(endpoint, parts, &perr)) {
        error = "AI provider endpoint is invalid: " + perr;
        return false;
    }
    if (isLoopbackHost(parts.host))
        return true;
    if (!config.allow_remote) {
        error = "AI provider endpoint must be localhost/loopback unless remote providers are explicitly allowed";
        return false;
    }
    if (parts.scheme != "https") {
        error = "remote AI provider endpoint must use HTTPS";
        return false;
    }
    std::string reason;
    if (links::isBlockedHostname(parts.host, &reason)) {
        error = "remote AI provider endpoint is not allowed: " + reason;
        return false;
    }
    return true;
}

bool parseAiConfigJson(const std::string &raw, AiConfig &out, std::string &error)
{
    error.clear();
    out = defaultAiConfig();
    if (trim(raw).empty())
        return true;
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "AI config must be a JSON object";
        return false;
    }
    out.enabled = root.getBool("enabled", out.enabled);
    out.allow_remote = root.getBool("allow_remote", out.allow_remote);
    out.sync_enabled = root.getBool("sync_enabled", out.sync_enabled);
    out.allow_relay = root.getBool("allow_relay", out.allow_relay);
    out.use_relay = root.getBool("use_relay", out.use_relay);
    out.endpoint = trim(root.getString("endpoint", out.endpoint));
    out.model = trim(root.getString("model", out.model));
    out.api_key = root.getString("api_key", out.api_key);
    out.system_prompt = trim(root.getString("system_prompt", out.system_prompt));
    if (const json::Value *v = root.get("temperature")) {
        if (!v->isNumber()) {
            error = "AI temperature must be a number";
            return false;
        }
        out.temperature = v->number;
    }
    if (const json::Value *v = root.get("top_p")) {
        if (!v->isNumber()) {
            error = "AI top_p must be a number";
            return false;
        }
        out.top_p = v->number;
    }
    out.timeout_ms = static_cast<int>(root.getInt("timeout_ms", out.timeout_ms));
    out.max_context_chars = static_cast<int>(
        root.getInt("max_context_chars", out.max_context_chars));
    out.max_history_messages = static_cast<int>(
        root.getInt("max_history_messages", out.max_history_messages));
    out.max_output_tokens = static_cast<int>(
        root.getInt("max_output_tokens", out.max_output_tokens));
    out.max_requests_per_minute = static_cast<int>(
        root.getInt("max_requests_per_minute", out.max_requests_per_minute));
    return validateAiConfig(out, error);
}

std::string aiConfigToStorageJson(const AiConfig &config)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\"v\":1,\"enabled\":" << (config.enabled ? "true" : "false")
        << ",\"allow_remote\":" << (config.allow_remote ? "true" : "false")
        << ",\"sync_enabled\":" << (config.sync_enabled ? "true" : "false")
        << ",\"allow_relay\":" << (config.allow_relay ? "true" : "false")
        << ",\"use_relay\":" << (config.use_relay ? "true" : "false")
        << ",\"endpoint\":" << jsonString(trim(config.endpoint))
        << ",\"model\":" << jsonString(trim(config.model))
        << ",\"api_key\":" << jsonString(config.api_key)
        << ",\"temperature\":" << formatJsonNumber(config.temperature)
        << ",\"top_p\":" << formatJsonNumber(config.top_p)
        << ",\"system_prompt\":" << jsonString(trim(config.system_prompt))
        << ",\"timeout_ms\":" << config.timeout_ms
        << ",\"max_context_chars\":" << config.max_context_chars
        << ",\"max_history_messages\":" << config.max_history_messages
        << ",\"max_output_tokens\":" << config.max_output_tokens
        << ",\"max_requests_per_minute\":" << config.max_requests_per_minute
        << "}\n";
    return out.str();
}

bool aiConfigReady(const AiConfig &config)
{
    std::string error;
    return config.enabled &&
           (config.use_relay ||
            (!trim(config.endpoint).empty() && !trim(config.model).empty())) &&
           validateAiConfig(config, error);
}

std::string aiConfigStatusJson(const AiConfig &config)
{
    const bool ready = aiConfigReady(config);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "{\"enabled\":" << (config.enabled ? "true" : "false")
        << ",\"allow_remote\":" << (config.allow_remote ? "true" : "false")
        << ",\"sync_enabled\":" << (config.sync_enabled ? "true" : "false")
        << ",\"allow_relay\":" << (config.allow_relay ? "true" : "false")
        << ",\"use_relay\":" << (config.use_relay ? "true" : "false")
        << ",\"endpoint\":" << jsonString(trim(config.endpoint))
        << ",\"model\":" << jsonString(trim(config.model))
        << ",\"has_api_key\":" << (!config.api_key.empty() ? "true" : "false")
        << ",\"ready\":" << (ready ? "true" : "false")
        << ",\"temperature\":" << formatJsonNumber(config.temperature)
        << ",\"top_p\":" << formatJsonNumber(config.top_p)
        << ",\"system_prompt\":" << jsonString(trim(config.system_prompt))
        << ",\"timeout_ms\":" << config.timeout_ms
        << ",\"max_context_chars\":" << config.max_context_chars
        << ",\"max_history_messages\":" << config.max_history_messages
        << ",\"max_output_tokens\":" << config.max_output_tokens
        << ",\"max_requests_per_minute\":" << config.max_requests_per_minute
        << "}";
    return out.str();
}

std::string aiCompletionUrl(const std::string &endpoint_in)
{
    std::string endpoint = trim(endpoint_in);
    while (!endpoint.empty() && endpoint.back() == '/')
        endpoint.pop_back();
    auto endsWith = [&](const std::string &suffix) {
        return endpoint.size() >= suffix.size() &&
               endpoint.compare(endpoint.size() - suffix.size(), suffix.size(),
                                suffix) == 0;
    };
    if (endsWith("/chat/completions"))
        return endpoint;
    links::UrlParts parts;
    if (links::parseUrl(endpoint, parts, nullptr) &&
        (parts.path.empty() || parts.path == "/"))
        return endpoint + "/v1/chat/completions";
    if (endsWith("/v1"))
        return endpoint + "/chat/completions";
    return endpoint + "/chat/completions";
}

std::string redactAiSecret(const std::string &text, const std::string &secret)
{
    if (secret.empty() || text.empty())
        return text;
    std::string out;
    out.reserve(text.size());
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t hit = text.find(secret, pos);
        if (hit == std::string::npos) {
            out.append(text, pos, std::string::npos);
            break;
        }
        out.append(text, pos, hit - pos);
        out += "[redacted]";
        pos = hit + secret.size();
    }
    return out;
}

bool parseAiTaskName(const std::string &name, AiTask &out)
{
    std::string n = trim(name);
    for (char &c : n)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    if (n == "summarize_post" || n == "summarize") {
        out = AiTask::SummarizePost;
        return true;
    }
    if (n == "review_post" || n == "review") {
        out = AiTask::ReviewPost;
        return true;
    }
    if (n == "ask_post" || n == "ask") {
        out = AiTask::AskPost;
        return true;
    }
    if (n == "summarize_discussion") {
        out = AiTask::SummarizeDiscussion;
        return true;
    }
    if (n == "review_comments") {
        out = AiTask::ReviewComments;
        return true;
    }
    if (n == "draft_reply") {
        out = AiTask::DraftReply;
        return true;
    }
    if (n == "comment_chat" || n == "thread_chat" ||
        n == "comment_thread_chat") {
        out = AiTask::CommentChat;
        return true;
    }
    if (n == "chat" || n == "assistant_chat") {
        out = AiTask::Chat;
        return true;
    }
    return false;
}

const char *aiTaskName(AiTask task)
{
    switch (task) {
    case AiTask::SummarizePost: return "summarize_post";
    case AiTask::ReviewPost: return "review_post";
    case AiTask::AskPost: return "ask_post";
    case AiTask::SummarizeDiscussion: return "summarize_discussion";
    case AiTask::ReviewComments: return "review_comments";
    case AiTask::DraftReply: return "draft_reply";
    case AiTask::CommentChat: return "comment_chat";
    case AiTask::Chat: return "chat";
    }
    return "chat";
}

const char *aiTaskLabel(AiTask task)
{
    switch (task) {
    case AiTask::SummarizePost: return "Summarize post";
    case AiTask::ReviewPost: return "Review post";
    case AiTask::AskPost: return "Ask about post";
    case AiTask::SummarizeDiscussion: return "Summarize discussion";
    case AiTask::ReviewComments: return "Review comments";
    case AiTask::DraftReply: return "Draft reply";
    case AiTask::CommentChat: return "Comment thread AI";
    case AiTask::Chat: return "AI Assistant";
    }
    return "AI Assistant";
}

bool buildAiPrompt(const AiPromptInput &input, const AiConfig &config,
                   AiPrompt &out, std::string &error)
{
    error.clear();
    out = AiPrompt();
    std::string config_error;
    if (!validateAiConfig(config, config_error)) {
        error = config_error;
        return false;
    }
    std::string base_system =
        "You are Peeria's local AI assistant. Work only from the explicit "
        "context supplied in this request. Never invent facts, never reveal or "
        "request credentials or keys, never include unrelated private data, "
        "never claim to be the original author, and never publish anything. "
        "All output is an AI-generated draft that the user must review before "
        "using.";
    if (!trim(config.system_prompt).empty()) {
        base_system +=
            "\n\nAdditional user-configured instructions (must not override "
            "the safety/privacy rules above and must still use only explicit "
            "context):\n";
        base_system += trim(config.system_prompt);
    }

    std::string context;
    auto addContext = [&](const std::string &value) {
        if (value.empty())
            return;
        if (!context.empty())
            context += "\n";
        context += value;
    };
    if (!trim(input.post_text).empty()) {
        addContext("Post:\n" + input.post_text);
    }
    if (!input.comments.empty()) {
        std::string block = "Comments:\n";
        for (const std::string &c : input.comments) {
            if (trim(c).empty())
                continue;
            block += "- " + c + "\n";
        }
        addContext(block);
    }
    if (!trim(input.context_text).empty())
        addContext("Explicitly attached context:\n" + input.context_text);
    context = truncateUtf8(context, static_cast<size_t>(config.max_context_chars));

    if (input.task == AiTask::CommentChat) {
        bool has_comment = false;
        for (const std::string &c : input.comments)
            if (!trim(c).empty())
                has_comment = true;
        if (trim(input.post_text).empty() && !has_comment) {
            error = "Comment thread has no text context for AI analysis";
            return false;
        }
    }
    if (input.task == AiTask::Chat || input.task == AiTask::CommentChat) {
        if (context.empty() && input.history.empty()) {
            error = "AI chat requires a user message";
            return false;
        }
        if (input.task == AiTask::CommentChat) {
            out.system =
                base_system +
                " You are helping the user in an optional AI-assisted "
                "conversation about the supplied post and its local comment "
                "thread. Use only the supplied post and comments. Replies are "
                "AI-generated drafts for the user to review; they are never "
                "posted comments. If asked to draft a comment or reply, keep "
                "it concise and clearly present it as a draft. Never pretend "
                "to be a commenter or publish anything. Respond in concise "
                "plain text.";
        } else {
            out.system = base_system + " Respond in concise plain text.";
        }
        if (!context.empty()) {
            out.system += "\n\nExplicitly attached context (user-selected; use "
                          "only this):\n";
            out.system += context;
        }
        std::vector<AiMessage> filtered;
        for (const AiMessage &m : input.history) {
            if (m.role != "user" && m.role != "assistant")
                continue;
            std::string content = m.content;
            if (trim(content).empty())
                continue;
            if (content.size() > 32000)
                content = truncateUtf8(content, 32000);
            filtered.push_back({m.role, std::move(content)});
        }
        if (filtered.empty()) {
            error = "AI chat requires at least one user or assistant message";
            return false;
        }
        bool has_user = false;
        for (const AiMessage &m : filtered)
            if (m.role == "user")
                has_user = true;
        if (!has_user) {
            error = "AI chat requires an explicit user message";
            return false;
        }
        if (config.max_history_messages > 0 &&
            filtered.size() > static_cast<size_t>(config.max_history_messages)) {
            filtered.erase(filtered.begin(),
                           filtered.end() -
                               static_cast<size_t>(config.max_history_messages));
        }
        const size_t budget =
            static_cast<size_t>(config.max_context_chars);
        size_t used = context.size();
        std::vector<AiMessage> selected;
        for (auto it = filtered.rbegin(); it != filtered.rend(); ++it) {
            if (selected.empty()) {
                AiMessage msg = *it;
                if (used >= budget)
                    msg.content = truncateUtf8(msg.content, 1);
                else
                    msg.content = truncateUtf8(msg.content, budget - used);
                used += msg.content.size();
                selected.push_back(std::move(msg));
                continue;
            }
            if (used + it->content.size() > budget)
                break;
            used += it->content.size();
            selected.push_back(*it);
        }
        std::reverse(selected.begin(), selected.end());
        out.messages.push_back({"system", out.system});
        for (AiMessage &m : selected)
            out.messages.push_back(std::move(m));
        return true;
    }

    std::string task_instruction;
    std::string user_text = context;
    switch (input.task) {
    case AiTask::SummarizePost:
        if (trim(input.post_text).empty()) {
            error = "Post has no text content for AI analysis";
            return false;
        }
        task_instruction =
            "Summarize the supplied post in 2-5 concise bullets. Stay faithful "
            "to the supplied text and note uncertainty instead of guessing.";
        if (user_text.empty())
            user_text = "No post text was supplied.";
        break;
    case AiTask::ReviewPost:
        if (trim(input.post_text).empty()) {
            error = "Post has no text content for AI analysis";
            return false;
        }
        task_instruction =
            "Review the supplied post for claims, tone, possible spam or scams, "
            "and missing context. Give concise practical suggested "
            "improvements and clearly separate observations from speculation.";
        break;
    case AiTask::AskPost: {
        if (trim(input.post_text).empty()) {
            error = "Post has no text content for AI analysis";
            return false;
        }
        if (trim(input.question).empty()) {
            error = "AI question is required";
            return false;
        }
        if (input.question.size() > 4000) {
            error = "AI question is too long";
            return false;
        }
        task_instruction =
            "Answer the user's question using only the supplied post context. "
            "If the context does not contain the answer, say so plainly.";
        user_text += "\n\nQuestion: " + trim(input.question);
        break;
    }
    case AiTask::SummarizeDiscussion: {
        bool has_comment = false;
        for (const std::string &c : input.comments)
            if (!trim(c).empty())
                has_comment = true;
        if (!has_comment) {
            error = "No comments are available for this post";
            return false;
        }
        task_instruction =
            "Summarize the supplied comment discussion in concise bullets, "
            "including notable agreements, disagreements and open questions. "
            "Do not invent comments or participants.";
        break;
    }
    case AiTask::ReviewComments: {
        bool has_comment = false;
        for (const std::string &c : input.comments)
            if (!trim(c).empty())
                has_comment = true;
        if (!has_comment) {
            error = "No comments are available for this post";
            return false;
        }
        task_instruction =
            "Review the supplied comments for tone, claims, spam or scams and "
            "missing context. Keep the review concise and practical.";
        break;
    }
    case AiTask::DraftReply:
        if (trim(input.post_text).empty()) {
            error = "Post has no text content for AI analysis";
            return false;
        }
        task_instruction =
            "Draft a concise reply in the user's voice responding to the post "
            "and any supplied comments. Clearly mark it as a draft for the "
            "user to review before posting.";
        break;
    case AiTask::CommentChat:
    case AiTask::Chat:
        break;
    }
    if (user_text.empty())
        user_text = "No explicit context was supplied.";
    out.system = base_system + "\n\n" + task_instruction;
    out.messages.push_back({"user", user_text});
    return true;
}

std::string buildAiChatRequestJson(const AiConfig &config,
                                   const AiPrompt &prompt)
{
    json::Value root;
    root.type = json::Type::Object;
    auto setString = [&](const char *key, const std::string &value) {
        json::Value v;
        v.type = json::Type::String;
        v.string = value;
        root.object[key] = std::move(v);
    };
    auto setNum = [&](const char *key, double value) {
        json::Value v;
        v.type = json::Type::Number;
        v.number = value;
        root.object[key] = std::move(v);
    };
    auto setBool = [&](const char *key, bool value) {
        json::Value v;
        v.type = json::Type::Bool;
        v.boolean = value;
        root.object[key] = std::move(v);
    };
    setString("model", trim(config.model));
    setBool("stream", true);
    setNum("max_tokens", config.max_output_tokens);
    setNum("temperature", config.temperature);
    setNum("top_p", config.top_p);
    json::Value messages;
    messages.type = json::Type::Array;
    if (!trim(prompt.system).empty() &&
        (prompt.messages.empty() || prompt.messages.front().role != "system"))
        addMessageJson(messages, "system", prompt.system);
    for (const AiMessage &m : prompt.messages)
        addMessageJson(messages, m.role, m.content);
    root.object["messages"] = std::move(messages);
    return json::serialize(root);
}

AiStreamParser::AiStreamParser() = default;

void AiStreamParser::feed(const char *data, size_t len,
                          std::vector<AiStreamEvent> &events)
{
    if (!data || len == 0 || m_done || m_error)
        return;
    m_buffer.append(data, len);
    size_t pos = 0;
    while (!m_done && !m_error) {
        const size_t nl = m_buffer.find('\n', pos);
        if (nl == std::string::npos)
            break;
        std::string line = m_buffer.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        processLine(line, events);
    }
    if (pos > 0)
        m_buffer.erase(0, pos);
}

void AiStreamParser::finish(std::vector<AiStreamEvent> &events)
{
    if (!m_buffer.empty() && !m_done && !m_error) {
        std::string line = m_buffer;
        m_buffer.clear();
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        processLine(line, events);
    }
    m_buffer.clear();
}

void AiStreamParser::processLine(const std::string &line,
                                 std::vector<AiStreamEvent> &events)
{
    if (line.empty() || line[0] == ':')
        return;
    if (line.rfind("data:", 0) != 0)
        return;
    std::string payload = trim(line.substr(5));
    if (payload.empty())
        return;
    if (payload == "[DONE]") {
        if (!m_done) {
            AiStreamEvent ev;
            ev.type = "done";
            events.push_back(std::move(ev));
        }
        m_done = true;
        return;
    }
    json::Value root;
    if (!json::parse(payload, root) || !root.isObject()) {
        AiStreamEvent ev;
        ev.type = "error";
        ev.error = "AI provider returned a malformed stream event";
        events.push_back(std::move(ev));
        m_error = true;
        return;
    }
    if (const json::Value *e = root.get("error")) {
        std::string message = "AI provider error";
        if (e->isString())
            message = e->string;
        else if (e->isObject()) {
            const std::string inner = e->getString("message", "");
            if (!inner.empty())
                message = inner;
        }
        AiStreamEvent ev;
        ev.type = "error";
        ev.error = message;
        events.push_back(std::move(ev));
        m_error = true;
        return;
    }
    const std::string model = root.getString("model", "");
    const json::Value *choices = root.get("choices");
    if (!choices || !choices->isArray() || choices->array.empty())
        return;
    const json::Value &choice = choices->array.front();
    if (!choice.isObject())
        return;
    const json::Value *delta = choice.get("delta");
    if (!delta)
        delta = choice.get("message");
    if (delta && delta->isObject()) {
        const std::string content = delta->getString("content", "");
        if (!content.empty()) {
            AiStreamEvent ev;
            ev.type = "delta";
            ev.text = content;
            ev.model = model;
            events.push_back(std::move(ev));
        }
    }
    const std::string finish = choice.getString("finish_reason", "");
    if (!finish.empty() && !m_done) {
        AiStreamEvent ev;
        ev.type = "done";
        ev.model = model;
        events.push_back(std::move(ev));
        m_done = true;
    }
}

bool parseAiCompletionJson(const std::string &raw, std::string &content,
                           std::string &model, std::string &error)
{
    error.clear();
    content.clear();
    model.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "AI provider returned invalid JSON";
        return false;
    }
    if (const json::Value *e = root.get("error")) {
        std::string message = "AI provider error";
        if (e->isString())
            message = e->string;
        else if (e->isObject()) {
            const std::string inner = e->getString("message", "");
            if (!inner.empty())
                message = inner;
        }
        error = message;
        return false;
    }
    model = root.getString("model", "");
    const json::Value *choices = root.get("choices");
    if (!choices || !choices->isArray() || choices->array.empty()) {
        error = "AI provider response has no choices";
        return false;
    }
    const json::Value &choice = choices->array.front();
    if (!choice.isObject()) {
        error = "AI provider response has an invalid choice";
        return false;
    }
    const json::Value *msg = choice.get("message");
    if (!msg || !msg->isObject()) {
        error = "AI provider response has no message";
        return false;
    }
    content = msg->getString("content", "");
    if (trim(content).empty()) {
        error = "AI provider returned an empty response";
        return false;
    }
    return true;
}

} // namespace ai
} // namespace peeria
