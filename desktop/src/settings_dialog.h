#ifndef P2PP_SETTINGS_DIALOG_H
#define P2PP_SETTINGS_DIALOG_H

#include <QDialog>
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(QWidget *parent = nullptr);

    void setValues(bool enabled, const QString &folder, bool recursive);

signals:
    void settingsAccepted(bool enabled, const QString &folder, bool recursive);

private slots:
    void onBrowse();

private:
    QCheckBox *m_enable = nullptr;
    QLineEdit *m_folder = nullptr;
    QPushButton *m_browseBtn = nullptr;
    QCheckBox *m_recursive = nullptr;
};

#endif
