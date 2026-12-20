#ifndef PEERIA_BYO_VM_CLIENT_H
#define PEERIA_BYO_VM_CLIENT_H

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

class QProcess;

/* Runs the app-side BYO-VM helper (`scripts/peeria-byo-vm.py`) over SSH.
   The helper receives the request (including any one-time password) on stdin,
   never on argv, and emits JSON progress lines. Passwords are never stored on
   this object or persisted; returned API tokens are forwarded to the C++
   controller/worker client and stripped from the QML-visible result map. */
class ByoVmClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool deployRunning READ deployRunning NOTIFY busyChanged)
    Q_PROPERTY(QString step READ step NOTIFY statusChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(QString error READ error NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap probeInfo READ probeInfo NOTIFY probeInfoChanged)
    Q_PROPERTY(QVariantMap lastResult READ lastResult NOTIFY resultChanged)
    Q_PROPERTY(QVariantList progressLog READ progressLog NOTIFY logChanged)

public:
    explicit ByoVmClient(const QString &dataDir, QObject *parent = nullptr);
    ~ByoVmClient() override;

    bool busy() const { return m_busy; }
    bool deployRunning() const {
        return m_busy && m_action == QLatin1String("deploy");
    }
    QString step() const { return m_step; }
    QString statusMessage() const { return m_status; }
    QString error() const { return m_error; }
    QVariantMap probeInfo() const { return m_probeInfo; }
    QVariantMap lastResult() const { return m_lastResult; }
    QVariantList progressLog() const { return m_progressLog; }

    Q_INVOKABLE void probe(const QVariantMap &request);
    Q_INVOKABLE void deploy(const QVariantMap &request);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clearResult();
    Q_INVOKABLE QString helperPath() const;

public slots:
    void reportError(const QString &message);

signals:
    void busyChanged();
    void statusChanged();
    void probeInfoChanged();
    void resultChanged();
    void logChanged();
    void primaryProvisioned(const QString &url, const QString &token,
                            const QString &name, const QString &identityPk);
    void workerInstalled(const QVariantMap &workerInfo);

private slots:
    void onReadyReadStandardOutput();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);

private:
    void startHelper(const QString &action, const QVariantMap &request);
    void handleLine(const QByteArray &line);
    void setStep(const QString &step, const QString &message);
    void setError(const QString &message);
    void appendLog(const QString &line);

    QString m_dataDir;
    QProcess *m_process = nullptr;
    QString m_action;
    bool m_busy = false;
    bool m_sawResult = false;
    QString m_step;
    QString m_status;
    QString m_error;
    QVariantMap m_probeInfo;
    QVariantMap m_lastResult;
    QVariantList m_progressLog;
    QByteArray m_stdoutBuffer;
};

#endif
