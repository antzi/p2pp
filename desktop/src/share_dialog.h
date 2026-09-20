#ifndef P2PP_SHARE_DIALOG_H
#define P2PP_SHARE_DIALOG_H

#include <QDialog>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QTextEdit>

class ShareDialog : public QDialog {
    Q_OBJECT
public:
    explicit ShareDialog(QWidget *parent = nullptr);

    void setMagnetLink(const QString &magnet);
    void setError(const QString &error);

signals:
    void shareRequested(const QString &filepath, const QString &name);

private slots:
    void onBrowseClicked();
    void onShareClicked();

private:
    QLineEdit *m_filePathInput = nullptr;
    QLineEdit *m_nameInput = nullptr;
    QTextEdit *m_magnetOutput = nullptr;
    QPushButton *m_browseBtn = nullptr;
    QPushButton *m_shareBtn = nullptr;
    QLabel *m_statusLabel = nullptr;
};

#endif
