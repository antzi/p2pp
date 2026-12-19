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
    /* Run a catalog operation on the daemon thread. */
    void postCatalogAction(
        std::function<void(p2pp_daemon_t *, peeria::catalog::CatalogClient &)> action);

    /* Re-emit the contact list (e.g. after editing a contact). */
    void refreshContacts();

signals:
    void catalogChanged();
    void peerConnected(const QString &peerId);
    void peerDisconnected(const QString &peerId);
    void downloadStarted(const QString &infohash, const QString &name, quint64 total);
    void downloadProgress(const QString &infohash, size_t downloaded, size_t total);
    void downloadComplete(const QString &infohash);
    void messageReceived(const QByteArray &senderPk, const QString &msg);
    void errorOccurred(const QString &error);
    void daemonReady();
    void profilePublished(const QString &magnet);
    void profileLoaded(const QString &magnet);
    void identityRegenerated(const QString &newPkHex);
    void contactsLoaded(const QVector<ContactEntry> &contacts);
    void seedingStatsUpdated(const QString &infohash, const QString &name,
                             uint64_t totalSize, uint32_t numPieces,
                             uint64_t bytesServed, int connectedPeers,
                             int timesCompleted);
    void dhtStatsUpdated(int good, int dubious, int cached, int incoming);
    void torrentRemoved(const QString &infohash);
    void torrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                          const QString &name, quint64 size);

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
