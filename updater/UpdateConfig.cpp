#include "UpdateConfig.h"
#include "ConfigManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace RepUpdater {

namespace {

bool isRootUser()
{
#ifdef Q_OS_UNIX
    return ::geteuid() == 0;
#else
    return false;
#endif
}

QString resolvePath(const QString &raw, const QString &anchor)
{
    const QString t = raw.trimmed();
    if (t.isEmpty())
        return {};
    if (QDir::isAbsolutePath(t))
        return QDir::cleanPath(t);
    const QString base = anchor.isEmpty() ? QCoreApplication::applicationDirPath() : anchor;
    return QDir::cleanPath(QDir(base).filePath(t));
}

int recommendedBuildJobs()
{
    const auto hw = RepLauncher::HardwareProfile::detect();
    // En Intel Celeron N4500 (tier=low, 2 hilos / 8 GB) limitamos a 2 jobs conservadores
    if (hw.tier == QLatin1String("low"))
        return 2;
    if (hw.tier == QLatin1String("medium"))
        return qBound(2, hw.logicalCores / 2, 4);
    return qBound(2, hw.logicalCores / 2, 6);
}

} // namespace

QString topologyToString(RepoTopology topology)
{
    return topology == RepoTopology::Monorepo ? QStringLiteral("monorepo") : QStringLiteral("multirepo");
}

bool parseTopology(const QString &text, RepoTopology *out)
{
    const QString low = text.trimmed().toLower();
    if (low == QLatin1String("multirepo") || low == QLatin1String("multi-repo")) {
        if (out)
            *out = RepoTopology::MultiRepo;
        return true;
    }
    if (low == QLatin1String("monorepo") || low == QLatin1String("mono-repo")) {
        if (out)
            *out = RepoTopology::Monorepo;
        return true;
    }
    return false;
}

bool UpdateConfig::isSafeAbsolutePath(const QString &path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty() || !QDir::isAbsolutePath(trimmed))
        return false;
    if (trimmed.contains(QChar('\0')))
        return false;
    // Rechazar explícitamente segmentos ".." en la cadena original para prevenir path traversal
    const QStringList parts = trimmed.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &seg : parts) {
        if (seg == QLatin1String(".."))
            return false;
    }
    return true;
}

QString UpdateConfig::normalizeRemoteUrl(const QString &url)
{
    QString s = url.trimmed();
    while (s.endsWith(QLatin1Char('/')))
        s.chop(1);
    if (s.endsWith(QStringLiteral(".git"), Qt::CaseInsensitive))
        s.chop(4);
    return s;
}

QString UpdateConfig::defaultConfigPath()
{
    const QString envSys = qEnvironmentVariable("REP_SYSTEM_UPDATE_CONFIG").trimmed();
    const QString sysPath = envSys.isEmpty() ? QStringLiteral("/etc/rep/update.conf") : envSys;
    const QFileInfo sysInfo(sysPath);
    if ((sysInfo.exists() && sysInfo.isReadable()) || isRootUser())
        return sysPath;

    const QString cfgBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString fallback = QDir::home().filePath(QStringLiteral(".config"));
    return QDir(cfgBase.isEmpty() ? fallback : cfgBase).filePath(QStringLiteral("REP/update.conf"));
}

UpdateConfig UpdateConfig::load(const QString &configOverridePath, const QString &anchorDirOverride)
{
    const QString appDir = anchorDirOverride.isEmpty()
                               ? QCoreApplication::applicationDirPath()
                               : QDir::cleanPath(anchorDirOverride);

    UpdateConfig cfg;
    cfg.maxJobs = recommendedBuildJobs();
    cfg.automaticActivation = false;
    cfg.buildMobile = false;

    const QString envCfg = qEnvironmentVariable("REP_UPDATE_CONFIG").trimmed();
    const QString rawCfg = !configOverridePath.isEmpty()
                               ? configOverridePath
                               : (!envCfg.isEmpty() ? envCfg : defaultConfigPath());
    cfg.configFilePath = resolvePath(rawCfg, appDir);

    // Defaults por defecto en MultiRepo apuntando a la estructura FHS /opt/rep/source/{backend,cliente}
    RepoTarget defBackend;
    defBackend.name = QStringLiteral("backend");
    defBackend.localPath = QStringLiteral("/opt/rep/source/backend");
    defBackend.expectedRemoteUrl = QStringLiteral("git@github.com:Toffy22Cj/REP.git");
    defBackend.remoteName = cfg.defaultRemote;
    defBackend.branch = cfg.defaultBranch;

    RepoTarget defCliente;
    defCliente.name = QStringLiteral("cliente");
    defCliente.localPath = QStringLiteral("/opt/rep/source/cliente");
    defCliente.expectedRemoteUrl = QStringLiteral("git@github.com:Toffy22Cj/rep-cliente.git");
    defCliente.remoteName = cfg.defaultRemote;
    defCliente.branch = cfg.defaultBranch;

    if (QFileInfo::exists(cfg.configFilePath)) {
        QSettings ini(cfg.configFilePath, QSettings::IniFormat);
        const QString anchor = QFileInfo(cfg.configFilePath).absolutePath();

        // [git]
        RepoTopology parsedTopo = cfg.topology;
        if (ini.contains(QStringLiteral("git/topology")) &&
            parseTopology(ini.value(QStringLiteral("git/topology")).toString(), &parsedTopo)) {
            cfg.topology = parsedTopo;
        } else if (ini.contains(QStringLiteral("git/repository")) &&
                   !ini.contains(QStringLiteral("git/backend_repository")) &&
                   !ini.contains(QStringLiteral("git/client_repository"))) {
            // Compatibilidad directa con el archivo conceptual de la Sección 15
            cfg.topology = RepoTopology::Monorepo;
        }

        cfg.defaultRemote = ini.value(QStringLiteral("git/remote"), cfg.defaultRemote).toString().trimmed();
        if (cfg.defaultRemote.isEmpty())
            cfg.defaultRemote = QStringLiteral("origin");

        cfg.defaultBranch = ini.value(QStringLiteral("git/branch"), cfg.defaultBranch).toString().trimmed();
        if (cfg.defaultBranch.isEmpty())
            cfg.defaultBranch = QStringLiteral("main");

        cfg.fetchTimeoutSec = qBound(5, ini.value(QStringLiteral("git/fetch_timeout"), cfg.fetchTimeoutSec).toInt(), 600);
        cfg.verifyCommitSignatures = ini.value(QStringLiteral("git/verify_signatures"), cfg.verifyCommitSignatures).toBool();

        if (cfg.topology == RepoTopology::Monorepo) {
            RepoTarget mono;
            mono.name = QStringLiteral("monorepo");
            mono.localPath = resolvePath(
                ini.value(QStringLiteral("git/repository"), QStringLiteral("/opt/rep/source")).toString(), anchor);
            mono.expectedRemoteUrl = ini.value(QStringLiteral("git/expected_remote_url"), QString()).toString().trimmed();
            mono.remoteName = cfg.defaultRemote;
            mono.branch = cfg.defaultBranch;
            cfg.repositories = {mono};
        } else {
            defBackend.remoteName = cfg.defaultRemote;
            defBackend.branch = cfg.defaultBranch;
            defCliente.remoteName = cfg.defaultRemote;
            defCliente.branch = cfg.defaultBranch;

            const QString bPath = ini.value(QStringLiteral("git/backend_repository"), defBackend.localPath).toString();
            const QString cPath = ini.value(QStringLiteral("git/client_repository"), defCliente.localPath).toString();
            defBackend.localPath = resolvePath(bPath, anchor);
            defCliente.localPath = resolvePath(cPath, anchor);
            defBackend.expectedRemoteUrl = ini.value(QStringLiteral("git/backend_remote_url"), defBackend.expectedRemoteUrl).toString().trimmed();
            defCliente.expectedRemoteUrl = ini.value(QStringLiteral("git/client_remote_url"), defCliente.expectedRemoteUrl).toString().trimmed();
            cfg.repositories = {defBackend, defCliente};
        }

        // [update]
        cfg.enabled = ini.value(QStringLiteral("update/enabled"), cfg.enabled).toBool();
        cfg.checkOnStart = ini.value(QStringLiteral("update/check_on_start"), cfg.checkOnStart).toBool();
        cfg.allowOffline = ini.value(QStringLiteral("update/allow_offline"), cfg.allowOffline).toBool();
        cfg.automaticBuild = ini.value(QStringLiteral("update/automatic_build"), cfg.automaticBuild).toBool();
        cfg.automaticActivation = ini.value(QStringLiteral("update/automatic_activation"), cfg.automaticActivation).toBool();

        // [build]
        cfg.maxJobs = qBound(1, ini.value(QStringLiteral("build/max_jobs"), cfg.maxJobs).toInt(), 16);
        cfg.buildBackend = ini.value(QStringLiteral("build/build_backend"), cfg.buildBackend).toBool();
        cfg.buildDesktop = ini.value(QStringLiteral("build/build_desktop"), cfg.buildDesktop).toBool();
        cfg.buildLauncher = ini.value(QStringLiteral("build/build_launcher"), cfg.buildLauncher).toBool();
        cfg.buildUpdater = ini.value(QStringLiteral("build/build_updater"), cfg.buildUpdater).toBool();
        // Por principio arquitectónico, la compilación móvil automática permanece deshabilitada
        cfg.buildMobile = false;

        // [release]
        cfg.keepPreviousVersions = qBound(1, ini.value(QStringLiteral("release/keep_previous_versions"), cfg.keepPreviousVersions).toInt(), 10);
        cfg.rollbackEnabled = ini.value(QStringLiteral("release/rollback_enabled"), cfg.rollbackEnabled).toBool();
        cfg.healthCheckTimeoutSec = qBound(5, ini.value(QStringLiteral("release/health_check_timeout"), cfg.healthCheckTimeoutSec).toInt(), 300);

        // [backup]
        cfg.backupRequiredBeforeMigration = ini.value(QStringLiteral("backup/required_before_migration"), cfg.backupRequiredBeforeMigration).toBool();
        cfg.verifyIntegrity = ini.value(QStringLiteral("backup/verify_integrity"), cfg.verifyIntegrity).toBool();

        // [paths]
        cfg.versionsDir = resolvePath(ini.value(QStringLiteral("paths/versions_dir"), cfg.versionsDir).toString(), anchor);
        cfg.stagingDir = resolvePath(ini.value(QStringLiteral("paths/staging_dir"), cfg.stagingDir).toString(), anchor);
        cfg.stateDir = resolvePath(ini.value(QStringLiteral("paths/state_dir"), cfg.stateDir).toString(), anchor);
        cfg.logDir = resolvePath(ini.value(QStringLiteral("paths/log_dir"), cfg.logDir).toString(), anchor);

        // [logging]
        cfg.loggingEnabled = ini.value(QStringLiteral("logging/enabled"), cfg.loggingEnabled).toBool();
        const int maxMb = qBound(1, ini.value(QStringLiteral("logging/max_size_mb"), int(cfg.maxLogBytes / (1024 * 1024))).toInt(), 100);
        cfg.maxLogBytes = qint64(maxMb) * 1024 * 1024;
        cfg.logRetention = qBound(1, ini.value(QStringLiteral("logging/retention"), cfg.logRetention).toInt(), 20);
    } else {
        cfg.repositories = {defBackend, defCliente};
    }

    return cfg;
}

bool UpdateConfig::save(const UpdateConfig &cfg, QString *errorOut)
{
    if (!isSafeAbsolutePath(cfg.configFilePath)) {
        if (errorOut)
            *errorOut = QStringLiteral("Ruta de configuración insegura o no absoluta: %1").arg(cfg.configFilePath);
        return false;
    }

    const QFileInfo fi(cfg.configFilePath);
    QDir parent(fi.absolutePath());
    if (!parent.exists() && !parent.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear el directorio de configuración: %1").arg(fi.absolutePath());
        return false;
    }
    RepLauncher::ConfigManager::hardenDirPermissions(fi.absolutePath());

    QSaveFile file(cfg.configFilePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo abrir %1 para escritura: %2").arg(cfg.configFilePath, file.errorString());
        return false;
    }

    const auto boolStr = [](bool v) { return v ? QStringLiteral("true") : QStringLiteral("false"); };

    QString out;
    out += QStringLiteral("# Configuración de REP Update System (sin credenciales ni tokens)\n");
    out += QStringLiteral("[git]\n");
    out += QStringLiteral("topology=%1\n").arg(topologyToString(cfg.topology));
    out += QStringLiteral("remote=%1\n").arg(cfg.defaultRemote);
    out += QStringLiteral("branch=%1\n").arg(cfg.defaultBranch);
    out += QStringLiteral("fetch_timeout=%1\n").arg(cfg.fetchTimeoutSec);
    out += QStringLiteral("verify_signatures=%1\n").arg(boolStr(cfg.verifyCommitSignatures));

    if (cfg.topology == RepoTopology::Monorepo && !cfg.repositories.isEmpty()) {
        out += QStringLiteral("repository=%1\n").arg(cfg.repositories.first().localPath);
        if (!cfg.repositories.first().expectedRemoteUrl.isEmpty())
            out += QStringLiteral("expected_remote_url=%1\n").arg(cfg.repositories.first().expectedRemoteUrl);
    } else {
        for (const RepoTarget &r : cfg.repositories) {
            if (r.name == QLatin1String("backend")) {
                out += QStringLiteral("backend_repository=%1\n").arg(r.localPath);
                if (!r.expectedRemoteUrl.isEmpty())
                    out += QStringLiteral("backend_remote_url=%1\n").arg(r.expectedRemoteUrl);
            } else if (r.name == QLatin1String("cliente")) {
                out += QStringLiteral("client_repository=%1\n").arg(r.localPath);
                if (!r.expectedRemoteUrl.isEmpty())
                    out += QStringLiteral("client_remote_url=%1\n").arg(r.expectedRemoteUrl);
            }
        }
    }

    out += QStringLiteral("\n[update]\n");
    out += QStringLiteral("enabled=%1\n").arg(boolStr(cfg.enabled));
    out += QStringLiteral("check_on_start=%1\n").arg(boolStr(cfg.checkOnStart));
    out += QStringLiteral("allow_offline=%1\n").arg(boolStr(cfg.allowOffline));
    out += QStringLiteral("automatic_build=%1\n").arg(boolStr(cfg.automaticBuild));
    out += QStringLiteral("automatic_activation=%1\n").arg(boolStr(cfg.automaticActivation));

    out += QStringLiteral("\n[build]\n");
    out += QStringLiteral("max_jobs=%1\n").arg(cfg.maxJobs);
    out += QStringLiteral("build_backend=%1\n").arg(boolStr(cfg.buildBackend));
    out += QStringLiteral("build_desktop=%1\n").arg(boolStr(cfg.buildDesktop));
    out += QStringLiteral("build_launcher=%1\n").arg(boolStr(cfg.buildLauncher));
    out += QStringLiteral("build_updater=%1\n").arg(boolStr(cfg.buildUpdater));
    out += QStringLiteral("build_mobile=false\n");

    out += QStringLiteral("\n[release]\n");
    out += QStringLiteral("keep_previous_versions=%1\n").arg(cfg.keepPreviousVersions);
    out += QStringLiteral("rollback_enabled=%1\n").arg(boolStr(cfg.rollbackEnabled));
    out += QStringLiteral("health_check_timeout=%1\n").arg(cfg.healthCheckTimeoutSec);

    out += QStringLiteral("\n[backup]\n");
    out += QStringLiteral("required_before_migration=%1\n").arg(boolStr(cfg.backupRequiredBeforeMigration));
    out += QStringLiteral("verify_integrity=%1\n").arg(boolStr(cfg.verifyIntegrity));

    out += QStringLiteral("\n[paths]\n");
    out += QStringLiteral("versions_dir=%1\n").arg(cfg.versionsDir);
    out += QStringLiteral("staging_dir=%1\n").arg(cfg.stagingDir);
    out += QStringLiteral("state_dir=%1\n").arg(cfg.stateDir);
    out += QStringLiteral("log_dir=%1\n").arg(cfg.logDir);

    out += QStringLiteral("\n[logging]\n");
    out += QStringLiteral("enabled=%1\n").arg(boolStr(cfg.loggingEnabled));
    out += QStringLiteral("max_size_mb=%1\n").arg(qMax<qint64>(1, cfg.maxLogBytes / (1024 * 1024)));
    out += QStringLiteral("retention=%1\n").arg(cfg.logRetention);

    if (file.write(out.toUtf8()) < 0 || !file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("Error guardando update.conf: %1").arg(file.errorString());
        return false;
    }

    RepLauncher::ConfigManager::hardenFilePermissions(cfg.configFilePath);
    return true;
}

} // namespace RepUpdater
