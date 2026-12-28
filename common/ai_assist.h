#ifndef PEERIA_COMMON_AI_ASSIST_H
#define PEERIA_COMMON_AI_ASSIST_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace ai {

/* Local-first AI assistance configuration. The API key is device/server
   local, stored in a mode-0600 file and never returned by status APIs or
   synchronized through own-device state. */
struct AiConfig {
    bool enabled = false;
    bool allow_remote = false;
    bool sync_enabled = false; /* opt-in encrypted own-device sync; keys never sync */
    bool allow_relay = false; /* server opt-in: relay prompts for linked own devices */
    bool use_relay = false;   /* device opt-in: use linked primary server provider */
    std::string endpoint;  /* OpenAI-compatible base URL or /chat/completions */
    std::string model;
    std::string api_key;
    double temperature = 0.2; /* 0.0..2.0 */
    double top_p = 1.0;       /* 0.0..1.0 */
    std::string system_prompt; /* optional local user instructions (<=4000) */
    int timeout_ms = 30000;
    int max_context_chars = 12000;
    int max_history_messages = 20;
    int max_output_tokens = 512;
    int max_requests_per_minute = 20;
};

AiConfig defaultAiConfig();
bool validateAiConfig(const AiConfig &config, std::string &error);

/* Parse a stored config file (includes api_key). */
bool parseAiConfigJson(const std::string &raw, AiConfig &out,
                       std::string &error);
/* Full storage JSON including api_key (caller writes it mode 0600). */
std::string aiConfigToStorageJson(const AiConfig &config);
/* Safe API/UI JSON without api_key (only has_api_key/ready flags). */
std::string aiConfigStatusJson(const AiConfig &config);

bool aiConfigReady(const AiConfig &config);
std::string aiCompletionUrl(const std::string &endpoint);
std::string redactAiSecret(const std::string &text,
                           const std::string &secret);

enum class AiTask {
    SummarizePost,
    ReviewPost,
    AskPost,
    SummarizeDiscussion,
    ReviewComments,
    DraftReply,
    CommentChat,
    Chat,
};

bool parseAiTaskName(const std::string &name, AiTask &out);
const char *aiTaskName(AiTask task);
const char *aiTaskLabel(AiTask task);

struct AiMessage {
    std::string role; /* system | user | assistant */
    std::string content;
};

struct AiPromptInput {
    AiTask task = AiTask::Chat;
    std::string post_text;
    std::vector<std::string> comments; /* formatted comment lines */
    std::string question;
    std::string context_text; /* explicit user-selected context for chat */
    std::vector<AiMessage> history; /* explicit chat history */
};

struct AiPrompt {
    std::string system;
    std::vector<AiMessage> messages;
};

bool buildAiPrompt(const AiPromptInput &input, const AiConfig &config,
                   AiPrompt &out, std::string &error);
std::string buildAiChatRequestJson(const AiConfig &config,
                                   const AiPrompt &prompt);

/* OpenAI-compatible streaming SSE parser. Handles arbitrary network chunk
   boundaries, `data:` lines, `[DONE]`, provider error objects and local
   provider fallback JSON when requested separately. */
struct AiStreamEvent {
    std::string type; /* delta | done | error */
    std::string text;
    std::string model;
    std::string error;
};

class AiStreamParser {
public:
    AiStreamParser();
    void feed(const char *data, size_t len,
              std::vector<AiStreamEvent> &events);
    void finish(std::vector<AiStreamEvent> &events);
    bool finished() const { return m_done; }

private:
    void processLine(const std::string &line,
                     std::vector<AiStreamEvent> &events);
    std::string m_buffer;
    bool m_done = false;
    bool m_error = false;
};

/* Parse a non-streaming OpenAI-compatible response (used when a local
   provider ignores stream=true and returns one JSON object). */
bool parseAiCompletionJson(const std::string &raw, std::string &content,
                           std::string &model, std::string &error);

} // namespace ai
} // namespace peeria

#endif
