#include "contact_model.h"

#include <QSet>

ContactModel::ContactModel(QObject *parent) : QAbstractListModel(parent) {}

int ContactModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_entries.size();
}

int ContactModel::rowFor(const QString &pkHex) const
{
    const QString key = pkHex.trimmed().toLower();
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].pkHex == key)
            return i;
    }
    return -1;
}

bool ContactModel::containsPk(const QString &pkHex) const
{
    return rowFor(pkHex) >= 0;
}

QString ContactModel::displayNameFor(const Entry &e)
{
    const QString trimmed = e.name.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    return e.pkHex.left(8);
}

QVariant ContactModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_entries.size())
        return QVariant();
    const Entry &e = m_entries.at(index.row());
    const QString display = displayNameFor(e);

    switch (role) {
    case PkHexRole: return e.pkHex;
    case NameRole: return e.name;
    case DisplayNameRole: return display;
    case InitialRole: return display.left(1).toUpper();
    case ShortIdRole: return e.pkHex.left(8);
    case AutoDownloadRole: return e.autoDownload;
    case UnreadRole: return e.unread;
    case LastMessageRole: return e.lastMessage;
    case EndorsementCountRole: return e.endorsementCount;
    case EndorsedByMeRole: return e.endorsedByMe;
    case OwnEndorsementIdRole: return e.ownEndorsementId;
    case EndorserNamesRole: return e.endorserNames;
    case IsContactRole: return e.isContact;
    case IsRequestRole: return e.isRequest;
    default: return QVariant();
    }
}

QHash<int, QByteArray> ContactModel::roleNames() const
{
    return {
        {PkHexRole, "pkHex"},
        {NameRole, "name"},
        {DisplayNameRole, "displayName"},
        {InitialRole, "initial"},
        {ShortIdRole, "shortId"},
        {AutoDownloadRole, "autoDownload"},
        {UnreadRole, "unread"},
        {LastMessageRole, "lastMessage"},
        {EndorsementCountRole, "endorsementCount"},
        {EndorsedByMeRole, "endorsedByMe"},
        {OwnEndorsementIdRole, "ownEndorsementId"},
        {EndorserNamesRole, "endorserNames"},
        {IsContactRole, "isContact"},
        {IsRequestRole, "isRequest"},
    };
}

void ContactModel::setContacts(const QVector<ContactEntry> &contacts)
{
    replaceEntries(contacts, {});
}

void ContactModel::setConversations(const QVector<ContactEntry> &contacts,
                                    const QVector<ContactEntry> &otherPeers)
{
    replaceEntries(contacts, otherPeers);
}

void ContactModel::replaceEntries(const QVector<ContactEntry> &contacts,
                                  const QVector<ContactEntry> &otherPeers)
{
    QHash<QString, Entry> old;
    for (const Entry &e : m_entries)
        old.insert(e.pkHex, e);

    auto makeEntry = [&old](const ContactEntry &c, bool isContact) {
        Entry e;
        e.pkHex = QString::fromLatin1(c.pk.toHex());
        e.name = c.name;
        e.autoDownload = isContact ? c.autoDownload : false;
        e.isContact = isContact;
        e.isRequest = !isContact;
        auto it = old.constFind(e.pkHex);
        if (it != old.constEnd()) {
            e.unread = it->unread;
            e.lastMessage = it->lastMessage;
            e.endorsementCount = it->endorsementCount;
            e.endorsedByMe = it->endorsedByMe;
            e.ownEndorsementId = it->ownEndorsementId;
            e.endorserNames = it->endorserNames;
        }
        return e;
    };

    beginResetModel();
    m_entries.clear();
    m_entries.reserve(contacts.size() + otherPeers.size());
    QSet<QString> seen;
    /* Non-contact message requests first, then the established contacts. */
    for (const ContactEntry &c : otherPeers) {
        Entry e = makeEntry(c, false);
        if (e.pkHex.isEmpty() || seen.contains(e.pkHex))
            continue;
        seen.insert(e.pkHex);
        m_entries.append(e);
    }
    for (const ContactEntry &c : contacts) {
        Entry e = makeEntry(c, true);
        if (e.pkHex.isEmpty() || seen.contains(e.pkHex))
            continue;
        seen.insert(e.pkHex);
        m_entries.append(e);
    }
    endResetModel();
    emit countChanged();
}

void ContactModel::setRequestPeers(const QSet<QString> &requestPeers)
{
    for (int i = 0; i < m_entries.size(); ++i) {
        const bool request =
            requestPeers.contains(m_entries[i].pkHex.trimmed().toLower());
        if (m_entries[i].isRequest == request)
            continue;
        m_entries[i].isRequest = request;
        const QModelIndex idx = index(i, 0);
        emit dataChanged(idx, idx, {IsRequestRole});
    }
}

void ContactModel::setUnread(const QString &pkHex, int unread)
{
    const int row = rowFor(pkHex);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    const int v = qMax(0, unread);
    if (e.unread == v)
        return;
    e.unread = v;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx, {UnreadRole});
}

void ContactModel::clearUnread(const QString &pkHex)
{
    setUnread(pkHex, 0);
}

void ContactModel::setLastMessage(const QString &pkHex, const QString &text)
{
    const int row = rowFor(pkHex);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    if (e.lastMessage == text)
        return;
    e.lastMessage = text;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx, {LastMessageRole});
}

void ContactModel::setEndorsement(const QString &pkHex, int count,
                                  bool endorsedByMe, const QString &ownEndorsementId,
                                  const QString &endorserNames)
{
    const int row = rowFor(pkHex);
    if (row < 0)
        return;
    Entry &e = m_entries[row];
    const int c = qMax(0, count);
    if (e.endorsementCount == c && e.endorsedByMe == endorsedByMe &&
        e.ownEndorsementId == ownEndorsementId &&
        e.endorserNames == endorserNames)
        return;
    e.endorsementCount = c;
    e.endorsedByMe = endorsedByMe;
    e.ownEndorsementId = ownEndorsementId;
    e.endorserNames = endorserNames;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx,
                     {EndorsementCountRole, EndorsedByMeRole, OwnEndorsementIdRole,
                      EndorserNamesRole});
}
