#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QTemporaryDir>
#include <QTimer>

#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

#include "core_thread.h"
#include "catalog_client.h"
#include "catalog_protocol.h"
#include "media_stream_server.h"

using namespace peeria::catalog;

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

namespace {

struct HttpResult {
    int status = 0;
    std::string headers;
    std::string body;
};

HttpResult loopbackRequest(int port, const std::string &method,
                           const std::string &target, const std::string &range)
{
    HttpResult out;
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return out;
    struct timeval tv;
    tv.tv_sec = 15;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return out;
    }
    std::ostringstream req;
    req << method << " " << target << " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    if (!range.empty())
        req << "Range: " << range << "\r\n";
    req << "\r\n";
    const std::string raw = req.str();
    size_t sent = 0;
    while (sent < raw.size()) {
        ssize_t n = ::send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
    std::string response;
    char buf[8192];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        response.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    const size_t split = response.find("\r\n\r\n");
    if (split == std::string::npos)
        return out;
    out.headers = response.substr(0, split);
    out.body = response.substr(split + 4);
    const size_t lineEnd = out.headers.find("\r\n");
    const std::string statusLine = out.headers.substr(0, lineEnd);
    std::istringstream ss(statusLine);
    std::string version;
    ss >> version >> out.status;
    return out;
}

bool headersContain(const HttpResult &r, const std::string &needle)
{
    return r.headers.find(needle) != std::string::npos;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    if (!temp.isValid()) {
        std::fprintf(stderr, "FAIL: temp dir\n");
        return 1;
    }
    const QString dataDir = temp.path() + QStringLiteral("/data");
    QDir().mkpath(dataDir);
    p2pp_config_t *def = p2pp_config_default();
    p2pp_config_t cfg = *def;
    std::free(def);
    std::snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dataDir.toUtf8().constData());
    const QByteArray dbPath = (dataDir + QStringLiteral("/state.db")).toUtf8();
    const QByteArray logPath = (dataDir + QStringLiteral("/peeria.log")).toUtf8();
    std::snprintf(cfg.db_path, sizeof(cfg.db_path), "%s", dbPath.constData());
    std::snprintf(cfg.log_file, sizeof(cfg.log_file), "%s", logPath.constData());
    cfg.skip_upnp = 1;
    cfg.skip_lan_discovery = 1;
    cfg.log_level = P2PP_LOG_ERROR;

    CoreThread thread(&cfg);
    bool ready = false;
    {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&thread, &CoreThread::daemonReady, &loop, [&]() {
            ready = true;
            loop.quit();
        });
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(20000);
        thread.start();
        loop.exec();
    }
    CHECK(ready, "daemon became ready");
    CHECK(thread.isCatalogReady(), "catalog client initialized on core thread");

    const QString sourcePath = temp.path() + QStringLiteral("/asset.bin");
    std::string payload;
    for (int i = 0; i < 200 * 1024; ++i)
        payload.push_back(static_cast<char>((i * 19 + 3) % 256));
    {
        QFile f(sourcePath);
        const bool opened = f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        CHECK(opened, "source asset opened");
        f.write(payload.data(), static_cast<qint64>(payload.size()));
    }

    bool action_done = false;
    bool publish_ok = false;
    bool feed_ok = false;
    int entry_count = 0;
    bool entry_has_media = false;
    std::string error_text;
    std::string collection_id;
    {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(10000);
        thread.postCatalogAction(
            [&](p2pp_daemon_t *, CatalogClient &catalog) {
                const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
                std::string err;
                CollectionManifest manifest;
                ContentFileSource src;
                src.path = "media/asset.bin";
                src.source_path = sourcePath.toStdString();
                src.mime = "application/octet-stream";
                src.kind = "file";
                publish_ok = catalog.publishLocalCollection(
                    "Desktop Album", {src}, now, manifest, err);
                collection_id = manifest.id;
                FeedMediaRef ref;
                ref.collection = manifest.id;
                ref.path = "media/asset.bin";
                ref.name = "asset.bin";
                ref.size = 200 * 1024;
                ref.mime = "application/octet-stream";
                ref.kind = "file";
                FeedEntry entry;
                if (publish_ok)
                    publish_ok = catalog.publishEntry(
                        "post", "desktop catalog post", {ref}, "", "", entry, err);
                if (publish_ok)
                    publish_ok = catalog.flushPending(now, err);
                if (!err.empty())
                    error_text = err;
                std::vector<FeedEntry> entries;
                FeedCursor next;
                std::vector<FeedHead> heads;
                if (catalog.feedPage(50, FeedCursor(), {}, entries, next, heads, err)) {
                    feed_ok = true;
                    entry_count = static_cast<int>(entries.size());
                    for (const FeedEntry &e : entries) {
                        if (e.kind == "post" && e.media.size() == 1 &&
                            e.media[0].collection == manifest.id)
                            entry_has_media = true;
                    }
                } else if (error_text.empty()) {
                    error_text = err;
                }
                QMetaObject::invokeMethod(&app, [&]() {
                    action_done = true;
                    loop.quit();
                }, Qt::QueuedConnection);
            });
        loop.exec();
    }
    CHECK(action_done, "catalog action completed on daemon thread");
    CHECK(publish_ok, "catalog collection/post published and sealed via daemon signing");
    CHECK(isHex(collection_id, 64), "collection id computed");
    CHECK(feed_ok && entry_count == 1 && entry_has_media,
          "sealed catalog feed contains published post with media reference");

    /* Loopback progressive media server: token auth, Range, HEAD and full
       file serving. */
    LocalMediaStreamServer mediaServer(&thread, dataDir);
    CHECK(mediaServer.isRunning(), "local media stream server listens");
    CHECK(mediaServer.baseUrl().startsWith(QStringLiteral("http://127.0.0.1:")),
          "local media stream server binds loopback only");
    CHECK(mediaServer.urlFor(QStringLiteral("nothex"), QStringLiteral("a")).isEmpty(),
          "stream URL rejects invalid collection ids");
    const QString mediaUrl = mediaServer.urlFor(QString::fromStdString(collection_id),
                                                QStringLiteral("media/asset.bin"));
    CHECK(mediaUrl.startsWith(QStringLiteral("http://127.0.0.1:")),
          "local media stream URL generated");
    const int slash = mediaUrl.indexOf(QLatin1Char('/'), 8);
    const QString authority = slash > 0 ? mediaUrl.mid(7, slash - 7) : QString();
    const QString portText = authority.section(QLatin1Char(':'), 1, 1);
    const int mediaPort = portText.toInt();
    const std::string target = mediaUrl.mid(slash).toStdString();
    CHECK(mediaPort > 0 && target.rfind("/stream/", 0) == 0,
          "local media stream URL parses into loopback port and token path");
    if (mediaPort > 0) {
        const HttpResult head = loopbackRequest(mediaPort, "HEAD", target, "");
        CHECK(head.status == 200 && head.body.empty() &&
              headersContain(head, "Content-Length: 204800") &&
              headersContain(head, "Accept-Ranges: bytes"),
              "HEAD reports media length and range support without a body");
        const HttpResult range = loopbackRequest(mediaPort, "GET", target,
                                                 "bytes=1024-2047");
        CHECK(range.status == 206 && range.body.size() == 1024 &&
              range.body == payload.substr(1024, 1024) &&
              headersContain(range, "Content-Range: bytes 1024-2047/204800"),
              "Range request returns exact byte slice");
        const HttpResult suffix = loopbackRequest(mediaPort, "GET", target,
                                                  "bytes=-128");
        CHECK(suffix.status == 206 && suffix.body == payload.substr(payload.size() - 128) &&
              headersContain(suffix, "Content-Range: bytes 204672-204799/204800"),
              "suffix range request returns tail of media");
        const HttpResult full = loopbackRequest(mediaPort, "GET", target, "");
        CHECK(full.status == 200 && full.body == payload,
              "full media GET streams complete local file");
        const HttpResult badRange = loopbackRequest(mediaPort, "GET", target,
                                                    "bytes=999999-1000000");
        CHECK(badRange.status == 416, "out-of-range request returns 416");
        const HttpResult badToken = loopbackRequest(
            mediaPort, "GET",
            "/stream/deadbeef/" + collection_id + "/media/asset.bin", "");
        CHECK(badToken.status == 404, "wrong stream token is rejected");
        const HttpResult traversal = loopbackRequest(
            mediaPort, "GET",
            "/stream/" + target.substr(8, target.find('/', 8) - 8) + "/" +
                collection_id + "/..%2Fescape.bin", "");
        CHECK(traversal.status == 400, "unsafe collection path is rejected by stream server");
    }
    mediaServer.notifyCatalogChanged();

    thread.stopAndWait();
    CHECK(!thread.isCatalogReady(), "catalog client stopped with daemon");

    std::error_code ec;
    std::filesystem::remove_all(dataDir.toStdString(), ec);
    if (g_failures) {
        std::fprintf(stderr, "test_core_thread_catalog: %d failure(s): %s\n",
                     g_failures, error_text.c_str());
        return 1;
    }
    std::printf("test_core_thread_catalog: all checks passed\n");
    return 0;
}
