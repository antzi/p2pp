#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdio>

#include "link_preview_service.h"
#include "video_link_resolver.h"

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } } while (0)

static bool pumpUntil(std::function<bool()> pred, int timeoutMs = 8000)
{
    QElapsedTimer t;
    t.start();
    while (!pred() && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
    }
    return pred();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    CHECK(temp.isValid(), "temp dir");
    if (!temp.isValid()) return 1;

    /* Minimal local HTTP fixture server (only enabled for this test via the
       explicit allow-private test hook). */
    QTcpServer server;
    CHECK(server.listen(QHostAddress::LocalHost, 0), "fixture server listens");
    const int port = server.serverPort();
    int requests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &app, [&]() {
        while (QTcpSocket *sock = server.nextPendingConnection()) {
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, &requests, port]() {
                const QByteArray req = sock->readAll();
                if (!req.contains("\r\n\r\n")) return;
                requests++;
                const QByteArray first = req.split('\n').value(0);
                if (first.contains("/img.png")) {
                    const QByteArray img = QByteArray::fromHex(
                        "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4"
                        "890000000d49444154789c6360f8cf00000006000557bfabd40000000049454e44ae426082");
                    const QByteArray hdr = "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: " +
                        QByteArray::number(img.size()) + "\r\nConnection: close\r\n\r\n";
                    sock->write(hdr); sock->write(img); sock->flush(); sock->disconnectFromHost();
                } else if (first.contains("/slow")) {
                    const QByteArray body = "<html><head><title>Should not fetch</title></head></html>";
                    const QByteArray hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                        QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n";
                    sock->write(hdr); sock->write(body); sock->flush(); sock->disconnectFromHost();
                } else {
                    const QByteArray body =
                        "<html><head><title>Fallback</title>"
                        "<meta property=\"og:title\" content=\"Fixture &amp; Page\">"
                        "<meta property=\"og:description\" content=\"Local fixture description\">"
                        "<meta property=\"og:site_name\" content=\"Fixture Site\">"
                        "<meta property=\"og:image\" content=\"/img.png\">"
                        "</head></html>";
                    const QByteArray hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                        QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n";
                    sock->write(hdr); sock->write(body); sock->flush(); sock->disconnectFromHost();
                }
            });
        }
    });

    const QString url = QStringLiteral("http://127.0.0.1:%1/page").arg(port);
    LinkPreviewService service(nullptr, temp.filePath(QStringLiteral("previews")));
    service.setAllowPrivateForTests(true);
    QVariantMap latest;
    QObject::connect(&service, &LinkPreviewService::previewUpdated, &app,
                     [&](const QString &, const QVariantMap &p) {
        if (p.value(QStringLiteral("state")).toString() == QLatin1String("ready") ||
            p.value(QStringLiteral("state")).toString() == QLatin1String("error"))
            latest = p;
    });
    service.requestPreview(url);
    CHECK(pumpUntil([&]() { return !latest.isEmpty(); }), "fixture preview completed");
    CHECK(latest.value(QStringLiteral("state")).toString() == QLatin1String("ready"),
          "fixture preview ready");
    CHECK(latest.value(QStringLiteral("title")).toString() == QStringLiteral("Fixture & Page"),
          "OpenGraph title parsed");
    CHECK(latest.value(QStringLiteral("description")).toString() ==
              QStringLiteral("Local fixture description"),
          "OpenGraph description parsed");
    const QString imgUrl = latest.value(QStringLiteral("imageFileUrl")).toString();
    CHECK(!imgUrl.isEmpty() && QFileInfo::exists(QUrl(imgUrl).toLocalFile()),
          "thumbnail cached to disk");
    CHECK(requests >= 2, "metadata and image fetched");
    CHECK(QFileInfo::exists(service.cacheDir() + QLatin1Char('/') +
                            QString::fromStdString(
                                peeria::links::urlCacheKey(url.toStdString())) +
                            QStringLiteral(".json")),
          "preview metadata cached");

    /* Cache hit avoids new network requests. */
    const int beforeCache = requests;
    latest.clear();
    LinkPreviewService serviceCached(nullptr, service.cacheDir());
    serviceCached.setAllowPrivateForTests(true);
    QObject::connect(&serviceCached, &LinkPreviewService::previewUpdated, &app,
                     [&](const QString &, const QVariantMap &p) { latest = p; });
    serviceCached.requestPreview(url);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
    CHECK(!latest.isEmpty() && latest.value(QStringLiteral("state")).toString() ==
                                   QLatin1String("ready"),
          "cached preview loaded synchronously");
    CHECK(requests == beforeCache, "cached preview does not refetch");

    /* Disabled mode does not auto-fetch, but explicit force click-to-load does. */
    const QString url2 = QStringLiteral("http://127.0.0.1:%1/slow").arg(port);
    LinkPreviewService disabled(nullptr, temp.filePath(QStringLiteral("previews2")));
    disabled.setAllowPrivateForTests(true);
    disabled.setEnabled(false);
    QVariantMap disabledState;
    QObject::connect(&disabled, &LinkPreviewService::previewUpdated, &app,
                     [&](const QString &, const QVariantMap &p) { disabledState = p; });
    const int beforeDisabled = requests;
    disabled.requestPreview(url2);
    CHECK(disabledState.value(QStringLiteral("state")).toString() ==
              QLatin1String("disabled"),
          "disabled preview reports disabled state");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
    CHECK(requests == beforeDisabled, "disabled service makes no request");
    disabledState.clear();
    disabled.requestPreview(url2, true);
    CHECK(pumpUntil([&]() { return !disabledState.isEmpty() &&
                                 disabledState.value(QStringLiteral("state")).toString() ==
                                     QLatin1String("ready"); }),
          "forced click-to-load fetches when auto previews are disabled");
    CHECK(requests > beforeDisabled, "forced fetch hit the fixture server");

    /* Default safety blocks private addresses. */
    LinkPreviewService strict(nullptr, temp.filePath(QStringLiteral("previews3")));
    QVariantMap strictState;
    QObject::connect(&strict, &LinkPreviewService::previewUpdated, &app,
                     [&](const QString &, const QVariantMap &p) { strictState = p; });
    strict.requestPreview(url2);
    CHECK(pumpUntil([&]() { return !strictState.isEmpty(); }),
          "unsafe URL rejected immediately");
    CHECK(strictState.value(QStringLiteral("state")).toString() == QLatin1String("error"),
          "private/localhost URL rejected by safety guard");

    /* Direct media links resolve synchronously without yt-dlp. */
    VideoLinkResolver resolver;
    QString resolvedUrl, resolvedKind, resolvedError;
    bool resolved = false;
    QObject::connect(&resolver, &VideoLinkResolver::resolved, &app,
                     [&](const QString &, const QString &streamUrl,
                         const QString &kind, const QString &,
                         const QString &error) {
        resolvedUrl = streamUrl; resolvedKind = kind; resolvedError = error;
        resolved = true;
    });
    resolver.resolve(QStringLiteral("https://cdn.example/clip.mp4"));
    CHECK(resolved && resolvedUrl == QStringLiteral("https://cdn.example/clip.mp4") &&
              resolvedKind == QStringLiteral("video") && resolvedError.isEmpty(),
          "direct media URL resolves natively");

    /* Fake yt-dlp executable resolves a platform page. */
    const QString fake = temp.filePath(QStringLiteral("yt-dlp-fake"));
    {
        QFile f(fake);
        CHECK(f.open(QIODevice::WriteOnly), "fake yt-dlp created");
        f.write("#!/bin/sh\necho 'https://stream.example/resolved.mp4'\n");
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                         QFileDevice::ExeOwner);
    }
    qputenv("PEERIA_YTDLP_BIN", fake.toUtf8());
    resolved = false; resolvedUrl.clear(); resolvedError.clear();
    resolver.resolve(QStringLiteral("https://youtu.be/dQw4w9WgXcQ"));
    CHECK(pumpUntil([&]() { return resolved; }), "fake yt-dlp result returned");
    CHECK(resolvedUrl == QStringLiteral("https://stream.example/resolved.mp4") &&
              resolvedError.isEmpty(),
          "platform URL resolved via yt-dlp to stream URL");
    qputenv("PEERIA_YTDLP_BIN", QByteArray("/nonexistent/yt-dlp"));
    resolved = false; resolvedUrl.clear(); resolvedError.clear();
    resolver.resolve(QStringLiteral("https://youtu.be/abcdefghijk"));
    CHECK(pumpUntil([&]() { return resolved; }), "missing yt-dlp failure returned");
    CHECK(resolvedUrl.isEmpty() && resolvedError.contains(QStringLiteral("yt-dlp")),
          "missing yt-dlp reports fallback error");

    if (g_failures) {
        std::fprintf(stderr, "test_link_preview_services: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_link_preview_services: all checks passed\n");
    return 0;
}
