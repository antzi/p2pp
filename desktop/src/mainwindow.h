#ifndef P2PP_MAINWINDOW_H
#define P2PP_MAINWINDOW_H

#include <QMainWindow>
#include <QTabWidget>
#include <QListWidget>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include "core_thread.h"
#include "p2pp_compat.h"

class DownloadPanel;
class MessagePanel;
class ShareDialog;
class ProfileTab;
class ContactsTab;
class SeedingTab;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private slots:
    void onDaemonReady();
    void onPeerConnected(const QString &peerId);
    void onPeerDisconnected(const QString &peerId);
    void onDownloadProgress(const QString &infohash, size_t downloaded, size_t total);
    void onDownloadComplete(const QString &infohash);
    void onMessageReceived(const QByteArray &senderPk, const QString &msg);
    void onErrorOccurred(const QString &error);
    void onShareClicked();
    void onDownloadClicked();
    void onProfilePublishRequested(uint64_t seq);
    void onProfileRegenerateRequested();
    void onProfilePublished(const QString &magnet);
    void onIdentityRegenerated(const QString &newPkHex);
    void onContactsLoaded(const QVector<QPair<QByteArray, QString>> &contacts);
    void onAddContactRequested(const QByteArray &pk, const QString &name);
    void onRemoveContactRequested(const QByteArray &pk);
    void onSendMessageRequested(const QByteArray &recipientPk, const QString &msg);
    void onRemoveTorrentRequested(const QString &infohash);
    void onTorrentAnnounced(const QByteArray &senderPk, const QString &infohash,
                            const QString &name, quint64 size);
    void onDownloadSelected();
    void onCancelDownloadRequested(const QString &infohash);
    void onSeedingStatsUpdated(const QString &infohash, const QString &name,
                               uint64_t totalSize, uint32_t numPieces,
                               uint64_t bytesServed, int connectedPeers,
                               int timesCompleted);
    void onDhtStatsUpdated(int good, int dubious, int cached, int incoming);

private:
    void setupUi();
    void setupDaemon();
    void startDownload(const QString &magnet, const QString &name);

    QTabWidget *m_tabs = nullptr;

    QWidget *m_browsePage = nullptr;
    QListWidget *m_mediaList = nullptr;
    QPushButton *m_downloadBtn = nullptr;
    QLabel *m_statusLabel = nullptr;

    DownloadPanel *m_downloadPanel = nullptr;
    MessagePanel *m_messagePanel = nullptr;
    ProfileTab *m_profileTab = nullptr;
    ContactsTab *m_contactsTab = nullptr;
    SeedingTab *m_seedingTab = nullptr;

    CoreThread *m_coreThread = nullptr;
    QSharedPointer<p2pp_config_t> m_config;
    int m_peerCount = 0;
    int m_dhtGood = 0;
};

#endif
