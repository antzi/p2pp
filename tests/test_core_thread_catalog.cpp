#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QMetaObject>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "core_thread.h"
#include "catalog_client.h"
#include "catalog_protocol.h"

using namespace peeria::catalog;

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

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
    {
        QFile f(sourcePath);
        const bool opened = f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        CHECK(opened, "source asset opened");
        std::string payload;
        for (int i = 0; i < 200 * 1024; ++i)
            payload.push_back(static_cast<char>((i * 19 + 3) % 256));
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
