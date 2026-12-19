#ifndef PEERIA_TORRENT_MODEL_H
#define PEERIA_TORRENT_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QVariantList>
#include <QVector>
#include <QString>

/* Unified downloads + seeding list for the Peeria UI. */
class TorrentModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(QVariantList sharedMedia READ sharedMedia NOTIFY sharedMediaChanged)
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
        KindRole,
        FileUrlRole,
        FilePathRole,
        TextPreviewRole,
        AvailabilityRole,
        PinnedRole,
    };

    explicit TorrentModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }
    QVariantList sharedMedia() const;

    Q_INVOKABLE bool contains(const QString &infohash) const;
    Q_INVOKABLE QVariantList search(const QString &query, int limit = 40) const;

    /* Sync catalog collections into the Transfers list (64-hex ids). */
    void replaceCatalogCollections(const QVariantList &collections);

public slots:
    void addTorrent(const QString &infohash, const QString &name, quint64 total = 0);
    void updateProgress(const QString &infohash, size_t downloaded, size_t total);
    void markComplete(const QString &infohash);
    void updateSeeding(const QString &infohash, const QString &name,
                       uint64_t totalSize, uint64_t bytesServed, int connectedPeers);
    void updateMediaInfo(const QString &infohash, const QString &kind,
                         const QString &fileUrl, const QString &filePath,
                         const QString &textPreview);
    void updateAvailability(const QString &infohash, int availability);
    void setPinned(const QString &infohash, bool pinned);
    void removeTorrent(const QString &infohash);

signals:
    void countChanged();
    void sharedMediaChanged();

private:
    struct Entry {
        QString infohash;
        QString name;
        quint64 total = 0;
        quint64 downloaded = 0;
        quint64 uploaded = 0;
        int peers = 0;
        int availability = 0;
        bool pinned = false;
        bool complete = false;
        bool seeding = false;
        bool catalog = false;
        QString kind;
        QString fileUrl;
        QString filePath;
        QString textPreview;
    };

    struct MediaInfo {
        QString kind;
        QString fileUrl;
        QString filePath;
        QString textPreview;
    };

    static QString normalize(const QString &infohash) { return infohash.trimmed().toLower(); }
    void applyMediaInfo(Entry &entry, const MediaInfo &info) const;
    int rowFor(const QString &infohash) const;
    void notifyRow(int row);
    QString statusKind(const Entry &e) const;
    QString statusText(const Entry &e) const;

    QVector<Entry> m_entries;
    QHash<QString, MediaInfo> m_mediaCache;
};

#endif
