#include "torrent_model.h"
#include "peeria_util.h"
#include <QSet>
#include <QVariantMap>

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

QVariantList TorrentModel::search(const QString &query, int limit) const
{
    const QString needle = query.trimmed().toLower();
    QVariantList out;
    if (needle.isEmpty())
        return out;
    for (const Entry &e : m_entries) {
        if (out.size() >= limit)
            break;
        const QString name = e.name.isEmpty() ? e.infohash.left(16) : e.name;
        if (!name.toLower().contains(needle) && !e.infohash.contains(needle))
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("kind"), QStringLiteral("collection"));
        m.insert(QStringLiteral("title"), name);
        m.insert(QStringLiteral("subtitle"),
                 e.infohash.left(12) + QStringLiteral("… · ") +
                     (e.seeding ? QStringLiteral("seeding") : QStringLiteral("collection")));
        m.insert(QStringLiteral("id"), e.infohash);
        m.insert(QStringLiteral("page"), 3);
        out.append(m);
    }
    return out;
}

QVariantList TorrentModel::sharedMedia() const
{
    QVariantList out;
    for (const Entry &e : m_entries) {
        if (!e.seeding)
            continue;
        if (e.name == QLatin1String("profile") ||
            e.name.startsWith(QStringLiteral("peeria-post-")))
            continue;
        QVariantMap m;
        m.insert(QStringLiteral("infohash"), e.infohash);
        m.insert(QStringLiteral("name"),
                 e.name.isEmpty() ? e.infohash.left(12) : e.name);
        m.insert(QStringLiteral("kind"),
                 e.kind.isEmpty() ? QStringLiteral("file") : e.kind);
        m.insert(QStringLiteral("sizeText"),
                 peeriaFormatSize(e.total > 0 ? e.total : e.downloaded));
        m.insert(QStringLiteral("size"),
                 QVariant::fromValue<qulonglong>(e.total > 0 ? e.total : e.downloaded));
        m.insert(QStringLiteral("fileUrl"), e.fileUrl);
        m.insert(QStringLiteral("filePath"), e.filePath);
        m.insert(QStringLiteral("textPreview"), e.textPreview);
        m.insert(QStringLiteral("available"), true);
        out.append(m);
    }
    return out;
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
    case KindRole: return e.kind.isEmpty() ? QStringLiteral("file") : e.kind;
    case FileUrlRole: return e.fileUrl;
    case FilePathRole: return e.filePath;
    case TextPreviewRole: return e.textPreview;
    case AvailabilityRole: return e.availability;
    case PinnedRole: return e.pinned;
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
        {KindRole, "kind"},
        {FileUrlRole, "fileUrl"},
        {FilePathRole, "filePath"},
        {TextPreviewRole, "textPreview"},
        {AvailabilityRole, "availability"},
        {PinnedRole, "pinned"},
    };
}

void TorrentModel::notifyRow(int row)
{
    if (row < 0 || row >= m_entries.size())
        return;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx);
}

void TorrentModel::applyMediaInfo(Entry &entry, const MediaInfo &info) const
{
    entry.kind = info.kind;
    entry.fileUrl = info.fileUrl;
    entry.filePath = info.filePath;
    entry.textPreview = info.textPreview;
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
        const auto cached = m_mediaCache.constFind(ih);
        if (cached != m_mediaCache.constEnd())
            applyMediaInfo(e, cached.value());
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
    if (changed) {
        notifyRow(row);
        if (e.seeding)
            emit sharedMediaChanged();
    }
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
    const bool wasSeeding = e.seeding;
    const quint64 oldTotal = e.total;
    e.downloaded = static_cast<quint64>(downloaded);
    e.total = static_cast<quint64>(total);
    if (e.total > 0 && e.downloaded >= e.total) {
        e.complete = true;
        e.seeding = true;
    }
    notifyRow(row);
    if (e.seeding && (!wasSeeding || e.total != oldTotal))
        emit sharedMediaChanged();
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
    const bool wasSeeding = e.seeding;
    e.complete = true;
    e.seeding = true;
    if (e.total == 0)
        e.total = e.downloaded;
    else
        e.downloaded = e.total;
    notifyRow(row);
    if (!wasSeeding)
        emit sharedMediaChanged();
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
    const bool wasSeeding = e.seeding;
    const QString oldName = e.name;
    const quint64 oldTotal = e.total;
    if (!name.isEmpty())
        e.name = name;
    if (totalSize > 0)
        e.total = totalSize;
    e.uploaded = bytesServed;
    e.peers = connectedPeers;
    e.availability = connectedPeers + 1;
    e.complete = true;
    e.seeding = true;
    if (e.total > 0)
        e.downloaded = e.total;
    notifyRow(row);
    if (!wasSeeding || e.name != oldName || e.total != oldTotal)
        emit sharedMediaChanged();
}

void TorrentModel::updateMediaInfo(const QString &infohash, const QString &kind,
                                   const QString &fileUrl, const QString &filePath,
                                   const QString &textPreview)
{
    const QString ih = normalize(infohash);
    if (ih.isEmpty())
        return;
    MediaInfo info;
    info.kind = kind;
    info.fileUrl = fileUrl;
    info.filePath = filePath;
    info.textPreview = textPreview;
    m_mediaCache.insert(ih, info);
    const int row = rowFor(ih);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    if (e.kind == kind && e.fileUrl == fileUrl &&
        e.filePath == filePath && e.textPreview == textPreview)
        return;
    applyMediaInfo(e, info);
    notifyRow(row);
    if (e.seeding)
        emit sharedMediaChanged();
}

void TorrentModel::updateAvailability(const QString &infohash, int availability)
{
    const int row = rowFor(infohash);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    const int v = qMax(0, availability);
    if (e.availability == v)
        return;
    e.availability = v;
    notifyRow(row);
}

void TorrentModel::setPinned(const QString &infohash, bool pinned)
{
    const int row = rowFor(infohash);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    if (e.pinned == pinned)
        return;
    e.pinned = pinned;
    notifyRow(row);
}

void TorrentModel::replaceCatalogCollections(const QVariantList &collections)
{
    QSet<QString> wanted;
    QHash<QString, QVariantMap> incoming;
    for (const QVariant &v : collections) {
        const QVariantMap m = v.toMap();
        const QString id = normalize(m.value(QStringLiteral("id")).toString());
        if (id.isEmpty())
            continue;
        wanted.insert(id);
        incoming.insert(id, m);
    }
    bool listChanged = false;
    bool sharingChanged = false;
    for (int i = m_entries.size() - 1; i >= 0; --i) {
        if (m_entries[i].catalog && !wanted.contains(m_entries[i].infohash)) {
            if (m_entries[i].seeding)
                sharingChanged = true;
            beginRemoveRows(QModelIndex(), i, i);
            m_entries.remove(i);
            endRemoveRows();
            listChanged = true;
        }
    }
    for (auto it = incoming.constBegin(); it != incoming.constEnd(); ++it) {
        const QString id = it.key();
        const QVariantMap m = it.value();
        int row = rowFor(id);
        if (row < 0) {
            Entry e;
            e.catalog = true;
            e.infohash = id;
            e.name = m.value(QStringLiteral("name")).toString();
            e.total = m.value(QStringLiteral("total")).toULongLong();
            e.downloaded = m.value(QStringLiteral("downloaded")).toULongLong();
            e.complete = m.value(QStringLiteral("complete")).toBool();
            e.seeding = m.value(QStringLiteral("seeding")).toBool();
            e.kind = m.value(QStringLiteral("kind")).toString();
            e.fileUrl = m.value(QStringLiteral("fileUrl")).toString();
            e.filePath = m.value(QStringLiteral("filePath")).toString();
            e.textPreview = m.value(QStringLiteral("textPreview")).toString();
            e.pinned = m.value(QStringLiteral("pinned")).toBool();
            e.availability = m.value(QStringLiteral("availability")).toInt();
            beginInsertRows(QModelIndex(), m_entries.size(), m_entries.size());
            m_entries.append(e);
            endInsertRows();
            listChanged = true;
            if (e.seeding)
                sharingChanged = true;
            continue;
        }
        Entry &e = m_entries[row];
        const bool wasSeeding = e.seeding;
        bool changed = false;
        auto updStrs = [&](QString &field, const QString &key) {
            const QString val = m.value(key).toString();
            if (field != val) {
                field = val;
                changed = true;
            }
        };
        auto updU64 = [&](quint64 &field, const QString &key) {
            const quint64 val = m.value(key).toULongLong();
            if (field != val) {
                field = val;
                changed = true;
            }
        };
        updStrs(e.name, QStringLiteral("name"));
        updU64(e.total, QStringLiteral("total"));
        updU64(e.downloaded, QStringLiteral("downloaded"));
        updStrs(e.kind, QStringLiteral("kind"));
        updStrs(e.fileUrl, QStringLiteral("fileUrl"));
        updStrs(e.filePath, QStringLiteral("filePath"));
        updStrs(e.textPreview, QStringLiteral("textPreview"));
        const bool complete = m.value(QStringLiteral("complete")).toBool();
        const bool seeding = m.value(QStringLiteral("seeding")).toBool();
        const bool pinned = m.value(QStringLiteral("pinned")).toBool();
        const int availability = m.value(QStringLiteral("availability")).toInt();
        if (e.complete != complete) { e.complete = complete; changed = true; }
        if (e.seeding != seeding) { e.seeding = seeding; changed = true; }
        if (e.pinned != pinned) { e.pinned = pinned; changed = true; }
        if (e.availability != availability) { e.availability = availability; changed = true; }
        if (changed) {
            notifyRow(row);
            if (wasSeeding != e.seeding)
                sharingChanged = true;
        }
    }
    if (listChanged)
        emit countChanged();
    if (sharingChanged)
        emit sharedMediaChanged();
}

void TorrentModel::removeTorrent(const QString &infohash)
{
    const int row = rowFor(infohash);
    if (row < 0)
        return;
    const bool wasSeeding = m_entries[row].seeding;
    beginRemoveRows(QModelIndex(), row, row);
    m_entries.remove(row);
    endRemoveRows();
    emit countChanged();
    if (wasSeeding)
        emit sharedMediaChanged();
}
