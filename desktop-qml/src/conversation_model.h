#ifndef PEERIA_CONVERSATION_MODEL_H
#define PEERIA_CONVERSATION_MODEL_H

#include <QAbstractListModel>
#include <QString>
#include <QVector>

struct ChatMessage {
    QString text;
    QString timestamp;
    bool outgoing = false;
};

/* Messages of the currently selected conversation. */
class ConversationModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        TextRole = Qt::UserRole + 1,
        OutgoingRole,
        TimestampRole,
    };

    explicit ConversationModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_messages.size(); }

    void setMessages(const QVector<ChatMessage> &messages);

signals:
    void countChanged();

private:
    QVector<ChatMessage> m_messages;
};

#endif
