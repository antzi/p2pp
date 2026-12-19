#include "core_thread.h"
#include <QDebug>
#include <cstring>
#include <ctime>
extern "C" {
#include "p2pp/identity.h"
}

CoreThread::CoreThread(const p2pp_config_t *config, QObject *parent)
    : QThread(parent)
{
    std::memcpy(&m_config, config, sizeof(m_config));
    qRegisterMetaType<QVector<ContactEntry>>("QVector<ContactEntry>");
}

void CoreThread::emitContacts()
{
    if (!m_daemon) return;
    p2pp_contact_t contacts[64];
    int count = 0;
    if (p2pp_daemon_list_contacts(m_daemon, contacts, 64, &count) != 0)
        return;

    QVector<ContactEntry> list;
    list.reserve(count);
    for (int i = 0; i < count; i++) {
        ContactEntry e;
        e.pk = QByteArray(reinterpret_cast<const char *>(contacts[i].pk), 32);
        e.name = QString::fromUtf8(contacts[i].name);
        e.autoDownload = contacts[i].auto_download != 0;
        list.append(e);
    }
    emit contactsLoaded(list);
}

void CoreThread::refreshContacts()
{
    postAction([this](p2pp_daemon_t *) { emitContacts(); });
}

CoreThread::~CoreThread()
{
    stopAndWait();
}

void CoreThread::requestStop()
{
    QMutexLocker lock(&m_mutex);
    m_stopRequested = true;
    if (m_daemon)
        p2pp_daemon_stop(m_daemon);
}

void CoreThread::stopAndWait()
{
    requestStop();
    if (!isRunning())
        return;
    if (!wait(15000)) {
        qWarning("CoreThread: daemon shutdown is taking longer than expected; waiting for it to finish");
        /* QThread aborts the process if destroyed while running, so always
           wait for the worker thread to exit cleanly. */
        wait();
    }
}

void CoreThread::postAction(std::function<void(p2pp_daemon_t *)> action)
{
    QMutexLocker lock(&m_mutex);
    if (!m_daemon || !m_daemonReady) return;

    auto *wrapper = new ActionWrapper{this, std::move(action)};
    p2pp_daemon_post(m_daemon, actionTrampoline, wrapper);
}

void CoreThread::actionTrampoline(void *userdata)
{
    auto *wrapper = static_cast<ActionWrapper *>(userdata);
    if (wrapper->self->m_daemon)
        wrapper->fn(wrapper->self->m_daemon);
    delete wrapper;
}

void CoreThread::run()
{
    p2pp_daemon_t *d = p2pp_daemon_create(&m_config);
    if (!d) {
        emit errorOccurred(QStringLiteral("Failed to create daemon"));
        return;
    }

    {
        QMutexLocker lock(&m_mutex);
        m_daemon = d;
        if (m_stopRequested)
            p2pp_daemon_stop(d);
    }

    p2pp_daemon_set_event_cb(d, eventCallback, this);

    const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
    if (pk) {
        m_identityPkHex = QByteArray(reinterpret_cast<const char *>(pk), 32).toHex();
    }
    const uint8_t *dev_pk = p2pp_daemon_get_device_pk(d);
    if (dev_pk)
        m_devicePkHex = QByteArray(reinterpret_cast<const char *>(dev_pk), 32).toHex();
    m_delegatedDevice = p2pp_daemon_is_delegated_device(d) != 0;
    {
        char cert_token[1024] = {0};
        p2pp_device_cert_t cert;
        if (p2pp_daemon_get_device_cert_token(d, cert_token, sizeof(cert_token)) == 0 &&
            p2pp_device_cert_from_token(cert_token, &cert) == 0) {
            m_deviceCertExpiresAt = static_cast<qint64>(cert.expires_at);
            m_deviceCertSerial = QString::fromLatin1(cert.serial);
            const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
            m_deviceCertDaysLeft = cert.expires_at > now
                ? static_cast<int>((cert.expires_at - now + 86399ULL) / 86400ULL)
                : 0;
        }
    }

    const char *pname = p2pp_daemon_get_profile_name(d);
    if (pname)
        m_profileName = QString::fromUtf8(pname);

    {
        QMutexLocker lock(&m_mutex);
        m_daemonReady = true;
    }
    emit daemonReady();

    /* Load contacts and emit to UI */
    emitContacts();

    p2pp_daemon_run(d);

    {
        QMutexLocker lock(&m_mutex);
        m_daemonReady = false;
    }

    p2pp_daemon_destroy(d);
    {
        QMutexLocker lock(&m_mutex);
        m_daemon = nullptr;
    }
}

void CoreThread::eventCallback(const p2pp_event_t *event, void *userdata)
{
    auto *self = static_cast<CoreThread *>(userdata);

    switch (event->type) {
    case P2PP_EVENT_PEER_CONNECTED:
        emit self->peerConnected(
            QString::fromLatin1(event->u.peer.peer_id, 20).toUtf8().toHex());
        break;
    case P2PP_EVENT_PEER_DISCONNECTED:
        emit self->peerDisconnected(
            QString::fromLatin1(event->u.peer.peer_id, 20).toUtf8().toHex());
        break;
    case P2PP_EVENT_DOWNLOAD_STARTED:
        emit self->downloadStarted(
            QString::fromUtf8(event->u.dl.infohash),
            QString::fromUtf8(event->u.dl.name),
            event->u.dl.total);
        break;
    case P2PP_EVENT_DOWNLOAD_COMPLETE:
        emit self->downloadComplete(
            QByteArray(reinterpret_cast<const char *>(event->u.progress.infohash), 20).toHex());
        break;
    case P2PP_EVENT_DOWNLOAD_PROGRESS:
        emit self->downloadProgress(
            QByteArray(reinterpret_cast<const char *>(event->u.progress.infohash), 20).toHex(),
            event->u.progress.downloaded,
            event->u.progress.total);
        break;
    case P2PP_EVENT_MESSAGE_RECEIVED:
        emit self->messageReceived(
            QByteArray(reinterpret_cast<const char *>(event->u.message.sender_pk), 32),
            QString::fromUtf8(event->u.message.msg, event->u.message.msg_len));
        break;
    case P2PP_EVENT_SEEDING_STATS:
        emit self->seedingStatsUpdated(
            QString::fromUtf8(event->u.seeding.infohash),
            QString::fromUtf8(event->u.seeding.name),
            event->u.seeding.total_size,
            event->u.seeding.num_pieces,
            event->u.seeding.bytes_served,
            event->u.seeding.connected_peers,
            event->u.seeding.times_completed);
        break;
    case P2PP_EVENT_DHT_STATS:
        emit self->dhtStatsUpdated(
            event->u.dht.good, event->u.dht.dubious,
            event->u.dht.cached, event->u.dht.incoming);
        break;
    case P2PP_EVENT_TORRENT_REMOVED:
        emit self->torrentRemoved(
            QString::fromUtf8(event->u.removed.infohash));
        break;
    case P2PP_EVENT_TORRENT_ANNOUNCED:
        {
            QByteArray ih(reinterpret_cast<const char *>(event->u.announced.infohash), 20);
            emit self->torrentAnnounced(
                QByteArray(reinterpret_cast<const char *>(event->u.announced.sender_pk), 32),
                QString::fromLatin1(ih.toHex()),
                QString::fromUtf8(event->u.announced.name),
                event->u.announced.size);
        }
        break;
    case P2PP_EVENT_ERROR:
        emit self->errorOccurred(
            QString::fromUtf8(event->u.error.error ? event->u.error.error : "unknown"));
        break;
    }
}
