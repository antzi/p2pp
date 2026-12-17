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
    default: return QVariant();
    }
}

QHash<int, QByteArray> ConversationModel::roleNames() const
{
    return {
        {TextRole, "text"},
        {OutgoingRole, "outgoing"},
        {TimestampRole, "timestamp"},
    };
}

void ConversationModel::setMessages(const QVector<ChatMessage> &messages)
{
    beginResetModel();
    m_messages = messages;
    endResetModel();
    emit countChanged();
}
