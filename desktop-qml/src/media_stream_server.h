#ifndef PEERIA_MEDIA_STREAM_SERVER_H
#define PEERIA_MEDIA_STREAM_SERVER_H

#include <QObject>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

class CoreThread;

/* Loopback-only HTTP/1.1 range server used by QML MediaPlayer to stream
   catalog audio/video files while collection blocks are still downloading.
   Each URL carries a random per-launch token and binds 127.0.0.1 only. */
class LocalMediaStreamServer : public QObject {
    Q_OBJECT
public:
    explicit LocalMediaStreamServer(CoreThread *core, const QString &dataDir,
                                    QObject *parent = nullptr);
    ~LocalMediaStreamServer() override;

    bool isRunning() const { return m_listenFd >= 0; }
    QString baseUrl() const;
    QString urlFor(const QString &collection, const QString &path) const;
    QString liveUrl(const QString &eventId, const QString &media = QStringLiteral("video")) const;
    void notifyCatalogChanged();

private:
    void runLoop();
    void handleClient(int fd);
    bool waitForBlock(const std::string &collection,
                      const std::string &localPath, uint64_t block,
                      uint64_t blockEnd, int timeoutMs,
                      std::mutex &requestMutex,
                      std::condition_variable &requestCv);

    CoreThread *m_core = nullptr;
    std::string m_dataDir;
    std::string m_token;
    int m_listenFd = -1;
    int m_port = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_active{0};
    std::thread m_thread;
    std::mutex m_waitMutex;
    std::condition_variable m_waitCv;
};

#endif
