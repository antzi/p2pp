# AI Assistance

> Status: **first slice implemented on the shared core, Peeria Node/Web UI
> and desktop/Android Qt Quick UI** (off by default; local-first
> OpenAI-compatible provider config, streaming post/comment actions and
> dedicated AI chat with explicit post/comment/selected-message/contact
> context and labeled drafts). No AI provider is called by default.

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

## Surfaces

1. **Provider/config layer:** pluggable provider abstraction, streaming,
   cancellation, timeouts, usage limits, offline/error states.
2. **Feed post actions:** Summarize post, Review post (claims/tone/spam/scam/
   missing context/suggested improvements), Ask about this post; dialog with
   copy/regenerate/stop/dismiss/use as comment draft.
3. **Post comments + AI in threads:** signed comments are implemented;
   Summarize discussion, Review comments and Draft reply are implemented
   (Draft reply fills the comment composer only). An optional clearly-marked
   ongoing AI conversation in the thread remains a follow-up.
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
  post/comments context attachment, explicit contact-details attachment, a
  checkbox modal to attach only selected local messages, stop/clear, and
  explicit **Insert last reply into conversation** before the user reviews and
  presses Send.
- **Desktop/Android Qt Quick (`desktop-qml/src/ai_service.{h,cpp}`,
  `AppController`, QML):** device-local OpenAI-compatible `AiService` using the
  shared config/prompt/SSE/redaction layer, mode-0600 `ai_config.json` and
  `ai_chat_history.json`, redirects disabled, timeout/rate limits and
  cancellation. Settings adds the AI card (local/consented-remote provider,
  write-only key, limits); feed cards and post detail add post
  **Summarize**/**Review**/**Ask** and comment-thread **Summarize discussion**/
  **Review comments**/**Draft reply** actions with a labeled **AI-generated
  draft** dialog (copy/regenerate/stop/dismiss/Use as comment draft; fills the
  comment composer only). Messages adds a pinned **AI Assistant** chat with
  device-local history, explicit current-conversation excerpt attachment, a
  checkbox picker for attaching only selected local messages, contact-details
  attachment (name/public key/relation), stop/clear, and **Insert last reply
  into conversation** that fills the composer for user review and Send;
  nothing is auto-published/sent. Selected-message/contact context is shown as
  an explicit attached-context chip and is sent only as request `context_text`.
- **Tests:** `test_ai_assist` (config/URL policy/redaction/prompts/SSE parser/
  JSON fallback), `test_ai_api.py` (mock local streaming/JSON/error/slow
  provider, auth header, key storage/redaction, context isolation, dedicated
  chat, cancellation, rate limit, embedded Web UI checks),
  `test_ai_desktop_service` (Qt network SSE/JSON/error/cancel/timeout/rate
  limit/key/chat-history storage) and `test_ai_desktop_ui` (QML draft dialog and
  Messages AI chat streaming/context/insert/clear behavior) plus
  `test_ai_desktop.py` static wiring checks.
- **Follow-up:** optional encrypted own-device AI history/config sync,
  ongoing AI conversation inside comment threads, and richer provider-specific
  options. The Node/shared layer intentionally does not persist AI chat history
  server-side; Web UI history is browser-local and desktop/Android history is
  device-local mode-0600 only.

## Testing expectations

Mock local HTTP/SSE provider tests for streaming/cancel/error handling, token
redaction, context scoping, UI/static checks for update/assistant labeling, and
integration tests for post review, comment-thread assistance and dedicated chat.
