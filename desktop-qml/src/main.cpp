#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QMenu>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSystemTrayIcon>

#include "app_controller.h"
#include "worker_controller_client.h"
#include "byo_vm_client.h"
#include "theme.h"

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.15.0"
#endif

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
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Peeria"));
    app.setApplicationDisplayName(QStringLiteral("Peeria"));
    app.setOrganizationName(QStringLiteral("Peeria"));
    app.setApplicationVersion(QStringLiteral(PEERIA_VERSION));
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
    engine.rootContext()->setContextProperty(QStringLiteral("conversations"), controller.conversations());
    engine.rootContext()->setContextProperty(QStringLiteral("contactShares"), controller.contactShares());
    engine.rootContext()->setContextProperty(QStringLiteral("feed"), controller.feed());
    engine.rootContext()->setContextProperty(QStringLiteral("conversation"), controller.conversation());
    engine.rootContext()->setContextProperty(QStringLiteral("workerController"), controller.workerController());
    engine.rootContext()->setContextProperty(QStringLiteral("byoVm"), controller.byoVm());

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed,
                     &app, []() { QCoreApplication::exit(-1); },
                     Qt::QueuedConnection);

    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty())
        return -1;

    const QIcon appIcon(QStringLiteral(":/assets/peeria.svg"));
    app.setWindowIcon(appIcon);

    QSystemTrayIcon *tray = nullptr;
    QQuickWindow *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray = new QSystemTrayIcon(appIcon, &app);
        tray->setToolTip(QStringLiteral("Peeria"));
        QMenu *trayMenu = new QMenu();
        QAction *showAction = trayMenu->addAction(QStringLiteral("Show Peeria"));
        QAction *quitAction = trayMenu->addAction(QStringLiteral("Quit"));
        tray->setContextMenu(trayMenu);
        QObject::connect(showAction, &QAction::triggered, &app, [window]() {
            if (window) {
                window->show();
                window->raise();
                window->requestActivate();
            }
        });
        QObject::connect(tray, &QSystemTrayIcon::activated, &app,
                         [window](QSystemTrayIcon::ActivationReason reason) {
            if (!window)
                return;
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                window->show();
                window->raise();
                window->requestActivate();
            }
        });
        QObject::connect(quitAction, &QAction::triggered, &app, &QCoreApplication::quit);
        QObject::connect(&controller, &AppController::notificationRequested, &app,
                         [tray](const QString &title, const QString &body) {
            if (tray && tray->isVisible())
                tray->showMessage(title, body, QSystemTrayIcon::Information, 5000);
        });
        tray->show();
    }

    return app.exec();
}
