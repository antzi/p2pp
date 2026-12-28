#include "http_server.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <filesystem>
#include <unistd.h>

namespace {

const char *statusText(int code)
{
    switch (code) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 416: return "Range Not Satisfiable";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default: return "OK";
    }
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool writeAll(int fd, const char *data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

int envTimeoutMs(const char *name, int fallback, int min_ms, int max_ms)
{
    const char *v = std::getenv(name);
    if (!v || !*v)
        return fallback;
    char *end = nullptr;
    long n = std::strtol(v, &end, 10);
    if (!end || *end != '\0' || n < min_ms || n > max_ms)
        return fallback;
    return static_cast<int>(n);
}

} // namespace

std::string urlDecode(const std::string &text)
{
    std::string out;
    out.reserve(text.size());
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%' && i + 2 < text.size()) {
            int hi = hexVal(text[i + 1]);
            int lo = hexVal(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            } else {
                out.push_back(c);
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

HttpServer::HttpServer(const std::string &bind_addr, int port, Handler handler)
    : m_bind(bind_addr), m_port(port), m_handler(std::move(handler)) {}

HttpServer::HttpServer(const std::string &unix_path, Handler handler)
    : m_unix_path(unix_path), m_handler(std::move(handler)) {}

HttpServer::~HttpServer()
{
    stop();
    join();
}

bool HttpServer::start(std::string &error)
{
    if (!m_unix_path.empty()) {
        if (m_unix_path.size() >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
            error = "unix socket path too long";
            return false;
        }
        std::error_code ec;
        std::filesystem::path parent = std::filesystem::path(m_unix_path).parent_path();
        if (!parent.empty())
            std::filesystem::create_directories(parent, ec);
        unlink(m_unix_path.c_str());
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            error = std::string("cannot create unix socket: ") + std::strerror(errno);
            return false;
        }
        struct sockaddr_un addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", m_unix_path.c_str());
        if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
            listen(fd, 64) != 0) {
            error = "cannot listen on unix socket " + m_unix_path + ": " +
                    std::strerror(errno);
            close(fd);
            return false;
        }
        chmod(m_unix_path.c_str(), 0600);
        m_fd = fd;
        m_stop.store(false);
        m_stopping.store(false);
        for (int i = 0; i < 8; ++i)
            m_workers.emplace_back(&HttpServer::worker, this);
        m_thread = std::thread(&HttpServer::run, this);
        return true;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    const std::string port_str = std::to_string(m_port);
    struct addrinfo *res = nullptr;
    int gai = getaddrinfo(m_bind.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0) {
        error = std::string("cannot resolve ") + m_bind + ": " + gai_strerror(gai);
        return false;
    }

    int last_errno = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last_errno = errno;
            continue;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(fd, 64) == 0) {
            m_fd = fd;
            break;
        }
        last_errno = errno;
        close(fd);
    }
    freeaddrinfo(res);

    if (m_fd < 0) {
        error = "cannot listen on " + m_bind + ":" + port_str + ": " + std::strerror(last_errno);
        return false;
    }

    m_stop.store(false);
    m_stopping.store(false);
    for (int i = 0; i < 8; ++i)
        m_workers.emplace_back(&HttpServer::worker, this);
    m_thread = std::thread(&HttpServer::run, this);
    return true;
}

void HttpServer::stop()
{
    m_stop.store(true);
}

void HttpServer::join()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    if (m_fd >= 0) {
        close(m_fd);
        m_fd = -1;
    }
    if (!m_unix_path.empty())
        unlink(m_unix_path.c_str());
    {
        std::lock_guard<std::mutex> lock(m_queue_mutex);
        m_stopping.store(true);
        while (!m_clients.empty()) {
            close(m_clients.front());
            m_clients.pop();
        }
    }
    m_queue_cv.notify_all();
    for (std::thread &t : m_workers) {
        if (t.joinable())
            t.join();
    }
    m_workers.clear();
    /* Streaming responses (SSE) run outside the fixed worker pool; wait for
       them to observe m_stop and close their sockets before destroying us. */
    std::unique_lock<std::mutex> lock(m_stream_mutex);
    m_stream_cv.wait(lock, [this]() { return m_stream_count.load() == 0; });
}

void HttpServer::run()
{
    while (!m_stop.load()) {
        struct pollfd pfd;
        pfd.fd = m_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, 200);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (rc == 0)
            continue;
        if (pfd.revents & (POLLIN | POLLERR | POLLHUP)) {
            struct sockaddr_storage peer_addr;
            socklen_t peer_len = sizeof(peer_addr);
            int client = accept(m_fd,
                                reinterpret_cast<struct sockaddr *>(&peer_addr),
                                &peer_len);
            if (client >= 0) {
                struct timeval tv;
                tv.tv_sec = 3;
                tv.tv_usec = 0;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                bool rejected = false;
                {
                    constexpr size_t kMaxQueuedClients = 128;
                    std::lock_guard<std::mutex> lock(m_queue_mutex);
                    if (m_clients.size() >= kMaxQueuedClients)
                        rejected = true;
                    else
                        m_clients.push(client);
                }
                if (rejected) {
                    const std::string body =
                        "{\"ok\":false,\"error\":\"server busy\"}\n";
                    std::ostringstream out;
                    out << "HTTP/1.1 503 Service Unavailable\r\n"
                        << "Content-Type: application/json; charset=utf-8\r\n"
                        << "Content-Length: " << body.size() << "\r\n"
                        << "Connection: close\r\n"
                        << "Cache-Control: no-store\r\n\r\n"
                        << body;
                    const std::string raw = out.str();
                    writeAll(client, raw.data(), raw.size());
                    close(client);
                    continue;
                }
                m_queue_cv.notify_one();
            }
        }
    }
}

void HttpServer::worker()
{
    while (true) {
        int fd = -1;
        {
            std::unique_lock<std::mutex> lock(m_queue_mutex);
            m_queue_cv.wait(lock, [this]() {
                return m_stopping.load() || !m_clients.empty();
            });
            if (m_clients.empty()) {
                if (m_stopping.load())
                    return;
                continue;
            }
            fd = m_clients.front();
            m_clients.pop();
        }
        if (fd >= 0) {
            if (!handleClient(fd))
                close(fd);
        }
    }
}

bool HttpServer::handleClient(int fd)
{
    constexpr size_t kMaxHeaders = 64 * 1024;
    /* Accommodates parent media uploads for the companion mirror API. */
    constexpr size_t kMaxBody = 64 * 1024 * 1024;
    constexpr size_t kMaxTotal = kMaxHeaders + kMaxBody;
    static const int header_timeout_ms =
        envTimeoutMs("PEERIA_HTTP_HEADER_TIMEOUT_MS", 5000, 100, 60000);
    static const int request_timeout_ms =
        envTimeoutMs("PEERIA_HTTP_REQUEST_TIMEOUT_MS", 30000, 100, 300000);
    const auto started = std::chrono::steady_clock::now();
    const auto header_deadline =
        started + std::chrono::milliseconds(header_timeout_ms);
    const auto request_deadline =
        started + std::chrono::milliseconds(request_timeout_ms);

    std::string data;
    size_t header_end = std::string::npos;
    size_t content_length = 0;
    bool sent_continue = false;
    bool headers_parsed = false;
    bool expect_continue = false;

    auto parseHeadersOnly = [&]() {
        headers_parsed = true;
        const std::string head = data.substr(0, header_end);
        std::istringstream ss(head);
        std::string line;
        std::getline(ss, line); /* request line */
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            size_t colon = line.find(':');
            if (colon == std::string::npos)
                continue;
            std::string key = lower(line.substr(0, colon));
            std::string val = line.substr(colon + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t'))
                val.erase(val.begin());
            if (key == "content-length") {
                char *end = nullptr;
                unsigned long long n = std::strtoull(val.c_str(), &end, 10);
                if (end && *end == '\0')
                    content_length = static_cast<size_t>(n);
            } else if (key == "expect") {
                if (lower(val).find("100-continue") != std::string::npos)
                    expect_continue = true;
            }
        }
        if (content_length > kMaxBody) {
            HttpResponse resp;
            resp.status = 413;
            resp.body = "{\"error\":\"request body too large\"}";
            resp.body.push_back('\n');
            std::ostringstream out;
            out << "HTTP/1.1 413 Payload Too Large\r\n"
                << "Content-Type: " << resp.contentType << "\r\n"
                << "Content-Length: " << resp.body.size() << "\r\n"
                << "Connection: close\r\n\r\n" << resp.body;
            const std::string raw = out.str();
            writeAll(fd, raw.data(), raw.size());
            content_length = static_cast<size_t>(-1);
        }
    };

    char buf[8192];
    while (true) {
        if (header_end != std::string::npos && !headers_parsed)
            parseHeadersOnly();
        if (content_length == static_cast<size_t>(-1))
            return false;
        if (header_end != std::string::npos &&
            data.size() >= header_end + 4 + content_length)
            break;
        if (header_end != std::string::npos && expect_continue && !sent_continue) {
            const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
            writeAll(fd, cont, sizeof(cont) - 1);
            sent_continue = true;
        }
        if (data.size() > kMaxTotal) {
            HttpResponse resp;
            resp.status = 413;
            resp.body = "{\"error\":\"request too large\"}\n";
            std::ostringstream out;
            out << "HTTP/1.1 413 Payload Too Large\r\n"
                << "Content-Type: " << resp.contentType << "\r\n"
                << "Content-Length: " << resp.body.size() << "\r\n"
                << "Connection: close\r\n\r\n" << resp.body;
            const std::string raw = out.str();
            writeAll(fd, raw.data(), raw.size());
            return false;
        }
        /* Enforce an absolute deadline: a client that trickles headers or
           body bytes cannot keep a worker parked indefinitely. */
        const auto deadline =
            (header_end == std::string::npos) ? header_deadline
                                              : request_deadline;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        int remaining_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now)
                .count());
        if (remaining_ms < 1)
            remaining_ms = 1;
        struct pollfd read_pfd;
        read_pfd.fd = fd;
        read_pfd.events = POLLIN;
        read_pfd.revents = 0;
        int poll_rc = poll(&read_pfd, 1, remaining_ms);
        if (poll_rc < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (poll_rc == 0)
            return false;
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            break;
        data.append(buf, static_cast<size_t>(n));
        if (header_end == std::string::npos) {
            header_end = data.find("\r\n\r\n");
            if (header_end == std::string::npos && data.size() > kMaxHeaders) {
                HttpResponse resp;
                resp.status = 400;
                resp.body = "{\"error\":\"headers too large\"}\n";
                std::ostringstream out;
                out << "HTTP/1.1 400 Bad Request\r\n"
                    << "Content-Type: " << resp.contentType << "\r\n"
                    << "Content-Length: " << resp.body.size() << "\r\n"
                    << "Connection: close\r\n\r\n" << resp.body;
                const std::string raw = out.str();
                writeAll(fd, raw.data(), raw.size());
                return false;
            }
        }
    }

    if (header_end == std::string::npos) {
        HttpResponse resp;
        resp.status = 400;
        resp.body = "{\"error\":\"malformed HTTP request\"}\n";
        std::ostringstream out;
        out << "HTTP/1.1 400 Bad Request\r\n"
            << "Content-Type: " << resp.contentType << "\r\n"
            << "Content-Length: " << resp.body.size() << "\r\n"
            << "Connection: close\r\n\r\n" << resp.body;
        const std::string raw = out.str();
        writeAll(fd, raw.data(), raw.size());
        return false;
    }

    HttpRequest req;
    {
        std::istringstream ss(data.substr(0, header_end));
        std::string line;
        std::getline(ss, line);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::istringstream first(line);
        std::string version;
        first >> req.method >> req.target >> version;
        if (req.method.empty() || req.target.empty()) {
            HttpResponse resp;
            resp.status = 400;
            resp.body = "{\"error\":\"malformed request line\"}\n";
            std::ostringstream out;
            out << "HTTP/1.1 400 Bad Request\r\n"
                << "Content-Type: " << resp.contentType << "\r\n"
                << "Content-Length: " << resp.body.size() << "\r\n"
                << "Connection: close\r\n\r\n" << resp.body;
            const std::string raw = out.str();
            writeAll(fd, raw.data(), raw.size());
            return false;
        }
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            size_t colon = line.find(':');
            if (colon == std::string::npos)
                continue;
            std::string key = lower(line.substr(0, colon));
            std::string val = line.substr(colon + 1);
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t'))
                val.erase(val.begin());
            req.headers[key] = val;
        }
    }

    /* Split path and query string. */
    {
        const std::string &target = req.target;
        size_t q = target.find('?');
        req.path = (q == std::string::npos) ? target : target.substr(0, q);
        if (q != std::string::npos) {
            std::string query = target.substr(q + 1);
            size_t pos = 0;
            while (pos <= query.size()) {
                size_t amp = query.find('&', pos);
                std::string pair = (amp == std::string::npos)
                                       ? query.substr(pos)
                                       : query.substr(pos, amp - pos);
                if (!pair.empty()) {
                    size_t eq = pair.find('=');
                    std::string key = eq == std::string::npos ? pair : pair.substr(0, eq);
                    std::string val = eq == std::string::npos ? "" : pair.substr(eq + 1);
                    req.query[urlDecode(key)] = urlDecode(val);
                }
                if (amp == std::string::npos)
                    break;
                pos = amp + 1;
            }
        }
    }
    if (header_end + 4 + content_length <= data.size())
        req.body = data.substr(header_end + 4, content_length);

    HttpResponse resp;
    try {
        resp = m_handler(req);
    } catch (const std::exception &e) {
        resp.status = 500;
        resp.contentType = "application/json; charset=utf-8";
        resp.body = std::string("{\"error\":\"internal server error\"}\n");
    } catch (...) {
        resp.status = 500;
        resp.contentType = "application/json; charset=utf-8";
        resp.body = std::string("{\"error\":\"internal server error\"}\n");
    }

    if (resp.stream) {
        constexpr int kMaxStreams = 64;
        if (m_stream_count.load() >= kMaxStreams) {
            const std::string busy =
                "{\"ok\":false,\"error\":\"too many active streams\"}\n";
            std::ostringstream out;
            out << "HTTP/1.1 503 Service Unavailable\r\n"
                << "Content-Type: application/json; charset=utf-8\r\n"
                << "Content-Length: " << busy.size() << "\r\n"
                << "Connection: close\r\n"
                << "Cache-Control: no-store\r\n"
                << "X-Content-Type-Options: nosniff\r\n\r\n"
                << busy;
            const std::string raw = out.str();
            writeAll(fd, raw.data(), raw.size());
            return false;
        }
        std::ostringstream out;
        out << "HTTP/1.1 " << resp.status << " " << statusText(resp.status) << "\r\n";
        out << "Content-Type: " << resp.contentType << "\r\n";
        out << "Connection: close\r\n";
        out << "Cache-Control: no-store\r\n";
        out << "X-Content-Type-Options: nosniff\r\n";
        for (const auto &h : resp.headers)
            out << h.first << ": " << h.second << "\r\n";
        out << "\r\n";
        const std::string raw = out.str();
        if (!writeAll(fd, raw.data(), raw.size()))
            return false;
        m_stream_count.fetch_add(1);
        auto stream_fn = std::move(resp.stream);
        std::thread([this, fd, stream_fn = std::move(stream_fn)]() mutable {
            HttpResponse::StreamWriter writer = [this, fd](const char *data, size_t len) {
                if (m_stop.load())
                    return false;
                return writeAll(fd, data, len);
            };
            stream_fn(writer);
            close(fd);
            if (m_stream_count.fetch_sub(1) == 1)
                m_stream_cv.notify_all();
        }).detach();
        return true;
    }

    const bool streaming = !resp.filePath.empty();
    const uint64_t response_length = streaming ? resp.fileLength : resp.body.size();
    std::ostringstream out;
    out << "HTTP/1.1 " << resp.status << " " << statusText(resp.status) << "\r\n";
    out << "Content-Type: " << resp.contentType << "\r\n";
    out << "Content-Length: " << response_length << "\r\n";
    out << "Connection: close\r\n";
    out << "Cache-Control: no-store\r\n";
    out << "X-Content-Type-Options: nosniff\r\n";
    for (const auto &h : resp.headers)
        out << h.first << ": " << h.second << "\r\n";
    out << "\r\n";
    const std::string raw = out.str();
    if (!writeAll(fd, raw.data(), raw.size()))
        return false;
    if (resp.suppressBody)
        return false;

    if (!streaming) {
        if (!resp.body.empty())
            writeAll(fd, resp.body.data(), resp.body.size());
        return false;
    }

    std::ifstream f(resp.filePath, std::ios::binary);
    if (!f)
        return false;
    f.seekg(static_cast<std::streamoff>(resp.fileOffset));
    std::vector<char> file_buf(64 * 1024);
    uint64_t remaining = resp.fileLength;
    while (remaining > 0) {
        const size_t want = static_cast<size_t>(
            std::min<uint64_t>(remaining, file_buf.size()));
        f.read(file_buf.data(), static_cast<std::streamsize>(want));
        const std::streamsize got = f.gcount();
        if (got <= 0)
            break;
        if (!writeAll(fd, file_buf.data(), static_cast<size_t>(got)))
            break;
        remaining -= static_cast<uint64_t>(got);
    }
    return false;
}
