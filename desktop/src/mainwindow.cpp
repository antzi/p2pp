#include "mainwindow.h"
#include "message_panel.h"
#include "share_dialog.h"
#include "profile_tab.h"
#include "contacts_tab.h"
#include "torrents_tab.h"
#include "settings_dialog.h"
#include <QMenuBar>
#include <QToolBar>
#include <QStatusBar>
#include <QAction>
#include <QMessageBox>
#include <QInputDialog>
#include <QMetaObject>
#include <QUrl>
#include <cstring>
extern "C" {
#include "p2pp/bt_metadata.h"
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setupUi();
    setupDaemon();
}

MainWindow::~MainWindow()
{
    if (m_coreThread) {
        m_coreThread->requestStop();
        m_coreThread->wait(5000);
        delete m_coreThread;
    }
}

void MainWindow::setupUi()
{
    setWindowTitle(QStringLiteral("p2pp — P2P Media Sharing"));
    resize(900, 600);

    auto *menu = menuBar()->addMenu(tr("&File"));
    auto *shareAction = menu->addAction(tr("&Share Files..."));
    connect(shareAction, &QAction::triggered, this, &MainWindow::onShareClicked);
    menu->addSeparator();
    auto *quitAction = menu->addAction(tr("&Quit"));
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    auto *toolsMenu = menuBar()->addMenu(tr("&Tools"));
    auto *downloadAction = toolsMenu->addAction(tr("Add &Download..."));
    connect(downloadAction, &QAction::triggered, this, &MainWindow::onDownloadClicked);
    toolsMenu->addSeparator();
    auto *settingsAction = toolsMenu->addAction(tr("&Settings..."));
    connect(settingsAction, &QAction::triggered, this, &MainWindow::onSettingsClicked);

    m_tabs = new QTabWidget(this);

    /* Browse page */
    m_browsePage = new QWidget();
    auto *browseLayout = new QVBoxLayout(m_browsePage);
    m_mediaList = new QListWidget();
    m_mediaList->setSelectionMode(QAbstractItemView::SingleSelection);
    browseLayout->addWidget(new QLabel(tr("Discovered Media:")));
    browseLayout->addWidget(m_mediaList);

    auto *browseBtnRow = new QHBoxLayout();
    m_downloadBtn = new QPushButton(tr("Download Selected"));
    m_downloadBtn->setEnabled(false);
    connect(m_downloadBtn, &QPushButton::clicked, this, &MainWindow::onDownloadSelected);
    browseBtnRow->addStretch();
    browseBtnRow->addWidget(m_downloadBtn);
    browseLayout->addLayout(browseBtnRow);

    m_statusLabel = new QLabel(tr("Connecting to DHT network..."));
    browseLayout->addWidget(m_statusLabel);

    connect(m_mediaList, &QListWidget::currentRowChanged, this, [this](int row) {
        m_downloadBtn->setEnabled(row >= 0);
    });

    m_tabs->addTab(m_browsePage, tr("Browse"));

    /* Torrents page */
    m_torrentsTab = new TorrentsTab();
    m_tabs->addTab(m_torrentsTab, tr("Torrents"));

    /* Messages page */
    m_messagePanel = new MessagePanel();
    m_tabs->addTab(m_messagePanel, tr("Messages"));

    /* Profile page */
    m_profileTab = new ProfileTab(m_coreThread);
    m_tabs->addTab(m_profileTab, tr("Profile"));

    /* Contacts page */
    m_contactsTab = new ContactsTab(m_coreThread);
    m_tabs->addTab(m_contactsTab, tr("Contacts"));
    connect(m_contactsTab, &ContactsTab::contactsChanged,
            m_messagePanel, &MessagePanel::setContacts);

    setCentralWidget(m_tabs);
    statusBar()->showMessage(tr("Ready"));
}

void MainWindow::setupDaemon()
{
    auto config = QSharedPointer<p2pp_config_t>::create();
    *config = *p2pp_config_default();

    std::snprintf(config->data_dir, sizeof(config->data_dir), "%s/.p2pp",
                  qgetenv("HOME").constData());
    std::snprintf(config->db_path, sizeof(config->db_path), "%s/.p2pp/state.db",
                  qgetenv("HOME").constData());

    m_config = config;

    m_coreThread = new CoreThread(m_config.data(), this);

    m_profileTab->setCoreThread(m_coreThread);
    m_contactsTab->setCoreThread(m_coreThread);

    connect(m_coreThread, &CoreThread::daemonReady, this, &MainWindow::onDaemonReady);
    connect(m_coreThread, &CoreThread::peerConnected, this, &MainWindow::onPeerConnected);
    connect(m_coreThread, &CoreThread::peerDisconnected, this, &MainWindow::onPeerDisconnected);
    connect(m_coreThread, &CoreThread::downloadProgress, this, &MainWindow::onDownloadProgress);
    connect(m_coreThread, &CoreThread::downloadComplete, this, &MainWindow::onDownloadComplete);
    connect(m_coreThread, &CoreThread::messageReceived, this, &MainWindow::onMessageReceived);
    connect(m_coreThread, &CoreThread::errorOccurred, this, &MainWindow::onErrorOccurred);
    connect(m_coreThread, &CoreThread::profilePublished, this, &MainWindow::onProfilePublished);
    connect(m_coreThread, &CoreThread::profileLoaded, m_profileTab, &ProfileTab::onProfileLoaded);
    connect(m_coreThread, &CoreThread::identityRegenerated, this, &MainWindow::onIdentityRegenerated);
    connect(m_coreThread, &CoreThread::contactsLoaded, this, &MainWindow::onContactsLoaded);
    connect(m_coreThread, &CoreThread::seedingStatsUpdated, this, &MainWindow::onSeedingStatsUpdated);
    connect(m_coreThread, &CoreThread::dhtStatsUpdated, this, &MainWindow::onDhtStatsUpdated);
    connect(m_coreThread, &CoreThread::torrentRemoved, m_torrentsTab, &TorrentsTab::removeTorrent);
    connect(m_coreThread, &CoreThread::torrentAnnounced, this, &MainWindow::onTorrentAnnounced);
    connect(m_coreThread, &CoreThread::downloadStarted, m_torrentsTab, &TorrentsTab::addTorrent);

    /* Profile tab signals */
    connect(m_profileTab, &ProfileTab::publishRequested, this, &MainWindow::onProfilePublishRequested);
    connect(m_profileTab, &ProfileTab::regenerateRequested, this, &MainWindow::onProfileRegenerateRequested);

    /* Contacts tab signals */
    connect(m_contactsTab, &ContactsTab::addContactRequested, this, &MainWindow::onAddContactRequested);
    connect(m_contactsTab, &ContactsTab::removeContactRequested, this, &MainWindow::onRemoveContactRequested);
    connect(m_contactsTab, &ContactsTab::editContactRequested, this, &MainWindow::onEditContactRequested);

    /* Message panel signal */
    connect(m_messagePanel, &MessagePanel::sendMessageRequested, this, &MainWindow::onSendMessageRequested);

    /* Torrents tab signal */
    connect(m_torrentsTab, &TorrentsTab::removeTorrentRequested, this, &MainWindow::onRemoveTorrentRequested);

    m_coreThread->start();
}

void MainWindow::onDaemonReady()
{
    QString pk = m_coreThread->identityPkHex();
    QString status = tr("DHT: %1 node(s) — %2 peer(s)").arg(m_dhtGood).arg(m_peerCount);
    if (!pk.isEmpty())
        status += tr("\nYour identity: %1").arg(pk);
    statusBar()->showMessage(tr("Daemon running"));
    m_statusLabel->setText(status);
    m_profileTab->onDaemonReady();
    m_contactsTab->onDaemonReady();

    /* Show the profile magnet if a profile is already shared. */
    if (m_coreThread) {
        auto *profileTab = m_profileTab;
        m_coreThread->postAction([profileTab](p2pp_daemon_t *d) {
            char magnet[512] = {0};
            if (p2pp_daemon_get_profile_magnet(d, magnet,
                                               sizeof(magnet)) == 0) {
                QString m = QString::fromUtf8(magnet);
                if (!m.isEmpty())
                    QMetaObject::invokeMethod(profileTab, [m, profileTab]() {
                        profileTab->onProfileLoaded(m);
                    });
            }
        });

        /* Cache the auto-share settings for the Settings dialog. */
        m_coreThread->postAction([this](p2pp_daemon_t *d) {
            int en = 0, rec = 0;
            char folder[1024] = {0};
            if (p2pp_daemon_get_auto_share(d, &en, folder, sizeof(folder),
                                           &rec) == 0) {
                QString f = QString::fromUtf8(folder);
                QMetaObject::invokeMethod(this,
                    [this, en, f, rec]() {
                        m_autoShareEnabled = en != 0;
                        m_autoShareFolder = f;
                        m_autoShareRecursive = rec != 0;
                        m_autoShareLoaded = true;
                    }, Qt::QueuedConnection);
            }
        });
    }
}

void MainWindow::onPeerConnected(const QString &peerId)
{
    m_peerCount++;
    QString status = tr("DHT: %1 node(s) — %2 peer(s)").arg(m_dhtGood).arg(m_peerCount);
    QString pk = m_coreThread->identityPkHex();
    if (!pk.isEmpty())
        status += tr("\nYour identity: %1").arg(pk);
    m_statusLabel->setText(status);
    statusBar()->showMessage(tr("Peer connected: %1").arg(peerId.left(8)));
}

void MainWindow::onPeerDisconnected(const QString &peerId)
{
    Q_UNUSED(peerId);
    if (m_peerCount > 0) m_peerCount--;
    QString status = tr("DHT: %1 node(s) — %2 peer(s)").arg(m_dhtGood).arg(m_peerCount);
    QString pk = m_coreThread->identityPkHex();
    if (!pk.isEmpty())
        status += tr("\nYour identity: %1").arg(pk);
    m_statusLabel->setText(status);
}

void MainWindow::onDownloadProgress(const QString &infohash, size_t downloaded, size_t total)
{
    m_torrentsTab->updateProgress(infohash, downloaded, total);
}

void MainWindow::onDownloadComplete(const QString &infohash)
{
    m_torrentsTab->markComplete(infohash);
    statusBar()->showMessage(tr("Download complete: %1").arg(infohash.left(8)));
}

void MainWindow::onMessageReceived(const QByteArray &senderPk, const QString &msg)
{
    m_messagePanel->addIncomingMessage(senderPk, msg);
}

void MainWindow::onErrorOccurred(const QString &error)
{
    statusBar()->showMessage(tr("Error: %1").arg(error), 5000);
}

void MainWindow::onShareClicked()
{
    ShareDialog dlg(this);
    connect(&dlg, &ShareDialog::shareRequested, this,
            [this, &dlg](const QString &filepath, const QString &name) {
                if (!m_coreThread) return;
                m_coreThread->postAction([&dlg, filepath, name](p2pp_daemon_t *d) {
                    char magnet[512] = {0};
                    int rc = p2pp_torrent_create(d, filepath.toUtf8().constData(),
                                        name.toUtf8().constData(),
                                        magnet, sizeof(magnet));
                    QString m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
                    QMetaObject::invokeMethod(&dlg, [rc, m, &dlg]() {
                        if (rc == 0 && !m.isEmpty())
                            dlg.setMagnetLink(m);
                        else
                            dlg.setError(QStringLiteral("Failed to create torrent"));
                    });
                });
            });
    dlg.exec();
}

void MainWindow::startDownload(const QString &magnet, const QString &name,
                               const QByteArray &seederPk)
{
    if (magnet.isEmpty()) return;

    /* Key the download entry by infohash so progress updates match. */
    char nm[256] = {0};
    uint8_t ih[20] = {0};
    QByteArray magnetUtf8 = magnet.toUtf8();
    QString ihHex;
    if (p2pp_parse_magnet(magnetUtf8.constData(), ih, nm, sizeof(nm)) == 0) {
        ihHex = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char *>(ih), 20).toHex());
    }

    QString display = name;
    if (display.isEmpty())
        display = nm[0] ? QString::fromUtf8(nm) : magnet;

    if (!ihHex.isEmpty())
        m_torrentsTab->addTorrent(ihHex, display);
    m_tabs->setCurrentIndex(1);

    QByteArray seeder = seederPk;
    if (seeder.size() == 32) {
        m_coreThread->postAction([magnet, seeder](p2pp_daemon_t *d) {
            p2pp_download_from(d,
                reinterpret_cast<const uint8_t *>(seeder.constData()),
                magnet.toUtf8().constData(), nullptr, nullptr);
        });
    } else {
        m_coreThread->postAction([magnet](p2pp_daemon_t *d) {
            p2pp_download(d, magnet.toUtf8().constData(), nullptr, nullptr);
        });
    }
}

void MainWindow::onDownloadClicked()
{
    bool ok;
    QString magnet = QInputDialog::getText(this, tr("Download"),
        tr("Magnet link or infohash:"), QLineEdit::Normal,
        QString(), &ok);
    if (!ok || magnet.isEmpty()) return;

    /* Parse display name from magnet link */
    char name_buf[256] = {0};
    uint8_t ih[20] = {0};
    QByteArray magnetUtf8 = magnet.toUtf8();
    QString name;
    if (p2pp_parse_magnet(magnetUtf8.constData(), ih, name_buf, sizeof(name_buf)) == 0 && name_buf[0])
        name = QString::fromUtf8(name_buf);
    startDownload(magnet, name);
}

void MainWindow::onTorrentAnnounced(const QByteArray &senderPk,
                                    const QString &infohash,
                                    const QString &name, quint64 size)
{
    if (!m_mediaList) return;

    /* Upsert by infohash. */
    for (int i = 0; i < m_mediaList->count(); i++) {
        QListWidgetItem *it = m_mediaList->item(i);
        if (it->data(Qt::UserRole).toString() == infohash) {
            it->setData(Qt::UserRole + 2, size);
            return;
        }
    }

    auto fmtSize = [](quint64 bytes) {
        const char *u[] = {"B", "KiB", "MiB", "GiB", "TiB"};
        double s = (double)bytes;
        int i = 0;
        while (s >= 1024.0 && i < 4) { s /= 1024.0; i++; }
        return QString("%1 %2").arg(s, 0, 'f', 1).arg(u[i]);
    };

    QString label = tr("%1 (%2) — from %3")
        .arg(name.isEmpty() ? infohash.left(16) : name)
        .arg(fmtSize(size))
        .arg(QString::fromLatin1(senderPk.toHex().left(8)));
    auto *item = new QListWidgetItem(label);
    item->setData(Qt::UserRole, infohash);
    item->setData(Qt::UserRole + 1, name);
    item->setData(Qt::UserRole + 2, size);
    item->setData(Qt::UserRole + 3, senderPk);
    m_mediaList->addItem(item);
    statusBar()->showMessage(tr("Contact shared: %1").arg(name), 4000);
}

void MainWindow::onDownloadSelected()
{
    QListWidgetItem *item = m_mediaList->currentItem();
    if (!item) return;
    QString infohash = item->data(Qt::UserRole).toString();
    QString name = item->data(Qt::UserRole + 1).toString();
    if (infohash.isEmpty()) return;

    QString magnet = QString("magnet:?xt=urn:btih:%1").arg(infohash);
    if (!name.isEmpty())
        magnet += QString("&dn=%1").arg(QString::fromLatin1(
            QUrl::toPercentEncoding(name)));
    QByteArray seederPk = item->data(Qt::UserRole + 3).toByteArray();
    startDownload(magnet, name, seederPk);
}

void MainWindow::onProfilePublishRequested(uint64_t seq)
{
    if (!m_coreThread) return;
    auto *profileTab = m_profileTab;
    m_coreThread->postAction([profileTab, seq](p2pp_daemon_t *d) {
        char magnet[512] = {0};
        int rc = p2pp_daemon_publish_profile(d, seq, magnet, sizeof(magnet));
        QString m = (rc == 0 && magnet[0]) ? QString::fromUtf8(magnet) : QString();
        QMetaObject::invokeMethod(profileTab, [rc, m, profileTab]() {
            if (rc == 0 && !m.isEmpty())
                profileTab->onProfilePublished(m);
        });
    });
}

void MainWindow::onProfileRegenerateRequested()
{
    if (!m_coreThread) return;
    auto *profileTab = m_profileTab;
    auto *statusLabel = m_statusLabel;
    m_coreThread->postAction([profileTab, statusLabel](p2pp_daemon_t *d) {
        p2pp_daemon_regenerate_identity(d);
        const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
        QString pkHex = pk ? QByteArray(reinterpret_cast<const char *>(pk), 32).toHex() : QString();
        QMetaObject::invokeMethod(profileTab, [pkHex, profileTab]() {
            profileTab->onIdentityRegenerated(pkHex);
        });
        QMetaObject::invokeMethod(statusLabel, [pkHex, statusLabel]() {
            statusLabel->setText(statusLabel->text().split('\n').first() +
                QStringLiteral("\nYour identity: %1").arg(pkHex));
        });
    });
}

void MainWindow::onProfilePublished(const QString &magnet)
{
    Q_UNUSED(magnet);
}

void MainWindow::onIdentityRegenerated(const QString &newPkHex)
{
    Q_UNUSED(newPkHex);
}

void MainWindow::onContactsLoaded(const QVector<ContactEntry> &contacts)
{
    m_contactsTab->onContactsLoaded(contacts);
}

void MainWindow::onAddContactRequested(const QByteArray &pk, const QString &name)
{
    if (!m_coreThread) return;
    m_coreThread->postAction([pk, name](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d,
            reinterpret_cast<const uint8_t *>(pk.constData()),
            name.toUtf8().constData());
    });
}

void MainWindow::onRemoveContactRequested(const QByteArray &pk)
{
    if (!m_coreThread) return;
    m_coreThread->postAction([pk](p2pp_daemon_t *d) {
        p2pp_daemon_remove_contact(d,
            reinterpret_cast<const uint8_t *>(pk.constData()));
    });
}

void MainWindow::onEditContactRequested(const QByteArray &pk,
                                        const QString &name, bool autoDownload)
{
    if (!m_coreThread) return;
    QByteArray nameUtf8 = name.toUtf8();
    m_coreThread->postAction([pk, nameUtf8, autoDownload](p2pp_daemon_t *d) {
        p2pp_daemon_add_contact(d,
            reinterpret_cast<const uint8_t *>(pk.constData()),
            nameUtf8.constData());
        p2pp_daemon_set_contact_auto_download(d,
            reinterpret_cast<const uint8_t *>(pk.constData()),
            autoDownload ? 1 : 0);
    });
    m_coreThread->refreshContacts();
}

void MainWindow::onSettingsClicked()
{
    if (!m_coreThread) return;

    SettingsDialog dlg(this);
    dlg.setValues(m_autoShareEnabled, m_autoShareFolder,
                  m_autoShareRecursive);

    connect(&dlg, &SettingsDialog::settingsAccepted, this,
            [this](bool enabled, const QString &folder, bool recursive) {
                m_autoShareEnabled = enabled;
                m_autoShareFolder = folder;
                m_autoShareRecursive = recursive;
                m_autoShareLoaded = true;
                if (!m_coreThread) return;
                QByteArray f = folder.toUtf8();
                m_coreThread->postAction([enabled, f, recursive](p2pp_daemon_t *d) {
                    p2pp_daemon_set_auto_share(d, enabled ? 1 : 0,
                                               f.constData(),
                                               recursive ? 1 : 0);
                });
            });

    dlg.exec();
}

void MainWindow::onSendMessageRequested(const QByteArray &recipientPk, const QString &msg)
{
    if (!m_coreThread) return;
    QByteArray pk = recipientPk;
    QByteArray msgBytes = msg.toUtf8();
    m_coreThread->postAction([pk, msgBytes](p2pp_daemon_t *d) {
        p2pp_send_message(d,
            reinterpret_cast<const uint8_t *>(pk.constData()),
            msgBytes.constData(), msgBytes.size());
    });
}

void MainWindow::onRemoveTorrentRequested(const QString &infohash)
{
    if (!m_coreThread) return;
    QByteArray hex = infohash.toLatin1();
    if (hex.size() < 40) return;
    uint8_t ih[20];
    for (int i = 0; i < 20; i++) {
        bool ok = false;
        ih[i] = (uint8_t)hex.mid(i * 2, 2).toUInt(&ok, 16);
        if (!ok) return;
    }
    QByteArray ihBytes(reinterpret_cast<const char *>(ih), 20);
    m_coreThread->postAction([ihBytes](p2pp_daemon_t *d) {
        p2pp_daemon_remove_torrent(d,
            reinterpret_cast<const uint8_t *>(ihBytes.constData()), 0);
    });
}

void MainWindow::onSeedingStatsUpdated(const QString &infohash, const QString &name,
                                       uint64_t totalSize, uint32_t numPieces,
                                       uint64_t bytesServed, int connectedPeers,
                                       int timesCompleted)
{
    if (m_torrentsTab)
        m_torrentsTab->updateSeedingStats(infohash, name, totalSize, numPieces,
                                          bytesServed, connectedPeers,
                                          timesCompleted);
}

void MainWindow::onDhtStatsUpdated(int good, int dubious, int cached, int incoming)
{
    m_dhtGood = good;
    QString status = tr("DHT: %1 node(s) — %2 peer(s)").arg(good).arg(m_peerCount);
    QString pk = m_coreThread->identityPkHex();
    if (!pk.isEmpty())
        status += tr("\nYour identity: %1").arg(pk);
    m_statusLabel->setText(status);
}
