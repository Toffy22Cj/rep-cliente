#include "LauncherGuiController.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QGuiApplication::setOrganizationName(QStringLiteral("REP"));
    QGuiApplication::setOrganizationDomain(QStringLiteral("rep.local"));
    QGuiApplication::setApplicationName(QStringLiteral("REP Launcher"));
    QGuiApplication::setApplicationVersion(QStringLiteral(PROJECT_VERSION_STRING));

    QQuickStyle::setStyle(QStringLiteral("Basic"));

    RepLauncherGui::LauncherGuiController controller;
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("launcherGui"), &controller);

    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed,
        &app, []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);

    engine.loadFromModule(QStringLiteral("RepLauncherGui"), QStringLiteral("LauncherGui"));
    if (engine.rootObjects().isEmpty())
        return -1;

    return app.exec();
}
