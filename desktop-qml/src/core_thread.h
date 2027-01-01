#ifndef P2PP_CORE_THREAD_H
#define P2PP_CORE_THREAD_H

#include <QThread>
#include <QMutex>
#include <atomic>
#include <functional>
#include <memory>
#include <QVector>
#include <QPair>
#include <QByteArray>
#include <QString>
#include "p2pp_compat.h"
#include "contact_entry.h"

namespace peeria {
namespace catalog {
class CatalogClient;
}
}

class CoreThread : public QThread {
    Q_OBJECT
public:
    explicit CoreThread(const p2pp_config_t *config, QObject *parent = nullptr);
    ~CoreThread() override;

    void requestStop();
    /* Stop the daemon and wait until the worker thread has fully exited.
       Never destroys a running QThread (which aborts the process). */
    void stopAndWait();
    bool isDaemonReady() const { return m_daemonReady; }
    bool isCatalogReady() const { return m_catalogReady.load(); }
    QByteArray identityPkHex() const { return m_identityPkHex; }
    QByteArray devicePkHex() const { return m_devicePkHex; }
    bool isDelegatedDevice() const { return m_delegatedDevice; }
    qint64 deviceCertExpiresAt() const { return m_deviceCertExpiresAt; }
    int deviceCertDaysLeft() const { return m_deviceCertDaysLeft; }
    QString deviceCertSerial() const { return m_deviceCertSerial; }
    QString profileName() const { return m_profileName; }

    void postAction(std::function<void(p2pp_daemon_t *)> action);
    /* Ask a peer for a specific author's catalog feed segments (used after
       receiving a private contact share so the subject profile is verified). */
    void requestCatalogAuthor(const QString &recipientPkHex,
                              const QString &authorPkHex,
                              quint64 afterSeq = 0);
    /* Run a catalog operation on the daemon thread. */
    void postCatalogAction(
        std::function<void(p2pp_daemon_t *, peeria::catalog::CatalogClient &)> action);
    /* Blocking catalog operation on the daemon thread (used by the local
       media streaming server from its worker thread). */
    bool callCatalogSync(
        std::function<void(p2pp_daemon_t *, peeria::catalog::CatalogClient &)> action,
        int timeout_ms = 10000);
    /* Decrypt an own-device crypto_box_seal payload using this device's
       certificate encryption secret (runs on the daemon thread). */
    bool openDeviceSealed(const QByteArray &cipher, QByteArray &plain,
                          int timeout_ms = 5000);

    /* Toggle BEP-43 read-only DHT mode on the running daemon. */
    void setDhtReadOnly(bool enabled);
    /* Re-emit the contact list (e.g. after editing a contact). */
    void refreshContacts();

signals:
    void catalogChanged();
    void liveChanged(const QString &eventId);
    void liveStateChanged(const QString &eventId);
    void peerConnected(const QString &peerId);
    void peerDisconnected(const QString &peerId);
    void messageReceived(const QByteArray &senderPk, const QString &msg);
    void errorOccurred(const QString &error);
    void daemonReady();
    void contactsLoaded(const QVector<ContactEntry> &contacts);
    void dhtStatsUpdated(int good, int dubious, int cached, int incoming);

protected:
    void run() override;

private:
    static void eventCallback(const p2pp_event_t *event, void *userdata);
    static void actionTrampoline(void *userdata);
    void emitContacts();
    bool initCatalog(p2pp_daemon_t *d);
    void notifyCatalogChanged();

    struct ActionWrapper {
        CoreThread *self;
        std::function<void(p2pp_daemon_t *)> fn;
    };

    p2pp_daemon_t *m_daemon = nullptr;
    p2pp_config_t m_config;
    bool m_daemonReady = false;
    bool m_stopRequested = false;
    QByteArray m_identityPkHex;
    QByteArray m_devicePkHex;
    bool m_delegatedDevice = false;
    qint64 m_deviceCertExpiresAt = 0;
    int m_deviceCertDaysLeft = 0;
    QString m_deviceCertSerial;
    QString m_profileName;
    std::unique_ptr<peeria::catalog::CatalogClient> m_catalog;
    std::atomic<bool> m_catalogReady{false};
    QMutex m_mutex;
};

#endif
