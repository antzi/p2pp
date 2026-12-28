#include "ai_service.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPair>
#include <QSaveFile>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVector>

#include <algorithm>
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

constexpr int kMaxChatHistoryMessages = 100;
constexpr int kMaxSyncMetaThreads = 40;

qint64 jsonTimeStamp(const QJsonValue &value)
{
    if (!value.isDouble())
        return 0;
    const double d = value.toDouble();
    if (d <= 0)
        return 0;
    return static_cast<qint64>(d);
}

qint64 nextSyncTimestamp(qint64 current)
{
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    return qMax(now, current + 1);
}

QJsonObject configSyncFields(const ai::AiConfig &config)
{
    QJsonObject out;
    out.insert(QStringLiteral("enabled"), config.enabled);
    out.insert(QStringLiteral("allow_remote"), config.allow_remote);
    out.insert(QStringLiteral("endpoint"),
               QString::fromStdString(config.endpoint).trimmed());
    out.insert(QStringLiteral("model"),
               QString::fromStdString(config.model).trimmed());
    out.insert(QStringLiteral("temperature"), config.temperature);
    out.insert(QStringLiteral("top_p"), config.top_p);
    out.insert(QStringLiteral("system_prompt"),
               QString::fromStdString(config.system_prompt).trimmed());
    out.insert(QStringLiteral("timeout_ms"), config.timeout_ms);
    out.insert(QStringLiteral("max_context_chars"), config.max_context_chars);
    out.insert(QStringLiteral("max_history_messages"),
               config.max_history_messages);
    out.insert(QStringLiteral("max_output_tokens"), config.max_output_tokens);
    out.insert(QStringLiteral("max_requests_per_minute"),
               config.max_requests_per_minute);
    return out;
}

QString configSyncCanonical(const ai::AiConfig &config)
{
    return QString::fromUtf8(
        QJsonDocument(configSyncFields(config)).toJson(QJsonDocument::Compact));
}

QJsonObject configSyncObject(qint64 updatedAt, const ai::AiConfig &config)
{
    QJsonObject out = configSyncFields(config);
    out.insert(QStringLiteral("updated_at"), static_cast<double>(updatedAt));
    return out;
}

bool applyConfigSyncFields(const QJsonObject &cfg, const ai::AiConfig &current,
                           ai::AiConfig &out, QString &fieldsCanonical,
                           QString &error)
{
    error.clear();
    out = current;
    if (cfg.contains(QStringLiteral("enabled")))
        out.enabled =
            cfg.value(QStringLiteral("enabled")).toBool(out.enabled);
    if (cfg.contains(QStringLiteral("allow_remote")))
        out.allow_remote =
            cfg.value(QStringLiteral("allow_remote")).toBool(out.allow_remote);
    if (cfg.contains(QStringLiteral("endpoint")))
        out.endpoint =
            cfg.value(QStringLiteral("endpoint")).toString().trimmed().toStdString();
    if (cfg.contains(QStringLiteral("model")))
        out.model =
            cfg.value(QStringLiteral("model")).toString().trimmed().toStdString();
    if (cfg.contains(QStringLiteral("temperature"))) {
        if (!cfg.value(QStringLiteral("temperature")).isDouble()) {
            error = QStringLiteral("AI temperature must be a number");
            return false;
        }
        out.temperature =
            cfg.value(QStringLiteral("temperature")).toDouble();
    }
    if (cfg.contains(QStringLiteral("top_p"))) {
        if (!cfg.value(QStringLiteral("top_p")).isDouble()) {
            error = QStringLiteral("AI top_p must be a number");
            return false;
        }
        out.top_p = cfg.value(QStringLiteral("top_p")).toDouble();
    }
    if (cfg.contains(QStringLiteral("system_prompt")))
        out.system_prompt =
            cfg.value(QStringLiteral("system_prompt"))
                .toString()
                .trimmed()
                .toStdString();
    if (cfg.contains(QStringLiteral("timeout_ms")))
        out.timeout_ms =
            cfg.value(QStringLiteral("timeout_ms")).toInt(out.timeout_ms);
    if (cfg.contains(QStringLiteral("max_context_chars")))
        out.max_context_chars = cfg.value(QStringLiteral("max_context_chars"))
                                    .toInt(out.max_context_chars);
    if (cfg.contains(QStringLiteral("max_history_messages")))
        out.max_history_messages =
            cfg.value(QStringLiteral("max_history_messages"))
                .toInt(out.max_history_messages);
    if (cfg.contains(QStringLiteral("max_output_tokens")))
        out.max_output_tokens = cfg.value(QStringLiteral("max_output_tokens"))
                                    .toInt(out.max_output_tokens);
    if (cfg.contains(QStringLiteral("max_requests_per_minute")))
        out.max_requests_per_minute =
            cfg.value(QStringLiteral("max_requests_per_minute"))
                .toInt(out.max_requests_per_minute);
    // Provider API keys and the local opt-in toggle never sync.
    out.api_key = current.api_key;
    out.sync_enabled = current.sync_enabled;
    std::string verr;
    if (!ai::validateAiConfig(out, verr)) {
        error = QString::fromStdString(verr);
        return false;
    }
    fieldsCanonical = configSyncCanonical(out);
    return true;
}

QString arrayCanonical(const QJsonArray &array)
{
    return QString::fromUtf8(
        QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QJsonArray truncateSyncMessages(const QJsonArray &clean, int maxMessages,
                                int maxChars)
{
    QVector<QJsonObject> reversed;
    int used = 0;
    for (int i = clean.size() - 1; i >= 0 && reversed.size() < maxMessages;
         --i) {
        QJsonObject item = clean.at(i).toObject();
        QString content = item.value(QStringLiteral("content")).toString();
        if (content.size() > 4000)
            content = content.left(4000) + QStringLiteral("…");
        if (!reversed.isEmpty() && used + content.size() > maxChars)
            break;
        if (reversed.isEmpty() && content.size() > maxChars)
            content = content.left(maxChars) + QStringLiteral("…");
        item.insert(QStringLiteral("content"), content);
        used += content.size();
        reversed.append(item);
    }
    QJsonArray out;
    for (int i = reversed.size() - 1; i >= 0; --i)
        out.append(reversed.at(i));
    return out;
}

int arrayContentChars(const QJsonArray &array)
{
    int total = 0;
    for (const QJsonValue &v : array)
        total += v.toObject().value(QStringLiteral("content")).toString().size();
    return total;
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

QString AiService::syncMetaPath() const
{
    return m_dataDir + QStringLiteral("/ai_sync_meta.json");
}

QJsonObject AiService::loadSyncMeta() const
{
    QFile f(syncMetaPath());
    if (!f.open(QIODevice::ReadOnly))
        return QJsonObject();
    const QByteArray raw = f.readAll();
    if (raw.size() > 1024 * 1024)
        return QJsonObject();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return QJsonObject();
    return doc.object();
}

bool AiService::saveSyncMeta(const QJsonObject &meta) const
{
    QJsonObject root;
    root.insert(QStringLiteral("v"), 1);
    const qint64 configTs =
        jsonTimeStamp(meta.value(QStringLiteral("config_updated_at")));
    const qint64 chatTs =
        jsonTimeStamp(meta.value(QStringLiteral("chat_updated_at")));
    if (configTs > 0)
        root.insert(QStringLiteral("config_updated_at"),
                    static_cast<double>(configTs));
    if (chatTs > 0)
        root.insert(QStringLiteral("chat_updated_at"),
                    static_cast<double>(chatTs));
    QJsonObject threads;
    const QJsonObject rawThreads =
        meta.value(QStringLiteral("thread_updated_at")).toObject();
    for (auto it = rawThreads.constBegin(); it != rawThreads.constEnd();
         ++it) {
        const QString key = normalizePostIdHex(it.key());
        const qint64 ts = jsonTimeStamp(it.value());
        if (key.isEmpty() || ts <= 0)
            continue;
        threads.insert(key, static_cast<double>(ts));
    }
    if (threads.size() > kMaxSyncMetaThreads) {
        QVector<QPair<qint64, QString>> order;
        order.reserve(threads.size());
        for (auto it = threads.constBegin(); it != threads.constEnd(); ++it)
            order.append({jsonTimeStamp(it.value()), it.key()});
        std::sort(order.begin(), order.end(),
                  [](const QPair<qint64, QString> &a,
                     const QPair<qint64, QString> &b) {
                      if (a.first != b.first)
                          return a.first > b.first;
                      return a.second > b.second;
                  });
        for (int i = kMaxSyncMetaThreads; i < order.size(); ++i)
            threads.remove(order.at(i).second);
    }
    if (!threads.isEmpty())
        root.insert(QStringLiteral("thread_updated_at"), threads);
    if (root.size() <= 1) {
        QFile::remove(syncMetaPath());
        return true;
    }
    return writePrivateFile(syncMetaPath(),
                            QJsonDocument(root).toJson(QJsonDocument::Compact));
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
    if (QFile::exists(configPath())) {
        QJsonObject meta = loadSyncMeta();
        if (jsonTimeStamp(meta.value(QStringLiteral("config_updated_at"))) <= 0) {
            qint64 ts = QFileInfo(configPath()).lastModified().toSecsSinceEpoch();
            if (ts <= 0)
                ts = QDateTime::currentSecsSinceEpoch();
            meta.insert(QStringLiteral("config_updated_at"),
                        static_cast<double>(ts));
            saveSyncMeta(meta);
        }
    }
}

QString AiService::endpoint() const
{
    return QString::fromStdString(m_config.endpoint);
}

QString AiService::model() const
{
    return QString::fromStdString(m_config.model);
}

QString AiService::systemPrompt() const
{
    return QString::fromStdString(m_config.system_prompt);
}

bool AiService::ready() const
{
    if (m_config.use_relay) {
        std::string error;
        return m_config.enabled && relayAvailable() &&
               ai::validateAiConfig(m_config, error);
    }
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
    return saveConfig(enabled, allowRemote, endpointIn, modelIn, apiKey,
                      clearApiKey, timeoutMs, maxOutputTokens, maxContextChars,
                      maxRate, m_config.temperature, m_config.top_p,
                      QString::fromStdString(m_config.system_prompt),
                      m_config.max_history_messages, error);
}

bool AiService::saveConfig(bool enabled, bool allowRemote,
                           const QString &endpointIn, const QString &modelIn,
                           const QString &apiKey, bool clearApiKey,
                           int timeoutMs, int maxOutputTokens,
                           int maxContextChars, int maxRate, double temperature,
                           double topP, const QString &systemPrompt,
                           int maxHistoryMessages, QString &error)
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
    next.temperature = temperature;
    next.top_p = topP;
    next.system_prompt = systemPrompt.trimmed().toStdString();
    next.timeout_ms = timeoutMs;
    next.max_output_tokens = maxOutputTokens;
    next.max_context_chars = maxContextChars;
    next.max_history_messages = maxHistoryMessages;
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
    QJsonObject meta = loadSyncMeta();
    meta.insert(
        QStringLiteral("config_updated_at"),
        static_cast<double>(nextSyncTimestamp(
            jsonTimeStamp(meta.value(QStringLiteral("config_updated_at"))))));
    saveSyncMeta(meta);
    emit configChanged();
    return true;
}

bool AiService::setSyncEnabled(bool enabled, QString &error)
{
    error.clear();
    if (m_config.sync_enabled == enabled)
        return true;
    ai::AiConfig next = m_config;
    next.sync_enabled = enabled;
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

bool AiService::setUseRelay(bool enabled, QString &error)
{
    error.clear();
    if (m_config.use_relay == enabled)
        return true;
    ai::AiConfig next = m_config;
    next.use_relay = enabled;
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

void AiService::setRelayConnection(const QString &url, const QString &token)
{
    QString clean = url.trimmed();
    while (clean.endsWith(QLatin1Char('/')))
        clean.chop(1);
    const QString cleanToken = token.trimmed();
    if (clean == m_relayUrl && cleanToken == m_relayToken)
        return;
    m_relayUrl = clean;
    m_relayToken = cleanToken;
    emit configChanged();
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
    if (m_config.use_relay) {
        if (!relayAvailable()) {
            error = QStringLiteral(
                "Linked primary server AI relay is not configured");
            return false;
        }
    } else if (!ai::aiConfigReady(m_config)) {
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

    QUrl url;
    QByteArray body;
    if (m_config.use_relay) {
        url = QUrl(m_relayUrl + QStringLiteral("/api/ai/relay"));
        QJsonObject relayRoot;
        QJsonArray relayMessages;
        auto appendRelayMessage = [&](const QString &role,
                                      const QString &content) {
            QJsonObject item;
            item.insert(QStringLiteral("role"), role);
            item.insert(QStringLiteral("content"), content);
            relayMessages.append(item);
        };
        if (!QString::fromStdString(prompt.system).trimmed().isEmpty() &&
            (prompt.messages.empty() ||
             prompt.messages.front().role != "system")) {
            appendRelayMessage(QStringLiteral("system"),
                               QString::fromStdString(prompt.system));
        }
        for (const ai::AiMessage &msg : prompt.messages) {
            appendRelayMessage(QString::fromStdString(msg.role),
                               QString::fromStdString(msg.content));
        }
        relayRoot.insert(QStringLiteral("messages"), relayMessages);
        body = QJsonDocument(relayRoot).toJson(QJsonDocument::Compact);
    } else {
        url = QUrl(QString::fromStdString(
            ai::aiCompletionUrl(m_config.endpoint)));
        body = QByteArray::fromStdString(
            ai::buildAiChatRequestJson(m_config, prompt));
    }
    if (!url.isValid()) {
        error = m_config.use_relay
                    ? QStringLiteral("Primary server relay URL is invalid")
                    : QStringLiteral("AI provider endpoint is invalid");
        return false;
    }
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json"));
    req.setRawHeader("Accept", "text/event-stream, application/json");
    if (m_config.use_relay) {
        req.setRawHeader("X-Peeria-Token", m_relayToken.toUtf8());
    } else if (!m_config.api_key.empty()) {
        req.setRawHeader("Authorization",
                         QByteArray("Bearer ") +
                             QByteArray::fromStdString(m_config.api_key));
    }
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);
    m_nextId++;
    m_activeId = m_nextId;
    m_activeTask = taskName;
    m_activeOutput.clear();
    m_activeModel.clear();
    m_activeError.clear();
    m_secret = QString::fromStdString(m_config.api_key);
    m_rawBody.clear();
    m_relayBuffer.clear();
    m_contentType.clear();
    m_contentIsSse = false;
    m_headersChecked = false;
    m_relayMode = m_config.use_relay;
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
    if (m_relayMode) {
        handleRelayBytes(bytes);
        return;
    }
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

void AiService::handleRelayBytes(const QByteArray &bytes)
{
    if (!m_reply || bytes.isEmpty() || m_sawError)
        return;
    if (m_rawBody.size() + bytes.size() <= 256 * 1024)
        m_rawBody.append(bytes);
    m_relayBuffer.append(bytes);
    int idx = -1;
    while (!m_sawError && (idx = m_relayBuffer.indexOf("\n\n")) >= 0) {
        const QByteArray frame = m_relayBuffer.left(idx);
        m_relayBuffer.remove(0, idx + 2);
        if (!processRelayFrame(frame))
            return;
    }
}

bool AiService::processRelayFrame(const QByteArray &frame)
{
    const QString text = QString::fromUtf8(frame);
    if (text.trimmed().isEmpty())
        return true;
    QString eventName = QStringLiteral("message");
    QString data;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (line.startsWith(QStringLiteral("event:")))
            eventName = line.mid(6).trimmed();
        else if (line.startsWith(QStringLiteral("data:")))
            data += (data.isEmpty() ? QString() : QStringLiteral("\n")) +
                    line.mid(5).trimmed();
    }
    if (data.isEmpty())
        return true;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(data.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject())
        return true;
    const QJsonObject obj = doc.object();
    const int id = m_activeId;
    if (eventName == QLatin1String("delta")) {
        const QString model = obj.value(QStringLiteral("model")).toString();
        if (!model.isEmpty())
            m_activeModel = model;
        const QString chunk = obj.value(QStringLiteral("text")).toString();
        if (!chunk.isEmpty()) {
            m_activeOutput += chunk;
            m_sawDelta = true;
            emit delta(id, chunk);
        }
    } else if (eventName == QLatin1String("done")) {
        m_sawDone = true;
        const QString model = obj.value(QStringLiteral("model")).toString();
        if (!model.isEmpty())
            m_activeModel = model;
    } else if (eventName == QLatin1String("error")) {
        m_sawError = true;
        m_activeError = obj.value(QStringLiteral("error")).toString();
        failActive(m_activeError.isEmpty()
                       ? QStringLiteral("Primary server AI relay error")
                       : m_activeError);
        return false;
    }
    return true;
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
    if (m_relayMode) {
        if (!m_relayBuffer.trimmed().isEmpty()) {
            const QByteArray leftover = m_relayBuffer;
            m_relayBuffer.clear();
            if (!processRelayFrame(leftover))
                return;
        }
    } else if (!m_headersChecked) {
        const QVariant ct =
            reply->header(QNetworkRequest::ContentTypeHeader);
        if (ct.isValid()) {
            m_contentType = ct.toString().toLower().toUtf8();
            m_contentIsSse =
                m_contentType.contains("text/event-stream");
            m_headersChecked = true;
        }
    }
    if (!m_relayMode && m_parser) {
        std::vector<ai::AiStreamEvent> tail;
        m_parser->finish(tail);
        if (!tail.empty() && !processEvents(tail))
            return;
    }
    if (m_sawError) {
        failActive(m_activeError.isEmpty()
                       ? (m_relayMode ? QStringLiteral("Primary server AI relay error")
                                      : QStringLiteral("AI provider error"))
                       : m_activeError);
        return;
    }
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status > 0 && (status < 200 || status >= 300)) {
        QString message = providerErrorFromBody(m_rawBody);
        if (message.isEmpty())
            message = (m_relayMode ? QStringLiteral("Primary server returned HTTP %1")
                                   : QStringLiteral("AI provider returned HTTP %1"))
                          .arg(status);
        failActive(message);
        return;
    }
    const QNetworkReply::NetworkError netErr = reply->error();
    if (!m_sawDelta && !m_sawDone && netErr != QNetworkReply::NoError) {
        const QString err = reply->errorString();
        failActive(err.isEmpty() ? (m_relayMode ? QStringLiteral("Primary server request failed")
                                               : QStringLiteral("AI provider request failed"))
                                 : err);
        return;
    }
    QString fallbackDelta;
    if (!m_sawDelta && !m_sawDone) {
        if (!m_relayMode && !m_rawBody.trimmed().isEmpty()) {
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
            failActive(m_relayMode
                           ? QStringLiteral("Primary server returned an empty response")
                           : QStringLiteral("AI provider returned an empty response"));
            return;
        }
    }
    if (netErr != QNetworkReply::NoError) {
        const QString err = reply->errorString();
        failActive(err.isEmpty() ? (m_relayMode ? QStringLiteral("Primary server request failed")
                                               : QStringLiteral("AI provider request failed"))
                                 : err);
        return;
    }
    if (!m_sawDelta) {
        failActive(m_relayMode
                       ? QStringLiteral("Primary server returned an empty response")
                       : QStringLiteral("AI provider returned an empty response"));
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
    m_relayBuffer.clear();
    m_relayMode = false;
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
    if (pe.error != QJsonParseError::NoError)
        return QStringLiteral("[]");
    QJsonArray arr;
    if (doc.isArray())
        arr = doc.array();
    else if (doc.isObject())
        arr = doc.object().value(QStringLiteral("messages")).toArray();
    else
        return QStringLiteral("[]");
    const QJsonArray clean =
        sanitizeHistoryMessages(arr, kMaxChatHistoryMessages);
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
    const QJsonArray clean =
        sanitizeHistoryMessages(doc.array(), kMaxChatHistoryMessages);
    if (!writePrivateFile(chatHistoryPath(),
                          QJsonDocument(clean).toJson(QJsonDocument::Compact))) {
        error = QStringLiteral("cannot write AI chat history");
        return false;
    }
    QJsonObject meta = loadSyncMeta();
    meta.insert(
        QStringLiteral("chat_updated_at"),
        static_cast<double>(nextSyncTimestamp(
            jsonTimeStamp(meta.value(QStringLiteral("chat_updated_at"))))));
    saveSyncMeta(meta);
    emit historyChanged();
    return true;
}

void AiService::clearChatHistory()
{
    QFile::remove(chatHistoryPath());
    QJsonObject meta = loadSyncMeta();
    meta.insert(
        QStringLiteral("chat_updated_at"),
        static_cast<double>(nextSyncTimestamp(
            jsonTimeStamp(meta.value(QStringLiteral("chat_updated_at"))))));
    saveSyncMeta(meta);
    emit historyChanged();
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
    QJsonObject meta = loadSyncMeta();
    QJsonObject threadMeta =
        meta.value(QStringLiteral("thread_updated_at")).toObject();
    const QJsonObject existing = readThreadHistoryPosts(threadHistoryPath());
    qint64 existingTs =
        jsonTimeStamp(threadMeta.value(key));
    if (existing.value(key).isObject()) {
        existingTs = qMax(
            existingTs,
            jsonTimeStamp(existing.value(key).toObject().value(
                QStringLiteral("updated_at"))));
    }
    const qint64 newTs = nextSyncTimestamp(existingTs);
    QJsonObject kept;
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
                     static_cast<double>(newTs));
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
    threadMeta.insert(key, static_cast<double>(newTs));
    meta.insert(QStringLiteral("thread_updated_at"), threadMeta);
    saveSyncMeta(meta);
    emit historyChanged();
    return true;
}

void AiService::clearThreadHistory(const QString &postId)
{
    const QString key = normalizePostIdHex(postId);
    if (key.isEmpty())
        return;
    QJsonObject posts = readThreadHistoryPosts(threadHistoryPath());
    QJsonObject meta = loadSyncMeta();
    QJsonObject threadMeta =
        meta.value(QStringLiteral("thread_updated_at")).toObject();
    const bool hadPost = posts.contains(key);
    if (!hadPost && !threadMeta.contains(key))
        return;
    qint64 existingTs = jsonTimeStamp(threadMeta.value(key));
    if (hadPost && posts.value(key).isObject()) {
        existingTs = qMax(
            existingTs,
            jsonTimeStamp(posts.value(key).toObject().value(
                QStringLiteral("updated_at"))));
    }
    const qint64 newTs = nextSyncTimestamp(existingTs);
    posts.remove(key);
    (void)writeThreadHistoryPosts(threadHistoryPath(), posts);
    threadMeta.insert(key, static_cast<double>(newTs));
    meta.insert(QStringLiteral("thread_updated_at"), threadMeta);
    saveSyncMeta(meta);
    emit historyChanged();
}

QString AiService::syncStateJson() const
{
    if (!m_config.sync_enabled)
        return QString();
    const QJsonObject meta = loadSyncMeta();
    qint64 configTs =
        jsonTimeStamp(meta.value(QStringLiteral("config_updated_at")));
    if (configTs <= 0 && QFile::exists(configPath())) {
        configTs = QFileInfo(configPath()).lastModified().toSecsSinceEpoch();
        if (configTs <= 0)
            configTs = QDateTime::currentSecsSinceEpoch();
    }
    QJsonObject root;
    root.insert(QStringLiteral("v"), 1);
    root.insert(QStringLiteral("config"), configSyncObject(configTs, m_config));

    qint64 chatTs =
        jsonTimeStamp(meta.value(QStringLiteral("chat_updated_at")));
    if (chatTs <= 0 && QFile::exists(chatHistoryPath())) {
        chatTs =
            QFileInfo(chatHistoryPath()).lastModified().toSecsSinceEpoch();
        if (chatTs <= 0)
            chatTs = QDateTime::currentSecsSinceEpoch();
    }
    QJsonArray chatMessages;
    {
        const QJsonDocument doc =
            QJsonDocument::fromJson(chatHistoryJson().toUtf8());
        chatMessages = truncateSyncMessages(
            sanitizeHistoryMessages(doc.array(), kMaxChatHistoryMessages),
            40, 8000);
    }
    QJsonObject chat;
    chat.insert(QStringLiteral("updated_at"), static_cast<double>(chatTs));
    chat.insert(QStringLiteral("messages"), chatMessages);
    root.insert(QStringLiteral("chat"), chat);

    struct ThreadSyncEntry {
        QString key;
        qint64 updatedAt = 0;
        QJsonArray messages;
    };
    QMap<QString, ThreadSyncEntry> combined;
    const QJsonObject threadPosts = readThreadHistoryPosts(threadHistoryPath());
    const QJsonObject threadMeta =
        meta.value(QStringLiteral("thread_updated_at")).toObject();
    for (auto it = threadPosts.constBegin(); it != threadPosts.constEnd();
         ++it) {
        const QString key = normalizePostIdHex(it.key());
        if (key.isEmpty() || !it.value().isObject())
            continue;
        const QJsonArray messages = sanitizeHistoryMessages(
            it.value().toObject().value(QStringLiteral("messages")).toArray(),
            kMaxThreadHistoryMessages);
        const qint64 ts = qMax(
            jsonTimeStamp(
                it.value().toObject().value(QStringLiteral("updated_at"))),
            jsonTimeStamp(threadMeta.value(key)));
        if (messages.isEmpty() && ts <= 0)
            continue;
        ThreadSyncEntry entry;
        entry.key = key;
        entry.updatedAt = ts;
        entry.messages = messages;
        combined.insert(key, entry);
    }
    for (auto it = threadMeta.constBegin(); it != threadMeta.constEnd(); ++it) {
        const QString key = normalizePostIdHex(it.key());
        const qint64 ts = jsonTimeStamp(it.value());
        if (key.isEmpty() || ts <= 0 || combined.contains(key))
            continue;
        ThreadSyncEntry entry;
        entry.key = key;
        entry.updatedAt = ts;
        entry.messages = QJsonArray();
        combined.insert(key, entry);
    }
    QVector<ThreadSyncEntry> ordered;
    ordered.reserve(combined.size());
    for (const ThreadSyncEntry &entry : combined)
        ordered.append(entry);
    std::sort(ordered.begin(), ordered.end(),
              [](const ThreadSyncEntry &a, const ThreadSyncEntry &b) {
                  if (a.updatedAt != b.updatedAt)
                      return a.updatedAt > b.updatedAt;
                  return a.key > b.key;
              });
    QJsonObject threads;
    const int count = qMin(static_cast<int>(ordered.size()),
                           kMaxThreadHistoryPosts);
    int threadChars = 0;
    for (int i = 0; i < count; ++i) {
        const QJsonArray messages = truncateSyncMessages(
            ordered.at(i).messages, 20, 4000);
        const int chars = arrayContentChars(messages);
        if (chars > 0 && threadChars + chars > 10000)
            continue;
        threadChars += chars;
        QJsonObject entry;
        entry.insert(QStringLiteral("updated_at"),
                     static_cast<double>(ordered.at(i).updatedAt));
        entry.insert(QStringLiteral("messages"), messages);
        threads.insert(ordered.at(i).key, entry);
    }
    root.insert(QStringLiteral("threads"), threads);
    return QString::fromUtf8(
        QJsonDocument(root).toJson(QJsonDocument::Compact));
}

bool AiService::applySyncStateJson(const QByteArray &json, bool &changed,
                                   QString &error)
{
    changed = false;
    error.clear();
    if (json.size() > 2 * 1024 * 1024) {
        error = QStringLiteral("AI sync state is too large");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("AI sync state must be a JSON object");
        return false;
    }
    const QJsonObject root = doc.object();
    QJsonObject meta = loadSyncMeta();
    bool metaChanged = false;
    bool configWasChanged = false;
    bool historyWasChanged = false;

    const QJsonObject remoteConfig =
        root.value(QStringLiteral("config")).toObject();
    if (!remoteConfig.isEmpty()) {
        const qint64 ts =
            jsonTimeStamp(remoteConfig.value(QStringLiteral("updated_at")));
        ai::AiConfig candidate;
        QString remoteFields;
        QString verr;
        if (ts > 0 &&
            applyConfigSyncFields(remoteConfig, m_config, candidate,
                                  remoteFields, verr)) {
            const qint64 localTs =
                jsonTimeStamp(meta.value(QStringLiteral("config_updated_at")));
            const QString localFields = configSyncCanonical(m_config);
            if (ts > localTs ||
                (ts == localTs && remoteFields > localFields)) {
                if (remoteFields != localFields) {
                    if (!writePrivateFile(
                            configPath(),
                            QByteArray::fromStdString(
                                ai::aiConfigToStorageJson(candidate)))) {
                        error = QStringLiteral("cannot write AI config");
                        return false;
                    }
                    m_config = candidate;
                    configWasChanged = true;
                }
                meta.insert(QStringLiteral("config_updated_at"),
                            static_cast<double>(ts));
                metaChanged = true;
            }
        }
    }

    const QJsonObject remoteChat =
        root.value(QStringLiteral("chat")).toObject();
    if (!remoteChat.isEmpty()) {
        const qint64 ts =
            jsonTimeStamp(remoteChat.value(QStringLiteral("updated_at")));
        if (ts > 0) {
            const QJsonArray clean = sanitizeHistoryMessages(
                remoteChat.value(QStringLiteral("messages")).toArray(),
                kMaxChatHistoryMessages);
            const QString remoteCanon = arrayCanonical(clean);
            const QJsonDocument localDoc =
                QJsonDocument::fromJson(chatHistoryJson().toUtf8());
            const QJsonArray localClean = sanitizeHistoryMessages(
                localDoc.array(), kMaxChatHistoryMessages);
            const QString localCanon = arrayCanonical(localClean);
            const qint64 localTs =
                jsonTimeStamp(meta.value(QStringLiteral("chat_updated_at")));
            if (ts > localTs ||
                (ts == localTs && remoteCanon > localCanon)) {
                if (remoteCanon != localCanon) {
                    if (!writePrivateFile(
                            chatHistoryPath(),
                            QJsonDocument(clean).toJson(QJsonDocument::Compact))) {
                        error = QStringLiteral("cannot write AI chat history");
                        return false;
                    }
                    historyWasChanged = true;
                }
                meta.insert(QStringLiteral("chat_updated_at"),
                            static_cast<double>(ts));
                metaChanged = true;
            }
        }
    }

    const QJsonObject remoteThreads =
        root.value(QStringLiteral("threads")).toObject();
    if (!remoteThreads.isEmpty()) {
        QJsonObject posts = readThreadHistoryPosts(threadHistoryPath());
        QJsonObject normalizedPosts;
        for (auto it = posts.constBegin(); it != posts.constEnd(); ++it) {
            const QString key = normalizePostIdHex(it.key());
            if (key.isEmpty() || !it.value().isObject())
                continue;
            const QJsonArray messages = sanitizeHistoryMessages(
                it.value().toObject().value(QStringLiteral("messages")).toArray(),
                kMaxThreadHistoryMessages);
            if (messages.isEmpty())
                continue;
            QJsonObject entry;
            entry.insert(QStringLiteral("updated_at"),
                         it.value().toObject().value(QStringLiteral("updated_at")));
            entry.insert(QStringLiteral("messages"), messages);
            normalizedPosts.insert(key, entry);
        }
        QJsonObject threadMeta =
            meta.value(QStringLiteral("thread_updated_at")).toObject();
        bool threadFileChanged = false;
        bool threadMetaTouched = false;
        for (auto it = remoteThreads.constBegin();
             it != remoteThreads.constEnd(); ++it) {
            const QString key = normalizePostIdHex(it.key());
            if (key.isEmpty() || !it.value().isObject())
                continue;
            const QJsonObject remoteEntry = it.value().toObject();
            const qint64 ts = jsonTimeStamp(
                remoteEntry.value(QStringLiteral("updated_at")));
            if (ts <= 0)
                continue;
            const QJsonArray clean = sanitizeHistoryMessages(
                remoteEntry.value(QStringLiteral("messages")).toArray(),
                kMaxThreadHistoryMessages);
            const QString remoteCanon = arrayCanonical(clean);
            const QJsonObject localEntry =
                normalizedPosts.value(key).toObject();
            const QJsonArray localClean = sanitizeHistoryMessages(
                localEntry.value(QStringLiteral("messages")).toArray(),
                kMaxThreadHistoryMessages);
            const QString localCanon = arrayCanonical(localClean);
            const qint64 localTs = qMax(
                jsonTimeStamp(localEntry.value(QStringLiteral("updated_at"))),
                jsonTimeStamp(threadMeta.value(key)));
            if (ts > localTs ||
                (ts == localTs && remoteCanon > localCanon)) {
                if (remoteCanon != localCanon) {
                    if (clean.isEmpty()) {
                        normalizedPosts.remove(key);
                    } else {
                        QJsonObject entry;
                        entry.insert(QStringLiteral("updated_at"),
                                     static_cast<double>(ts));
                        entry.insert(QStringLiteral("messages"), clean);
                        normalizedPosts.insert(key, entry);
                    }
                    threadFileChanged = true;
                }
                threadMeta.insert(key, static_cast<double>(ts));
                threadMetaTouched = true;
            }
        }
        if (threadFileChanged) {
            if (normalizedPosts.size() > kMaxThreadHistoryPosts) {
                QVector<QPair<qint64, QString>> order;
                order.reserve(normalizedPosts.size());
                for (auto it = normalizedPosts.constBegin();
                     it != normalizedPosts.constEnd(); ++it) {
                    order.append({
                        jsonTimeStamp(it.value().toObject().value(
                            QStringLiteral("updated_at"))),
                        it.key()});
                }
                std::sort(order.begin(), order.end(),
                          [](const QPair<qint64, QString> &a,
                             const QPair<qint64, QString> &b) {
                              if (a.first != b.first)
                                  return a.first > b.first;
                              return a.second < b.second;
                          });
                for (int i = kMaxThreadHistoryPosts; i < order.size(); ++i)
                    normalizedPosts.remove(order.at(i).second);
            }
            if (!writeThreadHistoryPosts(threadHistoryPath(),
                                         normalizedPosts)) {
                error = QStringLiteral("cannot write AI thread history");
                return false;
            }
            historyWasChanged = true;
        }
        if (threadMetaTouched) {
            meta.insert(QStringLiteral("thread_updated_at"), threadMeta);
            metaChanged = true;
        }
    }

    if (metaChanged) {
        if (!saveSyncMeta(meta)) {
            error = QStringLiteral("cannot write AI sync metadata");
            return false;
        }
    }
    changed = configWasChanged || historyWasChanged;
    if (configWasChanged)
        emit configChanged();
    if (historyWasChanged)
        emit historyChanged();
    return true;
}
