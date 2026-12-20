#include "video_link_resolver.h"
#include "link_preview.h"

#include <QDateTime>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <memory>

namespace links = peeria::links;

VideoLinkResolver::VideoLinkResolver(QObject *parent) : QObject(parent) {}
VideoLinkResolver::~VideoLinkResolver() = default;

QString VideoLinkResolver::ytDlpPath() const
{
    const QString explicitPath = qEnvironmentVariable("PEERIA_YTDLP_BIN");
    if (!explicitPath.isEmpty()) {
        const QFileInfo fi(explicitPath);
        return fi.isExecutable() ? fi.absoluteFilePath() : QString();
    }
    return QStandardPaths::findExecutable(QStringLiteral("yt-dlp"));
}

void VideoLinkResolver::resolve(const QString &url)
{
    const std::string urlStd = url.toStdString();
    links::LinkPlatform platform;
    const bool platformKnown = links::detectVideoPlatform(urlStd, platform);
    const QString mediaKind = platformKnown && !platform.media_kind.empty()
        ? QString::fromStdString(platform.media_kind) : QStringLiteral("video");
    const QString title = platformKnown && !platform.label.empty()
        ? QString::fromStdString(platform.label) : QString();
    if (platformKnown && platform.direct_media) {
        emit resolved(url, url, mediaKind,
                      title.isEmpty() ? QStringLiteral("Media") : title, QString());
        return;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    auto cached = m_cache.constFind(url);
    if (cached != m_cache.constEnd() && cached.value().expiresAt > now) {
        emit resolved(url, cached.value().streamUrl, cached.value().mediaKind,
                      title, QString());
        return;
    }
    if (m_pending.contains(url))
        return;

    const QString ytdlp = ytDlpPath();
    if (ytdlp.isEmpty()) {
        emit resolved(url, QString(), QString(), QString(),
                      QStringLiteral("yt-dlp is not installed"));
        return;
    }

    m_pending.insert(url, ytdlp);
    auto *proc = new QProcess(this);
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    auto finished = std::make_shared<bool>(false);
    auto complete = [this, url, proc, timer, finished, mediaKind, title](
                        const QString &streamUrl, const QString &error) {
        if (*finished) return;
        *finished = true;
        timer->stop();
        proc->deleteLater();
        m_pending.remove(url);
        if (!streamUrl.isEmpty()) {
            CacheEntry e;
            e.streamUrl = streamUrl;
            e.mediaKind = mediaKind;
            e.expiresAt = QDateTime::currentSecsSinceEpoch() + 600;
            m_cache.insert(url, e);
            emit resolved(url, streamUrl, mediaKind, title, QString());
        } else {
            emit resolved(url, QString(), QString(), title, error);
        }
    };
    QObject::connect(timer, &QTimer::timeout, proc, [proc, complete]() {
        proc->kill();
        complete(QString(), QStringLiteral("video stream resolution timed out"));
    });
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     this, [proc, complete](int exitCode, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit || exitCode != 0) {
            const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
            complete(QString(), err.isEmpty() ? QStringLiteral("yt-dlp failed") : err.left(240));
            return;
        }
        const QString out = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
        const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            const QString candidate = line.trimmed();
            if (candidate.startsWith(QStringLiteral("http://")) ||
                candidate.startsWith(QStringLiteral("https://"))) {
                complete(candidate, QString());
                return;
            }
        }
        complete(QString(), QStringLiteral("yt-dlp returned no playable stream URL"));
    });
    QObject::connect(proc, &QProcess::errorOccurred, this,
                     [complete](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart)
            complete(QString(), QStringLiteral("could not start yt-dlp"));
    });
    timer->start(25000);
    proc->start(ytdlp, {
        QStringLiteral("--no-playlist"),
        QStringLiteral("--no-warnings"),
        QStringLiteral("--no-progress"),
        QStringLiteral("-g"),
        QStringLiteral("-f"),
        QStringLiteral("best[ext=mp4][vcodec!=none][acodec!=none]/best[acodec!=none][vcodec!=none]/best"),
        url
    });
}
