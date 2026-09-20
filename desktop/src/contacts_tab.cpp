#include "contacts_tab.h"
#include "core_thread.h"
#include "p2pp_compat.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QDialog>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>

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
    m_editBtn = new QPushButton(tr("Edit Selected"));
    m_editBtn->setEnabled(false);
    connect(m_editBtn, &QPushButton::clicked, this, &ContactsTab::onEditClicked);
    btnRow->addStretch();
    btnRow->addWidget(m_editBtn);
    m_removeBtn = new QPushButton(tr("Remove Selected"));
    m_removeBtn->setEnabled(false);
    connect(m_removeBtn, &QPushButton::clicked, this, &ContactsTab::onRemoveClicked);
    btnRow->addWidget(m_removeBtn);
    layout->addLayout(btnRow);

    m_statusLabel = new QLabel();
    layout->addWidget(m_statusLabel);

    layout->addStretch();

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_removeBtn->setEnabled(row >= 0);
        m_editBtn->setEnabled(row >= 0);
    });
}

void ContactsTab::refreshList()
{
    m_list->clear();
    for (const ContactEntry &c : m_contacts) {
        QString display = c.name;
        if (display.isEmpty())
            display = QString::fromUtf8(c.pk.toHex().left(16)) + "...";
        else
            display += " (" + QString::fromUtf8(c.pk.toHex().left(16)) + "...)";
        if (c.autoDownload)
            display += tr(" [auto-download]");
        m_list->addItem(display);
    }
    emit contactsChanged(m_contacts);
}

void ContactsTab::onDaemonReady()
{
    if (!m_core) return;
    m_statusLabel->setText(tr("Ready"));
}

void ContactsTab::onContactsLoaded(const QVector<ContactEntry> &contacts)
{
    m_contacts = contacts;
    refreshList();
    m_statusLabel->setText(tr("%1 contacts loaded").arg(contacts.size()));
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

    ContactEntry e;
    e.pk = pk;
    e.name = name;
    m_contacts.prepend(e);
    refreshList();

    m_pkEdit->clear();
    m_nameEdit->clear();
    m_statusLabel->setText(tr("Contact added"));
}

void ContactsTab::onRemoveClicked()
{
    int row = m_list->currentRow();
    if (row < 0 || row >= m_contacts.size()) return;

    QByteArray pk = m_contacts[row].pk;
    emit removeContactRequested(pk);

    m_contacts.remove(row);
    refreshList();
    m_statusLabel->setText(tr("Contact removed"));
}

void ContactsTab::onEditClicked()
{
    int row = m_list->currentRow();
    if (row < 0 || row >= m_contacts.size()) return;

    ContactEntry entry = m_contacts[row];

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Edit Contact"));
    auto *form = new QFormLayout(&dlg);

    auto *nameEdit = new QLineEdit(entry.name);
    form->addRow(tr("Name:"), nameEdit);

    auto *autoDl = new QCheckBox(tr("Automatically download files shared by this contact"));
    autoDl->setChecked(entry.autoDownload);
    form->addRow(autoDl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok |
                                         QDialogButtonBox::Cancel);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    entry.name = nameEdit->text().trimmed();
    entry.autoDownload = autoDl->isChecked();
    m_contacts[row] = entry;
    refreshList();

    emit editContactRequested(entry.pk, entry.name, entry.autoDownload);
    m_statusLabel->setText(tr("Contact updated"));
}
