# AI Assistance

> Status: **first slice implemented on Peeria Node/shared core** (off by
> default; local-first OpenAI-compatible provider config, streaming post/
> comment actions and dedicated Web UI AI chat). Desktop/Android QML AI UI
> surfaces remain a follow-up. No AI provider is called by default.

The user can ask AI for a post summary/review, interact with AI in post
comment threads, and use a dedicated AI chat in Messages.

## Principles (accepted)

- **Local-first and off by default.** Prefer local Ollama / llama.cpp /
  OpenAI-compatible local endpoints. Remote provider APIs are opt-in and require
  explicit consent before any content leaves the device.
- **Explicit context only.** Users attach a post, comment thread, selected
  messages or a contact. No implicit global access, and never include root keys,
  recovery material or unrelated contacts/messages.
- **No silent publishing.** AI output is clearly labeled and requires user
  review/confirmation before becoming a comment, message or post. Network output
  is marked AI-assisted.
- **Device-local provider keys.** Provider config/API keys live in mode-0600
  local config and are never logged, returned by APIs or synced through
  own-device state sync.

## Planned surfaces

1. **Provider/config layer:** pluggable provider abstraction, streaming,
   cancellation, timeouts, usage limits, offline/error states.
2. **Feed post actions:** Summarize post, Review post (claims/tone/spam/scam/
   missing context/suggested improvements), Ask about this post; side panel with
   copy/regenerate/dismiss/draft comment.
3. **Post comments + AI in threads:** signed comments are already implemented;
   next add Summarize discussion, Review comments, Draft reply and optional
   clearly-marked AI conversation in the thread.
4. **Dedicated AI chat in Messages:** pinned AI Assistant conversation with
   locally persisted history, explicit context attachments and a final
   "insert into conversation" step before sending.
5. **Server-hosted provider (optional):** opt-in provider for always-on servers,
   clearly indicated; encrypted history sync only through existing encrypted
   own-device channels.

## Implementation status (first slice)

- **Shared provider/config layer (`common/ai_assist.{h,cpp}`):** off-by-default
  `AiConfig`, local loopback default with explicit `allow_remote` consent for
  HTTPS public providers, request timeout, context/history/output-token/rate
  limits, storage JSON vs write-only status JSON, API-key redaction, task
  prompt builders for post summarize/review/ask, comment/discussion
  summarize/review/draft-reply and AI chat, streaming SSE parser with provider
  error/`[DONE]`/finish-reason handling, and non-streaming JSON fallback.
- **Peeria Node (`server/src/ai.cpp`, `/api/ai/*`):** `GET/POST /api/ai/config`
  (key stored in mode-0600 `<data>/ai_config.json`, never returned/synced;
  remote HTTPS requires explicit consent; validation rejects HTTP/private/
  credentialed remote endpoints), `POST /api/ai/chat` streaming SSE responses
  with cancellation on client disconnect, timeout/rate limits, explicit
  post/comment context loaded only from the selected local catalog entry, chat
  history only from the request, and provider-error redaction.
- **Node Web UI:** Settings AI card (endpoint/model/key write-only/allow remote/
  limits), Feed post **Summarize**, **Review**, **Ask** actions, comment-thread
  **Summarize discussion**, **Review comments**, **Draft reply** (fills the
  comment box; user must still press Comment), clearly labeled **AI-generated
  draft** output modal with copy/regenerate/stop/dismiss, and pinned **AI
  Assistant** chat in Messages with browser-local history, optional explicit
  post/comments context attachment, stop/clear, and explicit **Insert last reply
  into conversation** before the user reviews and presses Send.
- **Tests:** `test_ai_assist` (config/URL policy/redaction/prompts/SSE parser/
  JSON fallback) and `test_ai_api.py` (mock local streaming/JSON/error/slow
  provider, auth header, key storage/redaction, context isolation, dedicated
  chat, cancellation, rate limit, embedded Web UI checks).
- **Follow-up:** desktop/Android Qt Quick AI UI wiring (AppController provider
  client + QML dialogs/chat), optional encrypted own-device AI history sync,
  selected-message/contact context attachments, and richer provider-specific
  options. Node/shared layer intentionally does not persist AI chat history
  server-side; dedicated Web UI history is browser-local only.

## Testing expectations

Mock local HTTP/SSE provider tests for streaming/cancel/error handling, token
redaction, context scoping, UI/static checks for update/assistant labeling, and
integration tests for post review, comment-thread assistance and dedicated chat.
