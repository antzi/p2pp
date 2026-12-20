#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdio>

#include "video_poster.h"

static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

static void setAge(const QString &path, int secondsAgo)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadWrite))
        return;
    f.setFileTime(QDateTime::currentDateTime().addSecs(-secondsAgo),
                  QFileDevice::FileModificationTime);
    f.close();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir temp;
    CHECK(temp.isValid(), "temporary directory created");
    if (!temp.isValid())
        return 1;

    const QString media = temp.filePath(QStringLiteral("clip.mp4"));
    {
        QFile f(media);
        CHECK(f.open(QIODevice::WriteOnly), "test media file created");
        f.write("not-a-real-video");
        f.close();
    }
    const QString cacheDir = temp.filePath(QStringLiteral("posters"));
    VideoPosterCache cache(nullptr, cacheDir);
    CHECK(QDir(cacheDir).exists(), "poster cache directory created");

    const QString key1 = cache.cacheKeyForFile(media);
    const QString key2 = cache.cacheKeyForFile(QUrl::fromLocalFile(media).toString());
    CHECK(key1.size() == 64 && key1 == key2,
          "poster cache key is deterministic across path and file URL forms");
    CHECK(cache.cacheKeyForFile(temp.filePath(QStringLiteral("missing.bin"))).isEmpty(),
          "missing file has no poster cache key");
    CHECK(cache.posterPathForFile(media) ==
              cacheDir + QLatin1Char('/') + key1 + QStringLiteral(".jpg"),
          "poster path is cacheDir/<sha256>.jpg");

    // Appending to the file changes the cache key (size/mtime invalidation).
    {
        QFile f(media);
        CHECK(f.open(QIODevice::Append), "test media file reopened for append");
        f.write(" changed");
        f.close();
    }
    setAge(media, 5);
    const QString key3 = cache.cacheKeyForFile(media);
    CHECK(key3.size() == 64 && key3 != key1,
          "poster cache key changes when the source file changes");

    // Bounded cache pruning removes oldest poster files first.
    const QString cacheTemp = temp.filePath(QStringLiteral("prune"));
    QDir().mkpath(cacheTemp);
    QStringList dummyPaths;
    for (int i = 0; i < 4; ++i) {
        const QString p = cacheTemp + QStringLiteral("/poster%1.jpg").arg(i);
        QFile f(p);
        CHECK(f.open(QIODevice::WriteOnly), "dummy poster created");
        f.write(QByteArray(1024, static_cast<char>('a' + i)));
        f.close();
        setAge(p, (4 - i) * 60);
        dummyPaths.append(p);
    }
    VideoPosterCache pruneCache(nullptr, cacheTemp);
    pruneCache.setCacheLimits(2, 1024 * 1024);
    pruneCache.pruneCache();
    CHECK(!QFileInfo::exists(dummyPaths[0]) && !QFileInfo::exists(dummyPaths[1]),
          "oldest poster cache files pruned by count");
    CHECK(QFileInfo::exists(dummyPaths[2]) && QFileInfo::exists(dummyPaths[3]),
          "newest poster cache files retained");

    // Optional live extraction check when ffmpeg is available to generate a
    // tiny video fixture (CI may not ship the ffmpeg CLI).
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (!ffmpeg.isEmpty()) {
        const QString video = temp.filePath(QStringLiteral("tiny.mp4"));
        QProcess gen;
        gen.start(ffmpeg, {
            QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
            QStringLiteral("error"), QStringLiteral("-y"),
            QStringLiteral("-f"), QStringLiteral("lavfi"),
            QStringLiteral("-i"), QStringLiteral("color=c=teal:s=160x90:d=1"),
            QStringLiteral("-frames:v"), QStringLiteral("10"),
            QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
            QStringLiteral("-c:v"), QStringLiteral("mpeg4"), video
        });
        CHECK(gen.waitForFinished(20000) && gen.exitCode() == 0 &&
                  QFileInfo::exists(video),
              "ffmpeg generated live poster test video");
        if (QFileInfo::exists(video)) {
            VideoPosterCache live(nullptr, temp.filePath(QStringLiteral("live-cache")));
            live.setMaxConcurrent(1);
            QString readySource;
            QString readyUrl;
            QObject::connect(&live, &VideoPosterCache::posterReady,
                             [&](const QString &source, const QString &url) {
                                 readySource = source;
                                 readyUrl = url;
                             });
            const QString source = QUrl::fromLocalFile(video).toString();
            const QString immediate = live.posterUrl(source);
            CHECK(immediate.isEmpty(),
                  "new video poster is extracted asynchronously");
            QElapsedTimer timer;
            timer.start();
            while (readyUrl.isEmpty() && timer.elapsed() < 20000) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                if (readySource == source && readyUrl.isEmpty() &&
                    timer.elapsed() > 15000)
                    break;
            }
            CHECK(!readyUrl.isEmpty(), "live video poster extraction emitted ready URL");
            if (!readyUrl.isEmpty()) {
                const QString local = QUrl(readyUrl).toLocalFile();
                const QFileInfo fi(local);
                CHECK(fi.exists() && fi.size() > 100 && fi.size() < 200 * 1024,
                      "generated poster is a small cached image");
                CHECK(live.posterUrl(source) == readyUrl,
                      "second lookup returns cached poster URL synchronously");
            }
        }
    }

    if (g_failures > 0) {
        std::fprintf(stderr, "test_video_poster: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("test_video_poster: all checks passed\n");
    return 0;
}
