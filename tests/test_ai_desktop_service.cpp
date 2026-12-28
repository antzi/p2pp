#include "ai_service.h"
#include "ai_assist.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <memory>
#include <sys/stat.h>

namespace ai = peeria::ai;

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

static bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 6000)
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

static int fileMode(const QString &path)
{
#ifdef Q_OS_UNIX
    struct stat sb {};
    if (::stat(QFile::encodeName(path).constData(), &sb) != 0)
        return -1;
    return sb.st_mode & 0777;
#else
    Q_UNUSED(path);
    return 0600;
#endif
}

class MockProvider : public QObject {
public:
    struct Request {
        QString path;
        QString auth;
        QString relayToken;
        QJsonObject body;
    };

    explicit MockProvider(QObject *parent = nullptr) : QObject(parent)
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = server.nextPendingConnection())
                attach(sock);
        });
    }

    quint16 port() const { return server.serverPort(); }
    QList<Request> requests;

private:
    void attach(QTcpSocket *sock)
    {
        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);
        connect(sock, &QTcpSocket::readyRead, this,
                [this, sock, buffer, handled]() {
                    buffer->append(sock->readAll());
                    if (*handled)
                        return;
                    const int headerEnd = buffer->indexOf("\r\n\r\n");
                    if (headerEnd < 0)
                        return;
                    const QByteArray headers = buffer->left(headerEnd);
                    int contentLength = 0;
                    QString path;
                    QString auth;
                    QString relayToken;
                    const QList<QByteArray> lines = headers.split('\n');
                    if (!lines.isEmpty()) {
                        const QList<QByteArray> parts = lines.at(0).trimmed().split(' ');
                        if (parts.size() >= 2)
                            path = QString::fromLatin1(parts.at(1));
                    }
                    for (const QByteArray &rawLine : lines) {
                        const QByteArray line = rawLine.trimmed();
                        const int colon = line.indexOf(':');
                        if (colon <= 0)
                            continue;
                        const QByteArray key = line.left(colon).trimmed().toLower();
                        const QByteArray value = line.mid(colon + 1).trimmed();
                        if (key == "content-length")
                            contentLength = value.toInt();
                        else if (key == "authorization")
                            auth = QString::fromLatin1(value);
                        else if (key == "x-peeria-token")
                            relayToken = QString::fromLatin1(value);
                    }
                    if (buffer->size() < headerEnd + 4 + contentLength)
                        return;
                    *handled = true;
                    const QByteArray body =
                        buffer->mid(headerEnd + 4, contentLength);
                    const QJsonObject obj =
                        QJsonDocument::fromJson(body).object();
                    requests.append({path, auth, relayToken, obj});
                    respond(sock, obj, path);
                });
        connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
    }

    static void writeHeaders(QTcpSocket *sock, int status,
                             const QByteArray &reason,
                             const QByteArray &contentType)
    {
        QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + " " +
                         reason + "\r\n";
        out += "Content-Type: " + contentType + "\r\n";
        out += "Connection: close\r\n\r\n";
        sock->write(out);
        sock->flush();
    }

    static void writeJson(QTcpSocket *sock, int status,
                          const QByteArray &reason, const QJsonObject &obj)
    {
        const QByteArray body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + " " +
                         reason + "\r\n";
        out += "Content-Type: application/json\r\n";
        out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        out += "Connection: close\r\n\r\n";
        out += body;
        sock->write(out);
        sock->flush();
        sock->disconnectFromHost();
    }

    void respond(QTcpSocket *sock, const QJsonObject &obj,
                 const QString &path)
    {
        QPointer<QTcpSocket> guard(sock);
        const QString model = obj.value(QStringLiteral("model")).toString();
        if (path == QStringLiteral("/api/ai/relay")) {
            writeHeaders(sock, 200, "OK", "text/event-stream");
            sock->write("event: delta\n"
                        "data: {\"text\":\"Relay hello \"}\n\n");
            sock->write("event: delta\n"
                        "data: {\"model\":\"relay-model\",\"text\":\"world\"}\n\n");
            sock->write("event: done\n"
                        "data: {\"model\":\"relay-model\",\"task\":\"relay\","
                        "\"label\":\"AI-generated draft\"}\n\n");
            sock->flush();
            sock->disconnectFromHost();
            return;
        }
        if (model == QStringLiteral("stream-model")) {
            writeHeaders(sock, 200, "OK", "text/event-stream");
            QTimer::singleShot(0, sock, [guard]() {
                if (guard)
                    guard->write("data: {\"model\":\"mock-stream\","
                                 "\"choices\":[{\"delta\":{\"content\":\"Hello \"}}]}\n\n");
            });
            QTimer::singleShot(25, sock, [guard]() {
                if (guard)
                    guard->write("data: {\"model\":\"mock-stream\","
                                 "\"choices\":[{\"delta\":{\"content\":\"world\"}}]}\n\n");
            });
            QTimer::singleShot(50, sock, [guard]() {
                if (!guard)
                    return;
                guard->write("data: [DONE]\n\n");
                guard->flush();
                guard->disconnectFromHost();
            });
        } else if (model == QStringLiteral("json-model")) {
            QJsonObject msg;
            msg.insert(QStringLiteral("role"), QStringLiteral("assistant"));
            msg.insert(QStringLiteral("content"),
                       QStringLiteral("JSON fallback answer"));
            QJsonObject choice;
            choice.insert(QStringLiteral("message"), msg);
            QJsonArray choices;
            choices.append(choice);
            QJsonObject root;
            root.insert(QStringLiteral("model"), QStringLiteral("mock-json"));
            root.insert(QStringLiteral("choices"), choices);
            writeJson(sock, 200, "OK", root);
        } else if (model == QStringLiteral("error-model")) {
            QJsonObject err;
            err.insert(QStringLiteral("message"),
                       QStringLiteral("provider rejected sk-test-secret-123"));
            QJsonObject root;
            root.insert(QStringLiteral("error"), err);
            writeJson(sock, 429, "Too Many Requests", root);
        } else if (model == QStringLiteral("empty-model")) {
            writeHeaders(sock, 200, "OK", "text/event-stream");
            sock->write("data: [DONE]\n\n");
            sock->flush();
            sock->disconnectFromHost();
        } else if (model == QStringLiteral("slow-model")) {
            writeHeaders(sock, 200, "OK", "text/event-stream");
            QTimer::singleShot(0, sock, [guard]() {
                if (guard) {
                    guard->write("data: {\"model\":\"mock-slow\","
                                 "\"choices\":[{\"delta\":{\"content\":\"first\"}}]}\n\n");
                    guard->flush();
                }
            });
            QTimer::singleShot(600, sock, [guard]() {
                if (!guard)
                    return;
                guard->write("data: {\"choices\":[{\"delta\":{\"content\":\"second\"}}]}\n\n"
                             "data: [DONE]\n\n");
                guard->flush();
                guard->disconnectFromHost();
            });
        } else if (model == QStringLiteral("timeout-model")) {
            writeHeaders(sock, 200, "OK", "text/event-stream");
            QTimer::singleShot(0, sock, [guard]() {
                if (guard) {
                    guard->write("data: {\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n");
                    guard->flush();
                }
            });
            QTimer::singleShot(1600, sock, [guard]() {
                if (!guard)
                    return;
                guard->write("data: [DONE]\n\n");
                guard->flush();
                guard->disconnectFromHost();
            });
        } else {
            QJsonObject msg;
            msg.insert(QStringLiteral("content"), QStringLiteral("default answer"));
            QJsonObject choice;
            choice.insert(QStringLiteral("message"), msg);
            QJsonArray choices;
            choices.append(choice);
            QJsonObject root;
            root.insert(QStringLiteral("model"), model);
            root.insert(QStringLiteral("choices"), choices);
            writeJson(sock, 200, "OK", root);
        }
    }

    QTcpServer server;
};

static ai::AiPrompt simplePrompt()
{
    ai::AiPromptInput input;
    input.task = ai::AiTask::SummarizePost;
    input.post_text = "UNIQUE_POST_TEXT about local AI";
    ai::AiConfig config = ai::defaultAiConfig();
    config.enabled = true;
    config.endpoint = "http://127.0.0.1/v1";
    config.model = "stream-model";
    ai::AiPrompt prompt;
    std::string err;
    if (!ai::buildAiPrompt(input, config, prompt, err))
        return ai::AiPrompt();
    return prompt;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString secret = QStringLiteral("sk-test-secret-123");
    MockProvider provider;
    check(provider.port() != 0, "mock provider listens on localhost");
    const QString endpoint = QStringLiteral("http://127.0.0.1:%1/v1")
                                 .arg(provider.port());

    QTemporaryDir dir;
    check(dir.isValid(), "temporary data dir created");
    AiService svc(dir.path());
    QString err;
    check(!svc.enabled() && !svc.ready() && !svc.hasApiKey(),
          "AI service defaults off without provider key");
    QVariantMap status = svc.status();
    check(!status.contains(QStringLiteral("api_key")) &&
              !status.value(QStringLiteral("has_api_key")).toBool(),
          "AI status map never contains api_key");

    check(!svc.saveConfig(true, false, QStringLiteral("http://example.com/v1"),
                          QStringLiteral("m"), QString(), false, 30000, 512,
                          12000, 20, err),
          "remote HTTP provider rejected without explicit consent");
    check(!svc.saveConfig(true, false, endpoint, QStringLiteral("stream-model"),
                          secret, false, 30000, 512, 12000, 20, 2.5, 1.0,
                          QString(), 20, err),
          "invalid AI temperature rejected by service");
    check(svc.saveConfig(true, false, endpoint, QStringLiteral("stream-model"),
                         secret, false, 30000, 512, 12000, 20, 0.65, 0.8,
                         QStringLiteral("DESKTOP_CUSTOM_INSTRUCTIONS"), 12,
                         err),
          "local provider config with options saved");
    check(svc.temperature() == 0.65 && svc.topP() == 0.8 &&
              svc.systemPrompt() ==
                  QStringLiteral("DESKTOP_CUSTOM_INSTRUCTIONS") &&
              svc.maxHistoryMessages() == 12,
          "AI provider options exposed by service");
    const QString configPath = dir.path() + QStringLiteral("/ai_config.json");
    check(fileMode(configPath) == 0600,
          "ai_config.json stored mode 0600");
    {
        QFile f(configPath);
        check(f.open(QIODevice::ReadOnly) &&
                  f.readAll().contains("api_key"),
              "storage config includes device-local API key");
    }
    status = svc.status();
    check(!status.contains(QStringLiteral("api_key")) &&
              status.value(QStringLiteral("has_api_key")).toBool() &&
              status.value(QStringLiteral("ready")).toBool() &&
              status.value(QStringLiteral("temperature")).toDouble() == 0.65 &&
              status.value(QStringLiteral("top_p")).toDouble() == 0.8 &&
              status.value(QStringLiteral("system_prompt")).toString() ==
                  QStringLiteral("DESKTOP_CUSTOM_INSTRUCTIONS") &&
              status.value(QStringLiteral("max_history_messages")).toInt() == 12,
          "safe status reports options/has_api_key/ready without key");
    {
        AiService reloaded(dir.path());
        check(reloaded.ready() && reloaded.hasApiKey(),
              "AI config reloads from device-local file");
    }

    ai::AiPrompt prompt = simplePrompt();
    check(!prompt.messages.empty(), "shared prompt builder produces messages");
    int requestId = 0;
    QStringList deltas;
    QString doneText;
    QString doneModel;
    QString errorText;
    bool gotDone = false;
    bool gotError = false;
    bool gotCancelled = false;
    QVector<QMetaObject::Connection> connections;
    auto armSignals = [&](AiService *target) {
        for (const auto &c : connections)
            QObject::disconnect(c);
        connections.clear();
        deltas.clear();
        doneText.clear();
        doneModel.clear();
        errorText.clear();
        gotDone = false;
        gotError = false;
        gotCancelled = false;
        connections.append(QObject::connect(
            target, &AiService::delta, [&](int id, const QString &text) {
                if (id == requestId)
                    deltas.append(text);
            }));
        connections.append(QObject::connect(
            target, &AiService::done,
            [&](int id, const QString &text, const QString &model) {
                if (id != requestId)
                    return;
                gotDone = true;
                doneText = text;
                doneModel = model;
            }));
        connections.append(QObject::connect(
            target, &AiService::error, [&](int id, const QString &message) {
                if (id != requestId)
                    return;
                gotError = true;
                errorText = message;
            }));
        connections.append(QObject::connect(
            target, &AiService::cancelled, [&](int id) {
                if (id == requestId)
                    gotCancelled = true;
            }));
    };

    armSignals(&svc);
    const int beforeRequests = provider.requests.size();
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "streaming AI prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }),
          "streaming AI prompt completes");
    check(gotDone && !gotError && doneText == QStringLiteral("Hello world") &&
              doneModel == QStringLiteral("mock-stream") &&
              deltas.join(QString()) == QStringLiteral("Hello world"),
          "SSE deltas and done text/model parsed");
    check(provider.requests.size() == beforeRequests + 1,
          "mock provider received AI request");
    if (provider.requests.size() > beforeRequests) {
        const MockProvider::Request &req =
            provider.requests.at(provider.requests.size() - 1);
        check(req.path == QStringLiteral("/v1/chat/completions"),
              "completion URL appends /chat/completions");
        check(req.auth == QStringLiteral("Bearer ") + secret,
              "Authorization header carries device-local API key");
        check(req.body.value(QStringLiteral("model")).toString() ==
                  QStringLiteral("stream-model") &&
                  req.body.value(QStringLiteral("stream")).toBool() &&
                  req.body.value(QStringLiteral("temperature")).toDouble() == 0.65 &&
                  req.body.value(QStringLiteral("top_p")).toDouble() == 0.8,
              "provider request uses selected model/stream/options");
        const QString bodyText = QString::fromUtf8(
            QJsonDocument(req.body).toJson(QJsonDocument::Compact));
        check(!bodyText.contains(secret),
              "API key is not present in provider request body");
    }
    check(!svc.active(), "active flag cleared after done");

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("json-model"),
                         QString(), false, 30000, 512, 12000, 20, err),
          "switching model keeps existing write-only API key");
    check(svc.hasApiKey(), "existing API key retained when blank key saved");
    armSignals(&svc);
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "JSON fallback prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }),
          "JSON fallback prompt completes");
    check(gotDone && doneText == QStringLiteral("JSON fallback answer") &&
              doneModel == QStringLiteral("mock-json") &&
              deltas.join(QString()) == QStringLiteral("JSON fallback answer"),
          "non-streaming JSON fallback parsed");

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("error-model"),
                         QString(), false, 30000, 512, 12000, 20, err),
          "error-model configured");
    armSignals(&svc);
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "error prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }),
          "error prompt completes");
    check(gotError && !gotDone &&
              errorText.contains(QStringLiteral("[redacted]")) &&
              !errorText.contains(secret),
          "HTTP provider error is surfaced with API key redacted");

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("empty-model"),
                         QString(), false, 30000, 512, 12000, 20, err),
          "empty-model configured");
    armSignals(&svc);
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "empty SSE prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }),
          "empty SSE prompt completes");
    check(gotError && errorText.contains(QStringLiteral("empty response")),
          "SSE stream with no content reports empty response");

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("slow-model"),
                         QString(), false, 30000, 512, 12000, 20, err),
          "slow-model configured");
    armSignals(&svc);
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "slow streaming prompt starts");
    check(waitFor([&]() { return !deltas.isEmpty(); }),
          "slow prompt emits first delta");
    check(svc.cancelRequest(requestId), "active AI request cancel accepted");
    check(gotCancelled && !gotDone && !svc.active(),
          "cancel emits cancelled and clears active request");

    {
        QTemporaryDir rateDir;
        AiService rateSvc(rateDir.path());
        check(rateSvc.saveConfig(true, false, endpoint,
                                 QStringLiteral("stream-model"), secret, false,
                                 30000, 512, 12000, 1, err),
              "rate-limited service configured");
        armSignals(&rateSvc);
        int firstId = 0;
        check(rateSvc.startPrompt(QStringLiteral("summarize_post"), prompt,
                                  firstId, err),
              "first request within rate limit starts");
        requestId = firstId;
        check(waitFor([&]() { return gotDone || gotError; }),
              "first rate-limit test request completes");
        int secondId = 0;
        check(!rateSvc.startPrompt(QStringLiteral("summarize_post"), prompt,
                                   secondId, err) &&
                  err.contains(QStringLiteral("rate limit")),
              "second request immediately is rejected by rate limit");
    }

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("timeout-model"),
                         QString(), false, 1000, 512, 12000, 20, err),
          "timeout-model configured with 1000 ms timeout");
    armSignals(&svc);
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId,
                          err),
          "timeout prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }, 4000),
          "timeout prompt completes");
    check(gotError && errorText.contains(QStringLiteral("timed out")) &&
              !gotDone && !svc.active(),
          "slow provider times out and clears active request");

    const QString historyPath =
        dir.path() + QStringLiteral("/ai_chat_history.json");
    check(!svc.saveChatHistoryJson(QStringLiteral("not-json"), err),
          "invalid AI chat history JSON rejected");
    check(svc.saveChatHistoryJson(
              QStringLiteral(
                  "[{\"role\":\"system\",\"content\":\"bad\"},"
                  "{\"role\":\"user\",\"content\":\"hello\"},"
                  "{\"role\":\"assistant\",\"content\":\"hi\"}]"),
              err),
          "valid AI chat history saved");
    check(fileMode(historyPath) == 0600,
          "AI chat history stored mode 0600");
    {
        const QJsonDocument doc = QJsonDocument::fromJson(
            svc.chatHistoryJson().toUtf8());
        const QJsonArray arr = doc.array();
        check(arr.size() == 2 &&
                  arr.at(0).toObject().value("role").toString() == "user" &&
                  arr.at(1).toObject().value("role").toString() == "assistant",
              "AI chat history filters non-user/assistant roles");
    }
    svc.clearChatHistory();
    check(svc.chatHistoryJson() == QStringLiteral("[]"),
          "cleared AI chat history returns empty array");

    const QString threadPath =
        dir.path() + QStringLiteral("/ai_thread_history.json");
    const QString postA = QString(64, QLatin1Char('a'));
    const QString postB = QString(64, QLatin1Char('b'));
    check(!svc.saveThreadHistoryJson(QStringLiteral("not-a-post"),
                                     QStringLiteral("[]"), err),
          "AI thread history rejects invalid post ID");
    check(!svc.saveThreadHistoryJson(postA, QStringLiteral("not-json"), err),
          "invalid AI thread history JSON rejected");
    check(svc.saveThreadHistoryJson(
              postA,
              QStringLiteral(
                  "[{\"role\":\"system\",\"content\":\"bad\"},"
                  "{\"role\":\"user\",\"content\":\"thread hello\"},"
                  "{\"role\":\"assistant\",\"content\":\"thread answer\"}]"),
              err),
          "valid per-post AI thread history saved");
    check(fileMode(threadPath) == 0600,
          "AI thread history stored mode 0600");
    {
        const QJsonDocument doc = QJsonDocument::fromJson(
            svc.threadHistoryJson(postA).toUtf8());
        const QJsonArray arr = doc.array();
        check(arr.size() == 2 &&
                  arr.at(0).toObject().value("role").toString() == "user" &&
                  arr.at(1).toObject().value("content").toString() ==
                      "thread answer",
              "AI thread history filters non-user/assistant roles");
    }
    check(svc.threadHistoryJson(postB) == QStringLiteral("[]"),
          "AI thread history is isolated per post");
    check(svc.saveThreadHistoryJson(
              postB,
              QStringLiteral(
                  "[{\"role\":\"user\",\"content\":\"other post question\"}]"),
              err),
          "second post AI thread history saved");
    svc.clearThreadHistory(postA);
    check(svc.threadHistoryJson(postA) == QStringLiteral("[]") &&
              svc.threadHistoryJson(postB).contains(
                  QStringLiteral("other post question")),
          "clearing one post AI thread history keeps other posts");
    svc.clearThreadHistory(postB);
    check(!QFile::exists(threadPath),
          "cleared last AI thread history removes device-local file");

    check(svc.setSyncEnabled(true, err) && svc.syncEnabled(),
          "AI cross-device sync opt-in enabled");
    {
        QFile cfgFile(configPath);
        check(fileMode(configPath) == 0600 &&
                  cfgFile.open(QIODevice::ReadOnly) &&
                  cfgFile.readAll().contains("\"sync_enabled\":true"),
              "AI sync flag stored in mode-0600 config");
    }
    check(!svc.status().contains(QStringLiteral("api_key")) &&
              svc.status().value(QStringLiteral("sync_enabled")).toBool() &&
              svc.hasApiKey(),
          "AI status exposes sync flag without API key");
    check(svc.saveChatHistoryJson(
              QStringLiteral(
                  "[{\"role\":\"user\",\"content\":\"local chat alpha\"},"
                  "{\"role\":\"assistant\",\"content\":\"local chat reply\"}]"),
              err) &&
              svc.saveThreadHistoryJson(
                  postA,
                  QStringLiteral(
                      "[{\"role\":\"user\",\"content\":\"local thread alpha\"}]"),
                  err),
          "local AI histories saved before sync export");
    const QString exported = svc.syncStateJson();
    {
        const QJsonObject obj =
            QJsonDocument::fromJson(exported.toUtf8()).object();
        check(obj.value(QStringLiteral("v")).toInt() == 1 &&
                  obj.value(QStringLiteral("config")).isObject() &&
                  obj.value(QStringLiteral("chat")).isObject() &&
                  obj.value(QStringLiteral("threads")).isObject() &&
                  exported.contains(QStringLiteral("local chat alpha")) &&
                  exported.contains(QStringLiteral("local thread alpha")) &&
                  exported.contains(QStringLiteral("DESKTOP_CUSTOM_INSTRUCTIONS")) &&
                  exported.contains(QStringLiteral("\"temperature\":0.65")) &&
                  !exported.contains(QStringLiteral("api_key")) &&
                  !exported.contains(QStringLiteral("sync_enabled")) &&
                  !exported.contains(secret),
              "AI sync state exports non-secret config/options and bounded histories without API key");
    }
    const qint64 future = QDateTime::currentSecsSinceEpoch() + 1000;
    QJsonObject remote;
    remote.insert(QStringLiteral("v"), 1);
    QJsonObject rcfg;
    rcfg.insert(QStringLiteral("updated_at"), static_cast<double>(future));
    rcfg.insert(QStringLiteral("enabled"), true);
    rcfg.insert(QStringLiteral("allow_remote"), false);
    rcfg.insert(QStringLiteral("endpoint"),
                QStringLiteral("http://127.0.0.1:9999/v1"));
    rcfg.insert(QStringLiteral("model"), QStringLiteral("synced-model"));
    rcfg.insert(QStringLiteral("temperature"), 1.1);
    rcfg.insert(QStringLiteral("top_p"), 0.75);
    rcfg.insert(QStringLiteral("system_prompt"),
                QStringLiteral("SYNCED_INSTRUCTIONS"));
    rcfg.insert(QStringLiteral("timeout_ms"), 12000);
    rcfg.insert(QStringLiteral("max_context_chars"), 3000);
    rcfg.insert(QStringLiteral("max_history_messages"), 7);
    rcfg.insert(QStringLiteral("max_output_tokens"), 99);
    rcfg.insert(QStringLiteral("max_requests_per_minute"), 5);
    remote.insert(QStringLiteral("config"), rcfg);
    QJsonObject um;
    um.insert(QStringLiteral("role"), QStringLiteral("user"));
    um.insert(QStringLiteral("content"), QStringLiteral("synced chat"));
    QJsonObject am;
    am.insert(QStringLiteral("role"), QStringLiteral("assistant"));
    am.insert(QStringLiteral("content"), QStringLiteral("synced answer"));
    QJsonArray syncedMsgs{um, am};
    QJsonObject rchat;
    rchat.insert(QStringLiteral("updated_at"), static_cast<double>(future));
    rchat.insert(QStringLiteral("messages"), syncedMsgs);
    remote.insert(QStringLiteral("chat"), rchat);
    QJsonObject rt;
    rt.insert(QStringLiteral("updated_at"), static_cast<double>(future));
    rt.insert(QStringLiteral("messages"), syncedMsgs);
    QJsonObject rthreads;
    rthreads.insert(postA, rt);
    remote.insert(QStringLiteral("threads"), rthreads);
    bool syncChanged = false;
    check(svc.applySyncStateJson(
              QJsonDocument(remote).toJson(QJsonDocument::Compact),
              syncChanged, err) &&
              syncChanged,
          "valid AI sync state applies remote config and histories");
    check(svc.model() == QStringLiteral("synced-model") &&
              svc.temperature() == 1.1 && svc.topP() == 0.75 &&
              svc.systemPrompt() == QStringLiteral("SYNCED_INSTRUCTIONS") &&
              svc.maxHistoryMessages() == 7 &&
              svc.timeoutMs() == 12000 &&
              svc.maxRequestsPerMinute() == 5 &&
              svc.hasApiKey() && svc.syncEnabled() &&
              svc.chatHistoryJson().contains(QStringLiteral("synced chat")) &&
              svc.threadHistoryJson(postA).contains(
                  QStringLiteral("synced answer")),
          "AI sync applies config/options/histories while preserving local key and sync opt-in");
    {
        QFile f(configPath);
        check(f.open(QIODevice::ReadOnly) &&
                  f.readAll().contains(secret.toUtf8()) &&
                  !svc.syncStateJson().contains(secret),
              "synced AI config keeps local API key out of sync state");
    }
    QJsonObject stale = remote;
    QJsonObject staleCfg = rcfg;
    staleCfg.insert(QStringLiteral("updated_at"),
                    static_cast<double>(future - 100));
    staleCfg.insert(QStringLiteral("model"), QStringLiteral("stale-model"));
    stale.insert(QStringLiteral("config"), staleCfg);
    QJsonObject staleChat = rchat;
    staleChat.insert(QStringLiteral("updated_at"),
                     static_cast<double>(future - 100));
    stale.insert(QStringLiteral("chat"), staleChat);
    syncChanged = true;
    check(svc.applySyncStateJson(
              QJsonDocument(stale).toJson(QJsonDocument::Compact),
              syncChanged, err) &&
              !syncChanged &&
              svc.model() == QStringLiteral("synced-model") &&
              svc.chatHistoryJson().contains(QStringLiteral("synced chat")),
          "stale AI sync state is ignored");
    QJsonObject cleared = remote;
    QJsonObject clearedChat = rchat;
    clearedChat.insert(QStringLiteral("updated_at"),
                       static_cast<double>(future + 10));
    clearedChat.insert(QStringLiteral("messages"), QJsonArray());
    cleared.insert(QStringLiteral("chat"), clearedChat);
    QJsonObject clearedThread;
    clearedThread.insert(QStringLiteral("updated_at"),
                         static_cast<double>(future + 10));
    clearedThread.insert(QStringLiteral("messages"), QJsonArray());
    QJsonObject clearedThreads;
    clearedThreads.insert(postA, clearedThread);
    cleared.insert(QStringLiteral("threads"), clearedThreads);
    check(svc.applySyncStateJson(
              QJsonDocument(cleared).toJson(QJsonDocument::Compact),
              syncChanged, err) &&
              syncChanged &&
              svc.chatHistoryJson() == QStringLiteral("[]") &&
              svc.threadHistoryJson(postA) == QStringLiteral("[]"),
          "newer AI sync clear tombstones clear local chat and thread history");

    check(svc.saveConfig(true, false, endpoint, QStringLiteral("stream-model"),
                         secret, false, 30000, 512, 12000, 600, err),
          "AI request rate limit raised for relay checks");
    check(svc.setUseRelay(true, err) && svc.useRelay(),
          "AI primary-server relay opt-in enabled");
    check(!svc.relayAvailable() && !svc.ready(),
          "AI relay is not ready until a primary server connection is configured");
    const QString relayBase =
        QStringLiteral("http://127.0.0.1:%1").arg(provider.port());
    svc.setRelayConnection(relayBase + QStringLiteral("/"), QStringLiteral("relay-token-123"));
    check(svc.relayAvailable() && svc.ready(),
          "AI relay becomes ready with linked primary server URL/token");
    check(svc.status().value(QStringLiteral("use_relay")).toBool() &&
              !svc.status().contains(QStringLiteral("api_key")),
          "AI relay status exposes use_relay without API key");
    armSignals(&svc);
    const int beforeRelayRequests = provider.requests.size();
    check(svc.startPrompt(QStringLiteral("summarize_post"), prompt, requestId, err),
          "AI relay prompt starts");
    check(waitFor([&]() { return gotDone || gotError; }),
          "AI relay prompt completes");
    check(gotDone && !gotError &&
              doneText == QStringLiteral("Relay hello world") &&
              doneModel == QStringLiteral("relay-model") &&
              deltas.join(QString()) == QStringLiteral("Relay hello world"),
          "AI relay parses Node SSE delta/done frames");
    check(provider.requests.size() == beforeRelayRequests + 1,
          "relay request reached primary server mock");
    if (provider.requests.size() > beforeRelayRequests) {
        const MockProvider::Request &relayReq =
            provider.requests.at(provider.requests.size() - 1);
        const QString bodyText = QString::fromUtf8(
            QJsonDocument(relayReq.body).toJson(QJsonDocument::Compact));
        const QJsonArray relayMsgs =
            relayReq.body.value(QStringLiteral("messages")).toArray();
        check(relayReq.path == QStringLiteral("/api/ai/relay") &&
                  relayReq.relayToken == QStringLiteral("relay-token-123") &&
                  relayReq.auth.isEmpty() &&
                  relayMsgs.size() == 2 &&
                  relayMsgs.at(0).toObject().value(QStringLiteral("role")).toString() ==
                      QStringLiteral("system") &&
                  relayMsgs.at(1).toObject().value(QStringLiteral("role")).toString() ==
                      QStringLiteral("user") &&
                  bodyText.contains(QStringLiteral("UNIQUE_POST_TEXT")) &&
                  bodyText.contains(QStringLiteral("never publish")) &&
                  !bodyText.contains(secret),
              "AI relay sends explicit prompt messages and primary token, never provider key");
    }
    {
        QTemporaryDir relayDir;
        AiService relayOnly(relayDir.path());
        check(relayOnly.setUseRelay(true, err) && relayOnly.useRelay(),
              "relay-only AI config accepts opt-in before provider setup");
        check(relayOnly.saveConfig(true, false, QString(), QString(), QString(),
                                   false, 30000, 512, 12000, 20, 0.2, 1.0,
                                   QString(), 20, err) &&
                  !relayOnly.ready(),
              "relay-only AI saves without local endpoint/model and waits for primary");
        int relayOnlyId = 0;
        check(!relayOnly.startPrompt(QStringLiteral("summarize_post"), prompt,
                                     relayOnlyId, err) &&
                  err.contains(QStringLiteral("relay")),
              "relay-only request rejected until primary connection exists");
        relayOnly.setRelayConnection(relayBase,
                                     QStringLiteral("relay-token-456"));
        check(relayOnly.ready(), "relay-only AI ready once primary is linked");
        check(!relayOnly.setUseRelay(false, err) &&
                  err.contains(QStringLiteral("required")),
              "disabling relay without a local provider endpoint/model is rejected");
        armSignals(&relayOnly);
        check(relayOnly.startPrompt(QStringLiteral("summarize_post"), prompt,
                                    requestId, err),
              "relay-only AI prompt starts through primary");
        check(waitFor([&]() { return gotDone || gotError; }),
              "relay-only AI prompt completes");
        check(gotDone && doneText == QStringLiteral("Relay hello world") &&
                  !provider.requests.isEmpty() &&
                  provider.requests.last().path ==
                      QStringLiteral("/api/ai/relay") &&
                  provider.requests.last().relayToken ==
                      QStringLiteral("relay-token-456") &&
                  provider.requests.last().auth.isEmpty(),
              "relay-only AI streams via primary token without local provider key");
    }

    check(svc.clearApiKey(err), "API key cleared from device-local config");
    check(!svc.hasApiKey(), "API key no longer present after clear");
    check(!QFile::exists(configPath) ||
              QFile(configPath).open(QIODevice::ReadOnly),
          "cleared config remains readable");

    for (const auto &c : connections)
        QObject::disconnect(c);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d AI desktop service checks failed\n",
                     g_failures);
        return 1;
    }
    std::printf("All AI desktop service checks passed\n");
    return 0;
}
