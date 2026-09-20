#ifndef P2PP_PROFILE_TAB_H
#define P2PP_PROFILE_TAB_H

#include <QWidget>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QTextEdit>

class CoreThread;

class ProfileTab : public QWidget {
    Q_OBJECT
public:
    explicit ProfileTab(CoreThread *core, QWidget *parent = nullptr);

    void setCoreThread(CoreThread *core) { m_core = core; }
    void onDaemonReady();
    void onProfilePublished(const QString &magnet);
    void onProfileLoaded(const QString &magnet);
    void onIdentityRegenerated(const QString &newPkHex);

signals:
    void publishRequested(uint64_t seq);
    void regenerateRequested();

private slots:
    void onPublishClicked();
    void onRegenerateClicked();
    void onNameEdited();

private:
    CoreThread *m_core;
    QLabel *m_pkLabel = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QPushButton *m_publishBtn = nullptr;
    QPushButton *m_regenBtn = nullptr;
    QLabel *m_statusLabel = nullptr;
    QTextEdit *m_magnetOutput = nullptr;
    uint64_t m_seq = 1;
};

#endif
