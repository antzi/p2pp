#include "seeding_tab.h"
#include <QHeaderView>
#include <QMessageBox>

SeedingTab::SeedingTab(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);

    auto *header = new QLabel(tr("Seeded Torrents"));
    header->setStyleSheet("font-weight: bold; font-size: 14px;");
    layout->addWidget(header);

    m_table = new QTableWidget();
    m_table->setColumnCount(7);
    m_table->setHorizontalHeaderLabels({
        tr("Name"), tr("Size"), tr("Pieces"),
        tr("Uploaded"), tr("Peers"), tr("Completed"), tr("Infohash")
    });
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->verticalHeader()->setVisible(false);
    layout->addWidget(m_table);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();
    m_removeBtn = new QPushButton(tr("Remove Selected"));
    m_removeBtn->setEnabled(false);
    connect(m_removeBtn, &QPushButton::clicked, this, &SeedingTab::onRemoveClicked);
    btnRow->addWidget(m_removeBtn);
    layout->addLayout(btnRow);

    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        m_removeBtn->setEnabled(m_table->currentRow() >= 0);
    });
}

void SeedingTab::onRemoveClicked()
{
    int row = m_table->currentRow();
    if (row < 0) return;
    auto *item = m_table->item(row, 6);
    if (!item) return;
    QString infohash = item->text();
    if (infohash.isEmpty()) return;

    if (QMessageBox::question(this, tr("Remove Torrent"),
            tr("Stop seeding and remove this torrent from the list?"),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
        return;

    removeTorrent(infohash);
    emit removeTorrentRequested(infohash);
}

void SeedingTab::removeTorrent(const QString &infohash)
{
    if (!m_rowMap.contains(infohash)) return;
    int row = m_rowMap[infohash];
    m_table->removeRow(row);
    m_rowMap.remove(infohash);

    /* Rebuild row indices for entries below the removed one. */
    QMap<QString, int> updated;
    for (auto it = m_rowMap.begin(); it != m_rowMap.end(); ++it) {
        int r = it.value();
        if (r > row) r--;
        updated.insert(it.key(), r);
    }
    m_rowMap = updated;
    m_nextRow = m_rowMap.size();
}

static QString formatSize(uint64_t bytes)
{
    const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double size = (double)bytes;
    int u = 0;
    while (size >= 1024.0 && u < 4) { size /= 1024.0; u++; }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[u]);
}

void SeedingTab::updateStats(const QString &infohash, const QString &name,
                             uint64_t totalSize, uint32_t numPieces,
                             uint64_t bytesServed, int connectedPeers,
                             int timesCompleted)
{
    int row;
    if (m_rowMap.contains(infohash)) {
        row = m_rowMap[infohash];
    } else {
        row = m_nextRow++;
        m_rowMap[infohash] = row;
        m_table->setRowCount(row + 1);
    }

    auto setCell = [&](int col, const QString &text) {
        auto *item = m_table->item(row, col);
        if (!item) {
            item = new QTableWidgetItem(text);
            m_table->setItem(row, col, item);
        } else {
            item->setText(text);
        }
    };

    setCell(0, name.isEmpty() ? infohash.left(16) : name);
    setCell(1, formatSize(totalSize));
    setCell(2, QString::number(numPieces));
    setCell(3, formatSize(bytesServed));
    setCell(4, QString::number(connectedPeers));
    setCell(5, QString::number(timesCompleted));
    setCell(6, infohash);
}
