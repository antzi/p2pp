#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>

#include "app_controller.h"
#include "theme.h"

static void copyDirRecursive(const QString &src, const QString &dst)
{
    QDir srcDir(src);
    if (!srcDir.exists())
        return;
    QDir().mkpath(dst);
    const QFileInfoList entries = srcDir.entryInfoList(
        QDir::NoDotAndDotDot | QDir::AllEntries, QDir::DirsFirst);
    for (const QFileInfo &fi : entries) {
        const QString target = dst + QLatin1Char('/') + fi.fileName();
        if (fi.isDir()) {
            copyDirRecursive(fi.absoluteFilePath(), target);
        } else if (!QFile::exists(target)) {
            QFile::copy(fi.absoluteFilePath(), target);
        }
    }
}

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Peeria"));
    app.setApplicationDisplayName(QStringLiteral("Peeria"));
    app.setOrganizationName(QStringLiteral("Peeria"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setDesktopFileName(QStringLiteral("peeria"));

    QQuickStyle::setStyle(QStringLiteral("Basic"));

    /* Migrate the legacy p2pp data directory once, keeping the old one intact. */
    const QString home = QDir::homePath();
    const QString newDir = home + QStringLiteral("/.peeria");
    const QString oldDir = home + QStringLiteral("/.p2pp");
    if (!QDir(newDir).exists() && QDir(oldDir).exists())
        copyDirRecursive(oldDir, newDir);

    Theme theme;
    AppController controller;

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("app"), &controller);
    engine.rootContext()->setContextProperty(QStringLiteral("torrents"), controller.torrents());
    engine.rootContext()->setContextProperty(QStringLiteral("contacts"), controller.contacts());
    engine.rootContext()->setContextProperty(QStringLiteral("feed"), controller.feed());
    engine.rootContext()->setContextProperty(QStringLiteral("conversation"), controller.conversation());

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed,
                     &app, []() { QCoreApplication::exit(-1); },
                     Qt::QueuedConnection);

    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty())
        return -1;

    return app.exec();
}
