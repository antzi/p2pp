#ifndef PEERIA_WORKER_CONTROLLER_CLIENT_H
#define PEERIA_WORKER_CONTROLLER_CLIENT_H

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

/* Thin Qt client for the primary Peeria Node child-node controller API.
   Used by the shared QML Child nodes page; provider credentials stay on the
   primary node and never enter QML or the app's controller config. */
class WorkerControllerClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString url READ url NOTIFY connectionChanged)
    Q_PROPERTY(QString token READ token NOTIFY connectionChanged)
    Q_PROPERTY(bool configured READ configured NOTIFY connectionChanged)
    Q_PROPERTY(QVariantList instances READ instances NOTIFY instancesChanged)
    Q_PROPERTY(QVariantList providers READ providers NOTIFY providersChanged)
    Q_PROPERTY(QVariantList auditEvents READ auditEvents NOTIFY auditChanged)
    Q_PROPERTY(QVariantMap lastJob READ lastJob NOTIFY lastJobChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool autoScale READ autoScale NOTIFY settingsChanged)
    Q_PROPERTY(int minWorkers READ minWorkers NOTIFY settingsChanged)
    Q_PROPERTY(int maxWorkers READ maxWorkers NOTIFY settingsChanged)
    Q_PROPERTY(int collectionsPerWorker READ collectionsPerWorker NOTIFY settingsChanged)
    Q_PROPERTY(QString primaryHost READ primaryHost NOTIFY providersChanged)
    Q_PROPERTY(int primaryPort READ primaryPort NOTIFY providersChanged)
    Q_PROPERTY(int dailyProvisionLimit READ dailyProvisionLimit NOTIFY providersChanged)

public:
    explicit WorkerControllerClient(const QString &dataDir,
                                    QObject *parent = nullptr);
    ~WorkerControllerClient() override;

    QString url() const { return m_url; }
    QString token() const { return m_token; }
    bool configured() const {
        return !m_url.trimmed().isEmpty() && !m_token.trimmed().isEmpty();
    }
    QVariantList instances() const { return m_instances; }
    QVariantList providers() const { return m_providers; }
    QVariantList auditEvents() const { return m_audit; }
    QVariantMap lastJob() const { return m_lastJob; }
    QString statusMessage() const { return m_status; }
    bool busy() const { return m_busy > 0; }
    bool autoScale() const { return m_autoScale; }
    int minWorkers() const { return m_minWorkers; }
    int maxWorkers() const { return m_maxWorkers; }
    int collectionsPerWorker() const { return m_collectionsPerWorker; }
    QString primaryHost() const { return m_primaryHost; }
    int primaryPort() const { return m_primaryPort; }
    int dailyProvisionLimit() const { return m_dailyProvisionLimit; }

    Q_INVOKABLE void setConnection(const QString &url, const QString &token);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void loadAudit();
    Q_INVOKABLE void deploy(const QString &provider, int count, bool dryRun = false);
    Q_INVOKABLE bool registerByoWorker(const QVariantMap &info);
    Q_INVOKABLE void scaleTo(int count, bool autoScale);
    Q_INVOKABLE void drainInstance(const QString &id);
    Q_INVOKABLE void removeInstance(const QString &id);

signals:
    void connectionChanged();
    void instancesChanged();
    void providersChanged();
    void auditChanged();
    void lastJobChanged();
    void statusChanged();
    void busyChanged();
    void settingsChanged();

private:
    void loadConfig();
    void saveConfig() const;
    void setStatus(const QString &message);
    void beginRequest(bool background = false);
    void endRequest(bool background = false);
    void request(const QString &method, const QString &path,
                 const QJsonObject &body,
                 std::function<void(bool, const QJsonObject &, const QString &)> done,
                 bool background = false);
    void refreshInternal(bool background);
    void handleJobResponse(const QJsonObject &obj);
    void refreshInstancesOnly(bool background = false);
    void applyInstances(const QJsonObject &obj);
    void applyJob(const QJsonObject &job);

    QString m_dataDir;
    QNetworkAccessManager *m_nam = nullptr;
    QTimer *m_timer = nullptr;
    QString m_url;
    QString m_token;
    QVariantList m_instances;
    QVariantList m_providers;
    QVariantList m_audit;
    QVariantMap m_lastJob;
    QString m_lastJobId;
    QString m_status;
    bool m_autoScale = false;
    int m_minWorkers = 1;
    int m_maxWorkers = 4;
    int m_collectionsPerWorker = 4;
    QString m_primaryHost;
    int m_primaryPort = 0;
    int m_dailyProvisionLimit = 0;
    int m_busy = 0;
};

#endif
