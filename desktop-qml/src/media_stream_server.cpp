#include "media_stream_server.h"
#include "core_thread.h"
#include "catalog_client.h"
#include "collection.h"
#include "link_preview.h"
#include "live_events.h"

#include <QRandomGenerator>
#include <QUrl>

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <sstream>
#include <vector>
#include <fcntl.h>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

bool sendAll(int fd, const char *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

void sendSimple(int fd, int status, const std::string &reason,
                const std::string &body)
{
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + body;
    sendAll(fd, out.data(), out.size());
}

bool parseRange(const std::string &header, uint64_t size,
                uint64_t &start, uint64_t &end, bool &partial,
                bool &unsatisfiable)
{
    partial = false;
    unsatisfiable = false;
    if (header.rfind("bytes=", 0) != 0 || size == 0)
        return true;
    std::string spec = header.substr(6);
    const size_t comma = spec.find(',');
    if (comma != std::string::npos)
        spec = spec.substr(0, comma);
    const size_t dash = spec.find('-');
    if (dash == std::string::npos)
        return false;
    const std::string a = spec.substr(0, dash);
    const std::string b = spec.substr(dash + 1);
    try {
        if (a.empty() && !b.empty()) {
            uint64_t suffix = std::stoull(b);
            if (suffix == 0) {
                unsatisfiable = true;
            } else {
                if (suffix > size) suffix = size;
                start = size - suffix;
                end = size - 1;
                partial = true;
            }
        } else if (!a.empty()) {
            start = std::stoull(a);
            if (start >= size) {
                unsatisfiable = true;
            } else {
                end = b.empty() ? size - 1
                                : std::min<uint64_t>(size - 1, std::stoull(b));
                if (end < start) unsatisfiable = true;
                else partial = true;
            }
        }
    } catch (...) {
        return false;
    }
    return true;
}

} // namespace

LocalMediaStreamServer::LocalMediaStreamServer(CoreThread *core,
                                               const QString &dataDir,
                                               QObject *parent)
    : QObject(parent), m_core(core), m_dataDir(dataDir.toStdString())
{
    const quint64 a = QRandomGenerator::global()->generate64();
    const quint64 b = QRandomGenerator::global()->generate64();
    char token[40];
    std::snprintf(token, sizeof(token), "%016llx%016llx",
                  static_cast<unsigned long long>(a),
                  static_cast<unsigned long long>(b));
    m_token = token;

    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 16) != 0) {
        ::close(fd);
        return;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &len) != 0) {
        ::close(fd);
        return;
    }
    m_port = ntohs(addr.sin_port);
    m_listenFd = fd;
    m_thread = std::thread(&LocalMediaStreamServer::runLoop, this);
}

LocalMediaStreamServer::~LocalMediaStreamServer()
{
    m_stop.store(true);
    m_waitCv.notify_all();
    if (m_listenFd >= 0) {
        ::shutdown(m_listenFd, SHUT_RDWR);
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    if (m_thread.joinable())
        m_thread.join();
    std::unique_lock<std::mutex> lock(m_waitMutex);
    m_waitCv.wait(lock, [&]() { return m_active.load() == 0; });
}

QString LocalMediaStreamServer::baseUrl() const
{
    if (m_port <= 0) return QString();
    return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
}

QString LocalMediaStreamServer::urlFor(const QString &collection,
                                       const QString &path) const
{
    if (m_port <= 0 || collection.size() != 64 || path.isEmpty())
        return QString();
    QString encoded;
    const QStringList parts = path.split(QLatin1Char('/'));
    for (int i = 0; i < parts.size(); ++i) {
        if (i) encoded += QLatin1Char('/');
        encoded += QString::fromStdString(
            peeria::links::percentEncode(parts.at(i).toStdString()));
    }
    return QStringLiteral("http://127.0.0.1:%1/stream/%2/%3/%4")
        .arg(m_port)
        .arg(QString::fromStdString(m_token))
        .arg(collection.toLower(), encoded);
}

QString LocalMediaStreamServer::liveUrl(const QString &eventId,
                                        const QString &media) const
{
    if (m_port <= 0 || eventId.size() != 64)
        return QString();
    const QString mime = media.compare(QLatin1String("audio"),
                                       Qt::CaseInsensitive) == 0
                             ? QStringLiteral("audio/webm")
                             : QStringLiteral("video/webm");
    return QStringLiteral("http://127.0.0.1:%1/live/%2/%3?mime=%4")
        .arg(m_port)
        .arg(QString::fromStdString(m_token))
        .arg(eventId.toLower(),
             QString::fromLatin1(QUrl::toPercentEncoding(mime)));
}

void LocalMediaStreamServer::notifyCatalogChanged()
{
    m_waitCv.notify_all();
}

void LocalMediaStreamServer::runLoop()
{
    while (!m_stop.load()) {
        struct pollfd pfd;
        pfd.fd = m_listenFd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = ::poll(&pfd, 1, 200);
        if (rc <= 0) continue;
        if (pfd.revents & (POLLIN | POLLERR | POLLHUP)) {
            int client = ::accept(m_listenFd, nullptr, nullptr);
            if (client < 0) {
                if (m_stop.load()) break;
                continue;
            }
            struct timeval tv;
            tv.tv_sec = 5;
            tv.tv_usec = 0;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            m_active.fetch_add(1);
            std::thread([this, client]() {
                handleClient(client);
                ::close(client);
                m_active.fetch_sub(1);
                m_waitCv.notify_all();
            }).detach();
        }
    }
}

bool LocalMediaStreamServer::waitForBlock(const std::string &collection,
                                          const std::string &localPath,
                                          uint64_t block, uint64_t blockEnd,
                                          int timeoutMs,
                                          std::mutex &requestMutex,
                                          std::condition_variable &requestCv)
{
    (void)localPath;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    std::map<uint64_t, std::chrono::steady_clock::time_point> lastRequested;
    while (!m_stop.load()) {
        bool present = false;
        bool ok = m_core && m_core->callCatalogSync([&](p2pp_daemon_t *,
                                                       peeria::catalog::CatalogClient &catalog) {
            std::string err;
            present = false;
            catalog.store().blockPresent(collection, block, present, err);
        });
        if (!ok)
            return false;
        if (present)
            return true;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        auto it = lastRequested.find(block);
        if (it == lastRequested.end() ||
            now - it->second > std::chrono::seconds(2)) {
            lastRequested[block] = now;
            std::vector<uint64_t> wanted;
            for (uint64_t b = block; b <= blockEnd && b <= block + 3; ++b)
                wanted.push_back(b);
            m_core->callCatalogSync([&](p2pp_daemon_t *,
                                        peeria::catalog::CatalogClient &catalog) {
                peeria::catalog::CatalogFetchResult result;
                std::string err;
                catalog.requestBlocks(collection, wanted,
                                      static_cast<uint64_t>(std::time(nullptr)),
                                      result, err);
            });
        }
        std::unique_lock<std::mutex> lock(requestMutex);
        requestCv.wait_for(lock, std::chrono::milliseconds(120),
                           [&]() { return m_stop.load(); });
    }
    return false;
}

void LocalMediaStreamServer::handleClient(int fd)
{
    std::string request;
    char buf[4096];
    while (request.size() < 32 * 1024) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return;
        }
        request.append(buf, static_cast<size_t>(n));
        if (request.find("\r\n\r\n") != std::string::npos)
            break;
    }
    const size_t headEnd = request.find("\r\n\r\n");
    if (headEnd == std::string::npos) {
        sendSimple(fd, 400, "Bad Request", "malformed request\n");
        return;
    }
    const size_t lineEnd = request.find("\r\n");
    const std::string requestLine = request.substr(0, lineEnd);
    std::istringstream first(requestLine);
    std::string method, target, version;
    first >> method >> target >> version;
    if (method != "GET" && method != "HEAD") {
        sendSimple(fd, 405, "Method Not Allowed", "method not allowed\n");
        return;
    }
    std::string rangeHeader;
    {
        std::istringstream hs(request.substr(lineEnd + 2, headEnd - lineEnd - 2));
        std::string line;
        while (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string key = line.substr(0, colon);
            for (char &c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            std::string value = line.substr(colon + 1);
            size_t p = 0;
            while (p < value.size() && (value[p] == ' ' || value[p] == '\t')) ++p;
            value = value.substr(p);
            if (key == "range") rangeHeader = value;
        }
    }
    const std::string live_prefix = "/live/" + m_token + "/";
    if (target.rfind(live_prefix, 0) == 0) {
        std::string base = target.substr(live_prefix.size());
        std::string query;
        const size_t qpos = base.find('?');
        if (qpos != std::string::npos) {
            query = base.substr(qpos + 1);
            base = base.substr(0, qpos);
        }
        const std::string event_id = base;
        if (!peeria::catalog::isHex(event_id, 64)) {
            sendSimple(fd, 400, "Bad Request", "invalid live event id\n");
            return;
        }
        std::string mime = "video/webm";
        size_t qp = 0;
        while (qp <= query.size()) {
            const size_t amp = query.find('&', qp);
            std::string pair = amp == std::string::npos
                                   ? query.substr(qp)
                                   : query.substr(qp, amp - qp);
            const size_t eq = pair.find('=');
            if (eq != std::string::npos &&
                pair.substr(0, eq) == "mime") {
                const std::string decoded = peeria::links::percentDecode(
                    pair.substr(eq + 1));
                if (peeria::live::liveMimeAllowed(decoded))
                    mime = decoded;
            }
            if (amp == std::string::npos)
                break;
            qp = amp + 1;
        }
        std::ostringstream headers;
        headers << "HTTP/1.1 200 OK\r\n"
                << "Content-Type: " << mime << "\r\n"
                << "Transfer-Encoding: chunked\r\n"
                << "X-Content-Type-Options: nosniff\r\n"
                << "Content-Security-Policy: default-src 'none'; sandbox\r\n"
                << "Cache-Control: no-store\r\n"
                << "Connection: close\r\n\r\n";
        const std::string head = headers.str();
        if (!sendAll(fd, head.data(), head.size()))
            return;
        if (method == "HEAD")
            return;
        peeria::live::LiveChunkStore chunks(m_dataDir);
        uint64_t seq = 1;
        auto last_data = std::chrono::steady_clock::now();
        while (!m_stop.load()) {
            std::string payload, lerr;
            if (chunks.readChunkPayload(event_id, seq, payload, lerr)) {
                std::ostringstream frame;
                frame << std::hex << payload.size() << "\r\n";
                const std::string frame_head = frame.str();
                if (!sendAll(fd, frame_head.data(), frame_head.size()) ||
                    !sendAll(fd, payload.data(), payload.size()) ||
                    !sendAll(fd, "\r\n", 2))
                    return;
                peeria::live::LiveChunk meta;
                bool final_chunk = false;
                if (chunks.readChunk(event_id, seq, meta, lerr))
                    final_chunk = meta.final;
                ++seq;
                last_data = std::chrono::steady_clock::now();
                if (final_chunk) {
                    static const char done[] = "0\r\n\r\n";
                    sendAll(fd, done, sizeof(done) - 1);
                    return;
                }
                continue;
            }
            bool ended = false;
            if (m_core && seq > 1) {
                m_core->callCatalogSync([&](p2pp_daemon_t *,
                                            peeria::catalog::CatalogClient &catalog) {
                    peeria::live::LiveEffectiveState state;
                    std::string serr;
                    if (catalog.getLiveEffectiveState(event_id, state, serr) &&
                        state.configured &&
                        (state.state == "ended" ||
                         state.state == "cancelled" ||
                         state.state == "replay_removed"))
                        ended = true;
                });
            }
            if (ended || std::chrono::steady_clock::now() - last_data >
                             std::chrono::seconds(180)) {
                static const char done[] = "0\r\n\r\n";
                sendAll(fd, done, sizeof(done) - 1);
                return;
            }
            std::unique_lock<std::mutex> lock(m_waitMutex);
            m_waitCv.wait_for(lock, std::chrono::milliseconds(200),
                              [&]() { return m_stop.load(); });
        }
        return;
    }
    const std::string prefix = "/stream/" + m_token + "/";
    if (target.rfind(prefix, 0) != 0) {
        sendSimple(fd, 404, "Not Found", "not found\n");
        return;
    }
    const std::string rest = target.substr(prefix.size());
    const size_t slash = rest.find('/');
    if (slash == std::string::npos) {
        sendSimple(fd, 404, "Not Found", "not found\n");
        return;
    }
    const std::string collection = rest.substr(0, slash);
    const std::string path = peeria::links::percentDecode(rest.substr(slash + 1));
    if (!peeria::catalog::isHex(collection, 64) || path.empty() ||
        !peeria::catalog::isSafeCollectionPath(path)) {
        sendSimple(fd, 400, "Bad Request", "invalid media path\n");
        return;
    }

    peeria::catalog::CollectionFile file;
    std::string localPath, mime, err;
    uint64_t size = 0;
    bool complete = false;
    bool infoOk = false;
    if (!m_core || !m_core->callCatalogSync([&](p2pp_daemon_t *,
                                               peeria::catalog::CatalogClient &catalog) {
            infoOk = catalog.collectionStreamInfo(collection, path, file, localPath,
                                                  mime, size, complete, err);
        })) {
        sendSimple(fd, 503, "Service Unavailable", "catalog unavailable\n");
        return;
    }
    if (!infoOk) {
        sendSimple(fd, 404, "Not Found", (err.empty() ? "media not found" : err) + "\n");
        return;
    }
    uint64_t start = 0;
    uint64_t end = size > 0 ? size - 1 : 0;
    bool partial = false;
    bool unsatisfiable = false;
    if (!rangeHeader.empty() &&
        !parseRange(rangeHeader, size, start, end, partial, unsatisfiable)) {
        sendSimple(fd, 400, "Bad Request", "invalid range\n");
        return;
    }
    if (unsatisfiable || size == 0 || start >= size || end < start) {
        std::string msg = "HTTP/1.1 416 Range Not Satisfiable\r\n"
                          "Content-Range: bytes */" + std::to_string(size) +
                          "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        sendAll(fd, msg.data(), msg.size());
        return;
    }

    std::mutex requestMutex;
    std::condition_variable requestCv;
    /* Resolve block size from manifest alongside stream info. */
    uint64_t manifestBlockSize = 0;
    bool haveManifest = false;
    if (m_core) {
        m_core->callCatalogSync([&](p2pp_daemon_t *,
                                    peeria::catalog::CatalogClient &catalog) {
            peeria::catalog::CollectionManifest manifest;
            std::string e;
            if (catalog.store().getCollection(collection, manifest, e)) {
                manifestBlockSize = manifest.block_size;
                haveManifest = true;
            }
        });
    }
    if (!haveManifest || manifestBlockSize == 0) {
        sendSimple(fd, 503, "Service Unavailable", "collection layout unavailable\n");
        return;
    }
    const uint64_t fileOffset = file.offset;
    if (!complete) {
        const uint64_t firstBlock =
            (fileOffset + start) / manifestBlockSize;
        if (!waitForBlock(collection, localPath, firstBlock, file.block_end,
                          15000, requestMutex, requestCv)) {
            sendSimple(fd, 503, "Service Unavailable", "media blocks are not available yet\n");
            return;
        }
    }

    const std::string safe_mime =
        peeria::catalog::safeInlineContentType(mime);
    std::ostringstream headers;
    headers << "HTTP/1.1 " << (partial ? 206 : 200) << " "
            << (partial ? "Partial Content" : "OK") << "\r\n"
            << "Content-Type: " << safe_mime << "\r\n"
            << "Content-Length: " << (end - start + 1) << "\r\n"
            << "Accept-Ranges: bytes\r\n"
            << "X-Content-Type-Options: nosniff\r\n"
            << "Content-Security-Policy: default-src 'none'; sandbox\r\n"
            << "Cache-Control: no-store\r\n"
            << "Connection: close\r\n";
    if (partial) {
        headers << "Content-Range: bytes " << start << "-" << end << "/"
                << size << "\r\n";
    }
    headers << "\r\n";
    const std::string head = headers.str();
    if (!sendAll(fd, head.data(), head.size()))
        return;
    if (method == "HEAD")
        return;

    int fileFd = -1;
    uint64_t pos = start;
    const uint64_t endExclusive = end + 1;
    while (pos < endExclusive && !m_stop.load()) {
        const uint64_t absPos = fileOffset + pos;
        const uint64_t block = absPos / manifestBlockSize;
        if (!complete) {
            if (!waitForBlock(collection, localPath, block, file.block_end,
                              30000, requestMutex, requestCv))
                break;
        }
        if (fileFd < 0) {
            fileFd = ::open(localPath.c_str(), O_RDONLY);
            if (fileFd < 0) {
                if (!complete) {
                    std::unique_lock<std::mutex> lock(requestMutex);
                    requestCv.wait_for(lock, std::chrono::milliseconds(100));
                    continue;
                }
                break;
            }
        }
        const uint64_t nextBlockAbs = (block + 1) * manifestBlockSize;
        const uint64_t blockEndPos = std::min<uint64_t>(
            endExclusive, nextBlockAbs - fileOffset);
        const size_t chunk = static_cast<size_t>(
            std::min<uint64_t>(blockEndPos - pos, 64 * 1024));
        char buf[64 * 1024];
        ssize_t n = ::pread(fileFd, buf, chunk, static_cast<off_t>(pos));
        if (n <= 0)
            break;
        if (!sendAll(fd, buf, static_cast<size_t>(n)))
            break;
        pos += static_cast<uint64_t>(n);
    }
    if (fileFd >= 0)
        ::close(fileFd);
}
