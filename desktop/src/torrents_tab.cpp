#include "torrents_tab.h"
#include <QHeaderView>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QColor>

enum {
    COL_NAME = 0,
    COL_SIZE,
    COL_PROGRESS,
    COL_STATUS,
    COL_PEERS,
    COL_UPLOADED,
    COL_COUNT
};

static QString formatSize(uint64_t bytes)
{
    const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double size = (double)bytes;
    int u = 0;
    while (size >= 1024.0 && u < 4) { size /= 1024.0; u++; }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[u]);
}

TorrentsTab::TorrentsTab(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);

    auto *header = new QLabel(tr("Torrents"));
    header->setStyleSheet("font-weight: bold; font-size: 14px;");
    layout->addWidget(header);

    m_table = new QTableWidget();
    m_table->setColumnCount(COL_COUNT);
    m_table->setHorizontalHeaderLabels({
        tr("Name"), tr("Size"), tr("Progress"),
        tr("Status"), tr("Peers"), tr("Uploaded")
    });
    m_table->horizontalHeader()->setSectionResizeMode(COL_NAME, QHeaderView::Stretch);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    layout->addWidget(m_table);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();
    m_removeBtn = new QPushButton(tr("Remove Selected"));
    m_removeBtn->setEnabled(false);
    connect(m_removeBtn, &QPushButton::clicked, this, &TorrentsTab::onRemoveClicked);
    btnRow->addWidget(m_removeBtn);
    layout->addLayout(btnRow);

    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        m_removeBtn->setEnabled(m_table->currentRow() >= 0);
    });
}

int TorrentsTab::ensureRow(const QString &infohash, const QString &name)
{
    if (m_rows.find(infohash) == m_rows.end()) {
        Row r;
        r.name = name.isEmpty() ? infohash.left(16) : name;
        m_rows.insert(infohash, r);
    }

    auto it = m_rowIndex.find(infohash);
    if (it != m_rowIndex.end())
        return it.value();

    int row = m_table->rowCount();
    m_table->insertRow(row);
    auto *nameItem = new QTableWidgetItem(name.isEmpty() ? infohash.left(16) : name);
    nameItem->setData(Qt::UserRole, infohash);
    m_table->setItem(row, COL_NAME, nameItem);
    for (int c = COL_SIZE; c < COL_COUNT; c++)
        m_table->setItem(row, c, new QTableWidgetItem());

    m_rowIndex.insert(infohash, row);
    return row;
}

void TorrentsTab::rebuildIndex()
{
    m_rowIndex.clear();
    for (int row = 0; row < m_table->rowCount(); row++) {
        auto *item = m_table->item(row, COL_NAME);
        if (item)
            m_rowIndex.insert(item->data(Qt::UserRole).toString(), row);
    }
}

void TorrentsTab::refreshRow(const QString &infohash)
{
    auto it = m_rows.find(infohash);
    auto rit = m_rowIndex.find(infohash);
    if (it == m_rows.end() || rit == m_rowIndex.end())
        return;
    const Row &r = it.value();
    int row = rit.value();

    auto set = [&](int col, const QString &text) {
        auto *item = m_table->item(row, col);
        if (!item) {
            item = new QTableWidgetItem();
            m_table->setItem(row, col, item);
        }
        item->setText(text);
    };

    set(COL_NAME, r.name.isEmpty() ? infohash.left(16) : r.name);
    set(COL_SIZE, formatSize(r.size > 0 ? r.size : r.total));

    int pct = 0;
    if (r.total > 0)
        pct = (int)((r.downloaded * 100) / r.total);
    if (r.complete || r.seeding)
        pct = 100;
    set(COL_PROGRESS, QString("%1%").arg(pct));

    QString status;
    if (r.seeding)
        status = r.peers > 0 ? tr("Seeding") : tr("Seeding (idle)");
    else if (r.complete)
        status = tr("Complete");
    else
        status = r.downloaded > 0 ? tr("Downloading") : tr("Stalled");
    set(COL_STATUS, status);
    set(COL_PEERS, QString::number(r.peers));
    set(COL_UPLOADED, formatSize(r.uploaded));

    QColor color = r.seeding ? Qt::darkGreen : Qt::darkBlue;
    for (int c = 0; c < COL_COUNT; c++) {
        auto *item = m_table->item(row, c);
        if (item)
            item->setForeground(QBrush(color));
    }
}

void TorrentsTab::addTorrent(const QString &infohash, const QString &name)
{
    ensureRow(infohash, name);
    auto it = m_rows.find(infohash);
    if (it != m_rows.end() && !name.isEmpty())
        it->name = name;
    refreshRow(infohash);
}

void TorrentsTab::updateProgress(const QString &infohash, size_t downloaded, size_t total)
{
    int r = ensureRow(infohash, QString());
    (void)r;
    auto it = m_rows.find(infohash);
    if (it == m_rows.end()) return;
    it->downloaded = downloaded;
    it->total = total;
    if (total > 0 && downloaded >= total) {
        it->complete = true;
        it->seeding = true;
    }
    refreshRow(infohash);
}

void TorrentsTab::updateSeedingStats(const QString &infohash, const QString &name,
                                     uint64_t totalSize, uint32_t numPieces,
                                     uint64_t bytesServed, int connectedPeers,
                                     int timesCompleted)
{
    Q_UNUSED(numPieces);
    Q_UNUSED(timesCompleted);
    ensureRow(infohash, name);
    auto it = m_rows.find(infohash);
    if (it == m_rows.end()) return;
    if (!name.isEmpty())
        it->name = name;
    if (totalSize > 0)
        it->size = totalSize;
    it->uploaded = bytesServed;
    it->peers = connectedPeers;
    it->complete = true;
    it->seeding = true;
    refreshRow(infohash);
}

void TorrentsTab::markComplete(const QString &infohash)
{
    ensureRow(infohash, QString());
    auto it = m_rows.find(infohash);
    if (it == m_rows.end()) return;
    it->complete = true;
    it->seeding = true;
    it->downloaded = it->total;
    refreshRow(infohash);
}

void TorrentsTab::removeTorrent(const QString &infohash)
{
    m_rows.remove(infohash);
    auto it = m_rowIndex.find(infohash);
    if (it != m_rowIndex.end()) {
        m_table->removeRow(it.value());
        rebuildIndex();
    }
}

void TorrentsTab::onRemoveClicked()
{
    int row = m_table->currentRow();
    if (row < 0) return;
    auto *item = m_table->item(row, COL_NAME);
    if (!item) return;
    QString infohash = item->data(Qt::UserRole).toString();
    if (infohash.isEmpty()) return;

    if (QMessageBox::question(this, tr("Remove Torrent"),
            tr("Remove this torrent? An in-progress download will be "
               "cancelled; a shared file is kept on disk."),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
        return;

    removeTorrent(infohash);
    emit removeTorrentRequested(infohash);
}
