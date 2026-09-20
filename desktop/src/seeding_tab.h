#ifndef P2PP_SEEDING_TAB_H
#define P2PP_SEEDING_TAB_H

#include <QWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QMap>
#include <QString>
#include <cstdint>

class SeedingTab : public QWidget {
    Q_OBJECT
public:
    explicit SeedingTab(QWidget *parent = nullptr);

    void updateStats(const QString &infohash, const QString &name,
                     uint64_t totalSize, uint32_t numPieces,
                     uint64_t bytesServed, int connectedPeers,
                     int timesCompleted);

private:
    QTableWidget *m_table;
    QMap<QString, int> m_rowMap;
    int m_nextRow = 0;
};

#endif
