#include "share_dialog.h"
#include <QFileDialog>
#include <QFileInfo>

ShareDialog::ShareDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Share Files"));
    setMinimumWidth(500);

    auto *layout = new QVBoxLayout(this);

    layout->addWidget(new QLabel(tr("Select files to share:")));

    auto *fileRow = new QHBoxLayout();
    m_filePathInput = new QLineEdit();
    m_filePathInput->setReadOnly(true);
    m_filePathInput->setPlaceholderText(tr("No file selected"));
    fileRow->addWidget(m_filePathInput);

    m_browseBtn = new QPushButton(tr("Browse..."));
    fileRow->addWidget(m_browseBtn);
    layout->addLayout(fileRow);

    layout->addWidget(new QLabel(tr("Name (optional):")));
    m_nameInput = new QLineEdit();
    m_nameInput->setPlaceholderText(tr("Display name for this share"));
    layout->addWidget(m_nameInput);

    m_magnetOutput = new QTextEdit();
    m_magnetOutput->setReadOnly(true);
    m_magnetOutput->setPlaceholderText(tr("Magnet link will appear here after sharing..."));
    m_magnetOutput->setMaximumHeight(80);
    layout->addWidget(new QLabel(tr("Magnet link:")));
    layout->addWidget(m_magnetOutput);

    m_statusLabel = new QLabel();
    layout->addWidget(m_statusLabel);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();

    m_shareBtn = new QPushButton(tr("Share"));
    m_shareBtn->setEnabled(false);
    btnRow->addWidget(m_shareBtn);

    auto *closeBtn = new QPushButton(tr("Close"));
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);

    connect(m_browseBtn, &QPushButton::clicked, this, &ShareDialog::onBrowseClicked);
    connect(m_shareBtn, &QPushButton::clicked, this, &ShareDialog::onShareClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    connect(m_filePathInput, &QLineEdit::textChanged, this, [this](const QString &text) {
        m_shareBtn->setEnabled(!text.isEmpty());
        if (!text.isEmpty() && m_nameInput->text().isEmpty()) {
            QFileInfo fi(text);
            m_nameInput->setText(fi.fileName());
        }
    });
}

void ShareDialog::setMagnetLink(const QString &magnet)
{
    m_magnetOutput->setPlainText(magnet);
    m_statusLabel->setText(tr("Share created successfully"));
    m_statusLabel->setStyleSheet("color: darkgreen");
}

void ShareDialog::setError(const QString &error)
{
    m_statusLabel->setText(tr("Error: %1").arg(error));
    m_statusLabel->setStyleSheet("color: red");
}

void ShareDialog::onBrowseClicked()
{
    QString filepath = QFileDialog::getOpenFileName(this, tr("Select File to Share"));
    if (!filepath.isEmpty())
        m_filePathInput->setText(filepath);
}

void ShareDialog::onShareClicked()
{
    QString filepath = m_filePathInput->text();
    QString name = m_nameInput->text().trimmed();
    if (filepath.isEmpty()) return;

    if (name.isEmpty()) {
        QFileInfo fi(filepath);
        name = fi.fileName();
    }

    m_statusLabel->setText(tr("Sharing..."));
    m_statusLabel->setStyleSheet("color: gray");
    emit shareRequested(filepath, name);
}
