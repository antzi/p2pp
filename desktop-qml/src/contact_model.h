#ifndef PEERIA_CONTACT_MODEL_H
#define PEERIA_CONTACT_MODEL_H

#include <QAbstractListModel>
#include <QHash>
#include <QString>
#include <QVector>
#include "contact_entry.h"

/* Contacts shown as People and as conversation targets. */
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
    };

    explicit ContactModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }

    void setContacts(const QVector<ContactEntry> &contacts);
    void setUnread(const QString &pkHex, int unread);
    void clearUnread(const QString &pkHex);
    void setLastMessage(const QString &pkHex, const QString &text);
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
    };

    int rowFor(const QString &pkHex) const;
    static QString displayNameFor(const Entry &e);

    QVector<Entry> m_entries;
};

#endif
