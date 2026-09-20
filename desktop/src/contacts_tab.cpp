#include "contacts_tab.h"
#include "core_thread.h"
#include "p2pp_compat.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>

ContactsTab::ContactsTab(CoreThread *core, QWidget *parent)
    : QWidget(parent), m_core(core)
{
    auto *layout = new QVBoxLayout(this);

    layout->addWidget(new QLabel(tr("Contacts:")));
    m_list = new QListWidget();
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_list);

    auto *addRow = new QHBoxLayout();
    m_pkEdit = new QLineEdit();
    m_pkEdit->setPlaceholderText(tr("Public key (64 hex chars)"));
    m_pkEdit->setMaxLength(64);
    addRow->addWidget(m_pkEdit);

    m_nameEdit = new QLineEdit();
    m_nameEdit->setPlaceholderText(tr("Name (optional)"));
    m_nameEdit->setMaxLength(255);
    addRow->addWidget(m_nameEdit);

    m_addBtn = new QPushButton(tr("Add"));
    connect(m_addBtn, &QPushButton::clicked, this, &ContactsTab::onAddClicked);
    addRow->addWidget(m_addBtn);
    layout->addLayout(addRow);

    auto *btnRow = new QHBoxLayout();
    m_removeBtn = new QPushButton(tr("Remove Selected"));
    m_removeBtn->setEnabled(false);
    connect(m_removeBtn, &QPushButton::clicked, this, &ContactsTab::onRemoveClicked);
    btnRow->addStretch();
    btnRow->addWidget(m_removeBtn);
    layout->addLayout(btnRow);

    m_statusLabel = new QLabel();
    layout->addWidget(m_statusLabel);

    layout->addStretch();

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_removeBtn->setEnabled(row >= 0);
    });
}

void ContactsTab::onDaemonReady()
{
    if (!m_core) return;
    m_statusLabel->setText(tr("Ready"));
}

void ContactsTab::onContactsLoaded(const QVector<QPair<QByteArray, QString>> &contacts)
{
    m_contacts = contacts;
    m_list->clear();
    for (const auto &c : contacts) {
        QString display = c.second;
        if (display.isEmpty())
            display = QString::fromUtf8(c.first.toHex().left(16)) + "...";
        else
            display += " (" + QString::fromUtf8(c.first.toHex().left(16)) + "...)";
        m_list->addItem(display);
    }
    m_statusLabel->setText(tr("%1 contacts loaded").arg(contacts.size()));
    emit contactsChanged(m_contacts);
}

void ContactsTab::onAddClicked()
{
    QString pkHex = m_pkEdit->text().trimmed();
    if (pkHex.length() != 64) {
        QMessageBox::warning(this, tr("Invalid Key"),
            tr("Public key must be 64 hex characters."));
        return;
    }

    QByteArray pk = QByteArray::fromHex(pkHex.toUtf8());
    QString name = m_nameEdit->text().trimmed();

    emit addContactRequested(pk, name);

    /* Update local list */
    m_contacts.append(qMakePair(pk, name));
    QString display = name;
    if (display.isEmpty())
        display = pkHex.left(16) + "...";
    else
        display += " (" + pkHex.left(16) + "...)";
    m_list->addItem(display);

    m_pkEdit->clear();
    m_nameEdit->clear();
    m_statusLabel->setText(tr("Contact added"));
    emit contactsChanged(m_contacts);
}

void ContactsTab::onRemoveClicked()
{
    int row = m_list->currentRow();
    if (row < 0 || row >= m_contacts.size()) return;

    QByteArray pk = m_contacts[row].first;
    emit removeContactRequested(pk);

    m_contacts.remove(row);
    delete m_list->takeItem(row);
    m_statusLabel->setText(tr("Contact removed"));
    emit contactsChanged(m_contacts);
}
