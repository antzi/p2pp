#include "conversation_model.h"

ConversationModel::ConversationModel(QObject *parent) : QAbstractListModel(parent) {}

int ConversationModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return m_messages.size();
}

QVariant ConversationModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_messages.size())
        return QVariant();
    const ChatMessage &m = m_messages.at(index.row());
    switch (role) {
    case TextRole: return m.text;
    case OutgoingRole: return m.outgoing;
    case TimestampRole: return m.timestamp;
    case MediaRole: return m.media;
    case StatusRole: return m.status;
    case LinksRole: return m.links;
    default: return QVariant();
    }
}

QHash<int, QByteArray> ConversationModel::roleNames() const
{
    return {
        {TextRole, "text"},
        {OutgoingRole, "outgoing"},
        {TimestampRole, "timestamp"},
        {MediaRole, "media"},
        {StatusRole, "status"},
        {LinksRole, "links"},
    };
}

bool ConversationModel::setMessages(const QVector<ChatMessage> &messages)
{
    if (messages.size() == m_messages.size()) {
        bool same = true;
        for (int i = 0; i < messages.size(); ++i) {
            const ChatMessage &a = m_messages[i];
            const ChatMessage &b = messages[i];
            if (a.text != b.text || a.timestamp != b.timestamp ||
                a.status != b.status || a.outgoing != b.outgoing ||
                a.media != b.media || a.links != b.links) {
                same = false;
                break;
            }
        }
        if (same)
            return false;
    }
    beginResetModel();
    m_messages = messages;
    endResetModel();
    emit countChanged();
    return true;
}

void ConversationModel::updateLinkPreview(const QString &url,
                                          const QVariantMap &preview)
{
    for (int i = 0; i < m_messages.size(); ++i) {
        QVariantList links = m_messages[i].links;
        bool changed = false;
        for (int j = 0; j < links.size(); ++j) {
            QVariantMap item = links.at(j).toMap();
            if (item.value(QStringLiteral("url")).toString() != url)
                continue;
            item = preview;
            item.insert(QStringLiteral("url"), url);
            if (links.at(j).toMap() != item) {
                links[j] = item;
                changed = true;
            }
        }
        if (changed) {
            m_messages[i].links = links;
            const QModelIndex idx = index(i, 0);
            emit dataChanged(idx, idx, {LinksRole});
        }
    }
}
