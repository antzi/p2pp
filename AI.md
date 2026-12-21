# AI Assistance (queued future functionality)

> Status: **accepted design, queued for implementation after current comments
> and security/recovery work.** No AI provider is called by default.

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

## Testing expectations

Mock local HTTP/SSE provider tests for streaming/cancel/error handling, token
redaction, context scoping, UI/static checks for update/assistant labeling, and
integration tests for post review, comment-thread assistance and dedicated chat.
