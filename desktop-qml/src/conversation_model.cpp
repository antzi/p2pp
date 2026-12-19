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
                a.media != b.media) {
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
