#ifndef PEERIA_CONVERSATION_MODEL_H
#define PEERIA_CONVERSATION_MODEL_H

#include <QAbstractListModel>
#include <QString>
#include <QVariantList>
#include <QVector>

struct ChatMessage {
    QString text;
    QString timestamp;
    QString status; /* sending | sent | failed for outgoing */
    bool outgoing = false;
    QVariantList media; /* embedded media maps */
    QVariantList links; /* link preview maps */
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
        MediaRole,
        StatusRole,
        LinksRole,
    };

    explicit ConversationModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_messages.size(); }

    /* Returns true when the conversation changed. */
    bool setMessages(const QVector<ChatMessage> &messages);
    void updateLinkPreview(const QString &url, const QVariantMap &preview);

signals:
    void countChanged();

private:
    QVector<ChatMessage> m_messages;
};

#endif
