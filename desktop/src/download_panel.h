#ifndef P2PP_DOWNLOAD_PANEL_H
#define P2PP_DOWNLOAD_PANEL_H

#include <QWidget>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QLabel>
#include <QMap>

struct DownloadItem {
    QString infohash;
    QString name;
    size_t downloaded = 0;
    size_t total = 0;
    bool complete = false;
};

class DownloadPanel : public QWidget {
    Q_OBJECT
public:
    explicit DownloadPanel(QWidget *parent = nullptr);

    void addDownload(const QString &infohash, const QString &name = QString());
    void updateProgress(const QString &infohash, size_t downloaded, size_t total);
    void markComplete(const QString &infohash);
    void setStatus(const QString &status);
    void removeDownload(const QString &infohash);

signals:
    void cancelRequested(const QString &infohash);

private:
    QListWidget *m_list = nullptr;
    QProgressBar *m_progress = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_cancelBtn = nullptr;
    QMap<QString, DownloadItem> m_downloads;
    QString m_selectedHash;
};

#endif
