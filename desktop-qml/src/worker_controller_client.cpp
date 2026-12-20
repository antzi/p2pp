#include "worker_controller_client.h"

#include <QDir>
#include <algorithm>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

WorkerControllerClient::WorkerControllerClient(const QString &dataDir,
                                               QObject *parent)
    : QObject(parent),
      m_dataDir(dataDir),
      m_nam(new QNetworkAccessManager(this))
{
    loadConfig();
    m_timer = new QTimer(this);
    m_timer->setInterval(3000);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        if (!m_url.isEmpty())
            refreshInternal(true);
    });
    m_timer->start();
}

WorkerControllerClient::~WorkerControllerClient() = default;

void WorkerControllerClient::loadConfig()
{
    m_url = QStringLiteral("http://127.0.0.1:8787");
    QFile f(m_dataDir + QStringLiteral("/controller.json"));
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            const QString fileUrl = obj.value(QStringLiteral("url")).toString();
            if (!fileUrl.trimmed().isEmpty())
                m_url = fileUrl.trimmed();
            m_token = obj.value(QStringLiteral("token")).toString();
        }
    }
    const QString envUrl = qEnvironmentVariable("PEERIA_CONTROLLER_URL");
    if (!envUrl.trimmed().isEmpty())
        m_url = envUrl.trimmed();
    const QString envToken = qEnvironmentVariable("PEERIA_CONTROLLER_TOKEN");
    if (!envToken.isEmpty())
        m_token = envToken;
    m_url = m_url.trimmed();
}

void WorkerControllerClient::saveConfig() const
{
    QDir().mkpath(m_dataDir);
    QJsonObject obj;
    obj.insert(QStringLiteral("url"), m_url);
    obj.insert(QStringLiteral("token"), m_token);
    QFile f(m_dataDir + QStringLiteral("/controller.json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
}

void WorkerControllerClient::setConnection(const QString &url,
                                           const QString &token)
{
    const QString cleanUrl = url.trimmed();
    if (cleanUrl == m_url && token == m_token)
        return;
    if (!cleanUrl.isEmpty()) {
        const QUrl parsed(cleanUrl);
        if (!parsed.isValid() ||
            (parsed.scheme() != QLatin1String("http") &&
             parsed.scheme() != QLatin1String("https")) ||
            parsed.host().isEmpty()) {
            setStatus(QStringLiteral("Controller URL must start with http:// or https://"));
            return;
        }
    }
    m_url = cleanUrl;
    m_token = token;
    saveConfig();
    emit connectionChanged();
    if (m_url.isEmpty()) {
        m_instances.clear();
        m_providers.clear();
        emit instancesChanged();
        emit providersChanged();
        setStatus(QStringLiteral("Not connected to a primary node controller"));
        return;
    }
    setStatus(QStringLiteral("Connecting to primary node controller…"));
    refresh();
}

void WorkerControllerClient::setStatus(const QString &message)
{
    if (m_status == message)
        return;
    m_status = message;
    emit statusChanged();
}

void WorkerControllerClient::beginRequest(bool background)
{
    if (background)
        return;
    if (m_busy++ == 0)
        emit busyChanged();
}

void WorkerControllerClient::endRequest(bool background)
{
    if (background)
        return;
    if (m_busy > 0)
        --m_busy;
    if (m_busy == 0)
        emit busyChanged();
}

void WorkerControllerClient::request(
    const QString &method, const QString &path, const QJsonObject &body,
    std::function<void(bool, const QJsonObject &, const QString &)> done,
    bool background)
{
    if (m_url.isEmpty()) {
        done(false, QJsonObject(), QStringLiteral("Controller URL is not configured"));
        return;
    }
    QUrl url(m_url);
    QString basePath = url.path();
    while (basePath.endsWith(QLatin1Char('/')))
        basePath.chop(1);
    QString requestPath = path;
    QString requestQuery;
    const int queryPos = requestPath.indexOf(QLatin1Char('?'));
    if (queryPos >= 0) {
        requestQuery = requestPath.mid(queryPos + 1);
        requestPath = requestPath.left(queryPos);
    }
    url.setPath(basePath + requestPath);
    if (!requestQuery.isEmpty())
        url.setQuery(requestQuery, QUrl::StrictMode);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json"));
    if (!m_token.isEmpty())
        req.setRawHeader("X-Peeria-Token", m_token.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);
    QByteArray payload;
    if (method != QLatin1String("GET"))
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = m_nam->sendCustomRequest(req, method.toUtf8(), payload);
    beginRequest(background);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done, background]() {
        endRequest(background);
        reply->deleteLater();
        const int httpStatus = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        QJsonObject obj;
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isObject())
            obj = doc.object();
        if (reply->error() != QNetworkReply::NoError) {
            QString message = obj.value(QStringLiteral("error")).toString();
            if (message.isEmpty())
                message = reply->errorString();
            done(false, obj, message);
            return;
        }
        if (httpStatus < 200 || httpStatus >= 300) {
            QString message = obj.value(QStringLiteral("error")).toString();
            if (message.isEmpty())
                message = QStringLiteral("Controller API HTTP %1").arg(httpStatus);
            done(false, obj, message);
            return;
        }
        done(true, obj, QString());
    });
}

void WorkerControllerClient::applyInstances(const QJsonObject &obj)
{
    m_instances = obj.value(QStringLiteral("instances")).toArray().toVariantList();
    const bool autoScale = obj.value(QStringLiteral("auto_scale")).toBool(m_autoScale);
    const int minWorkers = obj.value(QStringLiteral("min_workers")).toInt(m_minWorkers);
    const int maxWorkers = obj.value(QStringLiteral("max_workers")).toInt(m_maxWorkers);
    const int cpw = obj.value(QStringLiteral("collections_per_worker")).toInt(m_collectionsPerWorker);
    bool settingsChangedNow = autoScale != m_autoScale || minWorkers != m_minWorkers ||
                              maxWorkers != m_maxWorkers || cpw != m_collectionsPerWorker;
    m_autoScale = autoScale;
    m_minWorkers = minWorkers;
    m_maxWorkers = maxWorkers;
    m_collectionsPerWorker = cpw;
    emit instancesChanged();
    if (settingsChangedNow)
        emit settingsChanged();
}

void WorkerControllerClient::applyJob(const QJsonObject &job)
{
    m_lastJob = job.toVariantMap();
    m_lastJobId = job.value(QStringLiteral("id")).toString(m_lastJobId);
    emit lastJobChanged();
}

void WorkerControllerClient::handleJobResponse(const QJsonObject &obj)
{
    const QJsonObject job = obj.value(QStringLiteral("job")).toObject();
    if (job.isEmpty()) {
        setStatus(QStringLiteral("Controller did not return a job"));
        return;
    }
    applyJob(job);
    setStatus(QStringLiteral("Job %1 %2")
                  .arg(job.value(QStringLiteral("id")).toString(),
                       job.value(QStringLiteral("status")).toString()));
    refresh();
}

void WorkerControllerClient::refresh()
{
    refreshInternal(false);
}

void WorkerControllerClient::refreshInternal(bool background)
{
    if (m_url.isEmpty()) {
        setStatus(QStringLiteral("Set a primary node controller URL first"));
        return;
    }
    request(QStringLiteral("GET"), QStringLiteral("/api/workers/providers"),
            QJsonObject(), [this, background](bool ok, const QJsonObject &obj,
                                              const QString &err) {
        if (!ok) {
            if (!background)
                setStatus(QStringLiteral("Controller unavailable: %1").arg(err));
            return;
        }
        m_providers = obj.value(QStringLiteral("providers")).toArray().toVariantList();
        m_primaryHost = obj.value(QStringLiteral("primary_host")).toString();
        m_primaryPort = obj.value(QStringLiteral("primary_port")).toInt();
        m_dailyProvisionLimit = obj.value(QStringLiteral("daily_provision_limit")).toInt();
        emit providersChanged();
    }, background);
    refreshInstancesOnly(background);
    if (!m_lastJobId.isEmpty()) {
        const QString jobId = m_lastJobId;
        request(QStringLiteral("GET"),
                QStringLiteral("/api/workers/jobs/") +
                    QString::fromLatin1(QUrl::toPercentEncoding(jobId)),
                QJsonObject(), [this, jobId, background](bool ok, const QJsonObject &obj,
                                                         const QString &) {
            if (!ok)
                return;
            const QJsonObject job = obj.value(QStringLiteral("job")).toObject();
            if (job.isEmpty())
                return;
            const QString oldStatus = m_lastJob.value(QStringLiteral("status")).toString();
            const QString newStatus = job.value(QStringLiteral("status")).toString();
            applyJob(job);
            if (newStatus != oldStatus &&
                (newStatus == QLatin1String("completed") ||
                 newStatus == QLatin1String("failed"))) {
                setStatus(QStringLiteral("Job %1 %2").arg(jobId, newStatus));
                refreshInstancesOnly(background);
                loadAudit();
            }
        }, background);
    }
}

void WorkerControllerClient::refreshInstancesOnly(bool background)
{
    request(QStringLiteral("GET"), QStringLiteral("/api/workers/instances"),
            QJsonObject(), [this, background](bool ok, const QJsonObject &obj,
                                              const QString &err) {
        if (!ok) {
            if (!background)
                setStatus(QStringLiteral("Controller unavailable: %1").arg(err));
            return;
        }
        applyInstances(obj);
        if (!background)
            setStatus(QStringLiteral("Connected to primary node controller"));
    }, background);
}

void WorkerControllerClient::loadAudit()
{
    request(QStringLiteral("GET"), QStringLiteral("/api/workers/audit?limit=100"),
            QJsonObject(), [this](bool ok, const QJsonObject &obj, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Audit load failed: %1").arg(err));
            return;
        }
        m_audit = obj.value(QStringLiteral("events")).toArray().toVariantList();
        std::reverse(m_audit.begin(), m_audit.end());
        emit auditChanged();
    });
}

void WorkerControllerClient::deploy(const QString &provider, int count,
                                    bool dryRun)
{
    QJsonObject body;
    body.insert(QStringLiteral("provider"), provider.trimmed());
    body.insert(QStringLiteral("count"), qBound(1, count, 32));
    body.insert(QStringLiteral("dry_run"), dryRun);
    setStatus(dryRun ? QStringLiteral("Planning deployment…")
                     : QStringLiteral("Requesting deployment…"));
    request(QStringLiteral("POST"), QStringLiteral("/api/workers/deploy"), body,
            [this](bool ok, const QJsonObject &obj, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Deploy failed: %1").arg(err));
            return;
        }
        handleJobResponse(obj);
    });
}

bool WorkerControllerClient::registerByoWorker(const QVariantMap &info)
{
    if (!configured()) {
        setStatus(QStringLiteral("Connect to a primary node controller first"));
        return false;
    }
    const QString host = info.value(QStringLiteral("host")).toString().trimmed();
    const QString endpoint = info.value(QStringLiteral("endpoint")).toString().trimmed();
    const QString httpUrl = info.value(QStringLiteral("http_url")).toString().trimmed();
    const QString workerToken = info.value(QStringLiteral("worker_api_token")).toString();
    if (host.isEmpty() || endpoint.isEmpty() || httpUrl.isEmpty() ||
        workerToken.isEmpty()) {
        setStatus(QStringLiteral("BYO-VM worker registration is missing installation details"));
        return false;
    }
    QJsonObject body;
    body.insert(QStringLiteral("host"), host);
    body.insert(QStringLiteral("endpoint"), endpoint);
    body.insert(QStringLiteral("http_url"), httpUrl);
    body.insert(QStringLiteral("worker_api_token"), workerToken);
    if (info.contains(QStringLiteral("public_host"))) {
        // host is the placement label; public_host is already folded into URLs.
    }
    QJsonObject placement;
    placement.insert(QStringLiteral("provider"), QStringLiteral("byo-vm"));
    placement.insert(QStringLiteral("host"), host);
    if (info.contains(QStringLiteral("region")))
        placement.insert(QStringLiteral("region"),
                         info.value(QStringLiteral("region")).toString());
    body.insert(QStringLiteral("placement"), placement);
    setStatus(QStringLiteral("Registering BYO-VM worker with primary controller…"));
    request(QStringLiteral("POST"), QStringLiteral("/api/workers/byo"), body,
            [this](bool ok, const QJsonObject &obj, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Worker registration failed: %1").arg(err));
            return;
        }
        handleJobResponse(obj);
    });
    return true;
}

void WorkerControllerClient::scaleTo(int count, bool autoScale)
{
    QJsonObject body;
    body.insert(QStringLiteral("auto_scale"), autoScale);
    if (count >= 0)
        body.insert(QStringLiteral("count"), qBound(0, count, 64));
    setStatus(QStringLiteral("Requesting scale change…"));
    request(QStringLiteral("POST"), QStringLiteral("/api/workers/scale"), body,
            [this](bool ok, const QJsonObject &obj, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Scale failed: %1").arg(err));
            return;
        }
        handleJobResponse(obj);
    });
}

void WorkerControllerClient::drainInstance(const QString &id)
{
    request(QStringLiteral("POST"),
            QStringLiteral("/api/workers/instances/") +
                QString::fromLatin1(QUrl::toPercentEncoding(id)) +
                QStringLiteral("/drain"),
            QJsonObject(), [this, id](bool ok, const QJsonObject &, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Drain failed: %1").arg(err));
            return;
        }
        setStatus(QStringLiteral("Draining %1").arg(id));
        refreshInstancesOnly();
    });
}

void WorkerControllerClient::removeInstance(const QString &id)
{
    request(QStringLiteral("POST"),
            QStringLiteral("/api/workers/instances/") +
                QString::fromLatin1(QUrl::toPercentEncoding(id)) +
                QStringLiteral("/remove"),
            QJsonObject(), [this, id](bool ok, const QJsonObject &, const QString &err) {
        if (!ok) {
            setStatus(QStringLiteral("Remove failed: %1").arg(err));
            return;
        }
        setStatus(QStringLiteral("Removed %1").arg(id));
        refreshInstancesOnly();
        loadAudit();
    });
}
