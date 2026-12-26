#ifndef PEERIA_CONTACT_MODEL_H
#define PEERIA_CONTACT_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>
#include "contact_entry.h"

/* Contacts shown in People and conversation targets in Messages.
   Conversation entries may also represent known non-contact peers with
   pending messages (isContact == false). */
class ContactModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles {
        PkHexRole = Qt::UserRole + 1,
        NameRole,
        DisplayNameRole,
        InitialRole,
        ShortIdRole,
        AutoDownloadRole,
        UnreadRole,
        LastMessageRole,
        EndorsementCountRole,
        EndorsedByMeRole,
        OwnEndorsementIdRole,
        EndorserNamesRole,
        IsContactRole,
        IsRequestRole,
    };

    explicit ContactModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }

    void setContacts(const QVector<ContactEntry> &contacts);
    void setConversations(const QVector<ContactEntry> &contacts,
                          const QVector<ContactEntry> &otherPeers);
    void setRequestPeers(const QSet<QString> &requestPeers);
    void setUnread(const QString &pkHex, int unread);
    void clearUnread(const QString &pkHex);
    void setLastMessage(const QString &pkHex, const QString &text);
    void setEndorsement(const QString &pkHex, int count, bool endorsedByMe,
                        const QString &ownEndorsementId,
                        const QString &endorserNames = QString());
    bool containsPk(const QString &pkHex) const;

signals:
    void countChanged();

private:
    struct Entry {
        QString pkHex;
        QString name;
        bool autoDownload = false;
        int unread = 0;
        QString lastMessage;
        int endorsementCount = 0;
        bool endorsedByMe = false;
        QString ownEndorsementId;
        QString endorserNames;
        bool isContact = true;
        bool isRequest = false;
    };

    int rowFor(const QString &pkHex) const;
    void replaceEntries(const QVector<ContactEntry> &contacts,
                        const QVector<ContactEntry> &otherPeers);
    static QString displayNameFor(const Entry &e);

    QVector<Entry> m_entries;
};

#endif
