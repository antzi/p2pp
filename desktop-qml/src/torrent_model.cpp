#include "torrent_model.h"
#include "peeria_util.h"

TorrentModel::TorrentModel(QObject *parent) : QAbstractListModel(parent) {}

int TorrentModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_entries.size();
}

int TorrentModel::rowFor(const QString &infohash) const
{
    const QString ih = normalize(infohash);
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].infohash == ih)
            return i;
    }
    return -1;
}

bool TorrentModel::contains(const QString &infohash) const
{
    return rowFor(infohash) >= 0;
}

QString TorrentModel::statusKind(const Entry &e) const
{
    if (e.seeding)
        return QStringLiteral("seeding");
    if (e.complete)
        return QStringLiteral("complete");
    if (e.downloaded > 0 || e.total > 0)
        return QStringLiteral("downloading");
    return QStringLiteral("stalled");
}

QString TorrentModel::statusText(const Entry &e) const
{
    if (e.seeding)
        return e.peers > 0 ? QStringLiteral("Seeding") : QStringLiteral("Seeding (idle)");
    if (e.complete)
        return QStringLiteral("Complete");
    if (e.downloaded > 0)
        return QStringLiteral("Downloading");
    return QStringLiteral("Stalled");
}

QVariant TorrentModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return QVariant();
    const Entry &e = m_entries.at(index.row());

    switch (role) {
    case InfohashRole: return e.infohash;
    case NameRole: return e.name.isEmpty() ? e.infohash.left(16) : e.name;
    case TotalSizeRole: return QVariant::fromValue<qulonglong>(e.total);
    case DownloadedRole: return QVariant::fromValue<qulonglong>(e.downloaded);
    case ProgressRole: {
        if (e.complete || e.seeding)
            return 1.0;
        if (e.total == 0)
            return 0.0;
        double p = static_cast<double>(e.downloaded) / static_cast<double>(e.total);
        return qBound(0.0, p, 1.0);
    }
    case ProgressPercentRole: {
        if (e.complete || e.seeding)
            return 100;
        if (e.total == 0)
            return 0;
        return qBound(0, static_cast<int>((e.downloaded * 100) / e.total), 100);
    }
    case SizeTextRole: return peeriaFormatSize(e.total > 0 ? e.total : e.downloaded);
    case UploadedRole: return QVariant::fromValue<qulonglong>(e.uploaded);
    case UploadedTextRole: return peeriaFormatSize(e.uploaded);
    case StatusKindRole: return statusKind(e);
    case StatusTextRole: return statusText(e);
    case PeersRole: return e.peers;
    case CompleteRole: return e.complete;
    case SeedingRole: return e.seeding;
    default: return QVariant();
    }
}

QHash<int, QByteArray> TorrentModel::roleNames() const
{
    return {
        {InfohashRole, "infohash"},
        {NameRole, "name"},
        {TotalSizeRole, "totalSize"},
        {DownloadedRole, "downloaded"},
        {ProgressRole, "progress"},
        {ProgressPercentRole, "progressPercent"},
        {SizeTextRole, "sizeText"},
        {UploadedRole, "uploaded"},
        {UploadedTextRole, "uploadedText"},
        {StatusKindRole, "statusKind"},
        {StatusTextRole, "statusText"},
        {PeersRole, "peers"},
        {CompleteRole, "complete"},
        {SeedingRole, "seeding"},
    };
}

void TorrentModel::notifyRow(int row)
{
    if (row < 0 || row >= m_entries.size())
        return;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx);
}

void TorrentModel::addTorrent(const QString &infohash, const QString &name, quint64 total)
{
    const QString ih = normalize(infohash);
    if (ih.isEmpty())
        return;
    int row = rowFor(ih);
    if (row < 0) {
        Entry e;
        e.infohash = ih;
        e.name = name;
        e.total = total;
        beginInsertRows(QModelIndex(), m_entries.size(), m_entries.size());
        m_entries.append(e);
        endInsertRows();
        emit countChanged();
        return;
    }
    Entry &e = m_entries[row];
    bool changed = false;
    if (!name.isEmpty() && e.name != name) {
        e.name = name;
        changed = true;
    }
    if (total > 0 && e.total != total) {
        e.total = total;
        changed = true;
    }
    if (changed)
        notifyRow(row);
}

void TorrentModel::updateProgress(const QString &infohash, size_t downloaded, size_t total)
{
    const QString ih = normalize(infohash);
    int row = rowFor(ih);
    if (row < 0) {
        addTorrent(ih, QString(), static_cast<quint64>(total));
        row = rowFor(ih);
        if (row < 0)
            return;
    }
    Entry &e = m_entries[row];
    e.downloaded = static_cast<quint64>(downloaded);
    e.total = static_cast<quint64>(total);
    if (e.total > 0 && e.downloaded >= e.total) {
        e.complete = true;
        e.seeding = true;
    }
    notifyRow(row);
}

void TorrentModel::markComplete(const QString &infohash)
{
    const QString ih = normalize(infohash);
    int row = rowFor(ih);
    if (row < 0) {
        addTorrent(ih, QString());
        row = rowFor(ih);
        if (row < 0)
            return;
    }
    Entry &e = m_entries[row];
    e.complete = true;
    e.seeding = true;
    if (e.total == 0)
        e.total = e.downloaded;
    else
        e.downloaded = e.total;
    notifyRow(row);
}

void TorrentModel::updateSeeding(const QString &infohash, const QString &name,
                                 uint64_t totalSize, uint64_t bytesServed, int connectedPeers)
{
    const QString ih = normalize(infohash);
    int row = rowFor(ih);
    if (row < 0) {
        addTorrent(ih, name, totalSize);
        row = rowFor(ih);
        if (row < 0)
            return;
    }
    Entry &e = m_entries[row];
    if (!name.isEmpty())
        e.name = name;
    if (totalSize > 0)
        e.total = totalSize;
    e.uploaded = bytesServed;
    e.peers = connectedPeers;
    e.complete = true;
    e.seeding = true;
    if (e.total > 0)
        e.downloaded = e.total;
    notifyRow(row);
}

void TorrentModel::removeTorrent(const QString &infohash)
{
    const int row = rowFor(infohash);
    if (row < 0)
        return;
    beginRemoveRows(QModelIndex(), row, row);
    m_entries.remove(row);
    endRemoveRows();
    emit countChanged();
}
