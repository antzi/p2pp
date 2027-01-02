#!/usr/bin/env python3
"""Static wiring checks for desktop/Android QML AI assistance."""

from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    app_h = read("desktop-qml/src/app_controller.h")
    app_cpp = read("desktop-qml/src/app_controller.cpp")
    svc_h = read("desktop-qml/src/ai_service.h")
    svc_cpp = read("desktop-qml/src/ai_service.cpp")
    desktop_cmake = read("desktop-qml/CMakeLists.txt")
    android_cmake = read("android/CMakeLists.txt")
    settings = read("qml/pages/SettingsPage.qml")
    feed = read("qml/pages/FeedPage.qml")
    detail = read("qml/dialogs/PostDetailDialog.qml")
    messages = read("qml/pages/MessagesPage.qml")
    draft = read("qml/dialogs/AiDraftDialog.qml")

    check("ai_service.cpp" in desktop_cmake and "ai_service.h" in desktop_cmake and
          "ai_service.cpp" in android_cmake and "ai_service.h" in android_cmake,
          "desktop and Android CMake build the shared AiService")
    check("AiService *m_aiService" in app_h and
          "new AiService(m_dataDir, this)" in app_cpp and
          "aiConfigChanged" in app_h and "aiRequestActiveChanged" in app_h and
          "aiDelta" in app_h and "aiDone" in app_h and
          "aiError" in app_h and "aiCancelled" in app_h,
          "AppController owns AiService, exposes config/request properties and streams signals")
    check("Q_INVOKABLE bool saveAiConfig(" in app_h and
          "saveAiConfig(" in app_cpp and "clearAiApiKey" in app_cpp and
          "aiSyncEnabled" in app_h and "setAiSyncEnabled" in app_h and
          "setAiSyncEnabled" in app_cpp and
          "Q_INVOKABLE QVariantMap aiStartTask(" in app_h and
          "Q_INVOKABLE QVariantMap aiStartChat(" in app_h and
          "Q_INVOKABLE bool aiCancel(" in app_h and
          "Q_INVOKABLE QString aiChatHistoryJson(" in app_h and
          "saveAiChatHistoryJson(" in app_h and
          "aiHistoryChanged" in app_h and "aiHistoryChanged" in app_cpp,
          "AppController exposes AI config/sync, task/chat, cancel and local history bridge")

    check("ai::validateAiConfig" in svc_cpp and
          "ai::aiConfigToStorageJson" in svc_cpp and
          "ai::aiConfigStatusJson" in svc_cpp and
          "ai::buildAiChatRequestJson" in svc_cpp and
          "ai::parseAiCompletionJson" in svc_cpp and
          "AiStreamParser" in svc_h and
          "redactAiSecret" in svc_cpp and
          "QNetworkRequest::ManualRedirectPolicy" in svc_cpp and
          "writePrivateFile" in svc_cpp and "0600" in svc_cpp,
          "AiService reuses shared config/prompt/SSE/redaction policy and disables redirects")
    check("double temperature() const" in svc_h and "double topP() const" in svc_h and
          "QString systemPrompt() const" in svc_h and
          "double temperature" in svc_h and "double topP" in svc_h and
          "system_prompt" in svc_cpp and "top_p" in svc_cpp and
          "Q_PROPERTY(double aiTemperature" in app_h and
          "Q_PROPERTY(double aiTopP" in app_h and
          "Q_PROPERTY(QString aiSystemPrompt" in app_h and
          "Q_PROPERTY(int aiMaxHistoryMessages" in app_h and
          "AppController::aiTemperature" in app_cpp and
          "AppController::aiTopP" in app_cpp and
          "AppController::aiSystemPrompt" in app_cpp and
          "AppController::aiMaxHistoryMessages" in app_cpp and
          "temperature, topP, systemPrompt" in app_cpp and
          "maxHistoryMessages" in app_cpp,
          "AI provider options temperature/top_p/custom system prompt/max history are exposed and synced")

    check("ai_config.json" in svc_cpp and
          "ai_chat_history.json" in svc_cpp and
          '"api_key"' not in svc_cpp and
          "hasApiKey" in svc_h and
          "aiConfigStatusJson(m_config)" in svc_cpp,
          "device-local AI config and chat history paths are separate and status omits key")
    own_sync = read("desktop-qml/src/own_device_sync.cpp")
    own_sync_h = read("desktop-qml/src/own_device_sync.h")
    check("ai_config" not in own_sync and "ai_chat_history" not in own_sync and
          "ai_thread_history" not in own_sync and
          "api_key" not in own_sync and "api_key" not in own_sync_h and
          '"ai_sync"' in own_sync and "hasAiSync" in own_sync_h and
          "state.aiSync" in app_cpp and "applySyncStateJson" in app_cpp and
          "m_aiService->syncStateJson()" in app_cpp and
          "syncStateJson" in svc_h and "applySyncStateJson" in svc_h and
          "ai_sync_meta.json" in svc_cpp and
          "out.api_key = current.api_key" in svc_cpp and
          "out.sync_enabled = current.sync_enabled" in svc_cpp,
          "AI sync state travels only through encrypted own-device sync via AiService and never includes UI API key fields")

    check("loadAiPostContext" in app_cpp and
          "getEntryById(key.toStdString()" in app_cpp and
          "listPostActivity(key.toStdString()" in app_cpp and
          "AI chat accepts only user and assistant messages" in app_cpp and
          "AI context_text is too long" in app_cpp,
          "desktop AI context is loaded only from selected local post/comments and explicit chat data")
    check("bool useRelay() const" in svc_h and
          "bool relayAvailable() const" in svc_h and
          "setUseRelay" in svc_h and "setRelayConnection" in svc_h and
          "/api/ai/relay" in svc_cpp and
          "X-Peeria-Token" in svc_cpp and
          "processRelayFrame" in svc_cpp and
          "m_relayMode" in svc_cpp and
          "Q_PROPERTY(bool aiUseRelay" in app_h and
          "Q_PROPERTY(bool aiRelayAvailable" in app_h and
          "setAiUseRelay" in app_h and "setAiUseRelay" in app_cpp and
          "updateAiRelayConnection" in app_cpp and
          "setRelayConnection" in app_cpp and
          "setUseRelay" in app_cpp,
          "AI primary-server relay mode is wired through AppController, WorkerController connection and AiService SSE parser")
    check("aiStartCommentChat" in app_h and "aiStartCommentChat" in app_cpp and
          "includeCommentAttachments" in app_h and
          "commentAttachmentContext" in app_cpp and
          "ai::AiTask::CommentChat" in app_cpp and
          "aiThreadHistoryJson" in app_h and "aiThreadHistoryJson" in app_cpp and
          "saveAiThreadHistoryJson" in app_h and "saveAiThreadHistoryJson" in app_cpp and
          "clearAiThreadHistory" in app_h and "clearAiThreadHistory" in app_cpp and
          "ai_thread_history.json" in svc_cpp and
          "threadHistoryJson" in svc_h and
          "saveThreadHistoryJson" in svc_h and
          "clearThreadHistory" in svc_h and
          "kMaxThreadHistoryMessages" in svc_cpp and
          "kMaxThreadHistoryPosts" in svc_cpp,
          "desktop/Android AI thread conversation loads only selected post context and keeps bounded device-local per-post history")
    check("aiConversationExcerpt" in app_cpp and
          "Conversation with " in app_cpp and
          "aiConversationMessages" in app_h and
          "aiConversationMessages" in app_cpp and
          "aiSelectedMessagesExcerpt" in app_h and
          "aiSelectedMessagesExcerpt" in app_cpp and
          "aiContactContext" in app_h and
          "aiContactContext" in app_cpp and
          "aiInsertTargets" in app_cpp and
          "m_aiService->cancelRequest" in app_cpp,
          "explicit conversation/selected-message/contact context and insertion targets are implemented")

    check('text: "AI assistance"' in settings and
          "Enable AI assistance" in settings and
          "Allow remote HTTPS provider" in settings and
          'echoMode: TextInput.Password' in settings and
          "saveAiConfig(" in settings and
          "clearAiApiKey()" in settings and
          "app.aiSyncEnabled" in settings and
          "app.setAiSyncEnabled(value)" in settings and
          "Sync non-secret AI settings" in settings and
          "API key stays local" in settings and
          "app.aiUseRelay" in settings and
          "app.setAiUseRelay(value)" in settings and
          "Use linked primary server AI provider" in settings and
          "provider API key stays on the server" in settings and
          "AI ready via linked primary server relay" in settings and
          "aiProviderPresetLabels" in settings and
          "Ollama (localhost:11434)" in settings and
          "aiMaxHistoryDraft" in settings and
          "aiTemperatureDraft" in settings and
          "aiTopPDraft" in settings and
          "aiSystemPromptDraft" in settings and
          "aiSystemPromptArea" in settings and
          "Custom system instructions (optional)" in settings and
          "root.aiSystemPromptDraft.substring(0, 4000).trim()" in settings and
          "onAiConfigChanged" in settings and
          "local/loopback only" in settings and
          "remote providers allowed" in settings,
          "Settings AI card configures local/consented-remote provider, write-only key, opt-in encrypted sync/options and presets")

    check("openAiDraft(\"summarize_post\"" in feed and
          "openAiDraft(\"review_post\"" in feed and
          "openAiDraft(\"ask_post\"" in feed and
          "Summarize discussion" in feed and
          "Review comments" in feed and
          "Draft reply" in feed and
          "AI conversation" in feed and
          "openAiThread" in feed and
          "feedAiThreadDialog" in feed and
          "onInsertCommentDraft" in feed and
          "AI reply inserted as comment draft" in feed and
          "feedAiDraftDialog" in feed,
          "Feed post/comment AI actions open draft/thread dialogs and fill comment draft only")
    check("aiDraftDialog.openFor(\"summarize_post\"" in detail and
          "aiDraftDialog.openFor(\"review_post\"" in detail and
          "aiDraftDialog.openFor(\"ask_post\"" in detail and
          "aiDraftDialog.openFor(\"summarize_discussion\"" in detail and
          "aiDraftDialog.openFor(\"review_comments\"" in detail and
          "aiDraftDialog.openFor(\"draft_reply\"" in detail and
          "AI conversation" in detail and
          "aiThreadDialog.openFor(root.postId)" in detail and
          "onUseAsCommentDraft" in detail and
          "AI reply inserted as comment draft" in detail and
          "postAiDraftDialog" in detail and
          "postAiThreadDialog" in detail,
          "Post detail exposes post/comment AI actions and draft-reply/thread insertion")
    thread_dialog = read("qml/dialogs/AiThreadDialog.qml")
    feed_thread_start = feed.index("AiThreadDialog {")
    feed_thread_end = feed.index("\n    }", feed_thread_start) + 6
    feed_thread_body = feed[feed_thread_start:feed_thread_end]
    detail_thread_start = detail.index("AiThreadDialog {")
    detail_thread_end = detail.index("\n    }", detail_thread_start) + 6
    detail_thread_body = detail[detail_thread_start:detail_thread_end]
    check("AI conversation · comments" in thread_dialog and
          "AI-generated drafts, not comments" in thread_dialog and
          "conversation stays on this device for this post" in thread_dialog and
          "app.aiStartCommentChat(" in thread_dialog and
          "includeAttachmentMetadata" in thread_dialog and
          "aiThreadIncludeAttachmentsToggle" in thread_dialog and
          "metadata only; file bytes are never sent" in thread_dialog and
          "app.aiThreadHistoryJson(" in thread_dialog and
          "app.saveAiThreadHistoryJson(" in thread_dialog and
          "app.clearAiThreadHistory(" in thread_dialog and
          "app.aiCancel(" in thread_dialog and
          "Use as comment draft" in thread_dialog and
          "review it and press Comment/Post yourself" in thread_dialog and
          "createComment" not in thread_dialog and
          "createComment" not in feed_thread_body and
          "createComment" not in detail_thread_body and
          "commentDraft = text" in detail_thread_body and
          "insertCommentDraft" in feed_thread_body,
          "AiThreadDialog provides a labeled optional per-post AI conversation whose drafts only fill the comment composer")

    check("AI Assistant" in messages and
          "aiAssistantRow" in messages and
          "onAiHistoryChanged" in messages and
          "onAiHistoryChanged" in read("qml/dialogs/AiThreadDialog.qml") and
          "aiChatHistoryJson()" in messages and
          "saveAiChatHistoryJson(" in messages and
          "clearAiChatHistory()" in messages and
          "aiStartChat(" in messages and
          "aiCancel(" in messages and
          "attachAiConversation()" in messages and
          "attachAiContact()" in messages and
          "aiConversationExcerpt(" in messages and
          "Select messages…" in messages and
          "Attach contact" in messages and
          "aiSelectedMessagesExcerpt(" in messages and
          "aiContactContext(" in messages and
          "Conversation attached as explicit AI context" in messages and
          "Selected messages attached as explicit AI context" in messages and
          "Contact attached as explicit AI context" in messages and
          "Attached context: " in messages and
          (ROOT / "qml/dialogs/AiContextDialog.qml").is_file() and
          "aiContextAttachButton" in read("qml/dialogs/AiContextDialog.qml") and
          "setSelected" in read("qml/dialogs/AiContextDialog.qml"),
          "Messages has pinned AI Assistant chat with local persistence, stop and explicit conversation/selected-message/contact context attachment")
    insert_start = messages.index("function insertLastAiReply()")
    insert_end = messages.index("Component.onCompleted", insert_start)
    insert_body = messages[insert_start:insert_end]
    check("selectConversation(target.pk)" in insert_body and
          "msgInput.text = root.pendingConversationDraft" in insert_body and
          "review and press Send" in insert_body and
          "sendMessage" not in insert_body and
          "sendMessageWithMedia" not in insert_body,
          "Insert last AI reply fills conversation composer and never sends automatically")
    check("AI-generated drafts are never sent automatically" in messages and
          "AI-generated draft" in messages and "Local history" in messages and
          "enabled: app.aiReady && !root.aiChatBusy" in messages,
          "AI chat is labeled as draft, device-local and gated by AI readiness")

    check("AI-generated draft" in draft and
          "Nothing is published automatically; review before using or copying." in draft and
          "Use as comment draft" in draft and
          "Regenerate" in draft and "Stop" in draft and
          "Dismiss" in draft and
          "app.copyText(root.output)" in draft and
          "app.aiStartTask(" in draft and "app.aiCancel(" in draft and
          "includeAttachmentMetadata" in draft and
          "aiDraftIncludeAttachmentsToggle" in draft and
          "metadata only; file bytes are never sent" in draft and
          "app.showToast(" in draft,
          "AiDraftDialog exposes labeled draft actions copy/regenerate/stop/dismiss/use-as-comment")

    check("test_ai_desktop_service" in read("tests/CMakeLists.txt") and
          "test_ai_desktop_ui" in read("tests/CMakeLists.txt"),
          "CTest registers desktop AI service and QML UI tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
