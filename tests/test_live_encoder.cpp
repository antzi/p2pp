#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>

#include "live_encoder.h"

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } \
} while (0)

static bool pumpUntil(bool &done, int timeoutMs = 5000)
{
    QElapsedTimer t;
    t.start();
    while (!done && t.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
    return done;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    CHECK(temp.isValid(), "temp dir");
    if (!temp.isValid())
        return 1;
    const QString mediaPath = temp.filePath(QStringLiteral("sample.webm"));
    QByteArray payload;
    for (int i = 0; i < 70000; ++i)
        payload.append(static_cast<char>((i * 37 + 11) % 251));
    {
        QFile f(mediaPath);
        CHECK(f.open(QIODevice::WriteOnly), "test media file opens");
        f.write(payload);
        f.close();
    }

    qputenv("PEERIA_LIVE_TEST_MEDIA", mediaPath.toUtf8());
    QString error;
    LiveEncoder *encoder = createLiveEncoder(temp.path(), nullptr, error);
    CHECK(encoder != nullptr && error.isEmpty(), "test-file live encoder created");
    if (encoder) {
        QByteArray collected;
        bool done = false;
        int chunks = 0;
        QObject::connect(encoder, &LiveEncoder::chunkReady, &app,
                         [&](const QByteArray &data) {
                             ++chunks;
                             collected.append(data);
                         });
        QObject::connect(encoder, &LiveEncoder::finished, &app,
                         [&]() { done = true; });
        CHECK(encoder->start(QStringLiteral("video"), error),
              "test-file live encoder starts");
        CHECK(pumpUntil(done), "test-file live encoder finishes");
        CHECK(collected == payload && chunks >= 4,
              "live encoder emits bounded chunks that reassemble exactly");
        encoder->stop();
        delete encoder;
    }

    const QString cmd = QStringLiteral("/bin/cat '") + mediaPath + QStringLiteral("'");
    qputenv("PEERIA_LIVE_ENCODER", cmd.toUtf8());
    LiveEncoder *processEncoder = createLiveEncoder(temp.path(), nullptr, error);
    CHECK(processEncoder != nullptr, "process live encoder created");
    if (processEncoder) {
        QByteArray collected;
        bool done = false;
        QObject::connect(processEncoder, &LiveEncoder::chunkReady, &app,
                         [&](const QByteArray &data) { collected.append(data); });
        QObject::connect(processEncoder, &LiveEncoder::finished, &app,
                         [&]() { done = true; });
        CHECK(processEncoder->start(QStringLiteral("audio"), error),
              "process live encoder starts configured command");
        CHECK(pumpUntil(done), "process live encoder finishes");
        CHECK(collected == payload,
              "process encoder stream is forwarded complete");
        processEncoder->stop();
        delete processEncoder;
    }
    qunsetenv("PEERIA_LIVE_ENCODER");
    qunsetenv("PEERIA_LIVE_TEST_MEDIA");

    if (g_failures) {
        std::fprintf(stderr, "test_live_encoder: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_live_encoder: all checks passed\n");
    return 0;
}
