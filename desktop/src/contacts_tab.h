#ifndef P2PP_CONTACTS_TAB_H
#define P2PP_CONTACTS_TAB_H

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QVector>
#include <QPair>
#include <QByteArray>

class CoreThread;

class ContactsTab : public QWidget {
    Q_OBJECT
public:
    explicit ContactsTab(CoreThread *core, QWidget *parent = nullptr);

    void setCoreThread(CoreThread *core) { m_core = core; }
    void onDaemonReady();
    void onContactsLoaded(const QVector<QPair<QByteArray, QString>> &contacts);

signals:
    void addContactRequested(const QByteArray &pk, const QString &name);
    void removeContactRequested(const QByteArray &pk);
    void contactsChanged(const QVector<QPair<QByteArray, QString>> &contacts);

private slots:
    void onAddClicked();
    void onRemoveClicked();

private:
    CoreThread *m_core;
    QListWidget *m_list = nullptr;
    QLineEdit *m_pkEdit = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QPushButton *m_addBtn = nullptr;
    QPushButton *m_removeBtn = nullptr;
    QLabel *m_statusLabel = nullptr;

    QVector<QPair<QByteArray, QString>> m_contacts;
};

#endif
