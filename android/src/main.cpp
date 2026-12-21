#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#endif

#include "app_controller.h"
#include "byo_vm_client.h"
#include "theme.h"
#include "worker_controller_client.h"

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.3.0"
#endif

int main(int argc, char *argv[])
{
#ifdef Q_OS_ANDROID
    /* The Android emulator's SwiftShader OpenGL path mis-renders Qt Quick
       rounded rectangles/layers. Use the software scene graph there while
       keeping the normal GPU renderer on physical devices. */
    const QJniObject hardware = QJniObject::getStaticObjectField(
        "android/os/Build", "HARDWARE", "Ljava/lang/String;");
    if (hardware.isValid() &&
        hardware.toString().contains(QStringLiteral("ranchu"), Qt::CaseInsensitive))
        qputenv("QT_QUICK_BACKEND", "software");
#endif
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Peeria"));
    app.setApplicationDisplayName(QStringLiteral("Peeria"));
    app.setOrganizationName(QStringLiteral("Peeria"));
    app.setApplicationVersion(QStringLiteral(PEERIA_VERSION));

    QQuickStyle::setStyle(QStringLiteral("Basic"));

    Theme theme;
    AppController controller;

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("app"), &controller);
    engine.rootContext()->setContextProperty(QStringLiteral("torrents"), controller.torrents());
    engine.rootContext()->setContextProperty(QStringLiteral("contacts"), controller.contacts());
    engine.rootContext()->setContextProperty(QStringLiteral("feed"), controller.feed());
    engine.rootContext()->setContextProperty(QStringLiteral("conversation"), controller.conversation());
    engine.rootContext()->setContextProperty(QStringLiteral("workerController"),
                                             controller.workerController());
    engine.rootContext()->setContextProperty(QStringLiteral("byoVm"), controller.byoVm());

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed,
                     &app, []() { QCoreApplication::exit(-1); },
                     Qt::QueuedConnection);

    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty())
        return -1;

    if (QQuickWindow *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first()))
        window->setIcon(QIcon(QStringLiteral(":/assets/peeria.svg")));

    return app.exec();
}
