#include "download_panel.h"
#include <QHeaderView>
#include <QHBoxLayout>

DownloadPanel::DownloadPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);

    m_list = new QListWidget();
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_list);

    auto *progressRow = new QHBoxLayout();
    m_progress = new QProgressBar();
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    progressRow->addWidget(m_progress);

    m_cancelBtn = new QPushButton(tr("Cancel"));
    m_cancelBtn->setEnabled(false);
    progressRow->addWidget(m_cancelBtn);
    layout->addLayout(progressRow);

    m_statusLabel = new QLabel(tr("No active downloads"));
    layout->addWidget(m_statusLabel);

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_cancelBtn->setEnabled(row >= 0);
        if (row >= 0) {
            m_selectedHash = m_list->item(row)->data(Qt::UserRole).toString();
        }
    });

    connect(m_cancelBtn, &QPushButton::clicked, this, [this]() {
        if (!m_selectedHash.isEmpty())
            emit cancelRequested(m_selectedHash);
    });
}

void DownloadPanel::addDownload(const QString &infohash, const QString &name)
{
    QString display = name.isEmpty() ? infohash : name;
    auto it = m_downloads.find(infohash);
    if (it != m_downloads.end()) {
        it->name = display;
        for (int i = 0; i < m_list->count(); ++i) {
            auto *item = m_list->item(i);
            if (item->data(Qt::UserRole).toString() == infohash) {
                item->setText(display);
                break;
            }
        }
        return;
    }

    DownloadItem item;
    item.infohash = infohash;
    item.name = display;
    m_downloads.insert(infohash, item);

    auto *listItem = new QListWidgetItem(display);
    listItem->setData(Qt::UserRole, infohash);
    listItem->setData(Qt::StatusTipRole, tr("0%"));
    m_list->addItem(listItem);

    m_statusLabel->setText(tr("%1 active download(s)").arg(m_downloads.size()));
}

void DownloadPanel::updateProgress(const QString &infohash, size_t downloaded, size_t total)
{
    auto it = m_downloads.find(infohash);
    if (it == m_downloads.end()) return;

    it->downloaded = downloaded;
    it->total = total;

    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(Qt::UserRole).toString() == infohash) {
            if (total > 0) {
                int pct = static_cast<int>((downloaded * 100) / total);
                QString base = it->name;
                item->setText(tr("%1 — %2%").arg(base).arg(pct));
                item->setStatusTip(tr("%1% (%2 / %3)")
                    .arg(pct)
                    .arg(downloaded)
                    .arg(total));

                if (item == m_list->currentItem()) {
                    m_progress->setValue(pct);
                    m_statusLabel->setText(tr("%1% — %2 / %3 bytes")
                        .arg(pct).arg(downloaded).arg(total));
                }
            }
            break;
        }
    }
}

void DownloadPanel::markComplete(const QString &infohash)
{
    auto it = m_downloads.find(infohash);
    if (it != m_downloads.end())
        it->complete = true;

    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(Qt::UserRole).toString() == infohash) {
            item->setStatusTip(tr("Complete"));
            item->setForeground(QBrush(Qt::darkGreen));
            break;
        }
    }

    if (m_selectedHash == infohash) {
        m_progress->setValue(100);
        m_statusLabel->setText(tr("Download complete"));
    }
}

void DownloadPanel::setStatus(const QString &status)
{
    m_statusLabel->setText(status);
}

void DownloadPanel::removeDownload(const QString &infohash)
{
    m_downloads.remove(infohash);
    for (int i = 0; i < m_list->count(); ++i) {
        auto *item = m_list->item(i);
        if (item->data(Qt::UserRole).toString() == infohash) {
            delete m_list->takeItem(i);
            break;
        }
    }
    if (m_selectedHash == infohash) {
        m_selectedHash.clear();
        m_progress->setValue(0);
        m_cancelBtn->setEnabled(false);
    }
    m_statusLabel->setText(m_downloads.isEmpty()
        ? tr("No active downloads")
        : tr("%1 active download(s)").arg(m_downloads.size()));
}
