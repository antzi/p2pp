#include "profile_tab.h"
#include "core_thread.h"
#include "p2pp_compat.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QClipboard>
#include <QApplication>

ProfileTab::ProfileTab(CoreThread *core, QWidget *parent)
    : QWidget(parent), m_core(core)
{
    auto *layout = new QVBoxLayout(this);

    layout->addWidget(new QLabel(tr("Identity Public Key:")));
    m_pkLabel = new QLabel(tr("(waiting for daemon...)"));
    m_pkLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_pkLabel->setWordWrap(true);
    layout->addWidget(m_pkLabel);

    auto *regenRow = new QHBoxLayout();
    m_regenBtn = new QPushButton(tr("Regenerate Identity"));
    connect(m_regenBtn, &QPushButton::clicked, this, &ProfileTab::onRegenerateClicked);
    regenRow->addStretch();
    regenRow->addWidget(m_regenBtn);
    layout->addLayout(regenRow);

    layout->addSpacing(10);
    layout->addWidget(new QLabel(tr("Display Name:")));
    m_nameEdit = new QLineEdit();
    m_nameEdit->setPlaceholderText(tr("Enter your display name..."));
    connect(m_nameEdit, &QLineEdit::editingFinished, this, &ProfileTab::onNameEdited);
    layout->addWidget(m_nameEdit);

    layout->addSpacing(10);
    m_publishBtn = new QPushButton(tr("Publish Profile"));
    connect(m_publishBtn, &QPushButton::clicked, this, &ProfileTab::onPublishClicked);
    layout->addWidget(m_publishBtn);

    m_statusLabel = new QLabel();
    layout->addWidget(m_statusLabel);

    layout->addWidget(new QLabel(tr("Profile Magnet Link:")));
    m_magnetOutput = new QTextEdit();
    m_magnetOutput->setReadOnly(true);
    m_magnetOutput->setMaximumHeight(80);
    layout->addWidget(m_magnetOutput);

    layout->addStretch();
}

void ProfileTab::onDaemonReady()
{
    if (!m_core) return;
    QString pk = m_core->identityPkHex();
    if (!pk.isEmpty()) {
        m_pkLabel->setText(pk);
    }
    QString name = m_core->profileName();
    if (!name.isEmpty()) {
        m_nameEdit->setText(name);
    }
    m_statusLabel->setText(tr("Ready"));
}

void ProfileTab::onProfilePublished(const QString &magnet)
{
    m_magnetOutput->setText(magnet);
    m_statusLabel->setText(tr("Profile published successfully (seq=%1)").arg(m_seq));
    m_seq++;
}

void ProfileTab::onProfileLoaded(const QString &magnet)
{
    m_magnetOutput->setText(magnet);
    m_statusLabel->setText(tr("Profile is shared"));
}

void ProfileTab::onIdentityRegenerated(const QString &newPkHex)
{
    m_pkLabel->setText(newPkHex);
    m_statusLabel->setText(tr("Identity regenerated"));
}

void ProfileTab::onPublishClicked()
{
    m_statusLabel->setText(tr("Publishing..."));
    emit publishRequested(m_seq);
}

void ProfileTab::onRegenerateClicked()
{
    auto reply = QMessageBox::question(this, tr("Regenerate Identity"),
        tr("This will create a new identity. Your old identity will be lost. Continue?"),
        QMessageBox::Yes | QMessageBox::No);
    if (reply == QMessageBox::Yes) {
        emit regenerateRequested();
    }
}

void ProfileTab::onNameEdited()
{
    if (m_core && m_core->isDaemonReady()) {
        m_core->postAction([name = m_nameEdit->text().toStdString()](p2pp_daemon_t *d) {
            p2pp_daemon_set_profile_name(d, name.c_str());
        });
    }
}
