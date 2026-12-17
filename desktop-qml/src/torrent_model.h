#ifndef PEERIA_TORRENT_MODEL_H
#define PEERIA_TORRENT_MODEL_H

#include <QAbstractListModel>
#include <QVector>
#include <QString>

/* Unified downloads + seeding list for the Peeria UI. */
class TorrentModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        InfohashRole = Qt::UserRole + 1,
        NameRole,
        TotalSizeRole,
        DownloadedRole,
        ProgressRole,
        ProgressPercentRole,
        SizeTextRole,
        UploadedRole,
        UploadedTextRole,
        StatusKindRole,
        StatusTextRole,
        PeersRole,
        CompleteRole,
        SeedingRole,
    };

    explicit TorrentModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }

    Q_INVOKABLE bool contains(const QString &infohash) const;

public slots:
    void addTorrent(const QString &infohash, const QString &name, quint64 total = 0);
    void updateProgress(const QString &infohash, size_t downloaded, size_t total);
    void markComplete(const QString &infohash);
    void updateSeeding(const QString &infohash, const QString &name,
                       uint64_t totalSize, uint64_t bytesServed, int connectedPeers);
    void removeTorrent(const QString &infohash);

signals:
    void countChanged();

private:
    struct Entry {
        QString infohash;
        QString name;
        quint64 total = 0;
        quint64 downloaded = 0;
        quint64 uploaded = 0;
        int peers = 0;
        bool complete = false;
        bool seeding = false;
    };

    static QString normalize(const QString &infohash) { return infohash.trimmed().toLower(); }
    int rowFor(const QString &infohash) const;
    void notifyRow(int row);
    QString statusKind(const Entry &e) const;
    QString statusText(const Entry &e) const;

    QVector<Entry> m_entries;
};

#endif
