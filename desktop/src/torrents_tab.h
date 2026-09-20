#ifndef P2PP_TORRENTS_TAB_H
#define P2PP_TORRENTS_TAB_H

#include <QWidget>
#include <QTableWidget>
#include <QPushButton>
#include <QMap>
#include <QString>
#include <cstdint>

/* Single list of all torrents regardless of state (downloading, seeding,
   complete), like a regular BitTorrent client. */
class TorrentsTab : public QWidget {
    Q_OBJECT
public:
    explicit TorrentsTab(QWidget *parent = nullptr);

    void addTorrent(const QString &infohash, const QString &name);
    void updateProgress(const QString &infohash, size_t downloaded, size_t total);
    void updateSeedingStats(const QString &infohash, const QString &name,
                            uint64_t totalSize, uint32_t numPieces,
                            uint64_t bytesServed, int connectedPeers,
                            int timesCompleted);
    void markComplete(const QString &infohash);
    void removeTorrent(const QString &infohash);

signals:
    void removeTorrentRequested(const QString &infohash);

private slots:
    void onRemoveClicked();

private:
    struct Row {
        QString name;
        uint64_t size = 0;
        uint64_t downloaded = 0;
        uint64_t total = 0;
        uint64_t uploaded = 0;
        int peers = 0;
        bool complete = false;
        bool seeding = false;
    };

    int ensureRow(const QString &infohash, const QString &name);
    void refreshRow(const QString &infohash);
    void rebuildIndex();

    QTableWidget *m_table = nullptr;
    QPushButton *m_removeBtn = nullptr;
    QMap<QString, Row> m_rows;       /* infohash -> row data */
    QMap<QString, int> m_rowIndex;   /* infohash -> table row */
};

#endif
