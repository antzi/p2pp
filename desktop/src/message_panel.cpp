#include "message_panel.h"
#include <QDateTime>
#include <QScrollBar>

MessagePanel::MessagePanel(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);

    m_messageLog = new QTextEdit();
    m_messageLog->setReadOnly(true);
    m_messageLog->setPlaceholderText(tr("Messages will appear here..."));
    layout->addWidget(m_messageLog);

    auto *recipientRow = new QHBoxLayout();
    recipientRow->addWidget(new QLabel(tr("To:")));
    m_recipientCombo = new QComboBox();
    m_recipientCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_recipientCombo->setPlaceholderText(tr("Select a contact..."));
    recipientRow->addWidget(m_recipientCombo);
    layout->addLayout(recipientRow);

    auto *inputRow = new QHBoxLayout();
    m_messageInput = new QLineEdit();
    m_messageInput->setPlaceholderText(tr("Type a message..."));
    m_messageInput->setEnabled(false);
    inputRow->addWidget(m_messageInput);

    m_sendBtn = new QPushButton(tr("Send"));
    m_sendBtn->setEnabled(false);
    inputRow->addWidget(m_sendBtn);
    layout->addLayout(inputRow);

    m_statusLabel = new QLabel(tr("No messages yet"));
    layout->addWidget(m_statusLabel);

    connect(m_sendBtn, &QPushButton::clicked, this, &MessagePanel::onSendClicked);
    connect(m_messageInput, &QLineEdit::returnPressed, this, &MessagePanel::onSendClicked);

    connect(m_recipientCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
        bool enabled = index >= 0;
        m_messageInput->setEnabled(enabled);
        m_sendBtn->setEnabled(enabled);
    });
}

void MessagePanel::setContacts(const QVector<QPair<QByteArray, QString>> &contacts)
{
    m_contacts = contacts;
    m_recipientCombo->clear();
    for (const auto &c : m_contacts) {
        QString display = c.second;
        if (display.isEmpty())
            display = QString::fromUtf8(c.first.toHex().left(16)) + "...";
        m_recipientCombo->addItem(display);
    }
}

void MessagePanel::addIncomingMessage(const QByteArray &senderPk, const QString &msg)
{
    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");

    /* Try to resolve sender name from contacts */
    QString senderName;
    for (const auto &c : m_contacts) {
        if (c.first == senderPk) {
            senderName = c.second;
            break;
        }
    }
    if (senderName.isEmpty())
        senderName = senderPk.toHex().left(16);

    m_messageLog->append(
        QString("<b>[%1] %2:</b> %3")
            .arg(timestamp)
            .arg(senderName)
            .arg(msg.toHtmlEscaped()));

    auto *sb = m_messageLog->verticalScrollBar();
    sb->setValue(sb->maximum());

    m_statusLabel->setText(tr("Last message at %1").arg(timestamp));
}

void MessagePanel::addOutgoingMessage(const QString &recipientName, const QString &msg)
{
    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");
    m_messageLog->append(
        QString("<b>[%1] Me → %2:</b> %3")
            .arg(timestamp)
            .arg(recipientName)
            .arg(msg.toHtmlEscaped()));
}

void MessagePanel::setStatus(const QString &status)
{
    m_statusLabel->setText(status);
}

void MessagePanel::onSendClicked()
{
    int index = m_recipientCombo->currentIndex();
    if (index < 0 || index >= m_contacts.size()) return;

    QString msg = m_messageInput->text().trimmed();
    if (msg.isEmpty()) return;

    QByteArray recipientPk = m_contacts[index].first;
    QString recipientName = m_contacts[index].second;
    if (recipientName.isEmpty())
        recipientName = QString::fromUtf8(recipientPk.toHex().left(16));

    addOutgoingMessage(recipientName, msg);
    emit sendMessageRequested(recipientPk, msg);
    m_messageInput->clear();
}
