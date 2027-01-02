#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QSignalSpy>
#include <QStringList>
#include <QThread>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <cstdio>
#include <functional>

#include "contact_model.h"
#include "conversation_model.h"
#include "theme.h"

static int g_failures = 0;

static void check(bool condition, const char *message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    } else {
        std::printf("  ok: %s\n", message);
    }
}

static bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return true;
}

static QVariant evalQml(QObject *scope, const QString &script)
{
    QQmlExpression expr(qmlContext(scope), scope, script);
    const QVariant value = expr.evaluate();
    if (expr.hasError()) {
        std::fprintf(stderr, "QML eval error: %s\n",
                     expr.error().toString().toUtf8().constData());
        ++g_failures;
    }
    return value;
}

class MockApp : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString currentPeerPk READ currentPeerPk NOTIFY currentPeerChanged)
    Q_PROPERTY(QString currentPeerName READ currentPeerName NOTIFY currentPeerChanged)
    Q_PROPERTY(bool currentPeerIsContact READ currentPeerIsContact NOTIFY currentPeerChanged)
    Q_PROPERTY(bool currentPeerIsRequest READ currentPeerIsRequest NOTIFY currentPeerChanged)
    Q_PROPERTY(bool aiReady READ aiReady WRITE setAiReady NOTIFY aiConfigChanged)
    Q_PROPERTY(bool aiAllowRemote READ aiAllowRemote WRITE setAiAllowRemote NOTIFY aiConfigChanged)
    Q_PROPERTY(bool iconOnlyButtons READ iconOnlyButtons CONSTANT)

public:
    explicit MockApp(QObject *parent = nullptr) : QObject(parent)
    {
        alicePk = QString(64, QLatin1Char('a'));
        currentPeerPk_ = alicePk;
        currentPeerName_ = QStringLiteral("Alice");
        insertTargets.append(QVariantMap{
            {QStringLiteral("pk"), alicePk},
            {QStringLiteral("name"), QStringLiteral("Alice")}});
    }

    QString currentPeerPk() const { return currentPeerPk_; }
    QString currentPeerName() const { return currentPeerName_; }
    bool currentPeerIsContact() const { return currentPeerIsContact_; }
    bool currentPeerIsRequest() const { return false; }
    bool aiReady() const { return aiReady_; }
    void setAiReady(bool value)
    {
        if (aiReady_ == value)
            return;
        aiReady_ = value;
        emit aiConfigChanged();
    }
    bool aiAllowRemote() const { return aiAllowRemote_; }
    void setAiAllowRemote(bool value)
    {
        aiAllowRemote_ = value;
        emit aiConfigChanged();
    }
    bool iconOnlyButtons() const { return false; }

    Q_INVOKABLE QString linkifyText(const QString &text) const { return text; }
    Q_INVOKABLE void openExternalUrl(const QString &) {}
    Q_INVOKABLE QString videoPosterUrl(const QString &) const { return QString(); }
    Q_INVOKABLE void fetchCatalogMedia(const QString &, const QString &) {}
    Q_INVOKABLE void fetchCommentAttachment(const QString &, const QString &,
                                            const QString &, const QString &) {}
    Q_INVOKABLE void createCommentWithMedia(const QString &, const QString &,
                                            const QString &, const QStringList &,
                                            const QStringList &, const QStringList &,
                                            const QString &) {}
    Q_INVOKABLE QVariantMap localMediaPreview(const QString &path,
                                              const QString &name) const
    {
        return QVariantMap{{QStringLiteral("name"), name.isEmpty() ? path : name},
                           {QStringLiteral("kind"), QStringLiteral("file")}};
    }
    Q_INVOKABLE void openLocalPath(const QString &) {}
    Q_INVOKABLE void showToast(const QString &message) { toasts.append(message); }
    Q_INVOKABLE void copyText(const QString &text) { copied.append(text); }
    Q_INVOKABLE bool isPeerBlocked(const QString &) const { return false; }
    Q_INVOKABLE void acceptConversationRequest(const QString &) {}
    Q_INVOKABLE void declineConversationRequest(const QString &) {}
    Q_INVOKABLE void setPeerBlocked(const QString &, bool) {}
    Q_INVOKABLE void pickMediaFile(const QString &) {}
    Q_INVOKABLE void captureMediaPhoto(const QString &) {}
    Q_INVOKABLE void addContact(const QString &, const QString &, bool) {}
    Q_INVOKABLE void editContact(const QString &, const QString &, bool) {}
    Q_INVOKABLE void scanQrCode(const QString &) {}

    Q_INVOKABLE void selectConversation(const QString &pk)
    {
        selectedCalls.append(pk);
        currentPeerPk_ = pk;
        if (pk == alicePk)
            currentPeerName_ = QStringLiteral("Alice");
        else if (pk.isEmpty())
            currentPeerName_.clear();
        else
            currentPeerName_ = QStringLiteral("Peer");
        emit currentPeerChanged();
    }

    Q_INVOKABLE void sendMessage(const QString &text)
    {
        sentMessages.append(text);
    }
    Q_INVOKABLE void sendMessageWithMediaList(const QString &,
                                              const QStringList &,
                                              const QStringList &)
    {
        sentWithMedia.append(true);
    }

    Q_INVOKABLE QVariantMap aiStartTask(const QString &task,
                                        const QString &postId,
                                        const QString &question,
                                        bool includeAttachments = false)
    {
        lastTask = task;
        lastPostId = postId;
        lastQuestion = question;
        lastTaskIncludeAttachments = includeAttachments;
        const int id = ++requestCounter;
        lastTaskRequestId = id;
        return QVariantMap{{QStringLiteral("ok"), true},
                           {QStringLiteral("request_id"), id},
                           {QStringLiteral("task"), task}};
    }

    Q_INVOKABLE QVariantMap aiStartChat(const QString &messagesJson,
                                        const QString &contextText)
    {
        lastChatMessagesJson = messagesJson;
        lastChatContext = contextText;
        const int id = ++requestCounter;
        lastChatRequestId = id;
        return QVariantMap{{QStringLiteral("ok"), true},
                           {QStringLiteral("request_id"), id},
                           {QStringLiteral("task"), QStringLiteral("chat")}};
    }

    Q_INVOKABLE QVariantMap aiStartCommentChat(const QString &postId,
                                               const QString &messagesJson,
                                               bool includeAttachments = false)
    {
        lastThreadPostId = postId;
        lastThreadMessagesJson = messagesJson;
        lastThreadIncludeAttachments = includeAttachments;
        const int id = ++requestCounter;
        lastThreadRequestId = id;
        return QVariantMap{{QStringLiteral("ok"), true},
                           {QStringLiteral("request_id"), id},
                           {QStringLiteral("task"), QStringLiteral("comment_chat")}};
    }

    Q_INVOKABLE bool aiCancel(int requestId)
    {
        cancelCalls.append(requestId);
        emit aiCancelled(requestId);
        return true;
    }

    Q_INVOKABLE QString aiChatHistoryJson() const
    {
        return chatHistoryJson_;
    }
    Q_INVOKABLE bool saveAiChatHistoryJson(const QString &jsonText)
    {
        chatHistoryJson_ = jsonText;
        savedHistoryJsons.append(jsonText);
        ++saveHistoryCalls;
        return true;
    }
    Q_INVOKABLE void clearAiChatHistory()
    {
        chatHistoryJson_ = QStringLiteral("[]");
        ++clearHistoryCalls;
    }
    Q_INVOKABLE QString aiThreadHistoryJson(const QString &postId) const
    {
        threadHistoryCalls.append(postId);
        return threadHistories.value(postId, QStringLiteral("[]"));
    }
    Q_INVOKABLE bool saveAiThreadHistoryJson(const QString &postId,
                                             const QString &jsonText)
    {
        threadHistories.insert(postId, jsonText);
        savedThreadHistoryJsons.append(postId + QLatin1Char('|') + jsonText);
        ++saveThreadHistoryCalls;
        return true;
    }
    Q_INVOKABLE void clearAiThreadHistory(const QString &postId)
    {
        threadHistories.remove(postId);
        clearedThreadHistoryPosts.append(postId);
    }
    Q_INVOKABLE QString aiConversationExcerpt(const QString &pk,
                                              int maxMessages)
    {
        excerptCalls.append(pk);
        if (maxMessages <= 0)
            return QString();
        return excerptToReturn;
    }
    Q_INVOKABLE QVariantList aiConversationMessages(const QString &pk,
                                                    int maxMessages)
    {
        Q_UNUSED(maxMessages);
        messageListCalls.append(pk);
        QVariantList out;
        out.append(QVariantMap{
            {QStringLiteral("index"), 0},
            {QStringLiteral("outgoing"), false},
            {QStringLiteral("sender"), QStringLiteral("Alice")},
            {QStringLiteral("text"), QStringLiteral("first local message")},
            {QStringLiteral("timestamp"), QStringLiteral("10:00")}});
        out.append(QVariantMap{
            {QStringLiteral("index"), 1},
            {QStringLiteral("outgoing"), true},
            {QStringLiteral("sender"), QStringLiteral("You")},
            {QStringLiteral("text"), QStringLiteral("second local message")},
            {QStringLiteral("timestamp"), QStringLiteral("10:01")}});
        out.append(QVariantMap{
            {QStringLiteral("index"), 2},
            {QStringLiteral("outgoing"), false},
            {QStringLiteral("sender"), QStringLiteral("Alice")},
            {QStringLiteral("text"), QStringLiteral("third local message")},
            {QStringLiteral("timestamp"), QStringLiteral("10:02")}});
        return out;
    }
    Q_INVOKABLE QString aiSelectedMessagesExcerpt(const QString &pk,
                                                  const QVariantList &indices)
    {
        selectedMessageCalls.append(pk);
        lastSelectedIndices.clear();
        for (const QVariant &v : indices)
            lastSelectedIndices.append(v.toInt());
        if (lastSelectedIndices.isEmpty())
            return QString();
        return QStringLiteral(
            "Conversation with Alice (selected messages):\n"
            "[10:00] Alice: first local message\n"
            "[10:01] You: second local message");
    }
    Q_INVOKABLE QString aiContactContext(const QString &pk)
    {
        contactContextCalls.append(pk);
        return QStringLiteral("Contact: Alice\nPublic key: ") + pk +
               QStringLiteral("\nRelation: Contact");
    }
    Q_INVOKABLE QVariantList aiInsertTargets() const
    {
        return insertTargets;
    }

    void emitAiDelta(int id, const QString &text) { emit aiDelta(id, text); }
    void emitAiDone(int id, const QString &text, const QString &model)
    {
        emit aiDone(id, text, model);
    }
    void emitAiError(int id, const QString &message)
    {
        emit aiError(id, message);
    }

    QString alicePk;
    QString currentPeerPk_;
    QString currentPeerName_;
    bool currentPeerIsContact_ = true;
    bool aiReady_ = true;
    bool aiAllowRemote_ = false;
    QString chatHistoryJson_ = QStringLiteral("[]");
    QString excerptToReturn = QStringLiteral(
        "Conversation with Alice:\nAlice: hello from local history");
    QVariantList insertTargets;

    QString lastTask;
    QString lastPostId;
    QString lastQuestion;
    QString lastChatMessagesJson;
    QString lastChatContext;
    QString lastThreadPostId;
    QString lastThreadMessagesJson;
    bool lastTaskIncludeAttachments = false;
    bool lastThreadIncludeAttachments = false;
    QMap<QString, QString> threadHistories;
    mutable QStringList threadHistoryCalls;
    QStringList savedThreadHistoryJsons;
    QStringList clearedThreadHistoryPosts;
    int lastTaskRequestId = 0;
    int lastChatRequestId = 0;
    int lastThreadRequestId = 0;
    int requestCounter = 0;
    int saveHistoryCalls = 0;
    int clearHistoryCalls = 0;
    int saveThreadHistoryCalls = 0;
    QStringList toastMessages;
    QStringList toasts;
    QStringList copied;
    QStringList selectedCalls;
    QStringList sentMessages;
    QVector<bool> sentWithMedia;
    QVector<int> cancelCalls;
    QStringList savedHistoryJsons;
    QStringList excerptCalls;
    QStringList messageListCalls;
    QStringList selectedMessageCalls;
    QStringList contactContextCalls;
    QVector<int> lastSelectedIndices;
    QString selectedExcerpt = QStringLiteral(
        "Conversation with Alice (selected messages):\n"
        "[10:00] Alice: first local message\n"
        "[10:01] You: second local message");
    QString contactContextText = QStringLiteral(
        "Contact: Alice\nPublic key: ") + QString(64, QLatin1Char('a')) +
        QStringLiteral("\nRelation: Contact");

signals:
    void currentPeerChanged();
    void aiConfigChanged();
    void aiHistoryChanged();
    void conversationReset();
    void mediaFilePicked(const QString &purpose, const QString &path,
                         const QString &name);
    void mediaPickFailed(const QString &purpose, const QString &error);
    void aiDelta(int requestId, const QString &text);
    void aiDone(int requestId, const QString &text, const QString &model);
    void aiError(int requestId, const QString &message);
    void aiCancelled(int requestId);
};

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    Theme theme;
    MockApp mock;
    mock.chatHistoryJson_ = QStringLiteral(
        "[{\"role\":\"user\",\"content\":\"saved question\"},"
        "{\"role\":\"assistant\",\"content\":\"saved answer\"}]");
    ContactModel contacts;
    ConversationModel conversation;

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("app"), &mock);
    engine.rootContext()->setContextProperty(QStringLiteral("conversations"), &contacts);
    engine.rootContext()->setContextProperty(QStringLiteral("conversation"), &conversation);
    engine.load(QUrl::fromLocalFile(QStringLiteral(PEERIA_TEST_HARNESS_QML)));
    check(!engine.rootObjects().isEmpty(), "desktop AI QML harness loads");
    if (engine.rootObjects().isEmpty())
        return 1;
    QObject *root = engine.rootObjects().first();
    QObject *page = root->findChild<QObject *>(QStringLiteral("testMessagesPage"));
    QObject *dialog =
        root->findChild<QObject *>(QStringLiteral("testAiDraftDialog"));
    QObject *threadDialog =
        root->findChild<QObject *>(QStringLiteral("testAiThreadDialog"));
    check(page != nullptr, "MessagesPage instantiated");
    check(dialog != nullptr, "AiDraftDialog instantiated");
    check(threadDialog != nullptr, "AiThreadDialog instantiated");
    if (!page || !dialog || !threadDialog)
        return 1;

    // --- AiDraftDialog streaming / error / stop / ask / draft reply ---
    evalQml(dialog, QStringLiteral("openFor('summarize_post', 'post-1', '')"));
    check(mock.lastTask == QStringLiteral("summarize_post") &&
              mock.lastPostId == QStringLiteral("post-1"),
          "AiDraftDialog starts requested post task");
    const int summarizeId = dialog->property("requestId").toInt();
    check(summarizeId > 0 && dialog->property("busy").toBool(),
          "AiDraftDialog marks request busy with request id");
    mock.emitAiDelta(summarizeId, QStringLiteral("Hello "));
    check(dialog->property("output").toString() == QStringLiteral("Hello "),
          "AiDraftDialog streams delta output");
    mock.emitAiDelta(summarizeId, QStringLiteral("world"));
    mock.emitAiDone(summarizeId, QStringLiteral("Hello world"),
                    QStringLiteral("mock-stream"));
    check(!dialog->property("busy").toBool() &&
              dialog->property("output").toString() ==
                  QStringLiteral("Hello world") &&
              dialog->property("modelName").toString() ==
                  QStringLiteral("mock-stream"),
          "AiDraftDialog shows completed draft and model");
    QObject *draftOutput =
        dialog->findChild<QObject *>(QStringLiteral("aiDraftOutput"));
    check(draftOutput && draftOutput->property("text").toString() ==
                             QStringLiteral("Hello world"),
          "AiDraftDialog output area renders draft text");

    evalQml(dialog, QStringLiteral("openFor('draft_reply', 'post-1', '')"));
    const int draftId = dialog->property("requestId").toInt();
    mock.emitAiDone(draftId, QStringLiteral("Draft reply text"),
                    QStringLiteral("mock-stream"));
    QObject *useButton =
        dialog->findChild<QObject *>(QStringLiteral("aiDraftUseCommentButton"));
    check(useButton && useButton->property("visible").toBool(),
          "AiDraftDialog shows Use as comment draft for draft_reply");
    QSignalSpy draftSpy(dialog, SIGNAL(useAsCommentDraft(QString)));
    evalQml(useButton, QStringLiteral("clicked()"));
    check(draftSpy.count() == 1 &&
              draftSpy.at(0).at(0).toString() ==
                  QStringLiteral("Draft reply text"),
          "Use as comment draft emits reviewed text only");
    QObject *draftAttachmentsToggle =
        dialog->findChild<QObject *>(
            QStringLiteral("aiDraftIncludeAttachmentsToggle"));
    check(draftAttachmentsToggle != nullptr &&
              draftAttachmentsToggle->property("visible").toBool() &&
              !dialog->property("includeAttachmentMetadata").toBool() &&
              !mock.lastTaskIncludeAttachments,
          "AiDraftDialog exposes opt-in comment attachment metadata defaulting off");
    evalQml(dialog, QStringLiteral("includeAttachmentMetadata = true"));
    evalQml(dialog, QStringLiteral("run()"));
    check(mock.lastTaskIncludeAttachments,
          "AiDraftDialog regenerate passes opt-in attachment metadata flag");

    evalQml(dialog, QStringLiteral("openFor('review_post', 'post-1', '')"));
    const int reviewId = dialog->property("requestId").toInt();
    QObject *stopButton =
        dialog->findChild<QObject *>(QStringLiteral("aiDraftStopButton"));
    check(stopButton && stopButton->property("visible").toBool(),
          "AiDraftDialog shows Stop while streaming");
    const int cancelsBefore = mock.cancelCalls.size();
    evalQml(stopButton, QStringLiteral("clicked()"));
    check(mock.cancelCalls.size() == cancelsBefore + 1 &&
              mock.cancelCalls.last() == reviewId &&
              !dialog->property("busy").toBool(),
          "Stop cancels the active AI draft request");

    evalQml(dialog, QStringLiteral("openFor('ask_post', 'post-1', '')"));
    check(!dialog->property("busy").toBool() &&
              dialog->property("output").toString().contains(
                  QStringLiteral("Enter a question")),
          "Ask mode waits for a question before calling provider");
    QObject *askField =
        dialog->findChild<QObject *>(QStringLiteral("aiDraftAskField"));
    check(askField != nullptr, "Ask question field exists");
    if (askField)
        askField->setProperty("text", QStringLiteral("Why local?"));
    evalQml(dialog, QStringLiteral("run()"));
    check(mock.lastTask == QStringLiteral("ask_post") &&
              mock.lastQuestion == QStringLiteral("Why local?"),
          "Ask mode sends explicit question");
    const int askId = dialog->property("requestId").toInt();
    mock.emitAiError(askId, QStringLiteral("backend down"));
    check(dialog->property("failed").toBool() &&
              dialog->property("output").toString().contains(
                  QStringLiteral("backend down")) &&
              !dialog->property("busy").toBool(),
          "AiDraftDialog displays provider error");

    // --- AiThreadDialog: per-post local conversation + draft-only insertion ---
    mock.threadHistories.insert(
        QStringLiteral("post-1"),
        QStringLiteral(
            "[{\"role\":\"user\",\"content\":\"saved thread question\"},"
            "{\"role\":\"assistant\",\"content\":\"saved thread answer\"}]"));
    evalQml(threadDialog, QStringLiteral("openFor('post-1')"));
    check(threadDialog->property("postId").toString() ==
              QStringLiteral("post-1") &&
              threadDialog->property("history").toList().size() == 2 &&
              threadDialog->property("rows").toList().size() == 2 &&
              !mock.threadHistoryCalls.isEmpty() &&
              mock.threadHistoryCalls.last() == QStringLiteral("post-1"),
          "AiThreadDialog loads local per-post history on open");
    QObject *attachmentsToggle =
        threadDialog->findChild<QObject *>(
            QStringLiteral("aiThreadIncludeAttachmentsToggle"));
    check(attachmentsToggle != nullptr &&
              !threadDialog->property("includeAttachmentMetadata").toBool(),
          "AiThreadDialog exposes an explicit opt-in attachment metadata toggle defaulting off");
    check(!threadDialog->property("includeAttachmentMetadata").toBool(),
          "AI thread attachment metadata opt-in defaults off on open");
    evalQml(threadDialog, QStringLiteral(
        "includeAttachmentMetadata = true"));
    QObject *threadInput =
        threadDialog->findChild<QObject *>(QStringLiteral("aiThreadInput"));
    check(threadInput != nullptr && threadInput->property("enabled").toBool(),
          "AI thread input enabled when AI is ready");
    if (threadInput)
        threadInput->setProperty("text", QStringLiteral("Follow-up question"));
    evalQml(threadDialog, QStringLiteral("sendMessage()"));
    check(threadDialog->property("busy").toBool() &&
              mock.lastThreadPostId == QStringLiteral("post-1") &&
              threadDialog->property("requestId").toInt() ==
                  mock.lastThreadRequestId,
          "AI thread send starts per-post request");
    {
        const QJsonArray arr = QJsonDocument::fromJson(
            mock.lastThreadMessagesJson.toUtf8()).array();
        check(arr.size() == 3 &&
                  arr.at(0).toObject().value("content").toString() ==
                      "saved thread question" &&
                  arr.at(arr.size() - 1).toObject().value("role").toString() ==
                      "user" &&
                  arr.at(arr.size() - 1).toObject().value("content").toString() ==
                      "Follow-up question" &&
                  mock.lastThreadIncludeAttachments,
              "AI thread send includes local per-post history and opt-in attachment metadata flag");
    }
    check(threadInput && threadInput->property("text").toString().isEmpty(),
          "AI thread input clears after request starts");
    const int threadId = threadDialog->property("requestId").toInt();
    mock.emitAiDelta(threadId, QStringLiteral("Thread "));
    mock.emitAiDelta(threadId, QStringLiteral("reply"));
    check(threadDialog->property("streamingText").toString() ==
              QStringLiteral("Thread reply") &&
              threadDialog->property("rows").toList().size() == 4,
          "AI thread streams labeled draft response");
    mock.emitAiDone(threadId, QStringLiteral("Thread reply"),
                    QStringLiteral("mock-stream"));
    check(!threadDialog->property("busy").toBool() &&
              threadDialog->property("history").toList().size() == 4 &&
              threadDialog->property("history").toList().last().toMap()
                      .value("content").toString() ==
                  QStringLiteral("Thread reply") &&
              mock.saveThreadHistoryCalls >= 2 &&
              mock.savedThreadHistoryJsons.last().contains(
                  QStringLiteral("Thread reply")),
          "AI thread stores completed assistant reply device-locally per post");
    QSignalSpy threadDraftSpy(threadDialog,
                              SIGNAL(useAsCommentDraft(QString)));
    evalQml(threadDialog, QStringLiteral("useAsDraft(3)"));
    check(threadDraftSpy.count() == 1 &&
              threadDraftSpy.at(0).at(0).toString() ==
                  QStringLiteral("Thread reply"),
          "AI thread Use as comment draft emits reviewed text only");
    if (threadInput)
        threadInput->setProperty("text", QStringLiteral("Cancel question"));
    evalQml(threadDialog, QStringLiteral("sendMessage()"));
    const int cancelThreadId = threadDialog->property("requestId").toInt();
    mock.emitAiDelta(cancelThreadId, QStringLiteral("partial"));
    evalQml(threadDialog, QStringLiteral("cancelRequest()"));
    check(!threadDialog->property("busy").toBool() &&
              mock.cancelCalls.contains(cancelThreadId) &&
              threadDialog->property("history").toList().last().toMap()
                      .value("content").toString().contains(
                          QStringLiteral("[stopped]")),
          "AI thread stop cancels and keeps stopped partial draft");
    if (threadInput)
        threadInput->setProperty("text", QStringLiteral("Fail question"));
    evalQml(threadDialog, QStringLiteral("sendMessage()"));
    const int errorThreadId = threadDialog->property("requestId").toInt();
    mock.emitAiError(errorThreadId, QStringLiteral("thread provider offline"));
    check(!threadDialog->property("busy").toBool() &&
              threadDialog->property("failed").toBool() &&
              threadDialog->property("errorText").toString().contains(
                  QStringLiteral("thread provider offline")),
          "AI thread displays provider error without posting anything");
    const int clearsThreadBefore = mock.clearedThreadHistoryPosts.size();
    evalQml(threadDialog, QStringLiteral("clearHistory()"));
    check(mock.clearedThreadHistoryPosts.size() == clearsThreadBefore + 1 &&
              mock.clearedThreadHistoryPosts.last() ==
                  QStringLiteral("post-1") &&
              threadDialog->property("history").toList().isEmpty(),
          "AI thread clear removes only that post's local history");
    evalQml(threadDialog, QStringLiteral("close()"));

    // --- MessagesPage historical load + AI chat streaming / persist ---
    QObject *activePage = page;
    check(activePage->property("aiChatRows").toList().size() == 2 &&
              activePage->property("aiLastReply").toString() ==
                  QStringLiteral("saved answer"),
          "MessagesPage loads local AI history and last reply");

    evalQml(activePage, QStringLiteral("openAiChat()"));
    check(activePage->property("aiChatSelected").toBool(),
          "AI Assistant pinned row opens AI chat");
    QObject *aiChatInput =
        activePage->findChild<QObject *>(QStringLiteral("aiChatInput"));
    check(aiChatInput != nullptr && aiChatInput->property("enabled").toBool(),
          "AI chat input enabled when AI is ready");
    if (aiChatInput)
        aiChatInput->setProperty("text", QStringLiteral("Hello AI"));
    evalQml(activePage, QStringLiteral("sendAiChat()"));
    check(activePage->property("aiChatBusy").toBool(),
          "AI chat send starts busy request");
    {
        QJsonDocument doc = QJsonDocument::fromJson(
            mock.lastChatMessagesJson.toUtf8());
        QJsonArray arr = doc.array();
        check(arr.size() == 3 &&
                  arr.at(arr.size() - 1).toObject().value("role").toString() == "user" &&
                  arr.at(arr.size() - 1).toObject().value("content").toString() ==
                      "Hello AI",
              "AI chat sends browser-local history including new user message");
        check(mock.lastChatContext.isEmpty(),
              "AI chat sends no context unless user explicitly attaches it");
    }
    check(aiChatInput && aiChatInput->property("text").toString().isEmpty(),
          "AI chat clears input after request starts");
    const int chatId = activePage->property("aiChatRequestId").toInt();
    mock.emitAiDelta(chatId, QStringLiteral("Hello "));
    mock.emitAiDelta(chatId, QStringLiteral("from AI"));
    check(activePage->property("aiChatStreamingText").toString() ==
              QStringLiteral("Hello from AI"),
          "AI chat streams delta text");
    mock.emitAiDone(chatId, QStringLiteral("Hello from AI"),
                    QStringLiteral("mock-stream"));
    check(!activePage->property("aiChatBusy").toBool() &&
              activePage->property("aiLastReply").toString() ==
                  QStringLiteral("Hello from AI"),
          "AI chat stores completed assistant reply");
    {
        const QString saved = mock.savedHistoryJsons.isEmpty()
                                  ? QString()
                                  : mock.savedHistoryJsons.last();
        QJsonArray arr = QJsonDocument::fromJson(saved.toUtf8()).array();
        check(!arr.isEmpty() &&
                  arr.at(arr.size() - 1).toObject().value("content").toString() ==
                      "Hello from AI",
              "AI chat persists local history through device-local store");
    }

    // Explicit conversation attachment is sent only after user action.
    evalQml(activePage, QStringLiteral("attachAiConversation()"));
    check(activePage->property("aiContextText").toString() ==
              mock.excerptToReturn &&
              activePage->property("aiContextLabel").toString() ==
                  QStringLiteral("conversation with Alice"),
          "Attach conversation exposes explicit AI chat context");
    if (aiChatInput)
        aiChatInput->setProperty("text", QStringLiteral("With context"));
    evalQml(activePage, QStringLiteral("sendAiChat()"));
    check(mock.lastChatContext == mock.excerptToReturn,
          "Explicit attached conversation context is sent with AI chat");
    const int contextId = activePage->property("aiChatRequestId").toInt();
    mock.emitAiDone(contextId, QStringLiteral("Context answer"),
                    QStringLiteral("mock-stream"));
    evalQml(activePage, QStringLiteral("clearAiContext()"));
    check(activePage->property("aiContextText").toString().isEmpty(),
          "AI chat context can be removed explicitly");

    // Explicit selected-message picker attaches only chosen messages.
    QObject *contextDialog =
        activePage->findChild<QObject *>(QStringLiteral("aiContextDialog"));
    check(contextDialog != nullptr, "AI message context dialog is available");
    if (contextDialog) {
        evalQml(contextDialog, QStringLiteral("openFor('") + mock.alicePk +
                                    QStringLiteral("', 'Alice')"));
        check(contextDialog->property("messages").toList().size() == 3 &&
                  contextDialog->property("selectedCount").toInt() == 0,
              "AI message context picker loads local messages unselected");
        evalQml(contextDialog, QStringLiteral("selectedMap = {'0': true, '2': true}"));
        QObject *attachSelectedButton = contextDialog->findChild<QObject *>(
            QStringLiteral("aiContextAttachButton"));
        check(attachSelectedButton &&
                  attachSelectedButton->property("enabled").toBool(),
              "Attach selected enables when messages are checked");
        evalQml(attachSelectedButton, QStringLiteral("clicked()"));
        check(mock.lastSelectedIndices.size() == 2 &&
                  mock.lastSelectedIndices.at(0) == 0 &&
                  mock.lastSelectedIndices.at(1) == 2 &&
                  activePage->property("aiContextText").toString().contains(
                      QStringLiteral("selected messages")) &&
                  activePage->property("aiContextLabel").toString() ==
                      QStringLiteral("conversation with Alice (2 selected messages)"),
              "Selected messages become explicit AI context with count label");
        if (aiChatInput)
            aiChatInput->setProperty("text", QStringLiteral("Selected context"));
        evalQml(activePage, QStringLiteral("sendAiChat()"));
        check(mock.lastChatContext.contains(
                  QStringLiteral("first local message")) &&
                  mock.lastChatContext.contains(
                      QStringLiteral("second local message")),
              "Selected-message context is sent with AI chat");
        const int selectedId = activePage->property("aiChatRequestId").toInt();
        mock.emitAiDone(selectedId, QStringLiteral("Selected answer"),
                        QStringLiteral("mock-stream"));
        evalQml(activePage, QStringLiteral("clearAiContext()"));
    }

    // Explicit contact attachment includes only name, public key and relation.
    evalQml(activePage, QStringLiteral("attachAiContact()"));
    check(!mock.contactContextCalls.isEmpty() &&
              activePage->property("aiContextText").toString().startsWith(
                  QStringLiteral("Contact: Alice\nPublic key: ")) &&
              activePage->property("aiContextLabel").toString() ==
                  QStringLiteral("contact Alice"),
          "Attach contact exposes explicit contact context");
    if (aiChatInput)
        aiChatInput->setProperty("text", QStringLiteral("Contact context"));
    evalQml(activePage, QStringLiteral("sendAiChat()"));
    check(mock.lastChatContext.startsWith(
              QStringLiteral("Contact: Alice\nPublic key: ")),
          "Explicit contact context is sent with AI chat");
    const int contactId = activePage->property("aiChatRequestId").toInt();
    mock.emitAiDone(contactId, QStringLiteral("Contact answer"),
                    QStringLiteral("mock-stream"));
    evalQml(activePage, QStringLiteral("clearAiContext()"));

    // Inserting last reply fills the composer only; Send is not pressed.
    evalQml(activePage, QStringLiteral("insertLastAiReply()"));
    check(!activePage->property("aiChatSelected").toBool() &&
              !mock.selectedCalls.isEmpty() &&
              mock.selectedCalls.last() == mock.alicePk,
          "Insert last reply switches to selected conversation");
    check(waitFor([&]() {
              QObject *msgInput = activePage->findChild<QObject *>(
                  QStringLiteral("messageInput"));
              return msgInput &&
                     msgInput->property("text").toString() ==
                         QStringLiteral("Contact answer");
          }),
          "Insert last reply fills conversation composer for review");
    check(activePage->property("aiLastReply").toString() ==
              QStringLiteral("Contact answer"),
          "Last assistant reply tracks latest context-aware answer");
    check(mock.sentMessages.isEmpty() && mock.sentWithMedia.isEmpty(),
          "Insert last reply never sends the message automatically");
    QObject *sendButton = activePage->findChild<QObject *>(
        QStringLiteral("messageSendButton"));
    check(sendButton && sendButton->property("enabled").toBool(),
          "Send button becomes available for user confirmation");
    check(mock.toasts.join(QStringLiteral(" ")).contains(
              QStringLiteral("review and press Send")),
          "Insert last reply shows review-before-send confirmation");

    // Cancel partial chat and error handling.
    evalQml(activePage, QStringLiteral("openAiChat()"));
    if (aiChatInput)
        aiChatInput->setProperty("text", QStringLiteral("Cancel me"));
    evalQml(activePage, QStringLiteral("sendAiChat()"));
    const int cancelChatId = activePage->property("aiChatRequestId").toInt();
    mock.emitAiDelta(cancelChatId, QStringLiteral("partial"));
    evalQml(activePage, QStringLiteral("cancelAiChat()"));
    check(!activePage->property("aiChatBusy").toBool() &&
              activePage->property("aiLastReply").toString().contains(
                  QStringLiteral("[stopped]")),
          "Cancelling AI chat keeps stopped partial draft");
    if (aiChatInput)
        aiChatInput->setProperty("text", QStringLiteral("Fail me"));
    evalQml(activePage, QStringLiteral("sendAiChat()"));
    const int errorChatId = activePage->property("aiChatRequestId").toInt();
    mock.emitAiError(errorChatId, QStringLiteral("provider offline"));
    check(!activePage->property("aiChatBusy").toBool() &&
              activePage->property("aiChatHistory").toList().last()
                      .toMap().value("content").toString()
                      .contains(QStringLiteral("provider offline")),
          "AI chat appends labeled error on provider failure");

    const int clearsBefore = mock.clearHistoryCalls;
    evalQml(activePage, QStringLiteral("clearAiChat()"));
    check(mock.clearHistoryCalls == clearsBefore + 1 &&
              activePage->property("aiChatRows").toList().isEmpty(),
          "Clear AI chat removes local history");

    mock.setAiReady(false);
    check(!aiChatInput->property("enabled").toBool() &&
              threadInput && !threadInput->property("enabled").toBool(),
          "AI chat and thread inputs disable when AI assistance is not ready");

    if (g_failures != 0) {
        std::fprintf(stderr, "%d desktop AI UI checks failed\n", g_failures);
        return 1;
    }
    std::printf("All desktop AI UI checks passed\n");
    return 0;
}

#include "test_ai_desktop_ui.moc"
