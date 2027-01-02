# AI Assistance

> Status: **implemented on the shared core, Peeria Node/Web UI and
> desktop/Android Qt Quick UI** (off by default; local-first
> OpenAI-compatible provider config, streaming post/comment actions, optional
> clearly labeled ongoing AI conversations in comment threads with local
> per-post history, dedicated AI chat with explicit
> post/comment/selected-message/contact context and labeled drafts,
> configurable provider options (temperature/top_p/custom instructions/max
> history and local presets), opt-in server-hosted provider relay for linked
> own devices, and opt-in encrypted own-device sync of non-secret settings and
> bounded histories). No AI provider is called by default.

The user can ask AI for a post summary/review, interact with AI in post
comment threads, and use a dedicated AI chat in Messages.

## Principles (accepted)

- **Local-first and off by default.** Prefer local Ollama / llama.cpp /
  OpenAI-compatible local endpoints. Remote provider APIs are opt-in and require
  explicit consent before any content leaves the device.
- **Explicit context only.** Users attach a post, comment thread, selected
  messages or a contact. No implicit global access, and never include root keys,
  recovery material or unrelated contacts/messages. Comment attachment bytes
  are never sent to a provider automatically; comment-thread and discussion AI
  can optionally include attachment names/captions metadata (kind/MIME/size
  and user-provided alt text) only when the user explicitly enables it — file
  bytes are never read or transmitted for AI context.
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
   ongoing AI conversation is available in each post's comment thread with
   local per-post history (explicit post + local comments context only),
   streaming/stop/clear, and per-reply **Use as comment draft** that only fills
   the comment composer for user review; AI replies are never posted
   automatically and are visually separated from real comments.
4. **Dedicated AI chat in Messages:** pinned AI Assistant conversation with
   locally persisted history, explicit context attachments and a final
   "insert into conversation" step before sending.
5. **Server-hosted provider (optional) and own-device sync:** opt-in
   provider for always-on servers, clearly indicated; linked own desktop/device
   apps may opt in to relay explicit prompts through the primary node's
   provider without copying its API key; optional encrypted settings/history
   sync uses only the existing encrypted own-device channels and never syncs
   provider API keys.

## Implementation status (first slice)

- **Shared provider/config layer (`common/ai_assist.{h,cpp}`):** off-by-default
  `AiConfig`, local loopback default with explicit `allow_remote` consent for
  HTTPS public providers, request timeout, context/history/output-token/rate
  limits, storage JSON vs write-only status JSON, opt-in `sync_enabled`
  flag, local-only relay flags (`allow_relay` server opt-in, `use_relay`
  device opt-in; both excluded from own-device config sync), provider request
  options (`temperature` 0–2, `top_p` 0–1, optional
  bounded `system_prompt` appended to the fixed safety rules, editable
  `max_history_messages`), API-key redaction, task prompt builders for post
  summarize/review/ask, comment/discussion summarize/review/draft-reply,
  per-post comment-thread AI conversation (`comment_chat`) and AI chat,
  system prompt serialization for all provider tasks, streaming SSE parser with
  provider
  error/`[DONE]`/finish-reason handling, and non-streaming JSON fallback.
- **Peeria Node (`server/src/ai.cpp`, `/api/ai/*`):** `GET/POST /api/ai/config`
  (key stored in mode-0600 `<data>/ai_config.json`, never returned/synced;
  remote HTTPS requires explicit consent; validation rejects HTTP/private/
  credentialed remote endpoints), `POST /api/ai/chat` streaming SSE responses
  with cancellation on client disconnect, timeout/rate limits, explicit
  post/comment context loaded only from the selected local catalog entry, chat
  history only from the request, and provider-error redaction. The
  `comment_chat` task always loads only the selected post and its local
  comments, accepts explicit user/assistant history, rejects extra
  `context_text` or unknown post IDs, and accepts opt-in
  `include_comment_attachments:true` to append bounded attachment metadata
  (names, kind/MIME/size and user-provided alt captions; never file bytes) to
  comment context for `comment_chat`/discussion tasks and explicit
  `chat`+`include_comments` requests. Metadata is omitted by default. When `sync_enabled` is opted in, the
  primary also stores/relays merged non-secret config and bounded chat/thread
  history in mode-0600 `ai_sync_state.json` through own-device sync; the API
  key is never included, and turning sync off clears the server-side synced
  copy. The Web UI's browser-local histories remain browser-local. When
  `allow_relay` is opted in, `POST /api/ai/relay` (authenticated by the node API
  token) streams prompts from linked own devices through the node's configured
  provider/model/options/key; it validates explicit messages (1–200 entries,
  system only first, bounded context/size, at least one user message), appends
  the node's custom instructions when not already present, applies node rate
  limits/redaction and never returns or sends the provider API key to the
  device.
- **Node Web UI:** Settings AI card (endpoint/model/key write-only/allow remote/
  limits/sync toggle, local provider presets for Ollama/llama.cpp/LM
  Studio/vLLM, temperature, top_p, max history and custom system instructions),
  with an **Allow linked own desktop/device apps to use this node's AI
  provider** relay toggle; Feed post **Summarize**, **Review**, **Ask** actions, comment-thread
  **Summarize discussion**, **Review comments**, **Draft reply** (fills the
  comment box; user must still press Comment), clearly labeled **AI-generated
  draft** output modal with copy/regenerate/stop/dismiss, optional per-post
  **AI thread conversation** inside comment threads with bounded
  browser-local `peeria_ai_thread_histories_v1` per-post history,
  streaming/stop/clear, an explicit opt-in attachment names/captions metadata
  toggle (file bytes are never sent), a clearly separated **AI-generated
  drafts · local history** panel, and per-reply **Use as comment draft** that
  fills only the comment box for user review, and pinned **AI Assistant** chat
  in Messages
  with browser-local history, optional explicit post/comments context
  attachment, explicit contact-details attachment, a checkbox modal to attach
  only selected local messages, stop/clear, and explicit **Insert last reply
  into conversation** before the user reviews and presses Send.
- **Desktop/Android Qt Quick (`desktop-qml/src/ai_service.{h,cpp}`,
  `AppController`, QML):** device-local OpenAI-compatible `AiService` using the
  shared config/prompt/SSE/redaction layer, mode-0600 `ai_config.json` and
  `ai_chat_history.json`, redirects disabled, timeout/rate limits and
  cancellation. Settings adds the AI card (local/consented-remote provider,
  write-only key, limits, local provider presets, temperature, top_p, max
  history and custom system instructions); feed cards and post detail add post
  **Summarize**/**Review**/**Ask** and comment-thread **Summarize discussion**/
  **Review comments**/**Draft reply** actions with a labeled **AI-generated
  draft** dialog (copy/regenerate/stop/dismiss/Use as comment draft; fills the
  comment composer only), plus an optional **AI conversation** dialog in
  comment threads with device-local mode-0600 bounded per-post history
  (`ai_thread_history.json`, max 20 posts/40 messages), streaming/stop/clear,
  explicit post + local comments context only, an explicit opt-in attachment
  names/captions metadata toggle (file bytes are never sent), and per-reply
  **Use as comment draft** that only fills the comment composer. `AiService`
  also supports an
  opt-in **Use linked primary server AI provider** relay mode using the paired
  primary controller URL/token (`X-Peeria-Token`) and parsing the node's
  delta/done/error SSE frames; relay-only configs may omit local endpoint/model
  and local provider API keys are never sent to the relay. Settings exposes the
  relay toggle and readiness/status. `AiService` keeps local
  histories mode-0600, merges opt-in synced settings/histories with
  last-writer-wins timestamps/deterministic tie-breaks, preserves the local
  API key and sync toggle, emits `historyChanged` for live UI reload, and
  truncates exported histories to a bounded payload while keeping local
  history bounds. Settings exposes the opt-in sync toggle. Messages adds a
  pinned **AI Assistant** chat with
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
  limit/key/chat-history/per-post thread-history plus opt-in AI sync
  export/import/tombstone/key-preservation checks) and
  `test_ai_desktop_ui` (QML draft dialog, per-post AI thread conversation and
  Messages AI chat streaming/context/insert/clear behavior) plus
  `test_ai_desktop.py` static wiring checks and `test_desktop_sync.py` primary
  <-> desktop and two-desktop AI sync integration checks. Provider option tests
  cover validation, storage/status/API/sync roundtrips, presets, request JSON
  options and system-message serialization for plain and chat tasks. Server
  relay tests cover disabled-by-default opt-in, local-only flag sync exclusion,
  authenticated prompt streaming with node provider/key/options, message
  validation and error handling; desktop `test_ai_desktop_service` exercises
  relay SSE parsing, primary-token headers, key exclusion and relay-only
  configs without local endpoint/model.
  Comment-thread AI conversation/prompt/context/history tests cover
  `comment_chat`, per-post storage isolation/bounds and draft-only insertion.
- **Follow-up:** future provider-specific enhancements (e.g. structured
  outputs/tooling). By default the Node/shared layer does not persist
  AI chat or per-post thread history server-side; Web UI history is
  browser-local and desktop/Android history is device-local mode-0600.
  Optional encrypted own-device sync (off by default via `sync_enabled` on
  each node/device) is the only path that exchanges non-secret settings and
  bounded histories, always excluding provider API keys.

## Testing expectations

Mock local HTTP/SSE provider tests for streaming/cancel/error handling, token
redaction, context scoping, UI/static checks for update/assistant labeling, and
integration tests for post review, comment-thread assistance and dedicated chat.
