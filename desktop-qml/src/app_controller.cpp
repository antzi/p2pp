#include "app_controller.h"
#include "peeria_util.h"

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMetaObject>
#include <QTime>
#include <QUrl>
#include <cstdio>
#include <cstdlib>

extern "C" {
#include "p2pp/bt_metadata.h"
}

AppController::AppController(QObject *parent)
    : QObject(parent),
      m_torrents(new TorrentModel(this)),
      m_contacts(new ContactModel(this)),
      m_feed(new FeedModel(this)),
      m_conversation(new ConversationModel(this))
{
    p2pp_config_t *def = p2pp_config_default();
    p2pp_config_t cfg = *def;
    std::free(def);

    const QString home = QDir::homePath();
    const QByteArray dataDir = (home + QStringLiteral("/.peeria")).toUtf8();
    const QByteArray dbPath = (home + QStringLiteral("/.peeria/state.db")).toUtf8();
    const QByteArray logPath = (home + QStringLiteral("/.peeria/peeria.log")).toUtf8();
    std::snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dataDir.constData());
    std::snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", dbPath.constData());
    std::snprintf(cfg.log_file, sizeof(cfg.log_file), "%s", logPath.constData());

    m_core = new CoreThread(&cfg, this);

    connect(m_core, &CoreThread::daemonReady, this, &AppController::onDaemonReady);
    connect(m_core, &CoreThread::contactsLoaded, this, &AppController::onContactsLoaded);
    connect(m_core, &CoreThread::downloadStarted, this,
            [this](const QString &ih, const QString &name, quint64 total) {
                m_torrents->addTorrent(ih, name, total);
            });
    connect(m_core, &CoreThread::downloadProgress, this,
            [this](const QString &ih, size_t downloaded, size_t total) {
                m_torrents->updateProgress(ih, downloaded, total);
            });
    connect(m_core, &CoreThread::downloadComplete, this,
            [this](const QString &ih) { m_torrents->markComplete(ih); });
    connect(m_core, &CoreThread::seedingStatsUpdated, this,
            [this](const QString &ih, const QString &name, uint64_t totalSize,
                   uint32_t, uint64_t bytesServed, int connectedPeers, int) {
                m_torrents->updateSeeding(ih, name, totalSize, bytesServed, connectedPeers);
            });
    connect(m_core, &CoreThread::torrentRemoved, this,
            [this](const QString &ih) { m_torrents->removeTorrent(ih); });
    connect(m_core, &CoreThread::torrentAnnounced, this, &AppController::onTorrentAnnounced);
    connect(m_core, &CoreThread::messageReceived, this, &AppController::onMessageReceived);
    connect(m_core, &CoreThread::peerConnected, this, &AppController::onPeerConnected);
    connect(m_core, &CoreThread::peerDisconnected, this, &AppController::onPeerDisconnected);
    connect(m_core, &CoreThread::dhtStatsUpdated, this, &AppController::onDhtStatsUpdated);
    connect(m_core, &CoreThread::errorOccurred, this, &AppController::onErrorOccurred);

    m_core->start();
}

AppController::~AppController()
{
    if (m_core) {
        m_core->requestStop();
        m_core->wait(5000);
    }
}

QString AppController::cleanDisplayName(const QString &pkHex, const QString &name)
{
    const QString trimmed = name.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    return pkHex.left(8);
}

void AppController::onDaemonReady()
{
    m_identityPkHex = QString::fromLatin1(m_core->identityPkHex());
    m_profileName = m_core->profileName();
    m_daemonReady = true;
    emit identityPkHexChanged();
    emit profileNameChanged();
    emit daemonReadyChanged();

    m_core->postAction([this](p2pp_daemon_t *d) {
        char magnet[512] = {0};
        if (p2pp_daemon_get_profile_magnet(d, magnet, sizeof(magnet)) == 0) {
            const QString m = QString::fromUtf8(magnet);
            if (!m.isEmpty()) {
                QMetaObject::invokeMethod(this, [this, m]() {
                    if (m_profileMagnet != m) {
                        m_profileMagnet = m;
                        emit profileMagnetChanged();
                    }
                }, Qt::QueuedConnection);
            }
        }

        int en = 0, rec = 0;
        char folder[1024] = {0};
        if (p2pp_daemon_get_auto_share(d, &en, folder, sizeof(folder), &rec) == 0) {
            const QString f = QString::fromUtf8(folder);
            QMetaObject::invokeMethod(this, [this, en, f, rec]() {
                m_autoShareEnabled = en != 0;
                m_autoShareFolder = f;
                m_autoShareRecursive = rec != 0;
                emit autoShareChanged();
            }, Qt::QueuedConnection);
        }

        p2pp_announced_t ann[128];
        int n = 0;
        if (p2pp_daemon_list_announced(d, ann, 128, &n) == 0 && n > 0) {
            struct Ann {
                QByteArray pk;
                QString ih;
                QString name;
                quint64 size;
            };
            QVector<Ann> items;
            items.reserve(n);
            for (int i = 0; i < n; ++i) {
                Ann a;
                a.pk = QByteArray(reinterpret_cast<const char *>(ann[i].contact_pk), 32);
                a.ih = QString::fromLatin1(
                    QByteArray(reinterpret_cast<const char *>(ann[i].infohash), 20).toHex());
                a.name = QString::fromUtf8(ann[i].name);
                a.size = ann[i].size;
                items.append(a);
            }
            QMetaObject::invokeMethod(this, [this, items]() {
                for (const Ann &a : items) {
                    m_feed->upsert(QString::fromLatin1(a.pk.toHex()), a.ih, a.name, a.size);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void AppController::onContactsLoaded(const QVector<ContactEntry> &list)
{
    m_contactNames.clear();
    for (const ContactEntry &c : list)
        m_contactNames.insert(QString::fromLatin1(c.pk.toHex()), c.name);

    m_contacts->setContacts(list);
    m_feed->updateSenderNames(m_contactNames);
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it)
        m_contacts->setUnread(it.key(), it.value());

    if (!m_currentPeerPk.isEmpty()) {
        const QString newName = cleanDisplayName(m_currentPeerPk, m_contactNames.value(m_currentPeerPk));
        if (newName != m_currentPeerName) {
            m_currentPeerName = newName;
            emit currentPeerChanged();
        }
    }
}

void AppController::onTorrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                                       const QString &name, quint64 size)
{
    m_feed->upsert(QString::fromLatin1(senderPk.toHex()), infohash, name, size);
}

void AppController::onMessageReceived(const QByteArray &senderPk, const QString &msg)
{
    const QString peer = QString::fromLatin1(senderPk.toHex());
    StoredMessage sm;
    sm.peerPkHex = peer;
    sm.text = msg;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.outgoing = false;
    m_messages.append(sm);
    m_contacts->setLastMessage(peer, msg);

    if (m_currentPeerPk == peer) {
        rebuildConversation();
    } else if (m_contactNames.contains(peer)) {
        const int unread = m_unread.value(peer, 0) + 1;
        m_unread.insert(peer, unread);
        m_contacts->setUnread(peer, unread);
        updateUnreadTotal();
    }
}

void AppController::onPeerConnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    ++m_peerCount;
    emit networkStatsChanged();
}

void AppController::onPeerDisconnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    if (m_peerCount > 0)
        --m_peerCount;
    emit networkStatsChanged();
}

void AppController::onDhtStatsUpdated(int good, int dubious, int cached, int incoming)
{
    Q_UNUSED(dubious);
    Q_UNUSED(cached);
    Q_UNUSED(incoming);
    if (m_dhtGood != good) {
        m_dhtGood = good;
        emit networkStatsChanged();
    }
}

void AppController::onErrorOccurred(const QString &error)
{
    toast(QStringLiteral("Error: %1").arg(error));
}

void AppController::updateUnreadTotal()
{
    int total = 0;
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it)
        total += it.value();
    if (total != m_unreadTotal) {
        m_unreadTotal = total;
        emit unreadTotalChanged();
    }
}

void AppController::rebuildConversation()
{
    QVector<ChatMessage> list;
    for (const StoredMessage &sm : m_messages) {
        if (sm.peerPkHex != m_currentPeerPk)
            continue;
        ChatMessage m;
        m.text = sm.text;
        m.timestamp = sm.timestamp;
        m.outgoing = sm.outgoing;
        list.append(m);
    }
    m_conversation->setMessages(list);
    emit conversationReset();
}

void AppController::shareFile(const QString &path, const QString &name)
{
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    if (cleanPath.isEmpty()) {
        emit shareResult(QString(), QStringLiteral("No file selected"));
        return;
    }
    if (!m_daemonReady) {
        emit shareResult(QString(), QStringLiteral("The core is still starting up"));
        return;
    }

    QString display = name.trimmed();
    if (display.isEmpty())
        display = QFileInfo(cleanPath).fileName();
    if (display.isEmpty())
        display = QStringLiteral("shared file");

    m_core->postAction([this, cleanPath, display](p2pp_daemon_t *d) {
        char magnet[512] = {0};
        const int rc = p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                           display.toUtf8().constData(),
                                           magnet, sizeof(magnet));
        const QString m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
        const QString err = (rc == 0 && !m.isEmpty())
                                ? QString()
                                : QStringLiteral("Failed to share the file");
        QMetaObject::invokeMethod(this, [this, m, err, display]() {
            emit shareResult(m, err);
            if (!m.isEmpty())
                toast(QStringLiteral("Sharing %1").arg(display));
        }, Qt::QueuedConnection);
    });
}

void AppController::addDownloadMagnet(const QString &magnet)
{
    QString text = magnet.trimmed();
    if (text.isEmpty())
        return;
    if (text.size() == 40) {
        bool ok = true;
        const QByteArray raw = QByteArray::fromHex(text.toLatin1());
        if (raw.size() != 20)
            ok = false;
        if (!ok) {
            toast(QStringLiteral("Invalid magnet link"));
            return;
        }
        text = QStringLiteral("magnet:?xt=urn:btih:") + raw.toHex();
    }

    QByteArray utf8 = text.toUtf8();
    uint8_t ih[20] = {0};
    char nm[256] = {0};
    if (p2pp_parse_magnet(utf8.constData(), ih, nm, sizeof(nm)) != 0) {
        toast(QStringLiteral("Invalid magnet link"));
        return;
    }
    const QString ihHex = QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex());
    const QString display = nm[0] ? QString::fromUtf8(nm) : ihHex.left(16);
    m_torrents->addTorrent(ihHex, display, 0);
    m_core->postAction([text](p2pp_daemon_t *d) {
        p2pp_download(d, text.toUtf8().constData(), nullptr, nullptr);
    });
    toast(QStringLiteral("Downloading %1").arg(display));
}

void AppController::downloadFromFeed(const QString &infohash)
{
    const QVariantMap info = m_feed->item(infohash);
    const QString ih = info.value(QStringLiteral("infohash")).toString();
    if (ih.isEmpty())
        return;
    const QString name = info.value(QStringLiteral("name")).toString();
    const QString senderHex = info.value(QStringLiteral("senderPkHex")).toString();
    const quint64 size = info.value(QStringLiteral("size")).toULongLong();
    const QString display = name.isEmpty() ? ih.left(16) : name;

    m_torrents->addTorrent(ih, display, size);

    QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + ih;
    if (!name.isEmpty())
        magnet += QStringLiteral("&dn=") + QString::fromLatin1(QUrl::toPercentEncoding(name));

    const QByteArray seeder = QByteArray::fromHex(senderHex.toLatin1());
    if (seeder.size() == 32) {
        m_core->postAction([magnet, seeder](p2pp_daemon_t *d) {
            p2pp_download_from(d, reinterpret_cast<const uint8_t *>(seeder.constData()),
                               magnet.toUtf8().constData(), nullptr, nullptr);
        });
    } else {
        m_core->postAction([magnet](p2pp_daemon_t *d) {
            p2pp_download(d, magnet.toUtf8().constData(), nullptr, nullptr);
        });
    }
    toast(QStringLiteral("Downloading %1").arg(display));
}

void AppController::removeTorrent(const QString &infohash)
{
    const QString ih = infohash.trimmed().toLower();
    const QByteArray raw = QByteArray::fromHex(ih.toLatin1());
    if (raw.size() != 20)
        return;
    m_torrents->removeTorrent(ih);
    m_core->postAction([raw](p2pp_daemon_t *d) {
        p2pp_daemon_remove_torrent(d, reinterpret_cast<const uint8_t *>(raw.constData()), 0);
    });
    toast(QStringLiteral("Transfer removed"));
}

void AppController::addContact(const QString &pkHex, const QString &name, bool autoDownload)
{
    const QByteArray pk = QByteArray::fromHex(pkHex.trimmed().toLower().toLatin1());
    if (pk.size() != 32) {
        toast(QStringLiteral("Public key must be 64 hexadecimal characters"));
        return;
    }
    const QString nm = name.trimmed();
    m_core->postAction([pk, nm, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                nm.toUtf8().constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()), autoDownload ? 1 : 0);
    });
    m_core->refreshContacts();
    toast(QStringLiteral("Contact added"));
}

void AppController::editContact(const QString &pkHex, const QString &name, bool autoDownload)
{
    const QByteArray pk = QByteArray::fromHex(pkHex.trimmed().toLower().toLatin1());
    if (pk.size() != 32)
        return;
    const QString nm = name.trimmed();
    m_core->postAction([pk, nm, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                nm.toUtf8().constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()), autoDownload ? 1 : 0);
    });
    m_core->refreshContacts();
    toast(QStringLiteral("Contact updated"));
}

void AppController::removeContact(const QString &pkHex)
{
    const QString key = pkHex.trimmed().toLower();
    const QByteArray pk = QByteArray::fromHex(key.toLatin1());
    if (pk.size() != 32)
        return;
    m_core->postAction([pk](p2pp_daemon_t *d) {
        p2pp_daemon_remove_contact(d, reinterpret_cast<const uint8_t *>(pk.constData()));
    });
    m_core->refreshContacts();
    m_contactNames.remove(key);
    if (m_currentPeerPk == key)
        selectConversation(QString());
    toast(QStringLiteral("Contact removed"));
}

void AppController::selectConversation(const QString &pkHex)
{
    const QString key = pkHex.trimmed().toLower();
    m_currentPeerPk = key;
    if (key.isEmpty()) {
        m_currentPeerName.clear();
    } else {
        m_currentPeerName = cleanDisplayName(key, m_contactNames.value(key));
        if (m_unread.value(key, 0) > 0) {
            m_unread.insert(key, 0);
            m_contacts->clearUnread(key);
            updateUnreadTotal();
        }
    }
    emit currentPeerChanged();
    rebuildConversation();
}

void AppController::sendMessage(const QString &text)
{
    const QString body = text.trimmed();
    if (body.isEmpty() || m_currentPeerPk.isEmpty())
        return;
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;

    StoredMessage sm;
    sm.peerPkHex = m_currentPeerPk;
    sm.text = body;
    sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
    sm.outgoing = true;
    m_messages.append(sm);
    m_contacts->setLastMessage(m_currentPeerPk, body);

    const QByteArray utf8 = body.toUtf8();
    m_core->postAction([pk, utf8](p2pp_daemon_t *d) {
        p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                          utf8.constData(), static_cast<size_t>(utf8.size()));
    });
    rebuildConversation();
}

void AppController::updateProfileName(const QString &name)
{
    const QString nm = name.trimmed();
    if (nm == m_profileName)
        return;
    m_profileName = nm;
    emit profileNameChanged();
    m_core->postAction([nm](p2pp_daemon_t *d) {
        p2pp_daemon_set_profile_name(d, nm.toUtf8().constData());
    });
    toast(QStringLiteral("Display name saved"));
}

void AppController::publishProfile()
{
    const uint64_t seq = m_profileSeq++;
    m_core->postAction([this, seq](p2pp_daemon_t *d) {
        char magnet[512] = {0};
        const int rc = p2pp_daemon_publish_profile(d, seq, magnet, sizeof(magnet));
        const QString m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
        const bool ok = rc == 0 && !m.isEmpty();
        QMetaObject::invokeMethod(this, [this, ok, m]() {
            if (ok) {
                m_profileMagnet = m;
                emit profileMagnetChanged();
                toast(QStringLiteral("Profile published"));
            } else {
                toast(QStringLiteral("Failed to publish profile"));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::regenerateIdentity()
{
    m_core->postAction([this](p2pp_daemon_t *d) {
        const int rc = p2pp_daemon_regenerate_identity(d);
        const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
        const QString hex = pk ? QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(pk), 32).toHex()) : QString();
        QMetaObject::invokeMethod(this, [this, rc, hex]() {
            if (rc == 0 && !hex.isEmpty()) {
                m_identityPkHex = hex;
                emit identityPkHexChanged();
                toast(QStringLiteral("New identity generated"));
            } else {
                toast(QStringLiteral("Could not regenerate identity"));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::setAutoShare(bool enabled, const QString &folder, bool recursive)
{
    m_autoShareEnabled = enabled;
    m_autoShareFolder = folder.trimmed();
    m_autoShareRecursive = recursive;
    emit autoShareChanged();

    const QByteArray f = m_autoShareFolder.toUtf8();
    m_core->postAction([enabled, f, recursive](p2pp_daemon_t *d) {
        p2pp_daemon_set_auto_share(d, enabled ? 1 : 0, f.constData(), recursive ? 1 : 0);
    });
    toast(QStringLiteral("Settings saved"));
}

void AppController::copyText(const QString &text)
{
    if (text.isEmpty())
        return;
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(text);
        toast(QStringLiteral("Copied to clipboard"));
    }
}
