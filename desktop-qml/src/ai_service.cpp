#include "ai_service.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <sys/stat.h>

namespace ai = peeria::ai;

namespace {

bool writePrivateFile(const QString &path, const QByteArray &bytes)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (file.write(bytes) != bytes.size() || !file.commit())
        return false;
    QFile::setPermissions(path, QFileDevice::ReadOwner |
                                    QFileDevice::WriteOwner);
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(path).constData(), 0600);
#endif
    return true;
}

constexpr int kMaxThreadHistoryMessages = 40;
constexpr int kMaxThreadHistoryPosts = 20;

QString normalizePostIdHex(const QString &postId)
{
    const QString clean = postId.trimmed().toLower();
    if (clean.size() != 64)
        return QString();
    for (int i = 0; i < clean.size(); ++i) {
        const ushort u = clean.at(i).unicode();
        const bool hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f');
        if (!hex)
            return QString();
    }
    return clean;
}

QJsonArray sanitizeHistoryMessages(const QJsonArray &arr, int maxMessages)
{
    const int start = qMax(0, arr.size() - maxMessages);
    QJsonArray clean;
    for (int i = start; i < arr.size(); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject o = arr.at(i).toObject();
        const QString role = o.value(QStringLiteral("role")).toString();
        if (role != QStringLiteral("user") &&
            role != QStringLiteral("assistant"))
            continue;
        QString content = o.value(QStringLiteral("content")).toString();
        if (content.trimmed().isEmpty())
            continue;
        if (content.size() > 32000)
            content = content.left(32000) + QStringLiteral("…");
        QJsonObject item;
        item.insert(QStringLiteral("role"), role);
        item.insert(QStringLiteral("content"), content);
        clean.append(item);
    }
    return clean;
}

QJsonObject readThreadHistoryPosts(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QJsonObject();
    const QByteArray raw = f.readAll();
    if (raw.size() > 2 * 1024 * 1024)
        return QJsonObject();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return QJsonObject();
    const QJsonValue posts = doc.object().value(QStringLiteral("posts"));
    return posts.isObject() ? posts.toObject() : QJsonObject();
}

bool writeThreadHistoryPosts(const QString &path, const QJsonObject &posts)
{
    if (posts.isEmpty()) {
        QFile::remove(path);
        return true;
    }
    QJsonObject root;
    root.insert(QStringLiteral("v"), 1);
    root.insert(QStringLiteral("posts"), posts);
    return writePrivateFile(path,
                            QJsonDocument(root).toJson(QJsonDocument::Compact));
}

QString providerErrorFromBody(const QByteArray &raw)
{
    const QString text = QString::fromUtf8(raw).trimmed();
    if (text.isEmpty())
        return QString();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return QStringLiteral("AI provider returned an HTTP error");
    const QJsonObject root = doc.object();
    const QJsonValue e = root.value(QStringLiteral("error"));
    if (e.isString() && !e.toString().isEmpty())
        return e.toString();
    if (e.isObject()) {
        const QString message =
            e.toObject().value(QStringLiteral("message")).toString();
        if (!message.isEmpty())
            return message;
    }
    const QString message = root.value(QStringLiteral("message")).toString();
    if (!message.isEmpty())
        return message;
    return QStringLiteral("AI provider returned an HTTP error");
}

} // namespace

AiService::AiService(const QString &dataDir, QObject *parent)
    : QObject(parent),
      m_dataDir(dataDir),
      m_nam(new QNetworkAccessManager(this))
{
    loadConfig();
}

AiService::~AiService()
{
    cleanupActive();
}

QString AiService::configPath() const
{
    return m_dataDir + QStringLiteral("/ai_config.json");
}

QString AiService::chatHistoryPath() const
{
    return m_dataDir + QStringLiteral("/ai_chat_history.json");
}

QString AiService::threadHistoryPath() const
{
    return m_dataDir + QStringLiteral("/ai_thread_history.json");
}

void AiService::loadConfig()
{
    ai::AiConfig config = ai::defaultAiConfig();
    QFile f(configPath());
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray raw = f.readAll();
        if (!raw.trimmed().isEmpty()) {
            std::string error;
            ai::AiConfig loaded;
            if (ai::parseAiConfigJson(raw.toStdString(), loaded, error))
                config = std::move(loaded);
            else
                qWarning("ai: ignoring invalid ai_config.json: %s",
                         error.c_str());
        }
    }
    m_config = std::move(config);
}

QString AiService::endpoint() const
{
    return QString::fromStdString(m_config.endpoint);
}

QString AiService::model() const
{
    return QString::fromStdString(m_config.model);
}

bool AiService::ready() const
{
    return ai::aiConfigReady(m_config);
}

QVariantMap AiService::status() const
{
    const QByteArray json =
        QByteArray::fromStdString(ai::aiConfigStatusJson(m_config));
    return QJsonDocument::fromJson(json).object().toVariantMap();
}

bool AiService::saveConfig(bool enabled, bool allowRemote,
                           const QString &endpointIn, const QString &modelIn,
                           const QString &apiKey, bool clearApiKey,
                           int timeoutMs, int maxOutputTokens,
                           int maxContextChars, int maxRate, QString &error)
{
    error.clear();
    ai::AiConfig next = m_config;
    next.enabled = enabled;
    next.allow_remote = allowRemote;
    next.endpoint = endpointIn.trimmed().toStdString();
    next.model = modelIn.trimmed().toStdString();
    if (clearApiKey)
        next.api_key.clear();
    else if (!apiKey.isEmpty())
        next.api_key = apiKey.toStdString();
    next.timeout_ms = timeoutMs;
    next.max_output_tokens = maxOutputTokens;
    next.max_context_chars = maxContextChars;
    next.max_requests_per_minute = maxRate;
    std::string verr;
    if (!ai::validateAiConfig(next, verr)) {
        error = QString::fromStdString(verr);
        return false;
    }
    if (!writePrivateFile(configPath(),
                          QByteArray::fromStdString(
                              ai::aiConfigToStorageJson(next)))) {
        error = QStringLiteral("cannot write AI config");
        return false;
    }
    m_config = std::move(next);
    emit configChanged();
    return true;
}

bool AiService::clearApiKey(QString &error)
{
    error.clear();
    ai::AiConfig next = m_config;
    next.api_key.clear();
    if (!writePrivateFile(configPath(),
                          QByteArray::fromStdString(
                              ai::aiConfigToStorageJson(next)))) {
        error = QStringLiteral("cannot write AI config");
        return false;
    }
    m_config = std::move(next);
    emit configChanged();
    return true;
}

bool AiService::allowRequestNow()
{
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    while (!m_requestTimes.empty() &&
           m_requestTimes.front() + 60 <= now)
        m_requestTimes.pop_front();
    if (static_cast<int>(m_requestTimes.size()) >=
        m_config.max_requests_per_minute)
        return false;
    m_requestTimes.push_back(now);
    return true;
}

bool AiService::startPrompt(const QString &taskName, const ai::AiPrompt &prompt,
                            int &requestId, QString &error)
{
    requestId = 0;
    error.clear();
    if (!m_config.enabled) {
        error = QStringLiteral("AI assistance is disabled in Settings");
        return false;
    }
    std::string verr;
    if (!ai::validateAiConfig(m_config, verr)) {
        error = QString::fromStdString(verr);
        return false;
    }
    if (!ai::aiConfigReady(m_config)) {
        error = QStringLiteral("AI provider endpoint and model are required");
        return false;
    }
    if (m_reply) {
        error = QStringLiteral("Another AI request is still running; stop it first");
        return false;
    }
    if (!allowRequestNow()) {
        error = QStringLiteral("AI request rate limit reached; try again shortly");
        return false;
    }

    const QUrl url(
        QString::fromStdString(ai::aiCompletionUrl(m_config.endpoint)));
    if (!url.isValid()) {
        error = QStringLiteral("AI provider endpoint is invalid");
        return false;
    }
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json"));
    req.setRawHeader("Accept", "text/event-stream, application/json");
    if (!m_config.api_key.empty()) {
        req.setRawHeader("Authorization",
                         QByteArray("Bearer ") +
                             QByteArray::fromStdString(m_config.api_key));
    }
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);

    const QByteArray body = QByteArray::fromStdString(
        ai::buildAiChatRequestJson(m_config, prompt));
    m_nextId++;
    m_activeId = m_nextId;
    m_activeTask = taskName;
    m_activeOutput.clear();
    m_activeModel.clear();
    m_activeError.clear();
    m_secret = QString::fromStdString(m_config.api_key);
    m_rawBody.clear();
    m_contentType.clear();
    m_contentIsSse = false;
    m_headersChecked = false;
    m_sawDelta = false;
    m_sawDone = false;
    m_sawError = false;
    m_parser = std::make_unique<ai::AiStreamParser>();

    QNetworkReply *reply = m_nam->post(req, body);
    if (!reply) {
        m_parser.reset();
        m_secret.clear();
        m_activeId = 0;
        error = QStringLiteral("AI HTTP client unavailable");
        return false;
    }
    m_reply = reply;
    const int id = m_activeId;
    requestId = id;
    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (reply != m_reply)
            return;
        const QByteArray bytes = reply->readAll();
        if (!bytes.isEmpty())
            handleBytes(bytes);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (reply != m_reply)
            return;
        finishReply();
    });
    m_timeout = new QTimer(this);
    m_timeout->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this, [this, id]() {
        if (m_activeId != id || !m_reply)
            return;
        failActive(QStringLiteral("AI provider request timed out"));
    });
    m_timeout->start(m_config.timeout_ms);
    emit activeChanged();
    emit requestStarted(id, taskName);
    return true;
}

void AiService::handleBytes(const QByteArray &bytes)
{
    if (!m_reply || bytes.isEmpty() || m_sawError)
        return;
    if (!m_headersChecked) {
        const QVariant ct =
            m_reply->header(QNetworkRequest::ContentTypeHeader);
        if (ct.isValid()) {
            m_contentType = ct.toString().toLower().toUtf8();
            m_contentIsSse =
                m_contentType.contains("text/event-stream");
            m_headersChecked = true;
        }
    }
    if (m_contentIsSse) {
        std::vector<ai::AiStreamEvent> events;
        m_parser->feed(bytes.constData(), static_cast<size_t>(bytes.size()),
                       events);
        processEvents(events);
        return;
    }
    if (m_rawBody.size() + bytes.size() > 256 * 1024) {
        failActive(QStringLiteral("AI provider response is too large"));
        return;
    }
    m_rawBody.append(bytes);
}

bool AiService::processEvents(const std::vector<ai::AiStreamEvent> &events)
{
    for (const ai::AiStreamEvent &ev : events) {
        if (ev.type == "delta") {
            if (!ev.model.empty())
                m_activeModel = QString::fromStdString(ev.model);
            const QString text = QString::fromStdString(ev.text);
            m_activeOutput += text;
            m_sawDelta = true;
            const int id = m_activeId;
            emit delta(id, text);
        } else if (ev.type == "done") {
            m_sawDone = true;
            if (!ev.model.empty())
                m_activeModel = QString::fromStdString(ev.model);
        } else if (ev.type == "error") {
            m_sawError = true;
            m_activeError = QString::fromStdString(ev.error);
            failActive(m_activeError.isEmpty()
                           ? QStringLiteral("AI provider error")
                           : m_activeError);
            return false;
        }
    }
    return true;
}

void AiService::finishReply()
{
    QNetworkReply *reply = m_reply;
    if (!reply)
        return;
    if (reply->bytesAvailable() > 0) {
        const QByteArray rest = reply->readAll();
        if (!rest.isEmpty())
            handleBytes(rest);
        if (reply != m_reply)
            return;
    }
    if (!m_headersChecked) {
        const QVariant ct =
            reply->header(QNetworkRequest::ContentTypeHeader);
        if (ct.isValid()) {
            m_contentType = ct.toString().toLower().toUtf8();
            m_contentIsSse =
                m_contentType.contains("text/event-stream");
            m_headersChecked = true;
        }
    }
    if (m_parser) {
        std::vector<ai::AiStreamEvent> tail;
        m_parser->finish(tail);
        if (!tail.empty() && !processEvents(tail))
            return;
    }
    if (m_sawError) {
        failActive(m_activeError.isEmpty()
                       ? QStringLiteral("AI provider error")
                       : m_activeError);
        return;
    }
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status > 0 && (status < 200 || status >= 300)) {
        QString message = providerErrorFromBody(m_rawBody);
        if (message.isEmpty())
            message = QStringLiteral("AI provider returned HTTP %1").arg(status);
        failActive(message);
        return;
    }
    const QNetworkReply::NetworkError netErr = reply->error();
    if (!m_sawDelta && !m_sawDone && netErr != QNetworkReply::NoError) {
        const QString err = reply->errorString();
        failActive(err.isEmpty() ? QStringLiteral("AI provider request failed")
                                 : err);
        return;
    }
    QString fallbackDelta;
    if (!m_sawDelta && !m_sawDone) {
        if (!m_rawBody.trimmed().isEmpty()) {
            std::string content, model, perr;
            if (!ai::parseAiCompletionJson(m_rawBody.toStdString(), content,
                                           model, perr)) {
                failActive(QString::fromStdString(
                    perr.empty() ? "AI provider error" : perr));
                return;
            }
            if (!model.empty())
                m_activeModel = QString::fromStdString(model);
            fallbackDelta = QString::fromStdString(content);
            m_activeOutput = fallbackDelta;
            m_sawDelta = true;
            m_sawDone = true;
        } else {
            failActive(QStringLiteral("AI provider returned an empty response"));
            return;
        }
    }
    if (netErr != QNetworkReply::NoError) {
        const QString err = reply->errorString();
        failActive(err.isEmpty() ? QStringLiteral("AI provider request failed")
                                 : err);
        return;
    }
    if (!m_sawDelta) {
        failActive(QStringLiteral("AI provider returned an empty response"));
        return;
    }
    const int id = m_activeId;
    const QString output = m_activeOutput;
    const QString model = m_activeModel;
    cleanupActive();
    m_activeId = 0;
    emit activeChanged();
    if (!fallbackDelta.isEmpty())
        emit delta(id, fallbackDelta);
    emit done(id, output, model);
}

void AiService::failActive(const QString &message)
{
    const int id = m_activeId;
    const std::string secret =
        m_secret.isEmpty() ? m_config.api_key : m_secret.toStdString();
    const QString redacted = QString::fromStdString(
        ai::redactAiSecret(message.toStdString(), secret));
    cleanupActive();
    m_activeId = 0;
    emit activeChanged();
    emit error(id, redacted);
}

void AiService::cleanupActive()
{
    if (m_timeout) {
        m_timeout->stop();
        m_timeout->deleteLater();
        m_timeout = nullptr;
    }
    if (m_reply) {
        QNetworkReply *reply = m_reply;
        m_reply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_parser.reset();
    m_secret.clear();
    m_rawBody.clear();
}

bool AiService::cancelRequest(int requestId)
{
    if (!m_reply || m_activeId == 0)
        return false;
    if (requestId > 0 && requestId != m_activeId)
        return false;
    const int id = m_activeId;
    cleanupActive();
    m_activeId = 0;
    emit activeChanged();
    emit cancelled(id);
    return true;
}

QString AiService::chatHistoryJson() const
{
    QFile f(chatHistoryPath());
    if (!f.open(QIODevice::ReadOnly))
        return QStringLiteral("[]");
    const QByteArray raw = f.readAll();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray())
        return QStringLiteral("[]");
    QJsonArray clean;
    const QJsonArray arr = doc.array();
    const int start = qMax(0, arr.size() - 100);
    for (int i = start; i < arr.size(); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject o = arr.at(i).toObject();
        const QString role = o.value(QStringLiteral("role")).toString();
        if (role != QStringLiteral("user") &&
            role != QStringLiteral("assistant"))
            continue;
        QString content = o.value(QStringLiteral("content")).toString();
        if (content.trimmed().isEmpty())
            continue;
        if (content.size() > 32000)
            content = content.left(32000) + QStringLiteral("…");
        QJsonObject item;
        item.insert(QStringLiteral("role"), role);
        item.insert(QStringLiteral("content"), content);
        clean.append(item);
    }
    return QString::fromUtf8(
        QJsonDocument(clean).toJson(QJsonDocument::Compact));
}

bool AiService::saveChatHistoryJson(const QString &jsonText, QString &error)
{
    error.clear();
    QJsonParseError pe;
    const QJsonDocument doc =
        QJsonDocument::fromJson(jsonText.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) {
        error = QStringLiteral("AI chat history must be a JSON array");
        return false;
    }
    QJsonArray clean;
    const QJsonArray arr = doc.array();
    const int start = qMax(0, arr.size() - 100);
    for (int i = start; i < arr.size(); ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject o = arr.at(i).toObject();
        const QString role = o.value(QStringLiteral("role")).toString();
        if (role != QStringLiteral("user") &&
            role != QStringLiteral("assistant"))
            continue;
        QString content = o.value(QStringLiteral("content")).toString();
        if (content.trimmed().isEmpty())
            continue;
        if (content.size() > 32000)
            content = content.left(32000) + QStringLiteral("…");
        QJsonObject item;
        item.insert(QStringLiteral("role"), role);
        item.insert(QStringLiteral("content"), content);
        clean.append(item);
    }
    if (!writePrivateFile(chatHistoryPath(),
                          QJsonDocument(clean).toJson(QJsonDocument::Compact))) {
        error = QStringLiteral("cannot write AI chat history");
        return false;
    }
    return true;
}

void AiService::clearChatHistory()
{
    QFile::remove(chatHistoryPath());
}

QString AiService::threadHistoryJson(const QString &postId) const
{
    const QString key = normalizePostIdHex(postId);
    if (key.isEmpty())
        return QStringLiteral("[]");
    const QJsonObject posts = readThreadHistoryPosts(threadHistoryPath());
    const QJsonValue entry = posts.value(key);
    if (!entry.isObject())
        return QStringLiteral("[]");
    const QJsonArray clean = sanitizeHistoryMessages(
        entry.toObject().value(QStringLiteral("messages")).toArray(),
        kMaxThreadHistoryMessages);
    return QString::fromUtf8(
        QJsonDocument(clean).toJson(QJsonDocument::Compact));
}

bool AiService::saveThreadHistoryJson(const QString &postId,
                                      const QString &jsonText, QString &error)
{
    error.clear();
    const QString key = normalizePostIdHex(postId);
    if (key.isEmpty()) {
        error = QStringLiteral("AI thread history requires a valid post ID");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc =
        QJsonDocument::fromJson(jsonText.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) {
        error = QStringLiteral("AI thread history must be a JSON array");
        return false;
    }
    const QJsonArray clean =
        sanitizeHistoryMessages(doc.array(), kMaxThreadHistoryMessages);
    QJsonObject kept;
    const QJsonObject existing = readThreadHistoryPosts(threadHistoryPath());
    const QStringList existingKeys = existing.keys();
    for (const QString &rawKey : existingKeys) {
        const QString existingKey = normalizePostIdHex(rawKey);
        if (existingKey.isEmpty() || existingKey == key)
            continue;
        const QJsonValue v = existing.value(rawKey);
        if (!v.isObject())
            continue;
        const QJsonArray messages = sanitizeHistoryMessages(
            v.toObject().value(QStringLiteral("messages")).toArray(),
            kMaxThreadHistoryMessages);
        if (messages.isEmpty())
            continue;
        QJsonObject entry;
        entry.insert(QStringLiteral("updated_at"),
                     v.toObject().value(QStringLiteral("updated_at")).toDouble(0));
        entry.insert(QStringLiteral("messages"), messages);
        kept.insert(existingKey, entry);
    }
    if (!clean.isEmpty()) {
        QJsonObject entry;
        entry.insert(QStringLiteral("updated_at"),
                     static_cast<double>(QDateTime::currentSecsSinceEpoch()));
        entry.insert(QStringLiteral("messages"), clean);
        kept.insert(key, entry);
    }
    while (kept.size() > kMaxThreadHistoryPosts) {
        QString oldestKey;
        double oldestTs = 0;
        for (auto it = kept.begin(); it != kept.end(); ++it) {
            const double ts =
                it.value().toObject().value(QStringLiteral("updated_at")).toDouble(0);
            if (oldestKey.isEmpty() || ts < oldestTs) {
                oldestKey = it.key();
                oldestTs = ts;
            }
        }
        if (oldestKey.isEmpty())
            break;
        kept.remove(oldestKey);
    }
    if (!writeThreadHistoryPosts(threadHistoryPath(), kept)) {
        error = QStringLiteral("cannot write AI thread history");
        return false;
    }
    return true;
}

void AiService::clearThreadHistory(const QString &postId)
{
    const QString key = normalizePostIdHex(postId);
    if (key.isEmpty())
        return;
    QJsonObject posts = readThreadHistoryPosts(threadHistoryPath());
    if (!posts.contains(key))
        return;
    posts.remove(key);
    (void)writeThreadHistoryPosts(threadHistoryPath(), posts);
}
