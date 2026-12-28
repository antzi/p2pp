#ifndef PEERIA_AI_SERVICE_H
#define PEERIA_AI_SERVICE_H

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <deque>
#include <memory>

#include "ai_assist.h"

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

/* Device-local AI provider client used by the Qt Quick desktop and Android
   apps. Configuration and the write-only API key are stored in mode-0600
   <data-dir>/ai_config.json and are never exposed to QML. The API key is never
   included in own-device sync; optional cross-device sync of non-secret
   settings and bounded histories only runs when sync_enabled is opted in and
   uses the existing encrypted own-device channel. Requests stream
   OpenAI-compatible SSE through the shared ai_assist parser. */
class AiService : public QObject {
    Q_OBJECT
public:
    explicit AiService(const QString &dataDir, QObject *parent = nullptr);
    ~AiService() override;

    bool enabled() const { return m_config.enabled; }
    bool allowRemote() const { return m_config.allow_remote; }
    bool syncEnabled() const { return m_config.sync_enabled; }
    bool useRelay() const { return m_config.use_relay; }
    bool relayAvailable() const {
        return !m_relayUrl.isEmpty() && !m_relayToken.isEmpty();
    }
    QString endpoint() const;
    QString model() const;
    bool hasApiKey() const { return !m_config.api_key.empty(); }
    bool ready() const;
    double temperature() const { return m_config.temperature; }
    double topP() const { return m_config.top_p; }
    QString systemPrompt() const;
    int timeoutMs() const { return m_config.timeout_ms; }
    int maxOutputTokens() const { return m_config.max_output_tokens; }
    int maxContextChars() const { return m_config.max_context_chars; }
    int maxHistoryMessages() const { return m_config.max_history_messages; }
    int maxRequestsPerMinute() const { return m_config.max_requests_per_minute; }
    bool active() const { return m_reply != nullptr; }
    const peeria::ai::AiConfig &config() const { return m_config; }

    /* Safe status map without the API key (enabled/ready/has_api_key/limits). */
    QVariantMap status() const;

    bool saveConfig(bool enabled, bool allowRemote, const QString &endpoint,
                    const QString &model, const QString &apiKey,
                    bool clearApiKey, int timeoutMs, int maxOutputTokens,
                    int maxContextChars, int maxRate, QString &error);
    bool saveConfig(bool enabled, bool allowRemote, const QString &endpoint,
                    const QString &model, const QString &apiKey,
                    bool clearApiKey, int timeoutMs, int maxOutputTokens,
                    int maxContextChars, int maxRate, double temperature,
                    double topP, const QString &systemPrompt,
                    int maxHistoryMessages, QString &error);
    bool setSyncEnabled(bool enabled, QString &error);
    bool setUseRelay(bool enabled, QString &error);
    void setRelayConnection(const QString &url, const QString &token);
    bool clearApiKey(QString &error);

    /* Start a prompt built with shared buildAiPrompt(). Returns false with an
       error before any network request when disabled/unconfigured/rate-limited
       or when another request is still running. */
    bool startPrompt(const QString &taskName,
                     const peeria::ai::AiPrompt &prompt,
                     int &requestId, QString &error);
    bool cancelRequest(int requestId = 0);

    /* Device-local AI chat history (mode-0600 JSON; optional encrypted
       own-device sync when sync_enabled). */
    QString chatHistoryJson() const;
    bool saveChatHistoryJson(const QString &jsonText, QString &error);
    void clearChatHistory();

    /* Device-local per-post AI thread conversation history (mode-0600 JSON,
       bounded; optional encrypted own-device sync when sync_enabled). */
    QString threadHistoryJson(const QString &postId) const;
    bool saveThreadHistoryJson(const QString &postId, const QString &jsonText,
                               QString &error);
    void clearThreadHistory(const QString &postId);

    /* Opt-in encrypted own-device sync payload helpers. The exported object
       never contains the API key; config/history merges use last-writer-wins
       with deterministic timestamp/canonical tie-breaks and bounded sizes. */
    QString syncStateJson() const;
    bool applySyncStateJson(const QByteArray &json, bool &changed,
                            QString &error);

signals:
    void configChanged();
    void historyChanged();
    void activeChanged();
    void requestStarted(int requestId, const QString &task);
    void delta(int requestId, const QString &text);
    void done(int requestId, const QString &text, const QString &model);
    void error(int requestId, const QString &message);
    void cancelled(int requestId);

private:
    QString configPath() const;
    QString chatHistoryPath() const;
    QString threadHistoryPath() const;
    QString syncMetaPath() const;
    QJsonObject loadSyncMeta() const;
    bool saveSyncMeta(const QJsonObject &meta) const;
    void loadConfig();
    bool allowRequestNow();
    void handleBytes(const QByteArray &bytes);
    void handleRelayBytes(const QByteArray &bytes);
    bool processRelayFrame(const QByteArray &frame);
    bool processEvents(const std::vector<peeria::ai::AiStreamEvent> &events);
    void finishReply();
    void failActive(const QString &message);
    void cleanupActive();

    QString m_dataDir;
    peeria::ai::AiConfig m_config;
    QNetworkAccessManager *m_nam = nullptr;
    QNetworkReply *m_reply = nullptr;
    QTimer *m_timeout = nullptr;
    std::unique_ptr<peeria::ai::AiStreamParser> m_parser;
    int m_nextId = 0;
    int m_activeId = 0;
    QString m_activeTask;
    QString m_activeOutput;
    QString m_activeModel;
    QString m_activeError;
    QString m_secret;
    QString m_relayUrl;
    QString m_relayToken;
    QByteArray m_rawBody;
    QByteArray m_relayBuffer;
    QByteArray m_contentType;
    bool m_contentIsSse = false;
    bool m_headersChecked = false;
    bool m_relayMode = false;
    bool m_sawDelta = false;
    bool m_sawDone = false;
    bool m_sawError = false;
    std::deque<qint64> m_requestTimes;
};

#endif
