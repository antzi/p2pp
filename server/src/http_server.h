#ifndef PEERIA_SERVER_HTTP_SERVER_H
#define PEERIA_SERVER_HTTP_SERVER_H

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct HttpRequest {
    std::string method;
    std::string target;
    std::string path;
    std::string body;
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    /* When set, the body is streamed through this callback (e.g. SSE). */
    using StreamWriter = std::function<bool(const char *, size_t)>;
    std::function<void(const StreamWriter &)> stream;
    /* When filePath is set the body is streamed from disk instead of body. */
    std::string filePath;
    uint64_t fileOffset = 0;
    uint64_t fileLength = 0;
    bool suppressBody = false; /* HEAD requests */
};

class HttpServer {
public:
    using Handler = std::function<HttpResponse(const HttpRequest &)>;

    HttpServer(const std::string &bind_addr, int port, Handler handler);
    /* Optional Unix-domain HTTP listener (AF_UNIX, HTTP/1.1 same API). */
    HttpServer(const std::string &unix_path, Handler handler);
    ~HttpServer();

    HttpServer(const HttpServer &) = delete;
    HttpServer &operator=(const HttpServer &) = delete;

    bool start(std::string &error);
    void stop();
    void join();
    int port() const { return m_port; }

private:
    void run();
    void worker();
    /* Returns true when fd ownership was handed to a streaming thread. */
    bool handleClient(int fd);

    std::string m_bind;
    int m_port = 0;
    std::string m_unix_path;
    Handler m_handler;
    int m_fd = -1;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_stopping{false};
    std::thread m_thread;

    std::mutex m_queue_mutex;
    std::condition_variable m_queue_cv;
    std::queue<int> m_clients;
    std::vector<std::thread> m_workers;
    std::mutex m_stream_mutex;
    std::condition_variable m_stream_cv;
    std::atomic<int> m_stream_count{0};
};

std::string urlDecode(const std::string &text);

#endif
