#include "ConfigManager.h"
#include "LauncherController.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QSocketNotifier>
#include <iostream>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifdef Q_OS_UNIX
int g_signalFds[2] = {-1, -1};

void posixSignalHandler(int sig)
{
    const char byte = static_cast<char>(sig & 0xFF);
    if (g_signalFds[0] >= 0) {
        const ssize_t ignored = ::write(g_signalFds[0], &byte, sizeof(byte));
        (void)ignored;
    }
}

bool installPosixSignalBridge(QObject *owner, RepLauncher::LauncherController *controller)
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_signalFds) != 0)
        return false;

    auto *notifier = new QSocketNotifier(g_signalFds[1], QSocketNotifier::Read, owner);
    QObject::connect(notifier, &QSocketNotifier::activated, controller, [notifier, controller]() {
        notifier->setEnabled(false);
        char sigByte = 0;
        const ssize_t n = ::read(g_signalFds[1], &sigByte, sizeof(sigByte));
        (void)n;
        controller->requestShutdown();
        notifier->setEnabled(true);
    });

    struct sigaction sa {};
    sa.sa_handler = posixSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
    return true;
}
#endif

void printConfigSummary(const RepLauncher::LauncherConfig &cfg)
{
    std::cout << "REP Launcher v" << QCoreApplication::applicationVersion().toStdString() << "\n"
              << "  Modo            : " << RepLauncher::modeToString(cfg.mode).toStdString() << "\n"
              << "  Hardware        : tier=" << cfg.hardware.tier.toStdString()
              << " (" << cfg.hardware.logicalCores << " hilos, " << cfg.hardware.totalRamMb << " MB RAM"
              << (cfg.hardware.cpuModel.isEmpty() ? "" : ", " + cfg.hardware.cpuModel.toStdString()) << ")\n"
              << "  Enlace HTTP     : " << cfg.bindHost.toStdString() << ":" << cfg.port << "\n"
              << "  Descubrimiento  : UDP=" << (cfg.enableDiscovery ? "on" : "off")
              << " mDNS=" << (cfg.enableMdns ? "on" : "off")
              << " Hotspot=" << (cfg.enableHotspot ? "on" : "off") << "\n"
              << "  Tokio workers   : " << cfg.tokioWorkerThreads << "\n"
              << "  Timeouts        : startup=" << cfg.startupTimeoutMs
              << " ms, health_interval=" << cfg.healthCheckIntervalMs
              << " ms, shutdown=" << cfg.shutdownTimeoutMs << " ms\n"
              << "  Config          : " << cfg.configFilePath.toStdString() << "\n"
              << "  Backend bin     : " << cfg.backendBinaryPath.toStdString() << "\n"
              << "  Cliente bin     : " << cfg.clientBinaryPath.toStdString() << "\n"
              << "  Static dir      : " << cfg.staticDirPath.toStdString() << "\n"
              << "  Datos (REP_HOME): " << cfg.dataDirPath.toStdString() << "\n"
              << "  Backups         : " << cfg.backupDirPath.toStdString() << "\n"
              << "  Logs            : " << cfg.logDirPath.toStdString() << "\n"
              << "  Runtime         : " << cfg.runtimeDirPath.toStdString() << "\n";
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("REP"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("rep.local"));
    QCoreApplication::setApplicationName(QStringLiteral("rep-launcher"));
    QCoreApplication::setApplicationVersion(QStringLiteral(PROJECT_VERSION_STRING));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Gestor profesional del ciclo de vida de REP (rep-server Rust + appRep Qt 6)."));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption modeOpt({QStringLiteral("m"), QStringLiteral("mode")},
                               QStringLiteral("Modo operativo: desktop (por defecto) o server."),
                               QStringLiteral("modo"), QStringLiteral("desktop"));
    QCommandLineOption configOpt({QStringLiteral("c"), QStringLiteral("config")},
                                 QStringLiteral("Ruta del archivo launcher.conf."),
                                 QStringLiteral("archivo"));
    QCommandLineOption hostOpt(QStringLiteral("host"),
                               QStringLiteral("Dirección IP de enlace del backend (desktop: 127.0.0.1, server: 0.0.0.0)."),
                               QStringLiteral("ip"));
    QCommandLineOption portOpt({QStringLiteral("p"), QStringLiteral("port")},
                               QStringLiteral("Puerto TCP del backend REP (por defecto 8080)."),
                               QStringLiteral("puerto"));
    QCommandLineOption timeoutOpt(QStringLiteral("timeout"),
                                  QStringLiteral("Timeout de espera del health check en ms."),
                                  QStringLiteral("ms"));
    QCommandLineOption withClientOpt(QStringLiteral("with-client"),
                                     QStringLiteral("En modo server, abre appRep desacoplado sin vincular el ciclo de vida del backend."));
    QCommandLineOption allowNonLoopbackDesktopOpt(
        QStringLiteral("allow-non-loopback-desktop"),
        QStringLiteral("Permite explícitamente enlazar --host fuera de loopback en modo desktop (uso avanzado)."));
    QCommandLineOption saveConfigOpt(QStringLiteral("save-config"),
                                     QStringLiteral("Guarda la configuración efectiva en launcher.conf y sale."));

    parser.addOption(modeOpt);
    parser.addOption(configOpt);
    parser.addOption(hostOpt);
    parser.addOption(portOpt);
    parser.addOption(timeoutOpt);
    parser.addOption(withClientOpt);
    parser.addOption(allowNonLoopbackDesktopOpt);
    parser.addOption(saveConfigOpt);
    parser.addPositionalArgument(QStringLiteral("comando"),
                                 QStringLiteral("start (por defecto) | status | stop | backup | info"),
                                 QStringLiteral("[comando]"));
    parser.process(app);

    const QStringList pos = parser.positionalArguments();
    const QString command = pos.isEmpty() ? QStringLiteral("start") : pos.first().trimmed().toLower();

    RepLauncher::LauncherMode mode = RepLauncher::LauncherMode::Desktop;
    if (parser.isSet(modeOpt)) {
        if (!RepLauncher::parseMode(parser.value(modeOpt), &mode)) {
            std::cerr << "Error: modo inválido '" << parser.value(modeOpt).toStdString()
                      << "'. Use 'desktop' o 'server'.\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
    } else if (command == QLatin1String("status") || command == QLatin1String("stop")) {
        // status y stop operan por defecto sobre el servicio en modo servidor
        mode = RepLauncher::LauncherMode::Server;
    }

    RepLauncher::LauncherConfig cfg = RepLauncher::ConfigManager::load(mode, parser.value(configOpt));

    if (parser.isSet(hostOpt)) {
        const QString h = parser.value(hostOpt).trimmed();
        if (!RepLauncher::ConfigManager::isValidBindHost(h)) {
            std::cerr << "Error: dirección --host inválida: " << h.toStdString() << "\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
        if (mode == RepLauncher::LauncherMode::Desktop &&
            !RepLauncher::ConfigManager::isLoopbackHost(h) &&
            !parser.isSet(allowNonLoopbackDesktopOpt)) {
            std::cerr << "Error: en modo desktop solo se permite loopback (127.0.0.1/::1). "
                         "Use --mode server para exponer en red o añada --allow-non-loopback-desktop explícitamente.\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
        cfg.bindHost = h;
    }
    if (parser.isSet(portOpt)) {
        bool ok = false;
        const int p = parser.value(portOpt).toInt(&ok);
        if (!ok || p <= 0 || p > 65535) {
            std::cerr << "Error: puerto --port inválido.\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
        cfg.port = quint16(p);
    }
    if (parser.isSet(timeoutOpt)) {
        bool ok = false;
        const int t = parser.value(timeoutOpt).toInt(&ok);
        if (!ok || t < 1000 || t > 120000) {
            std::cerr << "Error: --timeout debe estar entre 1000 y 120000 ms.\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
        cfg.startupTimeoutMs = t;
    }
    if (parser.isSet(withClientOpt))
        cfg.launchClientInServerMode = true;

    if (parser.isSet(saveConfigOpt)) {
        QString err;
        if (!RepLauncher::ConfigManager::save(cfg, &err)) {
            std::cerr << "Error guardando configuración: " << err.toStdString() << "\n";
            return static_cast<int>(RepLauncher::ExitCode::ConfigError);
        }
        std::cout << "Configuración guardada en: " << cfg.configFilePath.toStdString() << "\n";
        return 0;
    }

    if (command == QLatin1String("info")) {
        printConfigSummary(cfg);
        return 0;
    }

    RepLauncher::LauncherController controller(cfg);

    if (command == QLatin1String("status")) {
        const auto rep = controller.queryServerStatus();
        std::cout << "Estado REP (" << cfg.localProbeBaseUrl().toString().toStdString() << "): "
                  << rep.summary.toStdString() << "\n"
                  << "  Perfil hardware : " << cfg.hardware.tier.toStdString()
                  << " (" << cfg.hardware.logicalCores << " hilos, " << cfg.hardware.totalRamMb << " MB RAM)\n"
                  << "  Backend PID     : " << rep.backendPid
                  << (rep.managedBackendAlive ? " (verificado)" : " (no gestionado/inactivo)") << "\n"
                  << "  Datos (REP_HOME): " << rep.dataDir.toStdString() << "\n";
        return rep.httpProbe.status == RepLauncher::ProbeStatus::RepHealthy ? 0 : 1;
    }

    if (command == QLatin1String("stop")) {
        QString msg;
        const bool ok = controller.stopManagedServer(&msg);
        (ok ? std::cout : std::cerr) << msg.toStdString() << "\n";
        return ok ? 0 : static_cast<int>(RepLauncher::ExitCode::StopFailed);
    }

    if (command == QLatin1String("backup")) {
        const auto res = controller.performBackup();
        if (!res.ok) {
            std::cerr << "Error en respaldo SQLite: " << res.errorMessage.toStdString() << "\n";
            return static_cast<int>(RepLauncher::ExitCode::BackupFailed);
        }
        std::cout << "Respaldo SQLite (" << (res.onlineMode ? "online/WAL" : "en frío")
                  << ") creado y verificado: " << res.backupFilePath.toStdString()
                  << " (" << res.pagesCopied << " páginas)\n";
        return 0;
    }

    if (command != QLatin1String("start")) {
        std::cerr << "Error: comando desconocido '" << command.toStdString()
                  << "'. Use: start, status, stop, backup o info.\n";
        return static_cast<int>(RepLauncher::ExitCode::ConfigError);
    }

#ifdef Q_OS_UNIX
    installPosixSignalBridge(&app, &controller);
#endif

    QObject::connect(&controller, &RepLauncher::LauncherController::finished,
                     &app, [&](int exitCode, const QString &message) {
                         if (exitCode != 0 && !message.isEmpty())
                             std::cerr << "[rep-launcher] " << message.toStdString() << "\n";
                         QCoreApplication::exit(exitCode);
                     });

    QMetaObject::invokeMethod(&controller, &RepLauncher::LauncherController::start, Qt::QueuedConnection);
    return app.exec();
}
