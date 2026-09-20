#ifndef P2PP_CONTACTS_TAB_H
#define P2PP_CONTACTS_TAB_H

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QVector>
#include <QByteArray>
#include "contact_entry.h"

class CoreThread;

class ContactsTab : public QWidget {
    Q_OBJECT
public:
    explicit ContactsTab(CoreThread *core, QWidget *parent = nullptr);

    void setCoreThread(CoreThread *core) { m_core = core; }
    void onDaemonReady();
    void onContactsLoaded(const QVector<ContactEntry> &contacts);

signals:
    void addContactRequested(const QByteArray &pk, const QString &name);
    void removeContactRequested(const QByteArray &pk);
    void editContactRequested(const QByteArray &pk, const QString &name,
                              bool autoDownload);
    void contactsChanged(const QVector<ContactEntry> &contacts);

private slots:
    void onAddClicked();
    void onRemoveClicked();
    void onEditClicked();

private:
    void refreshList();

    CoreThread *m_core;
    QListWidget *m_list = nullptr;
    QLineEdit *m_pkEdit = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_removeBtn = nullptr;
    QPushButton *m_editBtn = nullptr;
    QLabel *m_statusLabel = nullptr;

    QVector<ContactEntry> m_contacts;
};

#endif
