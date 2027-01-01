#include "p2pp/net_addr.h"
#include "core_thread.h"
#include "catalog_client.h"
#include "catalog_protocol.h"

#include <QDebug>
#include <QMetaObject>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <ctime>
#include <string>
#include <vector>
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

void CoreThread::setDhtReadOnly(bool enabled)
{
    postAction([enabled](p2pp_daemon_t *d) {
        p2pp_daemon_set_dht_read_only(d, enabled ? 1 : 0);
    });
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

void CoreThread::requestCatalogAuthor(const QString &recipientPkHex,
                                      const QString &authorPkHex,
                                      quint64 afterSeq)
{
    const QString recipient = recipientPkHex.trimmed().toLower();
    const QString author = authorPkHex.trimmed().toLower();
    if (recipient.size() != 64 || author.size() != 64)
        return;
    postAction([recipient, author, afterSeq](p2pp_daemon_t *d) {
        namespace cat = peeria::catalog;
        cat::CatalogSyncMessage msg;
        msg.type = cat::CatalogSyncType::WantSegments;
        msg.author = author.toStdString();
        msg.after_seq = static_cast<uint64_t>(afterSeq);
        msg.limit = 32;
        std::string wire, error;
        if (!cat::encodeCatalogSyncMessage(msg, wire, error))
            return;
        uint8_t pk[32];
        if (!cat::fromHex(recipient.toStdString(), pk, 32))
            return;
        p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
    });
}

void CoreThread::postCatalogAction(
    std::function<void(p2pp_daemon_t *, peeria::catalog::CatalogClient &)> action)
{
    postAction([this, action = std::move(action)](p2pp_daemon_t *d) {
        if (m_catalog && m_catalogReady.load())
            action(d, *m_catalog);
    });
}

bool CoreThread::callCatalogSync(
    std::function<void(p2pp_daemon_t *, peeria::catalog::CatalogClient &)> action,
    int timeout_ms)
{
    if (!m_daemon || !m_daemonReady || !m_catalog || !m_catalogReady.load())
        return false;
    struct Task {
        std::function<void()> fn;
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };
    auto task = std::make_shared<Task>();
    p2pp_daemon_t *d = m_daemon;
    peeria::catalog::CatalogClient *catalog = m_catalog.get();
    task->fn = [this, d, catalog, action = std::move(action)]() {
        if (catalog && m_catalogReady.load())
            action(d, *catalog);
    };
    auto *holder = new std::shared_ptr<Task>(task);
    if (p2pp_daemon_post(d, [](void *ud) {
            auto *h = static_cast<std::shared_ptr<Task> *>(ud);
            std::shared_ptr<Task> t = *h;
            delete h;
            t->fn();
            {
                std::lock_guard<std::mutex> lock(t->mutex);
                t->done = true;
            }
            t->cv.notify_all();
        }, holder) != 0) {
        delete holder;
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(task->mutex);
    while (!task->done) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        task->cv.wait_for(lock, std::chrono::milliseconds(std::min<long long>(remaining, 100)),
                          [&]() { return task->done; });
    }
    return task->done;
}

bool CoreThread::openDeviceSealed(const QByteArray &cipher, QByteArray &plain,
                                  int timeout_ms)
{
    plain.clear();
    if (!m_daemon || !m_daemonReady || cipher.isEmpty())
        return false;
    struct Task {
        std::function<void()> fn;
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        bool opened = false;
        QByteArray result;
    };
    auto task = std::make_shared<Task>();
    p2pp_daemon_t *d = m_daemon;
    Task *rawTask = task.get();
    task->fn = [d, cipher, rawTask]() {
        uint8_t *out = nullptr;
        size_t outLen = 0;
        if (p2pp_daemon_open_device_sealed(
                d, reinterpret_cast<const uint8_t *>(cipher.constData()),
                static_cast<size_t>(cipher.size()), &out, &outLen) == 0) {
            if (out && outLen > 0)
                rawTask->result = QByteArray(reinterpret_cast<const char *>(out),
                                             static_cast<int>(outLen));
            else
                rawTask->result.clear();
            if (out)
                free(out);
            rawTask->opened = true;
        }
    };
    auto *holder = new std::shared_ptr<Task>(task);
    if (p2pp_daemon_post(d, [](void *ud) {
            auto *h = static_cast<std::shared_ptr<Task> *>(ud);
            std::shared_ptr<Task> t = *h;
            delete h;
            t->fn();
            {
                std::lock_guard<std::mutex> lock(t->mutex);
                t->done = true;
            }
            t->cv.notify_all();
        }, holder) != 0) {
        delete holder;
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(task->mutex);
    while (!task->done) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0)
            break;
        task->cv.wait_for(lock, std::chrono::milliseconds(std::min<long long>(remaining, 100)),
                          [&]() { return task->done; });
    }
    if (!task->done)
        return false;
    if (task->opened)
        plain = task->result;
    return task->opened;
}

void CoreThread::notifyCatalogChanged()
{
    QMetaObject::invokeMethod(this, [this]() { emit catalogChanged(); },
                              Qt::QueuedConnection);
}

bool CoreThread::initCatalog(p2pp_daemon_t *d)
{
    if (!d)
        return false;
    namespace cat = peeria::catalog;
    std::string data_dir = m_config.data_dir;
    if (data_dir.empty())
        data_dir = ".";
    auto catalog = std::make_unique<cat::CatalogClient>(data_dir);
    std::string err;
    if (!catalog->open(err)) {
        emit errorOccurred(QStringLiteral("Catalog: %1").arg(QString::fromStdString(err)));
        return false;
    }
    cat::CatalogIdentity identity;
    const uint8_t *id_pk = p2pp_daemon_get_identity_pk(d);
    const uint8_t *root_pk = p2pp_daemon_get_root_pk(d);
    const uint8_t *device_pk = p2pp_daemon_get_device_pk(d);
    if (!id_pk || !root_pk || !device_pk)
        return false;
    identity.identity_pk = cat::toHex(id_pk, 32);
    identity.root_pk = cat::toHex(root_pk, 32);
    identity.device_pk = cat::toHex(device_pk, 32);
    char cert[1024] = {0};
    if (p2pp_daemon_get_device_cert_token(d, cert, sizeof(cert)) != 0 || !cert[0])
        return false;
    identity.device_cert = cert;
    const size_t chain_count = p2pp_daemon_root_chain_count(d);
    for (size_t i = 0; i < chain_count; ++i) {
        char token[1024] = {0};
        if (p2pp_daemon_root_chain_token(d, i, token, sizeof(token)) == 0 && token[0])
            identity.root_chain.push_back(token);
    }
    catalog->setIdentity(identity);

    cat::CatalogClientCallbacks cb;
    cb.sign = [d](const std::string &bytes, std::string &sig_hex) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(bytes.data()),
                bytes.size(), sig) != 0)
            return false;
        sig_hex = peeria::catalog::toHex(sig, sizeof(sig));
        return true;
    };
    cb.send_catalog = [d](const std::string &recipient, const std::string &wire) {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(recipient, pk, 32))
            return -1;
        return p2pp_send_catalog_message(d, pk, wire.data(), wire.size());
    };
    cb.send_content = [d](const std::string &recipient, const std::string &wire) {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(recipient, pk, 32))
            return -1;
        return p2pp_send_content_message(d, pk, wire.data(), wire.size());
    };
    cb.list_contacts = [d]() {
        std::vector<std::string> out;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
            for (int i = 0; i < count; ++i)
                out.push_back(peeria::catalog::toHex(contacts[i].pk, 32));
        }
        return out;
    };
    cb.peer_endpoint = [d](const std::string &pk_hex) -> std::string {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(pk_hex, pk, 32))
            return std::string();
        char host[64] = {0};
        uint16_t port = 0;
        if (p2pp_daemon_get_peer_endpoint(d, pk, host, sizeof(host), &port) != 0 ||
            port == 0)
            return std::string();
        char formatted[160];
        if (p2pp_format_host_port(host, port, formatted,
                                  sizeof(formatted)) != 0)
            return std::string();
        return std::string(formatted);
    };
    cb.connect_contact = [d](const std::string &pk_hex, const std::string &host,
                             uint16_t port) {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(pk_hex, pk, 32))
            return false;
        return p2pp_daemon_connect_contact_addr(d, pk, host.c_str(), port) == 0;
    };
    cb.on_block = [this](const std::string &, uint64_t) {
        notifyCatalogChanged();
    };
    cb.is_contact = [d](const std::string &pk_hex) {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(pk_hex, pk, 32))
            return false;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return false;
        for (int i = 0; i < count; ++i) {
            if (std::memcmp(contacts[i].pk, pk, 32) == 0)
                return true;
        }
        return false;
    };
    cb.allow_live_seeding = [d](const std::string &, const std::string &author) {
        uint8_t pk[32];
        if (!peeria::catalog::fromHex(author, pk, 32))
            return false;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return false;
        for (int i = 0; i < count; ++i) {
            if (std::memcmp(contacts[i].pk, pk, 32) == 0)
                return contacts[i].auto_download != 0;
        }
        return false;
    };
    cb.on_live_chunk = [this](const std::string &event_id, uint64_t) {
        const QString id = QString::fromStdString(event_id);
        QMetaObject::invokeMethod(this, [this, id]() { emit liveChanged(id); },
                                  Qt::QueuedConnection);
    };
    cb.on_live_state = [this](const std::string &event_id,
                              const std::string &) {
        const QString id = QString::fromStdString(event_id);
        QMetaObject::invokeMethod(
            this, [this, id]() { emit liveStateChanged(id); },
            Qt::QueuedConnection);
    };
    catalog->setCallbacks(std::move(cb));
    m_catalog = std::move(catalog);
    m_catalogReady.store(true);
    return true;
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

    initCatalog(d);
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
    m_catalogReady.store(false);
    m_catalog.reset();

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
    case P2PP_EVENT_MESSAGE_RECEIVED:
        emit self->messageReceived(
            QByteArray(reinterpret_cast<const char *>(event->u.message.sender_pk), 32),
            QString::fromUtf8(event->u.message.msg, event->u.message.msg_len));
        break;
    case P2PP_EVENT_DHT_STATS:
        emit self->dhtStatsUpdated(
            event->u.dht.good, event->u.dht.dubious,
            event->u.dht.cached, event->u.dht.incoming);
        break;
    case P2PP_EVENT_CONTACT_ONLINE:
        if (self->m_catalog && self->m_catalogReady.load()) {
            const std::string pk =
                peeria::catalog::toHex(event->u.contact.pk, 32);
            self->m_catalog->sendHello(pk);
            self->m_catalog->sendAvailability(pk);
            /* Directional follow relations: pull feeds we follow and push our
               own head only to peers that follow us. */
            self->m_catalog->requestFollowedFeed(pk);
            self->m_catalog->sendOwnHeadUpdateTo(pk);
        }
        break;
    case P2PP_EVENT_CATALOG_MESSAGE:
        if (self->m_catalog && self->m_catalogReady.load() &&
            event->u.catalog.data && event->u.catalog.len > 0) {
            const std::string sender =
                peeria::catalog::toHex(event->u.catalog.sender_pk, 32);
            const std::string raw(event->u.catalog.data, event->u.catalog.len);
            self->m_catalog->handleCatalogMessage(
                sender, raw, static_cast<uint64_t>(std::time(nullptr)));
            self->notifyCatalogChanged();
        }
        break;
    case P2PP_EVENT_CONTENT_MESSAGE:
        if (self->m_catalog && self->m_catalogReady.load() &&
            event->u.content.data && event->u.content.len > 0) {
            const std::string sender =
                peeria::catalog::toHex(event->u.content.sender_pk, 32);
            const std::string raw(event->u.content.data, event->u.content.len);
            self->m_catalog->handleContentMessage(
                sender, raw, static_cast<uint64_t>(std::time(nullptr)));
        }
        break;
    case P2PP_EVENT_ERROR:
        emit self->errorOccurred(
            QString::fromUtf8(event->u.error.error ? event->u.error.error : "unknown"));
        break;
    }
}
