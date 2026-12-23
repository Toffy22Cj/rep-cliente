#include "ChangeAnalyzer.h"
#include "GitManager.h"
#include "LogManager.h"
#include "SelfUpdateManager.h"
#include "UpdateConfig.h"
#include "UpdateManager.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <iostream>

namespace {

bool runCommandSync(const QString &program, const QStringList &args, int timeoutMs,
                    QString *stdOutOut = nullptr, QString *errorOut = nullptr)
{
    QProcess p;
    p.start(program, args);
    if (!p.waitForStarted(5000)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar %1: %2").arg(program, p.errorString());
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.terminate();
        if (!p.waitForFinished(2000))
            p.kill();
        if (errorOut)
            *errorOut = QStringLiteral("Timeout ejecutando %1 %2").arg(program, args.join(QLatin1Char(' ')));
        return false;
    }
    if (stdOutOut)
        *stdOutOut = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("%1 falló (código=%2): %3")
                            .arg(program)
                            .arg(p.exitCode())
                            .arg(QString::fromUtf8(p.readAllStandardError()).trimmed());
        }
        return false;
    }
    return true;
}

bool isSystemdServiceActive()
{
    QString out;
    return runCommandSync(QStringLiteral("/usr/bin/sudo"),
                          {QStringLiteral("-n"), QStringLiteral("/usr/bin/systemctl"),
                           QStringLiteral("is-active"), QStringLiteral("rep-server-launcher.service")},
                          5000, &out)
           && out.trimmed() == QLatin1String("active");
}

void printInfo(const RepUpdater::UpdateConfig &cfg)
{
    std::cout << "REP Updater v" << QCoreApplication::applicationVersion().toStdString() << "\n"
              << "  Config             : " << cfg.configFilePath.toStdString() << "\n"
              << "  Topología          : " << RepUpdater::topologyToString(cfg.topology).toStdString() << "\n"
              << "  Remoto / Rama      : " << cfg.defaultRemote.toStdString() << " / " << cfg.defaultBranch.toStdString() << "\n"
              << "  Fetch timeout      : " << cfg.fetchTimeoutSec << " s\n"
              << "  Verificar firmas   : " << (cfg.verifyCommitSignatures ? "true" : "false") << "\n"
              << "  Activación auto    : " << (cfg.automaticActivation ? "true" : "false") << "\n"
              << "  Build max_jobs     : " << cfg.maxJobs << "\n"
              << "  Build móvil auto   : " << (cfg.buildMobile ? "true" : "false") << "\n"
              << "  Versions / Staging : " << cfg.versionsDir.toStdString() << " | " << cfg.stagingDir.toStdString() << "\n"
              << "  State / Logs       : " << cfg.stateDir.toStdString() << " | " << cfg.logDir.toStdString() << "\n"
              << "  Repositorios       :\n";
    for (const auto &r : cfg.repositories) {
        std::cout << "    - [" << r.name.toStdString() << "] " << r.localPath.toStdString()
                  << " (" << r.remoteName.toStdString() << "/" << r.branch.toStdString()
                  << (r.expectedRemoteUrl.isEmpty() ? "" : ", esperado=" + r.expectedRemoteUrl.toStdString())
                  << ")\n";
    }
}

void printRecord(const RepUpdater::UpdateTransactionRecord &r)
{
    std::cout << "Transacción : " << r.transactionId.toStdString() << "\n"
              << "  Estado    : " << RepUpdater::updateStateToString(r.state).toStdString() << "\n"
              << "  Inicio    : " << r.startedAtUtc.toStdString() << "\n"
              << "  Fin       : " << r.finishedAtUtc.toStdString() << "\n"
              << "  Afectados : " << r.affectedComponents.join(QStringLiteral(", ")).toStdString() << "\n";
    if (!r.buildSummary.isEmpty())
        std::cout << "  Build     : " << r.buildSummary.toStdString() << "\n";
    if (!r.validationSummary.isEmpty())
        std::cout << "  Validación: " << r.validationSummary.toStdString() << "\n";
    if (!r.backupPath.isEmpty())
        std::cout << "  Backup    : " << r.backupPath.toStdString()
                  << (r.backupSha256.isEmpty() ? "" : " (sha256=" + r.backupSha256.left(16).toStdString() + "...)") << "\n";
    if (!r.activatedReleaseId.isEmpty())
        std::cout << "  Release   : " << r.activatedReleaseId.toStdString() << "\n";
    if (r.selfUpdateCompleted)
        std::cout << "  SelfUpdate: completado\n";
    if (r.rollbackPerformed)
        std::cout << "  Rollback  : restaurado " << r.restoredReleaseId.toStdString()
                  << (r.databaseRestoredOnRollback ? " (+ BD restaurada)" : "") << "\n";
    if (!r.failureReason.isEmpty())
        std::cout << "  Motivo    : " << r.failureReason.toStdString() << "\n";
}

int mapStatusToExitCode(const QList<RepUpdater::GitCheckResult> &results, bool anyUpdate)
{
    for (const auto &r : results) {
        switch (r.status) {
        case RepUpdater::GitStatus::LocalChanges: return 21;
        case RepUpdater::GitStatus::RefConflict: return 22;
        case RepUpdater::GitStatus::InvalidRemote:
        case RepUpdater::GitStatus::WrongBranch:
        case RepUpdater::GitStatus::RepoMissing:
        case RepUpdater::GitStatus::RepoCorrupted:
        case RepUpdater::GitStatus::SignatureInvalid:
            return 23;
        case RepUpdater::GitStatus::AuthError:
            return 24;
        case RepUpdater::GitStatus::NoConnection:
            return 20;
        case RepUpdater::GitStatus::CommandError:
            return 25;
        case RepUpdater::GitStatus::UpToDate:
        case RepUpdater::GitStatus::UpdateAvailable:
            break;
        }
    }
    return anyUpdate ? 10 : 0;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("REP"));
    QCoreApplication::setOrganizationDomain(QStringLiteral("rep.local"));
    QCoreApplication::setApplicationName(QStringLiteral("rep-updater"));
    QCoreApplication::setApplicationVersion(QStringLiteral(PROJECT_VERSION_STRING));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("REP Update System — verificación, compilación aislada, activación atómica y rollback basados en Git puro."));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption configOpt({QStringLiteral("c"), QStringLiteral("config")},
                                 QStringLiteral("Ruta del archivo update.conf."),
                                 QStringLiteral("archivo"));
    QCommandLineOption jsonOpt(QStringLiteral("json"),
                               QStringLiteral("Emitir resultado estructurado en formato JSON."));
    QCommandLineOption saveConfigOpt(QStringLiteral("save-config"),
                                     QStringLiteral("Guardar configuración efectiva en update.conf (sin secretos) y salir."));
    QCommandLineOption currentLinkOpt(QStringLiteral("current-link"),
                                      QStringLiteral("Ruta del enlace simbólico current (por defecto <versions>/../current)."),
                                      QStringLiteral("ruta"));
    QCommandLineOption dbPathOpt(QStringLiteral("db"),
                                 QStringLiteral("Ruta de rep.db para backup directo (en modo servidor se delega a rep-launcher)."),
                                 QStringLiteral("ruta"), QStringLiteral("/var/lib/rep/datos/rep.db"));
    QCommandLineOption backupDirOpt(QStringLiteral("backup-dir"),
                                    QStringLiteral("Directorio de backups SQLite."),
                                    QStringLiteral("dir"), QStringLiteral("/var/backups/rep"));
    QCommandLineOption healthUrlOpt(QStringLiteral("health-url"),
                                    QStringLiteral("URL base HTTP para mantenimiento y health check (por defecto http://127.0.0.1:8080)."),
                                    QStringLiteral("url"), QStringLiteral("http://127.0.0.1:8080"));
    QCommandLineOption markerOpt(QStringLiteral("maintenance-marker"),
                                 QStringLiteral("Ruta del marcador persistente de mantenimiento."),
                                 QStringLiteral("ruta"), QStringLiteral("/run/rep/maintenance.json"));
    QCommandLineOption tokenOpt(QStringLiteral("maintenance-token"),
                                QStringLiteral("Ruta del token local efímero de mantenimiento."),
                                QStringLiteral("ruta"), QStringLiteral("/run/rep/maintenance.token"));
    QCommandLineOption drainTimeoutOpt(QStringLiteral("drain-timeout-ms"),
                                       QStringLiteral("Tiempo máximo de espera para drenar peticiones activas (ms)."),
                                       QStringLiteral("ms"), QStringLiteral("15000"));
    QCommandLineOption noServiceCtrlOpt(QStringLiteral("no-service-control"),
                                        QStringLiteral("No invocar systemd ni backup delegado vía sudo (pruebas o control manual)."));
    QCommandLineOption skipTestsOpt(QStringLiteral("skip-tests"),
                                    QStringLiteral("Omitir ejecución de pruebas durante build (solo mantenimiento)."));
    QCommandLineOption candidateOpt(QStringLiteral("candidate"),
                                    QStringLiteral("Ruta del nuevo binario para comando self-update."),
                                    QStringLiteral("ruta"));
    QCommandLineOption targetBinOpt(QStringLiteral("target"),
                                    QStringLiteral("Ruta del binario instalado a actualizar en self-update."),
                                    QStringLiteral("ruta"));
    QCommandLineOption shaOpt(QStringLiteral("sha256"),
                              QStringLiteral("Hash SHA-256 esperado para self-update."),
                              QStringLiteral("hash"));

    parser.addOption(configOpt);
    parser.addOption(jsonOpt);
    parser.addOption(saveConfigOpt);
    parser.addOption(currentLinkOpt);
    parser.addOption(dbPathOpt);
    parser.addOption(backupDirOpt);
    parser.addOption(healthUrlOpt);
    parser.addOption(markerOpt);
    parser.addOption(tokenOpt);
    parser.addOption(drainTimeoutOpt);
    parser.addOption(noServiceCtrlOpt);
    parser.addOption(skipTestsOpt);
    parser.addOption(candidateOpt);
    parser.addOption(targetBinOpt);
    parser.addOption(shaOpt);
    parser.addPositionalArgument(QStringLiteral("comando"),
                                 QStringLiteral("check (defecto) | verify | prepare | apply | rollback | self-update | maintenance-off | status | history | info"),
                                 QStringLiteral("[comando]"));
    parser.process(app);

    const QStringList pos = parser.positionalArguments();
    const QString command = pos.isEmpty() ? QStringLiteral("check") : pos.first().trimmed().toLower();

    RepUpdater::UpdateConfig cfg = RepUpdater::UpdateConfig::load(parser.value(configOpt));

    if (parser.isSet(saveConfigOpt)) {
        QString err;
        if (!RepUpdater::UpdateConfig::save(cfg, &err)) {
            std::cerr << "Error guardando update.conf: " << err.toStdString() << "\n";
            return 2;
        }
        std::cout << "Configuración guardada en: " << cfg.configFilePath.toStdString() << "\n";
        return 0;
    }

    if (command == QLatin1String("info")) {
        printInfo(cfg);
        return 0;
    }

    RepLauncher::LogManager logger;
    if (cfg.loggingEnabled)
        logger.configure(cfg.logDir, cfg.maxLogBytes, cfg.logRetention);

    const QString currentLink = parser.isSet(currentLinkOpt)
                                    ? parser.value(currentLinkOpt)
                                    : QDir(QFileInfo(cfg.versionsDir).absolutePath()).filePath(QStringLiteral("current"));

    if (command == QLatin1String("status")) {
        RepUpdater::UpdateManager mgr(cfg, &logger);
        RepUpdater::UpdateTransactionRecord inter;
        if (mgr.hasInterruptedTransaction(&inter))
            std::cout << "[AVISO] Existe una transacción interrumpida sin finalizar:\n";
        if (QFileInfo::exists(parser.value(markerOpt)))
            std::cout << "[AVISO] Marcador de mantenimiento activo: " << parser.value(markerOpt).toStdString() << "\n";
        printRecord(mgr.readLastState());
        return 0;
    }

    if (command == QLatin1String("maintenance-off")) {
        RepUpdater::UpdateManager mgr(cfg, &logger);
        QString detail;
        const bool ok = mgr.exitMaintenanceRecovery(
            parser.value(markerOpt),
            QUrl(parser.value(healthUrlOpt)),
            parser.value(tokenOpt),
            &detail);
        if (!ok) {
            std::cerr << "Error desactivando mantenimiento: " << detail.toStdString() << "\n";
            return 1;
        }
        std::cout << "Modo mantenimiento desactivado y marcador retirado.\n";
        return 0;
    }

    if (command == QLatin1String("history")) {
        RepUpdater::UpdateManager mgr(cfg, &logger);
        const auto hist = mgr.readHistory();
        if (hist.isEmpty()) {
            std::cout << "Sin transacciones registradas en " << mgr.historyFilePath().toStdString() << "\n";
            return 0;
        }
        for (const auto &r : hist) {
            std::cout << r.transactionId.toStdString() << " | "
                      << RepUpdater::updateStateToString(r.state).toStdString() << " | "
                      << r.startedAtUtc.toStdString() << " | "
                      << r.activatedReleaseId.toStdString() << "\n";
        }
        return 0;
    }

    if (command == QLatin1String("prepare") || command == QLatin1String("apply")) {
        RepUpdater::UpdateManager mgr(cfg, &logger);
        RepUpdater::UpdateRunOptions opts;
        opts.activate = (command == QLatin1String("apply"));
        opts.currentLinkPath = currentLink;
        opts.sqliteDbPath = parser.value(dbPathOpt);
        opts.backupDir = parser.value(backupDirOpt);
        opts.runBackendTests = !parser.isSet(skipTestsOpt);
        opts.runClientTests = !parser.isSet(skipTestsOpt);
        opts.drainTimeoutMs = qBound(500, parser.value(drainTimeoutOpt).toInt(), 120000);
        opts.updaterTargetBinaryPath = QStringLiteral("/opt/rep/updater/rep-updater");

        if (opts.activate) {
            opts.healthCheckBaseUrl = QUrl(parser.value(healthUrlOpt));
            opts.maintenanceMarkerPath = parser.value(markerOpt);
            opts.maintenanceTokenPath = parser.value(tokenOpt);

            const bool useSystemd = !parser.isSet(noServiceCtrlOpt) &&
                                    QFileInfo::exists(QStringLiteral("/etc/rep/launcher.conf"));
            if (useSystemd) {
                opts.backendRunning = isSystemdServiceActive();
                opts.backupCommandHook = [](QString *bakPathOut, QString *errOut) -> bool {
                    QString out;
                    const bool ok = runCommandSync(
                        QStringLiteral("/usr/bin/sudo"),
                        {QStringLiteral("-n"), QStringLiteral("-u"), QStringLiteral("rep"),
                         QStringLiteral("/opt/rep/current/bin/rep-launcher"),
                         QStringLiteral("--mode"), QStringLiteral("server"),
                         QStringLiteral("--config"), QStringLiteral("/etc/rep/launcher.conf"),
                         QStringLiteral("backup")},
                        60000, &out, errOut);
                    if (ok && bakPathOut)
                        *bakPathOut = out;
                    return ok;
                };
                opts.stopServiceHook = [](const QString &, QString *errOut) -> bool {
                    return runCommandSync(
                        QStringLiteral("/usr/bin/sudo"),
                        {QStringLiteral("-n"), QStringLiteral("/usr/bin/systemctl"),
                         QStringLiteral("stop"), QStringLiteral("rep-server-launcher.service")},
                        30000, nullptr, errOut);
                };
                opts.startServiceHook = [](const QString &, QString *errOut) -> bool {
                    return runCommandSync(
                        QStringLiteral("/usr/bin/sudo"),
                        {QStringLiteral("-n"), QStringLiteral("/usr/bin/systemctl"),
                         QStringLiteral("start"), QStringLiteral("rep-server-launcher.service")},
                        30000, nullptr, errOut);
                };
            }
        }

        const auto rec = mgr.runUpdate(opts);
        printRecord(rec);
        return (rec.state == RepUpdater::UpdateState::Success ||
                rec.state == RepUpdater::UpdateState::NoUpdates)
                   ? 0
                   : 1;
    }

    if (command == QLatin1String("rollback")) {
        RepUpdater::UpdateManager mgr(cfg, &logger);
        const QUrl hUrl(parser.value(healthUrlOpt));
        const bool useSystemd = !parser.isSet(noServiceCtrlOpt) &&
                                QFileInfo::exists(QStringLiteral("/etc/rep/launcher.conf"));
        std::function<bool(const QString &, QString *)> restartHook;
        if (useSystemd) {
            restartHook = [](const QString &, QString *errOut) -> bool {
                return runCommandSync(
                    QStringLiteral("/usr/bin/sudo"),
                    {QStringLiteral("-n"), QStringLiteral("/usr/bin/systemctl"),
                     QStringLiteral("restart"), QStringLiteral("rep-server-launcher.service")},
                    30000, nullptr, errOut);
            };
        }
        const auto rec = mgr.performManualRollback(
            currentLink, restartHook, hUrl, parser.value(markerOpt), parser.value(tokenOpt));
        printRecord(rec);
        return rec.rollbackPerformed ? 0 : 1;
    }

    if (command == QLatin1String("self-update")) {
        RepUpdater::SelfUpdateRequest sreq;
        sreq.candidateBinaryPath = parser.value(candidateOpt);
        sreq.targetBinaryPath = parser.value(targetBinOpt);
        sreq.expectedSha256 = parser.value(shaOpt);
        sreq.componentName = QFileInfo(sreq.targetBinaryPath).fileName();
        RepUpdater::SelfUpdateManager smgr(&logger);
        const auto sres = smgr.applySelfUpdate(sreq);
        if (!sres.ok) {
            std::cerr << "Error en self-update: " << sres.errorMessage.toStdString() << "\n";
            return 1;
        }
        std::cout << "Self-update de " << sreq.componentName.toStdString()
                  << " completado (sha256=" << sres.activatedSha256.left(16).toStdString() << "...)\n";
        return 0;
    }

    if (command != QLatin1String("check") && command != QLatin1String("verify")) {
        std::cerr << "Error: comando desconocido '" << command.toStdString()
                  << "'. Use: check, verify, prepare, apply, rollback, self-update, maintenance-off, status, history o info.\n";
        return 2;
    }

    RepUpdater::GitManager git(&logger);
    QList<RepUpdater::GitCheckResult> results;
    bool anyUpdate = false;
    for (const auto &repo : cfg.repositories) {
        const auto res = (command == QLatin1String("verify"))
                             ? git.verifyRepository(repo)
                             : git.checkForUpdates(repo, cfg.fetchTimeoutSec * 1000, cfg.verifyCommitSignatures);
        if (res.status == RepUpdater::GitStatus::UpdateAvailable)
            anyUpdate = true;
        results.append(res);
    }

    const RepUpdater::ChangeImpact impact = RepUpdater::ChangeAnalyzer::analyze(cfg.topology, results);

    if (parser.isSet(jsonOpt)) {
        QJsonArray reposArr;
        for (const auto &r : results) {
            QJsonArray filesArr;
            for (const auto &f : r.changedFiles) {
                QJsonObject fo;
                fo.insert(QStringLiteral("status"), f.statusCode);
                fo.insert(QStringLiteral("path"), f.path);
                if (!f.oldPath.isEmpty())
                    fo.insert(QStringLiteral("oldPath"), f.oldPath);
                filesArr.append(fo);
            }
            QJsonObject ro;
            ro.insert(QStringLiteral("name"), r.repoName);
            ro.insert(QStringLiteral("path"), r.repoPath);
            ro.insert(QStringLiteral("status"), RepUpdater::gitStatusToString(r.status));
            ro.insert(QStringLiteral("branch"), r.currentBranch);
            ro.insert(QStringLiteral("localCommit"), r.localCommit);
            ro.insert(QStringLiteral("remoteCommit"), r.remoteCommit);
            ro.insert(QStringLiteral("fastForwardPossible"), r.fastForwardPossible);
            ro.insert(QStringLiteral("changedFiles"), filesArr);
            ro.insert(QStringLiteral("message"), r.message);
            reposArr.append(ro);
        }
        QJsonObject impactObj;
        impactObj.insert(QStringLiteral("rebuildBackend"), impact.rebuildBackend);
        impactObj.insert(QStringLiteral("rebuildDesktopClient"), impact.rebuildDesktopClient);
        impactObj.insert(QStringLiteral("selfUpdateLauncher"), impact.selfUpdateLauncher);
        impactObj.insert(QStringLiteral("selfUpdateUpdater"), impact.selfUpdateUpdater);
        impactObj.insert(QStringLiteral("runMigrations"), impact.runMigrations);
        impactObj.insert(QStringLiteral("sharedContractChanged"), impact.sharedContractChanged);
        impactObj.insert(QStringLiteral("mobileChanged"), impact.mobileChanged);
        impactObj.insert(QStringLiteral("docsOnly"), impact.docsOnly);
        impactObj.insert(QStringLiteral("summary"), impact.summary());

        QJsonObject root;
        root.insert(QStringLiteral("topology"), RepUpdater::topologyToString(cfg.topology));
        root.insert(QStringLiteral("updateAvailable"), anyUpdate);
        root.insert(QStringLiteral("repositories"), reposArr);
        root.insert(QStringLiteral("impact"), impactObj);
        std::cout << QJsonDocument(root).toJson(QJsonDocument::Indented).toStdString();
    } else {
        for (const auto &r : results) {
            std::cout << "[" << r.repoName.toStdString() << "] "
                      << RepUpdater::gitStatusToString(r.status).toStdString()
                      << " — " << r.message.toStdString() << "\n";
        }
        if (anyUpdate)
            std::cout << "Impacto: " << impact.summary().toStdString() << "\n";
    }

    return mapStatusToExitCode(results, anyUpdate);
}
