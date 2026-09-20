#ifndef P2PP_MESSAGE_PANEL_H
#define P2PP_MESSAGE_PANEL_H

#include <QWidget>
#include <QListWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QLabel>
#include <QTextEdit>
#include <QComboBox>
#include <QVector>
#include <QByteArray>
#include <QString>
#include "contact_entry.h"

class MessagePanel : public QWidget {
    Q_OBJECT
public:
    explicit MessagePanel(QWidget *parent = nullptr);

    void addIncomingMessage(const QByteArray &senderPk, const QString &msg);
    void addOutgoingMessage(const QString &recipientName, const QString &msg);
    void setStatus(const QString &status);
    void setContacts(const QVector<ContactEntry> &contacts);

signals:
    void sendMessageRequested(const QByteArray &recipientPk, const QString &msg);

private slots:
    void onSendClicked();

private:
    QTextEdit *m_messageLog = nullptr;
    QComboBox *m_recipientCombo = nullptr;
    QLineEdit *m_messageInput = nullptr;
    QPushButton *m_sendBtn = nullptr;
    QLabel *m_statusLabel = nullptr;

    QVector<ContactEntry> m_contacts;
};

#endif
