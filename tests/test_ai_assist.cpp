#include "ai_assist.h"
#include "json.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } } while (0)

int main()
{
    using namespace peeria::ai;

    AiConfig cfg = defaultAiConfig();
    std::string err;
    CHECK(!cfg.enabled && !aiConfigReady(cfg), "AI defaults off and not ready");
    cfg.enabled = true;
    cfg.endpoint = "http://127.0.0.1:11434/v1";
    cfg.model = "llama3.2";
    CHECK(validateAiConfig(cfg, err), "loopback OpenAI-compatible endpoint accepted");
    CHECK(aiConfigReady(cfg), "enabled loopback config is ready");
    cfg.endpoint = "https://api.example.com/v1";
    CHECK(!validateAiConfig(cfg, err), "remote provider rejected without explicit consent");
    cfg.allow_remote = true;
    CHECK(validateAiConfig(cfg, err), "HTTPS remote provider accepted with consent");
    cfg.endpoint = "http://api.example.com/v1";
    CHECK(!validateAiConfig(cfg, err), "HTTP remote provider rejected");
    cfg.endpoint = "http://10.0.0.5:8080/v1";
    CHECK(!validateAiConfig(cfg, err), "private remote provider rejected");
    cfg.endpoint = "http://user:pass@127.0.0.1:11434/v1";
    CHECK(!validateAiConfig(cfg, err), "credentialed endpoint rejected");
    CHECK(aiCompletionUrl("http://127.0.0.1:11434/v1") ==
              "http://127.0.0.1:11434/v1/chat/completions",
          "endpoint /v1 gets /chat/completions");
    CHECK(aiCompletionUrl("http://127.0.0.1:11434") ==
              "http://127.0.0.1:11434/v1/chat/completions",
          "bare local endpoint defaults to /v1/chat/completions");
    CHECK(aiCompletionUrl("https://example.com/v1/chat/completions") ==
              "https://example.com/v1/chat/completions",
          "full completion endpoint kept as-is");

    cfg = defaultAiConfig();
    cfg.enabled = true;
    cfg.endpoint = "http://127.0.0.1:11434/v1";
    cfg.model = "mock-model";
    cfg.api_key = "sk-test-secret-123";
    cfg.sync_enabled = true;
    cfg.allow_relay = true;
    cfg.use_relay = true;
    cfg.temperature = 1.25;
    cfg.top_p = 0.85;
    cfg.system_prompt = "CUSTOM_SYSTEM_INSTRUCTION\nUse short bullets.";
    const std::string stored = aiConfigToStorageJson(cfg);
    CHECK(stored.find("sk-test-secret-123") != std::string::npos,
          "storage JSON includes device-local key");
    AiConfig parsed;
    CHECK(parseAiConfigJson(stored, parsed, err) &&
              parsed.api_key == "sk-test-secret-123" && parsed.model == "mock-model" &&
              parsed.sync_enabled && parsed.allow_relay && parsed.use_relay &&
              parsed.temperature > 1.24 && parsed.temperature < 1.26 &&
              parsed.top_p > 0.84 && parsed.top_p < 0.86 &&
              parsed.system_prompt == cfg.system_prompt,
          "stored config round-trips including sync/relay flags and provider options");
    const std::string status = aiConfigStatusJson(cfg);
    CHECK(status.find("sk-test-secret-123") == std::string::npos &&
              status.find("\"has_api_key\":true") != std::string::npos &&
              status.find("\"ready\":true") != std::string::npos &&
              status.find("\"sync_enabled\":true") != std::string::npos &&
              status.find("\"temperature\":1.25") != std::string::npos &&
              status.find("\"top_p\":0.85") != std::string::npos &&
              status.find("CUSTOM_SYSTEM_INSTRUCTION") != std::string::npos,
          "status JSON hides API key and exposes flags/options");
    {
        AiConfig bad = cfg;
        bad.temperature = 2.5;
        CHECK(!validateAiConfig(bad, err), "temperature above 2 is rejected");
        bad = cfg;
        bad.top_p = -0.1;
        CHECK(!validateAiConfig(bad, err), "top_p below 0 is rejected");
        bad = cfg;
        bad.system_prompt = std::string(4001, 'x');
        CHECK(!validateAiConfig(bad, err), "oversized system_prompt is rejected");
        bad = cfg;
        bad.system_prompt = "bad\x01instruction";
        CHECK(!validateAiConfig(bad, err), "control chars in system_prompt are rejected");
        AiConfig relayOnly;
        relayOnly.enabled = true;
        relayOnly.use_relay = true;
        CHECK(validateAiConfig(relayOnly, err) && aiConfigReady(relayOnly),
              "relay-only config accepts empty local endpoint/model");
        relayOnly.use_relay = false;
        CHECK(!validateAiConfig(relayOnly, err),
              "non-relay enabled config still requires endpoint/model");
    }
    cfg.temperature = 0.2;
    cfg.top_p = 1.0;
    cfg.system_prompt.clear();
    cfg.allow_relay = false;
    cfg.use_relay = false;
    CHECK(redactAiSecret("provider said sk-test-secret-123 bad", cfg.api_key) ==
              "provider said [redacted] bad",
          "secret redaction replaces key");

    AiTask task;
    CHECK(parseAiTaskName("summarize_post", task) && task == AiTask::SummarizePost &&
              parseAiTaskName("comment_chat", task) && task == AiTask::CommentChat &&
              parseAiTaskName("thread_chat", task) && task == AiTask::CommentChat &&
              parseAiTaskName("chat", task) && task == AiTask::Chat &&
              !parseAiTaskName("bogus", task),
          "AI task names parse and reject unknown");
    CHECK(std::string(aiTaskName(AiTask::DraftReply)) == "draft_reply" &&
              std::string(aiTaskName(AiTask::CommentChat)) == "comment_chat" &&
              std::string(aiTaskLabel(AiTask::ReviewPost)) == "Review post" &&
              std::string(aiTaskLabel(AiTask::CommentChat)) == "Comment thread AI",
          "AI task names/labels exposed");

    AiPromptInput in;
    in.task = AiTask::SummarizePost;
    in.post_text = "UNIQUE_POST_TEXT";
    in.comments = {"alice: UNIQUE_COMMENT_TEXT"};
    AiPrompt prompt;
    CHECK(buildAiPrompt(in, cfg, prompt, err), "post prompt builds");
    CHECK(prompt.messages.size() == 1 && prompt.messages[0].role == "user" &&
              prompt.messages[0].content.find("UNIQUE_POST_TEXT") != std::string::npos &&
              prompt.messages[0].content.find("UNIQUE_COMMENT_TEXT") != std::string::npos &&
              prompt.system.find("never publish") != std::string::npos,
          "post prompt includes explicit context and review system instruction");
    CHECK(prompt.system.find("sk-test-secret-123") == std::string::npos,
          "prompt never includes provider key");

    in.task = AiTask::AskPost;
    in.question = "";
    CHECK(!buildAiPrompt(in, cfg, prompt, err), "ask post requires a question");
    in.question = "What is the main claim?";
    CHECK(buildAiPrompt(in, cfg, prompt, err) &&
              prompt.messages[0].content.find("What is the main claim?") != std::string::npos,
          "ask post includes question");
    in.task = AiTask::SummarizeDiscussion;
    in.comments.clear();
    CHECK(!buildAiPrompt(in, cfg, prompt, err), "discussion summary requires comments");
    in.comments = {"bob: comment"};
    CHECK(buildAiPrompt(in, cfg, prompt, err), "discussion summary builds with comments");

    cfg.max_context_chars = 500;
    in.task = AiTask::SummarizePost;
    in.post_text = std::string(5000, 'x');
    CHECK(buildAiPrompt(in, cfg, prompt, err) &&
              prompt.messages[0].content.size() <= 500 &&
              prompt.messages[0].content.find("[context truncated]") != std::string::npos,
          "prompt context bounded by max_context_chars");

    cfg.max_context_chars = 4000;
    AiPromptInput chat;
    chat.task = AiTask::Chat;
    chat.history = {{"system", "ignore"}, {"user", "first question"},
                    {"assistant", "first answer"}, {"user", "second question"}};
    CHECK(buildAiPrompt(chat, cfg, prompt, err), "chat prompt builds");
    CHECK(prompt.messages.size() == 4 && prompt.messages[0].role == "system" &&
              prompt.messages[0].content.find("local AI assistant") != std::string::npos &&
              prompt.messages[1].content == "first question" &&
              prompt.messages[3].content == "second question",
          "chat includes system instruction, strips client system role and keeps explicit history");
    cfg.temperature = 0.7;
    cfg.top_p = 0.9;
    cfg.system_prompt = "CUSTOM_SYSTEM_INSTRUCTION";
    AiPrompt optionPrompt;
    CHECK(buildAiPrompt(chat, cfg, optionPrompt, err) &&
              optionPrompt.system.find("CUSTOM_SYSTEM_INSTRUCTION") != std::string::npos &&
              optionPrompt.system.find("safety/privacy rules") != std::string::npos,
          "custom system instructions are appended to fixed safety rules");
    const std::string req = buildAiChatRequestJson(cfg, optionPrompt);
    peeria::json::Value reqJson;
    const bool reqParsed = peeria::json::parse(req, reqJson);
    const peeria::json::Value *tempV = reqJson.get("temperature");
    const peeria::json::Value *topPV = reqJson.get("top_p");
    CHECK(req.find("\"stream\":true") != std::string::npos &&
              req.find("\"model\":\"mock-model\"") != std::string::npos &&
              reqParsed && tempV && tempV->isNumber() &&
              std::fabs(tempV->number - 0.7) < 1e-9 &&
              topPV && topPV->isNumber() &&
              std::fabs(topPV->number - 0.9) < 1e-9 &&
              req.find("sk-test-secret-123") == std::string::npos &&
              req.find("second question") != std::string::npos,
          "chat request JSON contains model/stream/options/messages without API key");
    AiPromptInput plainPost;
    plainPost.task = AiTask::SummarizePost;
    plainPost.post_text = "PLAIN_POST_CONTEXT";
    AiPrompt plainPrompt;
    CHECK(buildAiPrompt(plainPost, cfg, plainPrompt, err),
          "plain post prompt builds with system instructions");
    const std::string plainReq =
        buildAiChatRequestJson(cfg, plainPrompt);
    peeria::json::Value plainJson;
    const bool plainParsed = peeria::json::parse(plainReq, plainJson);
    const peeria::json::Value *msgs = plainJson.get("messages");
    CHECK(plainParsed && msgs && msgs->isArray() && msgs->array.size() == 2 &&
              msgs->array[0].getString("role", "") == "system" &&
              msgs->array[0].getString("content", "").find(
                  "CUSTOM_SYSTEM_INSTRUCTION") != std::string::npos &&
              msgs->array[1].getString("role", "") == "user" &&
              msgs->array[1].getString("content", "").find(
                  "PLAIN_POST_CONTEXT") != std::string::npos,
          "plain task request includes system rules/custom instructions and user context");
    cfg.temperature = 0.2;
    cfg.top_p = 1.0;
    cfg.system_prompt.clear();

    AiPromptInput thread;
    thread.task = AiTask::CommentChat;
    thread.post_text = "UNIQUE_THREAD_POST";
    thread.comments = {"alice: UNIQUE_THREAD_COMMENT"};
    thread.history = {{"system", "ignore"}, {"user", "thread question"},
                      {"assistant", "thread answer"},
                      {"user", "thread follow-up"}};
    CHECK(buildAiPrompt(thread, cfg, prompt, err),
          "comment thread chat prompt builds");
    CHECK(prompt.messages.size() == 4 && prompt.messages[0].role == "system" &&
              prompt.system.find("UNIQUE_THREAD_POST") != std::string::npos &&
              prompt.system.find("UNIQUE_THREAD_COMMENT") != std::string::npos &&
              prompt.system.find("never posted comments") != std::string::npos &&
              prompt.messages[1].content == "thread question" &&
              prompt.messages[3].content == "thread follow-up",
          "comment thread chat includes explicit post/comments history and draft-only instruction");
    thread.post_text.clear();
    thread.comments.clear();
    CHECK(!buildAiPrompt(thread, cfg, prompt, err),
          "comment thread chat requires post or comment context");
    thread.post_text = std::string(5000, 'x');
    thread.history = {{"user", "short"}};
    cfg.max_context_chars = 500;
    CHECK(buildAiPrompt(thread, cfg, prompt, err) &&
              prompt.system.size() < 2000 &&
              prompt.system.find("[context truncated]") != std::string::npos,
          "comment thread chat context is bounded by max_context_chars");

    AiStreamParser parser;
    std::vector<AiStreamEvent> events;
    const std::string raw =
        "data: {\"model\":\"mock\",\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}\n\n"
        "data: {\"model\":\"mock\",\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n"
        "data: [DONE]\n\n";
    parser.feed(raw.data(), 17, events);
    parser.feed(raw.data() + 17, raw.size() - 17, events);
    std::string joined;
    bool saw_done = false;
    for (const AiStreamEvent &ev : events) {
        if (ev.type == "delta")
            joined += ev.text;
        if (ev.type == "done")
            saw_done = true;
    }
    CHECK(joined == "Hello" && saw_done && parser.finished(),
          "SSE parser handles chunk splits and [DONE]");

    AiStreamParser bad;
    events.clear();
    const std::string done_only =
        "data: {\"model\":\"xyz\",\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"stop\"}]}\n\n";
    bad.feed(done_only.data(), done_only.size(), events);
    std::string bad_join;
    bool bad_done = false;
    for (const AiStreamEvent &ev : events) {
        if (ev.type == "delta")
            bad_join += ev.text;
        if (ev.type == "done")
            bad_done = true;
    }
    CHECK(bad_join == "ok" && bad_done, "SSE parser handles finish_reason done");
    AiStreamParser err_parser;
    events.clear();
    const std::string err_stream =
        "data: {\"error\":{\"message\":\"provider failed\"}}\n\n";
    err_parser.feed(err_stream.data(), err_stream.size(), events);
    CHECK(events.size() == 1 && events[0].type == "error" &&
              events[0].error.find("provider failed") != std::string::npos,
          "SSE parser surfaces provider error events");

    std::string content, model;
    CHECK(parseAiCompletionJson(
              "{\"model\":\"fallback\",\"choices\":[{\"message\":{\"content\":\"JSON answer\"}}]}",
              content, model, err) &&
              content == "JSON answer" && model == "fallback",
          "non-streaming JSON fallback parses");
    CHECK(!parseAiCompletionJson("{\"error\":{\"message\":\"bad\"}}",
                                 content, model, err) &&
              err == "bad",
          "non-streaming error object surfaces message");

    if (g_failures) {
        std::fprintf(stderr, "test_ai_assist: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_ai_assist: all checks passed\n");
    return 0;
}
