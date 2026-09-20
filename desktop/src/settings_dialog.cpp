#include "settings_dialog.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QLabel>
#include <QFileDialog>
#include <QDialogButtonBox>

SettingsDialog::SettingsDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Settings"));
    setMinimumWidth(520);

    auto *layout = new QVBoxLayout(this);

    m_enable = new QCheckBox(tr("Automatically share files from folder"));
    layout->addWidget(m_enable);

    auto *folderRow = new QHBoxLayout();
    folderRow->addWidget(new QLabel(tr("Folder:")));
    m_folder = new QLineEdit();
    m_folder->setPlaceholderText(tr("Folder to share..."));
    folderRow->addWidget(m_folder, 1);
    m_browseBtn = new QPushButton(tr("Browse..."));
    connect(m_browseBtn, &QPushButton::clicked, this, &SettingsDialog::onBrowse);
    folderRow->addWidget(m_browseBtn);
    layout->addLayout(folderRow);

    m_recursive = new QCheckBox(tr("Share files from sub-folders"));
    layout->addWidget(m_recursive);

    auto updateEnabled = [this]() {
        bool on = m_enable->isChecked();
        m_folder->setEnabled(on);
        m_browseBtn->setEnabled(on);
        m_recursive->setEnabled(on);
    };
    connect(m_enable, &QCheckBox::toggled, this, updateEnabled);

    layout->addStretch();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok |
                                         QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        emit settingsAccepted(m_enable->isChecked(),
                              m_folder->text().trimmed(),
                              m_recursive->isChecked());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    updateEnabled();
}

void SettingsDialog::setValues(bool enabled, const QString &folder, bool recursive)
{
    m_enable->setChecked(enabled);
    m_folder->setText(folder);
    m_recursive->setChecked(recursive);
}

void SettingsDialog::onBrowse()
{
    QString dir = QFileDialog::getExistingDirectory(this,
        tr("Select folder to share"), m_folder->text());
    if (!dir.isEmpty())
        m_folder->setText(dir);
}
