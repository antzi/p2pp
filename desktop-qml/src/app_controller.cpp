#include "app_controller.h"
#include "peeria_util.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

extern "C" {
#include "p2pp/bt_metadata.h"
}

namespace {

struct ParsedMessage {
    QString text;
    QVariantList media;
};

QString lowerStr(const QString &s)
{
    return s.toLower();
}

QString mimeForName(const QString &name)
{
    const QString ext = peeriaExtension(name).toLower();
    if (ext == "jpg" || ext == "jpeg") return QStringLiteral("image/jpeg");
    if (ext == "png") return QStringLiteral("image/png");
    if (ext == "gif") return QStringLiteral("image/gif");
    if (ext == "webp") return QStringLiteral("image/webp");
    if (ext == "bmp") return QStringLiteral("image/bmp");
    if (ext == "avif") return QStringLiteral("image/avif");
    if (ext == "svg") return QStringLiteral("image/svg+xml");
    if (ext == "mp4" || ext == "m4v") return QStringLiteral("video/mp4");
    if (ext == "webm") return QStringLiteral("video/webm");
    if (ext == "ogv") return QStringLiteral("video/ogg");
    if (ext == "mov") return QStringLiteral("video/quicktime");
    if (ext == "mkv") return QStringLiteral("video/x-matroska");
    if (ext == "mp3") return QStringLiteral("audio/mpeg");
    if (ext == "m4a" || ext == "aac") return QStringLiteral("audio/mp4");
    if (ext == "wav") return QStringLiteral("audio/wav");
    if (ext == "flac") return QStringLiteral("audio/flac");
    if (ext == "ogg" || ext == "oga") return QStringLiteral("audio/ogg");
    if (ext == "opus") return QStringLiteral("audio/opus");
    if (ext == "txt" || ext == "log") return QStringLiteral("text/plain; charset=utf-8");
    if (ext == "md" || ext == "markdown") return QStringLiteral("text/markdown; charset=utf-8");
    if (ext == "csv") return QStringLiteral("text/csv; charset=utf-8");
    if (ext == "json") return QStringLiteral("application/json; charset=utf-8");
    return QStringLiteral("application/octet-stream");
}

QString kindForName(const QString &name)
{
    const QString ext = peeriaExtension(name).toLower();
    if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" ||
        ext == "webp" || ext == "bmp" || ext == "avif" || ext == "svg")
        return QStringLiteral("image");
    if (ext == "mp4" || ext == "m4v" || ext == "webm" || ext == "ogv" ||
        ext == "mov" || ext == "mkv")
        return QStringLiteral("video");
    if (ext == "mp3" || ext == "m4a" || ext == "aac" || ext == "wav" ||
        ext == "flac" || ext == "ogg" || ext == "oga" || ext == "opus")
        return QStringLiteral("audio");
    if (ext == "txt" || ext == "log" || ext == "md" || ext == "markdown" ||
        ext == "csv" || ext == "json")
        return QStringLiteral("text");
    return QStringLiteral("file");
}

QString sanitizeMediaName(const QString &name)
{
    QString out = name;
    out.replace('/', '_');
    out.replace('\\', '_');
    while (out.startsWith('.'))
        out.remove(0, 1);
    if (out.trimmed().isEmpty() || out == QLatin1String(".") || out == QLatin1String(".."))
        out = QStringLiteral("file");
    if (out.size() > 200)
        out = out.left(200);
    return out;
}

QString readTextLimited(const QString &path, int maxBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray data = f.read(maxBytes);
    return QString::fromUtf8(data);
}

QByteArray readBytesLimited(const QString &path, int maxBytes)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.read(maxBytes);
}

QString magnetFor(const QString &ihHex, const QString &name)
{
    QString magnet = QStringLiteral("magnet:?xt=urn:btih:") + ihHex;
    if (!name.isEmpty())
        magnet += QStringLiteral("&dn=") + QString::fromLatin1(QUrl::toPercentEncoding(name));
    return magnet;
}

QByteArray payloadFromJson(const QJsonObject &obj)
{
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

ParsedMessage parseMessageRaw(const QString &raw)
{
    ParsedMessage pm;
    pm.text = raw;
    if (!raw.startsWith(QLatin1Char('{')))
        return pm;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return pm;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("peeria_message")).toInt(0) != 1)
        return pm;
    pm.text = obj.value(QStringLiteral("text")).toString();
    const QJsonArray media = obj.value(QStringLiteral("media")).toArray();
    for (const QJsonValue &mv : media) {
        if (!mv.isObject())
            continue;
        const QJsonObject mo = mv.toObject();
        const QString ih = lowerStr(mo.value(QStringLiteral("infohash")).toString());
        if (ih.size() != 40)
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("infohash"), ih);
        QString name = mo.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            name = ih.left(12);
        m.insert(QStringLiteral("name"), name);
        m.insert(QStringLiteral("mime"), mo.value(QStringLiteral("mime")).toString(mimeForName(name)));
        m.insert(QStringLiteral("kind"), mo.value(QStringLiteral("kind")).toString(kindForName(name)));
        m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(
            static_cast<qulonglong>(mo.value(QStringLiteral("size")).toDouble(0))));
        pm.media.append(m);
    }
    return pm;
}

QByteArray buildStructuredMessage(const QString &text, const QVariantList &media)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("peeria_message"), 1);
    obj.insert(QStringLiteral("text"), text);
    QJsonArray arr;
    for (const QVariant &v : media) {
        const QVariantMap m = v.toMap();
        QJsonObject mo;
        mo.insert(QStringLiteral("infohash"), m.value(QStringLiteral("infohash")).toString());
        mo.insert(QStringLiteral("name"), m.value(QStringLiteral("name")).toString());
        mo.insert(QStringLiteral("size"), static_cast<double>(m.value(QStringLiteral("size")).toULongLong()));
        mo.insert(QStringLiteral("mime"), m.value(QStringLiteral("mime")).toString());
        mo.insert(QStringLiteral("kind"), m.value(QStringLiteral("kind")).toString());
        arr.append(mo);
    }
    obj.insert(QStringLiteral("media"), arr);
    return payloadFromJson(obj);
}

QVariantList enrichMediaList(const QVariantList &refs,
                             const QHash<QString, QVariantMap> &info)
{
    QVariantList out;
    for (const QVariant &v : refs) {
        QVariantMap m = v.toMap();
        const QString ih = lowerStr(m.value(QStringLiteral("infohash")).toString());
        if (ih.size() != 40)
            continue;
        QString name = m.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
            name = ih.left(12);
        m.insert(QStringLiteral("infohash"), ih);
        m.insert(QStringLiteral("name"), name);
        if (m.value(QStringLiteral("mime")).toString().isEmpty())
            m.insert(QStringLiteral("mime"), mimeForName(name));
        if (m.value(QStringLiteral("kind")).toString().isEmpty())
            m.insert(QStringLiteral("kind"), kindForName(name));

        bool available = false;
        double progress = 0.0;
        QString fileUrl, filePath, textPreview;
        quint64 size = m.value(QStringLiteral("size")).toULongLong();
        const auto it = info.constFind(ih);
        if (it != info.constEnd()) {
            const QVariantMap &ti = it.value();
            available = ti.value(QStringLiteral("available")).toBool();
            progress = ti.value(QStringLiteral("progress")).toDouble();
            fileUrl = ti.value(QStringLiteral("fileUrl")).toString();
            filePath = ti.value(QStringLiteral("filePath")).toString();
            textPreview = ti.value(QStringLiteral("textPreview")).toString();
            if (size == 0)
                size = ti.value(QStringLiteral("size")).toULongLong();
        }
        m.insert(QStringLiteral("available"), available);
        m.insert(QStringLiteral("progress"), progress);
        m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(size));
        m.insert(QStringLiteral("fileUrl"), fileUrl);
        m.insert(QStringLiteral("filePath"), filePath);
        m.insert(QStringLiteral("textPreview"), textPreview);
        out.append(m);
    }
    return out;
}

} // namespace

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
    m_dataDir = home + QStringLiteral("/.peeria");
    const QByteArray dataDir = m_dataDir.toUtf8();
    const QByteArray dbPath = (m_dataDir + QStringLiteral("/state.db")).toUtf8();
    const QByteArray logPath = (m_dataDir + QStringLiteral("/peeria.log")).toUtf8();
    std::snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dataDir.constData());
    std::snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", dbPath.constData());
    std::snprintf(cfg.log_file, sizeof(cfg.log_file), "%s", logPath.constData());

    m_core = new CoreThread(&cfg, this);

    connect(m_core, &CoreThread::daemonReady, this, &AppController::onDaemonReady);
    connect(m_core, &CoreThread::contactsLoaded, this, &AppController::onContactsLoaded);
    connect(m_core, &CoreThread::downloadStarted, this,
            [this](const QString &ih, const QString &name, quint64 total) {
                m_torrents->addTorrent(ih, name, total);
                refreshFeed();
            });
    connect(m_core, &CoreThread::downloadProgress, this,
            [this](const QString &ih, size_t downloaded, size_t total) {
                m_torrents->updateProgress(ih, downloaded, total);
            });
    connect(m_core, &CoreThread::downloadComplete, this,
            [this](const QString &ih) {
                m_torrents->markComplete(ih);
                refreshFeed();
            });
    connect(m_core, &CoreThread::seedingStatsUpdated, this,
            [this](const QString &ih, const QString &name, uint64_t totalSize,
                   uint32_t, uint64_t bytesServed, int connectedPeers, int) {
                m_torrents->updateSeeding(ih, name, totalSize, bytesServed, connectedPeers);
            });
    connect(m_core, &CoreThread::torrentRemoved, this,
            [this](const QString &ih) {
                m_torrents->removeTorrent(ih);
                refreshFeed();
            });
    connect(m_core, &CoreThread::torrentAnnounced, this, &AppController::onTorrentAnnounced);
    connect(m_core, &CoreThread::messageReceived, this, &AppController::onMessageReceived);
    connect(m_core, &CoreThread::peerConnected, this, &AppController::onPeerConnected);
    connect(m_core, &CoreThread::peerDisconnected, this, &AppController::onPeerDisconnected);
    connect(m_core, &CoreThread::dhtStatsUpdated, this, &AppController::onDhtStatsUpdated);
    connect(m_core, &CoreThread::errorOccurred, this, &AppController::onErrorOccurred);

    m_feedTimer = new QTimer(this);
    m_feedTimer->setInterval(2000);
    connect(m_feedTimer, &QTimer::timeout, this, &AppController::refreshFeed);

    m_core->start();
}

AppController::~AppController()
{
    if (m_feedTimer)
        m_feedTimer->stop();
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
    });

    if (m_feedTimer)
        m_feedTimer->start();
    refreshFeed();
}

void AppController::onContactsLoaded(const QVector<ContactEntry> &list)
{
    m_contactNames.clear();
    for (const ContactEntry &c : list)
        m_contactNames.insert(QString::fromLatin1(c.pk.toHex()), c.name);

    m_contacts->setContacts(list);
    for (auto it = m_unread.constBegin(); it != m_unread.constEnd(); ++it)
        m_contacts->setUnread(it.key(), it.value());

    if (!m_currentPeerPk.isEmpty()) {
        const QString newName = cleanDisplayName(m_currentPeerPk, m_contactNames.value(m_currentPeerPk));
        if (newName != m_currentPeerName) {
            m_currentPeerName = newName;
            emit currentPeerChanged();
        }
    }
    refreshFeed();
}

void AppController::onTorrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                                       const QString &name, quint64 size)
{
    Q_UNUSED(infohash);
    Q_UNUSED(name);
    Q_UNUSED(size);
    Q_UNUSED(senderPk);
    refreshFeed();
}

void AppController::requestMediaFetch(const QString &senderPkHex, const QString &infohash,
                                      const QString &name)
{
    const QString ih = lowerStr(infohash.trimmed());
    if (ih.size() != 40 || senderPkHex.size() != 64 || senderPkHex == m_identityPkHex)
        return;
    if (!m_daemonReady || !m_core)
        return;
    const QString sender = lowerStr(senderPkHex);
    m_core->postAction([this, sender, ih, name](p2pp_daemon_t *d) {
        if (m_requestedMedia.contains(ih))
            return;
        p2pp_torrent_info_t tors[128];
        int n = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &n) == 0) {
            for (int i = 0; i < n; ++i) {
                const QByteArray raw(reinterpret_cast<const char *>(tors[i].infohash), 20);
                if (QString::fromLatin1(raw.toHex()) == ih)
                    return;
            }
        }
        const QByteArray pk = QByteArray::fromHex(sender.toLatin1());
        if (pk.size() != 32)
            return;
        m_requestedMedia.insert(ih);
        const QString magnet = magnetFor(ih, name);
        p2pp_download_from(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                           magnet.toUtf8().constData(), nullptr, nullptr);
    });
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

    const ParsedMessage parsed = parseMessageRaw(msg);
    m_contacts->setLastMessage(peer, parsed.text.isEmpty()
                                         ? QStringLiteral("[media]")
                                         : parsed.text);
    for (const QVariant &v : parsed.media) {
        const QVariantMap m = v.toMap();
        requestMediaFetch(peer, m.value(QStringLiteral("infohash")).toString(),
                          m.value(QStringLiteral("name")).toString());
    }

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
        const ParsedMessage parsed = parseMessageRaw(sm.text);
        m.text = parsed.text;
        m.timestamp = sm.timestamp;
        m.outgoing = sm.outgoing;
        m.media = enrichMediaList(parsed.media, m_torrentMedia);
        list.append(m);
    }
    if (m_conversation->setMessages(list))
        emit conversationReset();
}

void AppController::refreshFeed()
{
    if (!m_daemonReady || m_feedPending || !m_core)
        return;
    m_feedPending = true;
    const QString selfPk = m_identityPkHex;
    const QString dataDir = m_dataDir;

    struct MsgRef {
        QString peer;
        QString infohash;
        QString name;
    };
    QVector<MsgRef> msgRefs;
    for (const StoredMessage &sm : m_messages) {
        const ParsedMessage pm = parseMessageRaw(sm.text);
        for (const QVariant &v : pm.media) {
            const QVariantMap m = v.toMap();
            const QString ih = m.value(QStringLiteral("infohash")).toString();
            if (ih.size() == 40)
                msgRefs.append({sm.peerPkHex, ih, m.value(QStringLiteral("name")).toString()});
        }
    }

    m_core->postAction([this, selfPk, dataDir, msgRefs](p2pp_daemon_t *d) {
        struct TT {
            QString ih;
            QString name;
            QString filepath;
            quint64 total = 0;
            quint64 downloaded = 0;
            quint64 addedAt = 0;
            bool seed = false;
        };
        QVector<TT> tlist;
        QHash<QString, TT> tmap;
        QHash<QString, QVariantMap> mediaInfo;

        p2pp_torrent_info_t tors[128];
        int nt = 0;
        if (p2pp_daemon_list_torrents(d, tors, 128, &nt) == 0) {
            for (int i = 0; i < nt; ++i) {
                TT t;
                t.ih = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(tors[i].infohash), 20).toHex());
                t.name = QString::fromUtf8(tors[i].name);
                t.filepath = QString::fromUtf8(tors[i].filepath);
                t.total = tors[i].total_size;
                t.downloaded = tors[i].downloaded;
                t.addedAt = tors[i].added_at;
                t.seed = tors[i].is_seed != 0;
                tlist.append(t);
                tmap.insert(t.ih, t);

                QVariantMap mi;
                mi.insert(QStringLiteral("available"), t.seed);
                mi.insert(QStringLiteral("progress"),
                          t.seed ? 1.0
                                 : (t.total > 0 ? double(t.downloaded) / double(t.total) : 0.0));
                mi.insert(QStringLiteral("downloaded"), QVariant::fromValue<qulonglong>(t.downloaded));
                mi.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(t.total));
                mi.insert(QStringLiteral("filePath"), t.filepath);
                mi.insert(QStringLiteral("fileUrl"),
                          t.filepath.isEmpty() ? QString()
                                               : QUrl::fromLocalFile(t.filepath).toString());
                mi.insert(QStringLiteral("textPreview"),
                          (t.seed && kindForName(t.name) == QLatin1String("text") &&
                           !t.filepath.isEmpty())
                              ? readTextLimited(t.filepath, 8192)
                              : QString());
                mediaInfo.insert(t.ih, mi);
            }
        }

        QHash<QString, QString> contactNames;
        p2pp_contact_t contacts[128];
        int nc = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &nc) == 0) {
            for (int i = 0; i < nc; ++i) {
                const QString pk = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(contacts[i].pk), 32).toHex());
                contactNames.insert(pk, QString::fromUtf8(contacts[i].name));
            }
        }

        struct Ann {
            QString ih;
            QString name;
            QString sender;
            quint64 size = 0;
            quint64 last = 0;
        };
        QVector<Ann> anns;
        QHash<QString, Ann> annByIh;
        p2pp_announced_t announced[256];
        int na = 0;
        if (p2pp_daemon_list_announced(d, announced, 256, &na) == 0) {
            for (int i = 0; i < na; ++i) {
                Ann a;
                a.ih = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(announced[i].infohash), 20).toHex());
                a.name = QString::fromUtf8(announced[i].name);
                a.sender = QString::fromLatin1(QByteArray(
                    reinterpret_cast<const char *>(announced[i].contact_pk), 32).toHex());
                a.size = announced[i].size;
                a.last = announced[i].last_seen;
                anns.append(a);
                annByIh.insert(a.ih, a);
            }
        }

        auto ensureFetch = [&](const QString &senderHex, const QString &ih,
                               const QString &name) {
            if (ih.size() != 40 || senderHex.size() != 64)
                return;
            if (senderHex == selfPk)
                return;
            if (tmap.contains(ih))
                return;
            if (m_requestedMedia.contains(ih))
                return;
            const QByteArray pk = QByteArray::fromHex(senderHex.toLatin1());
            if (pk.size() != 32)
                return;
            m_requestedMedia.insert(ih);
            const QString magnet = magnetFor(ih, name);
            p2pp_download_from(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                               magnet.toUtf8().constData(), nullptr, nullptr);
        };

        auto nameForPk = [&](const QString &pk) -> QString {
            if (pk == selfPk)
                return QStringLiteral("You");
            const QString n = contactNames.value(pk);
            return n.trimmed().isEmpty() ? pk.left(8) : n.trimmed();
        };

        QVector<FeedPost> posts;
        QSet<QString> attached;
        QSet<QString> descriptorIhs;

        /* Post descriptors from torrents (own and received from contacts). */
        for (const TT &t : tlist) {
            if (!t.name.startsWith(QStringLiteral("peeria-post-")))
                continue;
            descriptorIhs.insert(t.ih);
            if (t.filepath.isEmpty())
                continue;
            const QByteArray raw = readBytesLimited(t.filepath, 262144);
            if (raw.isEmpty())
                continue;
            QJsonParseError perr;
            const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
            if (perr.error != QJsonParseError::NoError || !doc.isObject())
                continue;
            const QJsonObject obj = doc.object();
            const auto annIt = annByIh.constFind(t.ih);
            QString author = annIt != annByIh.constEnd()
                                 ? annIt->sender
                                 : lowerStr(obj.value(QStringLiteral("author")).toString());
            if (author.size() != 64)
                author = selfPk;
            FeedPost post;
            post.descriptorInfohash = t.ih;
            post.authorPk = author;
            post.self = author == selfPk;
            post.authorName = nameForPk(author);
            post.id = obj.value(QStringLiteral("id")).toString();
            if (post.id.isEmpty())
                post.id = t.ih;
            post.timestamp = static_cast<qint64>(obj.value(QStringLiteral("ts")).toDouble(0));
            if (post.timestamp == 0)
                post.timestamp = static_cast<qint64>(t.addedAt);
            post.text = obj.value(QStringLiteral("text")).toString();

            QVariantList refs;
            const QJsonArray marr = obj.value(QStringLiteral("media")).toArray();
            for (const QJsonValue &mv : marr) {
                if (!mv.isObject())
                    continue;
                const QJsonObject mo = mv.toObject();
                const QString ih = lowerStr(mo.value(QStringLiteral("infohash")).toString());
                if (ih.size() != 40)
                    continue;
                QVariantMap m;
                m.insert(QStringLiteral("infohash"), ih);
                m.insert(QStringLiteral("name"), mo.value(QStringLiteral("name")).toString());
                m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(
                    static_cast<qulonglong>(mo.value(QStringLiteral("size")).toDouble(0))));
                m.insert(QStringLiteral("mime"), mo.value(QStringLiteral("mime")).toString());
                m.insert(QStringLiteral("kind"), mo.value(QStringLiteral("kind")).toString());
                refs.append(m);
            }
            post.media = enrichMediaList(refs, mediaInfo);
            for (const QVariant &v : post.media) {
                const QVariantMap m = v.toMap();
                const QString ih = m.value(QStringLiteral("infohash")).toString();
                attached.insert(ih);
                ensureFetch(author, ih, m.value(QStringLiteral("name")).toString());
            }
            posts.append(post);
        }

        /* Raw contact shares that are not embedded in a post. */
        for (const Ann &a : anns) {
            if (descriptorIhs.contains(a.ih))
                continue;
            if (a.name.startsWith(QStringLiteral("peeria-post-")))
                continue;
            if (attached.contains(a.ih))
                continue;
            if (a.name == QLatin1String("profile") || a.name == QLatin1String("contact"))
                continue;

            FeedPost post;
            post.id = a.ih;
            post.authorPk = a.sender;
            post.self = false;
            post.authorName = nameForPk(a.sender);
            post.timestamp = static_cast<qint64>(a.last);
            post.title = a.name;
            const QString kind = kindForName(a.name);
            QVariantMap ref;
            ref.insert(QStringLiteral("infohash"), a.ih);
            ref.insert(QStringLiteral("name"), a.name);
            ref.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(a.size));
            ref.insert(QStringLiteral("mime"), mimeForName(a.name));
            ref.insert(QStringLiteral("kind"), kind);
            QVariantList enriched = enrichMediaList({ref}, mediaInfo);
            if (kind == QLatin1String("text")) {
                const QVariantMap mi = mediaInfo.value(a.ih);
                if (mi.value(QStringLiteral("available")).toBool()) {
                    const QString path = mi.value(QStringLiteral("filePath")).toString();
                    post.text = readTextLimited(path, 16384);
                } else {
                    post.media = enriched;
                }
            } else {
                post.media = enriched;
            }
            const bool autoFetch = kind == QLatin1String("image") ||
                                   kind == QLatin1String("video") ||
                                   kind == QLatin1String("audio") ||
                                   (kind == QLatin1String("text") && a.size <= 512 * 1024);
            if (autoFetch)
                ensureFetch(a.sender, a.ih, a.name);
            posts.append(post);
        }

        /* Auto-fetch media embedded in chat messages. */
        for (const MsgRef &mr : msgRefs)
            ensureFetch(mr.peer, mr.infohash, mr.name);

        std::sort(posts.begin(), posts.end(), [](const FeedPost &a, const FeedPost &b) {
            if (a.timestamp != b.timestamp)
                return a.timestamp > b.timestamp;
            return a.id > b.id;
        });

        QMetaObject::invokeMethod(this, [this, posts, mediaInfo]() {
            m_feedPending = false;
            m_torrentMedia = mediaInfo;
            m_feed->setPosts(posts);
            rebuildConversation();
        }, Qt::QueuedConnection);
    });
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

    QString display = sanitizeMediaName(name.trimmed());
    if (display == QLatin1String("file") && name.trimmed().isEmpty())
        display = sanitizeMediaName(QFileInfo(cleanPath).fileName());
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
            refreshFeed();
        }, Qt::QueuedConnection);
    });
}

void AppController::createPost(const QString &text, const QString &path, const QString &name)
{
    QString body = text.trimmed();
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    QString mediaName = sanitizeMediaName(name.trimmed());
    if (!cleanPath.isEmpty() && (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(QFileInfo(cleanPath).fileName());
    if (body.isEmpty() && cleanPath.isEmpty()) {
        toast(QStringLiteral("Write something or attach a media file first"));
        return;
    }
    if (!m_daemonReady) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    const QString selfPk = m_identityPkHex;
    const QString dataDir = m_dataDir;

    m_core->postAction([this, body, cleanPath, mediaName, selfPk, dataDir](p2pp_daemon_t *d) {
        QVariantList refs;
        if (!cleanPath.isEmpty()) {
            QFileInfo fi(cleanPath);
            if (!fi.isFile()) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("The selected media file does not exist"));
                }, Qt::QueuedConnection);
                return;
            }
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                    mediaName.toUtf8().constData(),
                                    magnet, sizeof(magnet)) != 0 || !magnet[0]) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to share the attached media"));
                }, Qt::QueuedConnection);
                return;
            }
            uint8_t ih[20] = {0};
            char parsedName[256] = {0};
            if (p2pp_parse_magnet(magnet, ih, parsedName, sizeof(parsedName)) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to create media torrent"));
                }, Qt::QueuedConnection);
                return;
            }
            QVariantMap m;
            m.insert(QStringLiteral("infohash"),
                     QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex()));
            m.insert(QStringLiteral("name"), mediaName);
            m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(fi.size()));
            m.insert(QStringLiteral("mime"), mimeForName(mediaName));
            m.insert(QStringLiteral("kind"), kindForName(mediaName));
            refs.append(m);
        }

        const QString id = QString::number(QDateTime::currentMSecsSinceEpoch()) + "-" +
                           QString::number(QRandomGenerator::global()->generate(), 16);
        QJsonObject post;
        post.insert(QStringLiteral("v"), 1);
        post.insert(QStringLiteral("type"), QStringLiteral("post"));
        post.insert(QStringLiteral("id"), id);
        post.insert(QStringLiteral("author"), selfPk);
        post.insert(QStringLiteral("ts"), static_cast<double>(QDateTime::currentSecsSinceEpoch()));
        post.insert(QStringLiteral("text"), body);
        QJsonArray arr;
        for (const QVariant &v : refs) {
            const QVariantMap m = v.toMap();
            QJsonObject mo;
            mo.insert(QStringLiteral("infohash"), m.value(QStringLiteral("infohash")).toString());
            mo.insert(QStringLiteral("name"), m.value(QStringLiteral("name")).toString());
            mo.insert(QStringLiteral("size"), static_cast<double>(m.value(QStringLiteral("size")).toULongLong()));
            mo.insert(QStringLiteral("mime"), m.value(QStringLiteral("mime")).toString());
            mo.insert(QStringLiteral("kind"), m.value(QStringLiteral("kind")).toString());
            arr.append(mo);
        }
        post.insert(QStringLiteral("media"), arr);

        QDir().mkpath(dataDir + QStringLiteral("/posts"));
        const QString filename = QStringLiteral("peeria-post-") + id + QStringLiteral(".json");
        const QString filepath = dataDir + QStringLiteral("/posts/") + filename;
        QFile f(filepath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            f.write(payloadFromJson(post)) < 0) {
            QMetaObject::invokeMethod(this, [this]() {
                toast(QStringLiteral("Failed to write post descriptor"));
            }, Qt::QueuedConnection);
            return;
        }
        f.close();

        char magnet[512] = {0};
        const int rc = p2pp_torrent_create(d, filepath.toUtf8().constData(),
                                           filename.toUtf8().constData(),
                                           magnet, sizeof(magnet));
        const bool ok = rc == 0 && magnet[0];
        const QString magnetStr = ok ? QString::fromUtf8(magnet) : QString();
        QMetaObject::invokeMethod(this, [this, ok, magnetStr, body]() {
            if (ok) {
                emit shareResult(magnetStr, QString());
                emit postShared();
                toast(QStringLiteral("Post shared"));
                refreshFeed();
            } else {
                emit shareResult(QString(), QStringLiteral("Failed to share post"));
                toast(QStringLiteral("Failed to share post"));
            }
        }, Qt::QueuedConnection);
    });
}

void AppController::addDownloadMagnet(const QString &magnet)
{
    QString text = magnet.trimmed();
    if (text.isEmpty())
        return;
    if (text.size() == 40) {
        const QByteArray raw = QByteArray::fromHex(text.toLatin1());
        if (raw.size() != 20) {
            toast(QStringLiteral("Invalid magnet link"));
            return;
        }
        text = QStringLiteral("magnet:?xt=urn:btih:") + raw.toHex();
    }

    const QByteArray utf8 = text.toUtf8();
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

void AppController::downloadMedia(const QString &infohash, const QString &name,
                                  const QString &senderPkHex)
{
    const QString ih = lowerStr(infohash.trimmed());
    const QByteArray raw = QByteArray::fromHex(ih.toLatin1());
    if (raw.size() != 20)
        return;
    const QString display = name.isEmpty() ? ih.left(16) : name;
    const QString magnet = magnetFor(ih, name);
    const QByteArray sender = QByteArray::fromHex(lowerStr(senderPkHex.trimmed()).toLatin1());
    if (sender.size() == 32 && senderPkHex.toLower() != m_identityPkHex) {
        m_core->postAction([magnet, sender](p2pp_daemon_t *d) {
            p2pp_download_from(d, reinterpret_cast<const uint8_t *>(sender.constData()),
                               magnet.toUtf8().constData(), nullptr, nullptr);
        });
    } else {
        m_core->postAction([magnet](p2pp_daemon_t *d) {
            p2pp_download(d, magnet.toUtf8().constData(), nullptr, nullptr);
        });
    }
    m_torrents->addTorrent(ih, display, 0);
    toast(QStringLiteral("Downloading %1").arg(display));
}

void AppController::openLocalPath(const QString &path)
{
    if (path.isEmpty())
        return;
    QString p = path;
    if (p.startsWith(QStringLiteral("file://")))
        p = QUrl(p).toLocalFile();
    QDesktopServices::openUrl(QUrl::fromLocalFile(p));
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

void AppController::sendMessageWithMedia(const QString &text, const QString &path,
                                         const QString &name)
{
    const QString body = text.trimmed();
    if (m_currentPeerPk.isEmpty())
        return;
    QString cleanPath = path.trimmed();
    if (cleanPath.startsWith(QStringLiteral("file://")))
        cleanPath = QUrl(cleanPath).toLocalFile();
    if (body.isEmpty() && cleanPath.isEmpty())
        return;
    if (!m_daemonReady) {
        toast(QStringLiteral("The core is still starting up"));
        return;
    }
    QFileInfo fi(cleanPath);
    if (!cleanPath.isEmpty() && !fi.isFile()) {
        toast(QStringLiteral("The selected media file does not exist"));
        return;
    }
    QString mediaName = sanitizeMediaName(name.trimmed());
    if (!cleanPath.isEmpty() && (name.trimmed().isEmpty() || mediaName == QLatin1String("file")))
        mediaName = sanitizeMediaName(fi.fileName());
    const QByteArray pk = QByteArray::fromHex(m_currentPeerPk.toLatin1());
    if (pk.size() != 32)
        return;
    const QString peer = m_currentPeerPk;

    m_core->postAction([this, peer, pk, body, cleanPath, mediaName, size = fi.size()](p2pp_daemon_t *d) {
        QVariantList refs;
        if (!cleanPath.isEmpty()) {
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, cleanPath.toUtf8().constData(),
                                    mediaName.toUtf8().constData(),
                                    magnet, sizeof(magnet)) != 0 || !magnet[0]) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to share media for the message"));
                }, Qt::QueuedConnection);
                return;
            }
            uint8_t ih[20] = {0};
            char parsedName[256] = {0};
            if (p2pp_parse_magnet(magnet, ih, parsedName, sizeof(parsedName)) != 0) {
                QMetaObject::invokeMethod(this, [this]() {
                    toast(QStringLiteral("Failed to create media torrent"));
                }, Qt::QueuedConnection);
                return;
            }
            QVariantMap m;
            m.insert(QStringLiteral("infohash"),
                     QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(ih), 20).toHex()));
            m.insert(QStringLiteral("name"), mediaName);
            m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(static_cast<qulonglong>(size)));
            m.insert(QStringLiteral("mime"), mimeForName(mediaName));
            m.insert(QStringLiteral("kind"), kindForName(mediaName));
            refs.append(m);
        }
        const QByteArray payload = refs.isEmpty()
                                       ? body.toUtf8()
                                       : buildStructuredMessage(body, refs);
        const int rc = p2pp_send_message(d, reinterpret_cast<const uint8_t *>(pk.constData()),
                                         payload.constData(),
                                         static_cast<size_t>(payload.size()));
        const QString rawPayload = QString::fromUtf8(payload);
        QMetaObject::invokeMethod(this, [this, peer, rawPayload, rc]() {
            if (rc != 0) {
                toast(QStringLiteral("Failed to queue message"));
                return;
            }
            StoredMessage sm;
            sm.peerPkHex = peer;
            sm.text = rawPayload;
            sm.timestamp = QTime::currentTime().toString(QStringLiteral("hh:mm"));
            sm.outgoing = true;
            m_messages.append(sm);
            const ParsedMessage parsed = parseMessageRaw(rawPayload);
            m_contacts->setLastMessage(peer, parsed.text.isEmpty()
                                                 ? QStringLiteral("[media]")
                                                 : parsed.text);
            rebuildConversation();
            refreshFeed();
        }, Qt::QueuedConnection);
    });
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
