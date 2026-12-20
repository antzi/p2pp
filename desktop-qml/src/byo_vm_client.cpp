#include "byo_vm_client.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>

namespace {

QString cleanHelperMessage(const QString &message)
{
    QString out = message.trimmed();
    if (out.size() > 500)
        out = out.left(500) + QStringLiteral("…");
    return out;
}

} // namespace

ByoVmClient::ByoVmClient(const QString &dataDir, QObject *parent)
    : QObject(parent), m_dataDir(dataDir)
{
}

ByoVmClient::~ByoVmClient()
{
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(1000);
        }
        delete m_process;
        m_process = nullptr;
    }
}

QString ByoVmClient::helperPath() const
{
    const QString envPath = qEnvironmentVariable("PEERIA_BYO_HELPER");
    if (!envPath.trimmed().isEmpty())
        return envPath.trimmed();
    QStringList candidates;
#ifdef PEERIA_SOURCE_SCRIPTS_DIR
    candidates << QStringLiteral(PEERIA_SOURCE_SCRIPTS_DIR "/peeria-byo-vm.py");
#endif
    const QString appDir = QCoreApplication::applicationDirPath();
    candidates << appDir + QStringLiteral("/../share/peeria/scripts/peeria-byo-vm.py")
               << appDir + QStringLiteral("/scripts/peeria-byo-vm.py")
               << QStringLiteral("/usr/share/peeria/scripts/peeria-byo-vm.py")
               << QDir::currentPath() + QStringLiteral("/scripts/peeria-byo-vm.py");
    for (const QString &candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile())
            return info.absoluteFilePath();
    }
    return candidates.isEmpty() ? QString() : QDir::cleanPath(candidates.first());
}

void ByoVmClient::setStep(const QString &step, const QString &message)
{
    const QString cleanStep = cleanHelperMessage(step);
    const QString cleanMessage = cleanHelperMessage(message);
    bool changed = false;
    if (m_step != cleanStep) {
        m_step = cleanStep;
        changed = true;
    }
    if (!cleanMessage.isEmpty() && m_status != cleanMessage) {
        m_status = cleanMessage;
        changed = true;
    }
    if (changed)
        emit statusChanged();
}

void ByoVmClient::setError(const QString &message)
{
    const QString clean = cleanHelperMessage(message);
    m_error = clean;
    if (!clean.isEmpty())
        m_status = clean;
    emit statusChanged();
}

void ByoVmClient::appendLog(const QString &line)
{
    const QString clean = cleanHelperMessage(line);
    if (clean.isEmpty())
        return;
    m_progressLog.append(clean);
    while (m_progressLog.size() > 40)
        m_progressLog.removeFirst();
    emit logChanged();
}

void ByoVmClient::reportError(const QString &message)
{
    setError(message);
}

void ByoVmClient::clearResult()
{
    if (m_busy)
        return;
    m_error.clear();
    m_step.clear();
    m_status.clear();
    m_lastResult.clear();
    m_probeInfo.clear();
    m_progressLog.clear();
    emit statusChanged();
    emit resultChanged();
    emit probeInfoChanged();
    emit logChanged();
}

void ByoVmClient::probe(const QVariantMap &request)
{
    startHelper(QStringLiteral("probe"), request);
}

void ByoVmClient::deploy(const QVariantMap &request)
{
    startHelper(QStringLiteral("deploy"), request);
}

void ByoVmClient::cancel()
{
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    setError(QStringLiteral("Cancelled"));
    m_process->kill();
}

void ByoVmClient::startHelper(const QString &action, const QVariantMap &request)
{
    if (m_busy) {
        setError(QStringLiteral("A server operation is already running"));
        return;
    }
    const QString helper = helperPath();
    if (helper.isEmpty() || !QFileInfo::exists(helper) || !QFileInfo(helper).isFile()) {
        setError(QStringLiteral("BYO-VM helper not found: %1").arg(helper));
        return;
    }
    QVariantMap payload = request;
    payload.insert(QStringLiteral("action"), action);
    payload.insert(QStringLiteral("app_key_path"),
                   m_dataDir + QStringLiteral("/byo_vm_ed25519"));
    const QJsonObject obj = QJsonObject::fromVariantMap(payload);
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    m_action = action;
    m_sawResult = false;
    m_error.clear();
    m_progressLog.clear();
    m_stdoutBuffer.clear();
    if (action == QLatin1String("probe")) {
        m_probeInfo.clear();
        emit probeInfoChanged();
    } else if (action == QLatin1String("deploy")) {
        m_lastResult.clear();
        emit resultChanged();
    }
    m_step = action == QLatin1String("probe") ? QStringLiteral("Checking VM")
                                              : QStringLiteral("Connecting");
    m_status = action == QLatin1String("probe")
        ? QStringLiteral("Inspecting the VM over SSH…")
        : QStringLiteral("Connecting to the VM over SSH…");
    m_busy = true;
    emit statusChanged();
    emit logChanged();
    emit busyChanged();

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::SeparateChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    QString python = env.value(QStringLiteral("PEERIA_BYO_PYTHON"));
    if (python.trimmed().isEmpty())
        python = QStringLiteral("python3");
    connect(m_process, &QProcess::readyReadStandardOutput, this,
            &ByoVmClient::onReadyReadStandardOutput);
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ByoVmClient::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this,
            &ByoVmClient::onProcessError);
    m_process->start(python, QStringList() << helper);
    if (!m_process->waitForStarted(5000)) {
        setError(QStringLiteral("Could not start BYO-VM helper: %1")
                     .arg(m_process->errorString()));
        m_process->deleteLater();
        m_process = nullptr;
        m_busy = false;
        emit busyChanged();
        return;
    }
    m_process->write(bytes);
    m_process->closeWriteChannel();
}

void ByoVmClient::onReadyReadStandardOutput()
{
    if (!m_process)
        return;
    m_stdoutBuffer += m_process->readAllStandardOutput();
    int newline = -1;
    while ((newline = m_stdoutBuffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_stdoutBuffer.left(newline);
        m_stdoutBuffer.remove(0, newline + 1);
        handleLine(line);
    }
}

void ByoVmClient::handleLine(const QByteArray &line)
{
    const QByteArray trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed);
    if (!doc.isObject())
        return;
    const QJsonObject obj = doc.object();
    const QString event = obj.value(QStringLiteral("event")).toString();
    if (event == QLatin1String("progress")) {
        const QString step = obj.value(QStringLiteral("step")).toString();
        const QString message = obj.value(QStringLiteral("message")).toString();
        if (!step.isEmpty() || !message.isEmpty())
            setStep(step, message);
        if (!message.isEmpty())
            appendLog(message);
        return;
    }
    if (event != QLatin1String("result"))
        return;
    m_sawResult = true;
    const bool ok = obj.value(QStringLiteral("ok")).toBool(false);
    if (!ok) {
        const QString err = obj.value(QStringLiteral("error")).toString(
            QStringLiteral("Server operation failed"));
        setError(err);
        appendLog(err);
        return;
    }
    if (m_action == QLatin1String("probe")) {
        m_probeInfo = obj.value(QStringLiteral("probe")).toObject().toVariantMap();
        emit probeInfoChanged();
        setStep(QStringLiteral("Ready"), QStringLiteral("VM checked successfully"));
        appendLog(QStringLiteral("VM checked successfully"));
        return;
    }

    // Deployment result. Keep tokens out of the QML-visible map; forward them
    // only to the C++ controller client through dedicated signals.
    m_lastResult = obj.toVariantMap();
    const QString role = obj.value(QStringLiteral("role")).toString();
    const QString primaryUrl = obj.value(QStringLiteral("http_url")).toString();
    const QString primaryToken = obj.value(QStringLiteral("api_token")).toString();
    const QString primaryName = obj.value(QStringLiteral("name")).toString();
    const QString identity = obj.value(QStringLiteral("identity_pk")).toString();
    QVariantMap workerInfo = obj.toVariantMap();
    const QString workerToken = obj.value(QStringLiteral("worker_api_token")).toString();
    m_lastResult.remove(QStringLiteral("api_token"));
    m_lastResult.remove(QStringLiteral("worker_api_token"));
    emit resultChanged();

    if (role == QLatin1String("primary")) {
        m_step = QStringLiteral("Done");
        m_status = QStringLiteral("Primary server installed and connected");
        emit statusChanged();
        appendLog(m_status);
        if (!primaryUrl.isEmpty() && !primaryToken.isEmpty())
            emit primaryProvisioned(primaryUrl, primaryToken, primaryName, identity);
    } else if (role == QLatin1String("worker")) {
        m_step = QStringLiteral("Done");
        m_status = QStringLiteral("Worker installed; registering with primary server");
        emit statusChanged();
        appendLog(m_status);
        if (!workerToken.isEmpty()) {
            workerInfo.insert(QStringLiteral("worker_api_token"), workerToken);
            emit workerInstalled(workerInfo);
        }
    }
}

void ByoVmClient::onProcessError(QProcess::ProcessError error)
{
    if (!m_process)
        return;
    if (error == QProcess::FailedToStart) {
        setError(QStringLiteral("Could not start BYO-VM helper: %1")
                     .arg(m_process->errorString()));
    }
}

void ByoVmClient::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (!m_process)
        return;
    onReadyReadStandardOutput();
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        handleLine(m_stdoutBuffer);
        m_stdoutBuffer.clear();
    }
    if (!m_sawResult && m_error.isEmpty()) {
        if (exitStatus == QProcess::CrashExit)
            setError(QStringLiteral("BYO-VM helper crashed"));
        else
            setError(QStringLiteral("BYO-VM helper exited with code %1").arg(exitCode));
    }
    QProcess *finished = m_process;
    m_process = nullptr;
    finished->deleteLater();
    if (m_busy) {
        m_busy = false;
        emit busyChanged();
    }
}
