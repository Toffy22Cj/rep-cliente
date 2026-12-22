#include "ChangeAnalyzer.h"
#include "GitManager.h"
#include "LogManager.h"
#include "UpdateConfig.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <iostream>

namespace {

void printInfo(const RepUpdater::UpdateConfig &cfg)
{
    std::cout << "REP Updater v" << QCoreApplication::applicationVersion().toStdString() << " (Fase 1: GitManager)\n"
              << "  Config             : " << cfg.configFilePath.toStdString() << "\n"
              << "  Topología          : " << RepUpdater::topologyToString(cfg.topology).toStdString() << "\n"
              << "  Remoto / Rama      : " << cfg.defaultRemote.toStdString() << " / " << cfg.defaultBranch.toStdString() << "\n"
              << "  Fetch timeout      : " << cfg.fetchTimeoutSec << " s\n"
              << "  Verificar firmas   : " << (cfg.verifyCommitSignatures ? "true" : "false") << "\n"
              << "  Activación auto    : " << (cfg.automaticActivation ? "true" : "false") << "\n"
              << "  Build max_jobs     : " << cfg.maxJobs << "\n"
              << "  Build móvil auto   : " << (cfg.buildMobile ? "true" : "false") << "\n"
              << "  Repositorios       :\n";
    for (const auto &r : cfg.repositories) {
        std::cout << "    - [" << r.name.toStdString() << "] " << r.localPath.toStdString()
                  << " (" << r.remoteName.toStdString() << "/" << r.branch.toStdString()
                  << (r.expectedRemoteUrl.isEmpty() ? "" : ", esperado=" + r.expectedRemoteUrl.toStdString())
                  << ")\n";
    }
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
        QStringLiteral("REP Update System — verificación, análisis y gestión de actualizaciones basadas en Git puro."));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption configOpt({QStringLiteral("c"), QStringLiteral("config")},
                                 QStringLiteral("Ruta del archivo update.conf."),
                                 QStringLiteral("archivo"));
    QCommandLineOption jsonOpt(QStringLiteral("json"),
                               QStringLiteral("Emitir resultado estructurado en formato JSON."));
    QCommandLineOption saveConfigOpt(QStringLiteral("save-config"),
                                     QStringLiteral("Guardar configuración efectiva en update.conf (sin secretos) y salir."));

    parser.addOption(configOpt);
    parser.addOption(jsonOpt);
    parser.addOption(saveConfigOpt);
    parser.addPositionalArgument(QStringLiteral("comando"),
                                 QStringLiteral("check (por defecto) | verify | info"),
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
    RepUpdater::GitManager git(&logger);

    if (command != QLatin1String("check") && command != QLatin1String("verify")) {
        std::cerr << "Error: comando desconocido '" << command.toStdString()
                  << "'. Use: check, verify o info.\n";
        return 2;
    }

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
