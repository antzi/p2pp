#include "feed_model.h"
#include "peeria_util.h"

FeedModel::FeedModel(QObject *parent) : QAbstractListModel(parent) {}

int FeedModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_entries.size();
}

int FeedModel::rowFor(const QString &infohash) const
{
    const QString ih = infohash.trimmed().toLower();
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].infohash == ih)
            return i;
    }
    return -1;
}

QString FeedModel::displaySender(const Entry &e)
{
    const QString trimmed = e.senderName.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    return e.senderPkHex.left(8);
}

QVariant FeedModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return QVariant();
    const Entry &e = m_entries.at(index.row());

    switch (role) {
    case InfohashRole: return e.infohash;
    case NameRole: return e.name.isEmpty() ? e.infohash.left(16) : e.name;
    case SizeRole: return QVariant::fromValue<qulonglong>(e.size);
    case SizeTextRole: return peeriaFormatSize(e.size);
    case SenderPkHexRole: return e.senderPkHex;
    case SenderNameRole: return displaySender(e);
    case SenderInitialRole: return displaySender(e).left(1).toUpper();
    case SenderShortRole: return e.senderPkHex.left(8);
    case ExtensionRole: return e.extension;
    default: return QVariant();
    }
}

QHash<int, QByteArray> FeedModel::roleNames() const
{
    return {
        {InfohashRole, "infohash"},
        {NameRole, "name"},
        {SizeRole, "size"},
        {SizeTextRole, "sizeText"},
        {SenderPkHexRole, "senderPkHex"},
        {SenderNameRole, "senderName"},
        {SenderInitialRole, "senderInitial"},
        {SenderShortRole, "senderShort"},
        {ExtensionRole, "extension"},
    };
}

void FeedModel::upsert(const QString &senderPkHex, const QString &infohash,
                       const QString &name, quint64 size)
{
    const QString ih = infohash.trimmed().toLower();
    if (ih.isEmpty())
        return;
    const QString sender = senderPkHex.trimmed().toLower();
    int row = rowFor(ih);
    if (row < 0) {
        Entry e;
        e.infohash = ih;
        e.name = name;
        e.size = size;
        e.senderPkHex = sender;
        e.extension = peeriaExtension(name);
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
        e.extension = peeriaExtension(name);
        changed = true;
    }
    if (size > 0 && e.size != size) {
        e.size = size;
        changed = true;
    }
    if (!sender.isEmpty() && e.senderPkHex != sender) {
        e.senderPkHex = sender;
        changed = true;
    }
    if (changed) {
        const QModelIndex idx = index(row, 0);
        emit dataChanged(idx, idx);
    }
}

void FeedModel::updateSenderNames(const QHash<QString, QString> &names)
{
    for (int i = 0; i < m_entries.size(); ++i) {
        Entry &e = m_entries[i];
        const QString name = names.value(e.senderPkHex, QString());
        if (e.senderName != name) {
            e.senderName = name;
            const QModelIndex idx = index(i, 0);
            emit dataChanged(idx, idx, {SenderNameRole, SenderInitialRole});
        }
    }
}

QVariantMap FeedModel::item(const QString &infohash) const
{
    QVariantMap m;
    const int row = rowFor(infohash);
    if (row < 0)
        return m;
    const Entry &e = m_entries.at(row);
    m.insert(QStringLiteral("infohash"), e.infohash);
    m.insert(QStringLiteral("name"), e.name);
    m.insert(QStringLiteral("size"), QVariant::fromValue<qulonglong>(e.size));
    m.insert(QStringLiteral("senderPkHex"), e.senderPkHex);
    m.insert(QStringLiteral("senderName"), displaySender(e));
    return m;
}
