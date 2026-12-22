#include "ConfigManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepLauncher {

namespace {

bool isExecutableFile(const QString &path)
{
    if (path.isEmpty())
        return false;
    const QFileInfo fi(path);
    return fi.exists() && fi.isFile() && fi.isExecutable();
}

bool isValidStaticDir(const QString &path)
{
    if (path.isEmpty())
        return false;
    const QDir d(path);
    return d.exists() && QFileInfo::exists(d.filePath(QStringLiteral("admin/index.html")));
}

QString readProcCpuModel()
{
    QFile f(QStringLiteral("/proc/cpuinfo"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    // En /proc el tamaño reportado es 0: debemos leer con readAll(), nunca comprobar atEnd() antes de leer.
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (const QByteArray &line : lines) {
        if (line.startsWith("model name")) {
            const int idx = line.indexOf(':');
            if (idx >= 0)
                return QString::fromUtf8(line.mid(idx + 1)).trimmed();
        }
    }
    return {};
}

quint64 readProcTotalRamMb()
{
    QFile f(QStringLiteral("/proc/meminfo"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return 4096;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (const QByteArray &line : lines) {
        if (line.startsWith("MemTotal:")) {
            const QList<QByteArray> parts = line.simplified().split(' ');
            if (parts.size() >= 2) {
                bool ok = false;
                const quint64 kb = parts.at(1).toULongLong(&ok);
                if (ok && kb > 0)
                    return kb / 1024;
            }
        }
    }
    return 4096;
}

bool isCurrentUserRoot()
{
#ifdef Q_OS_UNIX
    return ::geteuid() == 0;
#else
    return false;
#endif
}

bool isRunningAsRootOrSystemService()
{
#ifdef Q_OS_UNIX
    return isCurrentUserRoot() || !qEnvironmentVariableIsEmpty("INVOCATION_ID");
#else
    return false;
#endif
}

QString firstExistingDirOrPath(const QStringList &candidates, bool (*predicate)(const QString &))
{
    for (const QString &c : candidates) {
        const QString clean = QDir::cleanPath(c);
        if (predicate(clean))
            return QFileInfo(clean).absoluteFilePath();
    }
    return {};
}

} // namespace

QString modeToString(LauncherMode mode)
{
    return mode == LauncherMode::Server ? QStringLiteral("server") : QStringLiteral("desktop");
}

bool parseMode(const QString &text, LauncherMode *out)
{
    const QString low = text.trimmed().toLower();
    if (low == QLatin1String("desktop") || low == QLatin1String("escritorio")) {
        if (out)
            *out = LauncherMode::Desktop;
        return true;
    }
    if (low == QLatin1String("server") || low == QLatin1String("servidor")) {
        if (out)
            *out = LauncherMode::Server;
        return true;
    }
    return false;
}

HardwareProfile HardwareProfile::detect()
{
    const int cores = qMax(1, QThread::idealThreadCount());
    const quint64 ramMb = readProcTotalRamMb();
    const QString model = readProcCpuModel();
    return fromSpecs(cores, ramMb, model);
}

HardwareProfile HardwareProfile::fromSpecs(int logicalCores, quint64 totalRamMb, const QString &cpuModel)
{
    HardwareProfile p;
    p.logicalCores = qMax(1, logicalCores);
    p.totalRamMb = qMax<quint64>(512, totalRamMb);
    p.cpuModel = cpuModel.trimmed();

    // Clasificación adaptativa pensada para Celeron N4500 (2C / 8 GB) y equipos superiores
    if (p.logicalCores <= 2 || p.totalRamMb <= 8192) {
        p.tier = QStringLiteral("low");
        p.recommendedHealthIntervalMs = 250;
        p.recommendedStartupTimeoutMs = 15000;
        p.recommendedShutdownTimeoutMs = 8000;
        p.recommendedTokioWorkers = qBound(2, p.logicalCores, 2);
        p.recommendedMaxLogMb = 5;
        p.recommendedMaxLogFiles = 3;
    } else if (p.logicalCores <= 4 || p.totalRamMb <= 16384) {
        p.tier = QStringLiteral("medium");
        p.recommendedHealthIntervalMs = 200;
        p.recommendedStartupTimeoutMs = 12000;
        p.recommendedShutdownTimeoutMs = 6000;
        p.recommendedTokioWorkers = qBound(2, p.logicalCores, 4);
        p.recommendedMaxLogMb = 8;
        p.recommendedMaxLogFiles = 4;
    } else {
        p.tier = QStringLiteral("high");
        p.recommendedHealthIntervalMs = 150;
        p.recommendedStartupTimeoutMs = 10000;
        p.recommendedShutdownTimeoutMs = 5000;
        p.recommendedTokioWorkers = qBound(2, p.logicalCores, 8);
        p.recommendedMaxLogMb = 10;
        p.recommendedMaxLogFiles = 5;
    }

    return p;
}

QString LauncherConfig::sqliteDbPath() const
{
    return QDir(dataDirPath).filePath(QStringLiteral("datos/rep.db"));
}

QUrl LauncherConfig::localProbeBaseUrl() const
{
    // El monitoreo local siempre consulta 127.0.0.1 para no depender de DNS ni IP LAN
    const QString probeHost = (bindHost == QLatin1String("0.0.0.0") || bindHost == QLatin1String("::") || bindHost.isEmpty())
                                  ? QStringLiteral("127.0.0.1")
                                  : bindHost;
    return QUrl(QStringLiteral("http://%1:%2").arg(probeHost).arg(port));
}

QString LauncherConfig::clientApiUrl() const
{
    return localProbeBaseUrl().toString() + QStringLiteral("/api");
}

QString LauncherConfig::lockFilePath() const
{
    const QString name = (mode == LauncherMode::Server)
                             ? QStringLiteral("server.lock")
                             : QStringLiteral("desktop.lock");
    return QDir(runtimeDirPath).filePath(name);
}

QString LauncherConfig::serverStateFilePath() const
{
    return QDir(runtimeDirPath).filePath(QStringLiteral("server.state"));
}

QString ConfigManager::resolveAbsolutePath(const QString &rawPath, const QString &anchorDir)
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (QDir::isAbsolutePath(trimmed))
        return QDir::cleanPath(trimmed);
    const QString base = anchorDir.isEmpty() ? QCoreApplication::applicationDirPath() : anchorDir;
    return QDir::cleanPath(QDir(base).filePath(trimmed));
}

bool ConfigManager::isValidBindHost(const QString &host)
{
    const QString trimmed = host.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (trimmed.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    QHostAddress addr;
    return addr.setAddress(trimmed);
}

bool ConfigManager::isLoopbackHost(const QString &host)
{
    const QString trimmed = host.trimmed();
    if (trimmed.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0)
        return true;
    QHostAddress addr;
    return addr.setAddress(trimmed) && addr.isLoopback();
}

QString ConfigManager::defaultSystemServerConfigPath()
{
    const QString overrideSys = qEnvironmentVariable("REP_SYSTEM_SERVER_CONFIG").trimmed();
    return overrideSys.isEmpty() ? QStringLiteral("/etc/rep/launcher.conf") : overrideSys;
}

void ConfigManager::hardenDirPermissions(const QString &dirPath)
{
    if (dirPath.isEmpty())
        return;
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);
#else
    QFile::setPermissions(dirPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#endif
}

void ConfigManager::hardenFilePermissions(const QString &filePath)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath))
        return;
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(filePath).constData(), 0600);
#else
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
}

QString ConfigManager::defaultConfigPath(LauncherMode mode)
{
    if (mode == LauncherMode::Server) {
        const QString sysCfg = defaultSystemServerConfigPath();
        const QFileInfo sysInfo(sysCfg);
        // M-6: en Modo Servidor priorizar /etc/rep/launcher.conf siempre que exista y sea legible
        // (funciona tanto bajo systemd como con `sudo -u rep rep-launcher status/stop/backup`).
        if ((sysInfo.exists() && sysInfo.isReadable()) || isCurrentUserRoot())
            return sysCfg;
    }
    const QString cfgBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString fallback = QDir::home().filePath(QStringLiteral(".config"));
    return QDir(cfgBase.isEmpty() ? fallback : cfgBase).filePath(QStringLiteral("REP/launcher.conf"));
}

QString ConfigManager::defaultDataDir(LauncherMode mode)
{
    if (mode == LauncherMode::Server && isRunningAsRootOrSystemService()) {
        const QFileInfo varLib(QStringLiteral("/var/lib/rep"));
        if (varLib.exists() && varLib.isWritable())
            return varLib.absoluteFilePath();
        if (isCurrentUserRoot())
            return QStringLiteral("/var/lib/rep");
    }
    const QString dataBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const QString fallback = QDir::home().filePath(QStringLiteral(".local/share"));
    return QDir(dataBase.isEmpty() ? fallback : dataBase).filePath(QStringLiteral("REP/server"));
}

QString ConfigManager::defaultBackupDir(LauncherMode mode)
{
    if (mode == LauncherMode::Server && isRunningAsRootOrSystemService()) {
        const QFileInfo varBak(QStringLiteral("/var/backups/rep"));
        if (varBak.exists() && varBak.isWritable())
            return varBak.absoluteFilePath();
        if (isCurrentUserRoot())
            return QStringLiteral("/var/backups/rep");
    }
    const QString dataBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const QString fallback = QDir::home().filePath(QStringLiteral(".local/share"));
    return QDir(dataBase.isEmpty() ? fallback : dataBase).filePath(QStringLiteral("REP/backups"));
}

QString ConfigManager::defaultLogDir(LauncherMode mode)
{
    if (mode == LauncherMode::Server && isRunningAsRootOrSystemService()) {
        const QFileInfo varLog(QStringLiteral("/var/log/rep"));
        if (varLog.exists() && varLog.isWritable())
            return varLog.absoluteFilePath();
        if (isCurrentUserRoot())
            return QStringLiteral("/var/log/rep");
    }
    const QString stateBase = qEnvironmentVariable("XDG_STATE_HOME");
    const QString base = stateBase.isEmpty() ? QDir::home().filePath(QStringLiteral(".local/state")) : stateBase;
    return QDir(base).filePath(QStringLiteral("REP/logs"));
}

QString ConfigManager::defaultRuntimeDir(LauncherMode mode)
{
    if (mode == LauncherMode::Server && isRunningAsRootOrSystemService()) {
        const QFileInfo runDir(QStringLiteral("/run/rep"));
        if (runDir.exists() && runDir.isWritable())
            return runDir.absoluteFilePath();
        if (isCurrentUserRoot())
            return QStringLiteral("/run/rep");
    }
    const QString xdgRuntime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!xdgRuntime.isEmpty() && QFileInfo(xdgRuntime).isWritable())
        return QDir(xdgRuntime).filePath(QStringLiteral("rep"));
#ifdef Q_OS_UNIX
    return QDir(QDir::tempPath()).filePath(QStringLiteral("rep-runtime-%1").arg(::getuid()));
#else
    return QDir(QDir::tempPath()).filePath(QStringLiteral("rep-runtime"));
#endif
}

QString ConfigManager::discoverBackendBinary(const QString &appDir)
{
    const QStringList candidates = {
        QStringLiteral("/opt/rep/current/bin/rep-server"),
        QDir(appDir).filePath(QStringLiteral("rep-server")),
        QDir(appDir).filePath(QStringLiteral("../libexec/rep-server")),
        QStringLiteral("/opt/rep/bin/rep-server"),
        QStringLiteral("/usr/local/bin/rep-server"),
        QStringLiteral("/usr/bin/rep-server"),
        // Entorno de desarrollo paralelo: rep-cliente/build -> ../../REP/target/release/rep-server
        QDir(appDir).filePath(QStringLiteral("../../REP/target/release/rep-server")),
        QDir(appDir).filePath(QStringLiteral("../REP/target/release/rep-server")),
        QDir(appDir).filePath(QStringLiteral("../../REP/target/debug/rep-server")),
    };
    return firstExistingDirOrPath(candidates, &isExecutableFile);
}

QString ConfigManager::discoverClientBinary(const QString &appDir)
{
    const QStringList candidates = {
        QStringLiteral("/opt/rep/current/bin/appRep"),
        QDir(appDir).filePath(QStringLiteral("appRep")),
        QDir(appDir).filePath(QStringLiteral("../appRep")),
        QStringLiteral("/opt/rep/bin/appRep"),
        QStringLiteral("/usr/local/bin/appRep"),
        QStringLiteral("/usr/bin/appRep"),
    };
    return firstExistingDirOrPath(candidates, &isExecutableFile);
}

QString ConfigManager::discoverStaticDir(const QString &appDir, const QString &backendBin)
{
    QStringList candidates = {
        QStringLiteral("/opt/rep/current/share/rep-server/static"),
        QDir(appDir).filePath(QStringLiteral("../share/rep-server/static")),
        QDir(appDir).filePath(QStringLiteral("static")),
        QStringLiteral("/opt/rep/share/rep-server/static"),
        QStringLiteral("/usr/local/share/rep-server/static"),
        QStringLiteral("/usr/share/rep-server/static"),
    };
    if (!backendBin.isEmpty()) {
        const QString backendDir = QFileInfo(backendBin).absolutePath();
        candidates.prepend(QDir(backendDir).filePath(QStringLiteral("../../static")));
        candidates.prepend(QDir(backendDir).filePath(QStringLiteral("../share/rep-server/static")));
        candidates.prepend(QDir(backendDir).filePath(QStringLiteral("static")));
    }
    candidates.append(QDir(appDir).filePath(QStringLiteral("../../REP/static")));
    return firstExistingDirOrPath(candidates, &isValidStaticDir);
}

LauncherConfig ConfigManager::load(LauncherMode mode,
                                   const QString &configOverridePath,
                                   const QString &appDirOverride,
                                   const HardwareProfile *hardwareOverride)
{
    const QString appDir = appDirOverride.isEmpty()
                               ? QCoreApplication::applicationDirPath()
                               : QDir::cleanPath(appDirOverride);

    LauncherConfig cfg;
    cfg.mode = mode;
    cfg.hardware = hardwareOverride ? *hardwareOverride : HardwareProfile::detect();

    // Valores por defecto adaptados al modo y al hardware del PC anfitrión
    cfg.bindHost = (mode == LauncherMode::Server) ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1");
    cfg.port = 8080;
    cfg.enableDiscovery = (mode == LauncherMode::Server);
    cfg.enableMdns = (mode == LauncherMode::Server);
    cfg.enableHotspot = (mode == LauncherMode::Server);

    cfg.healthCheckIntervalMs = cfg.hardware.recommendedHealthIntervalMs;
    cfg.startupTimeoutMs = cfg.hardware.recommendedStartupTimeoutMs;
    cfg.shutdownTimeoutMs = cfg.hardware.recommendedShutdownTimeoutMs;
    cfg.tokioWorkerThreads = cfg.hardware.recommendedTokioWorkers;
    cfg.maxLogFileBytes = qint64(cfg.hardware.recommendedMaxLogMb) * 1024 * 1024;
    cfg.maxLogFiles = cfg.hardware.recommendedMaxLogFiles;
    cfg.backupRetentionCount = 7;

    // Ruta del archivo de configuración
    const QString envCfg = qEnvironmentVariable("REP_LAUNCHER_CONFIG");
    const QString rawCfgPath = !configOverridePath.isEmpty()
                                   ? configOverridePath
                                   : (!envCfg.isEmpty() ? envCfg : defaultConfigPath(mode));
    cfg.configFilePath = resolveAbsolutePath(rawCfgPath, appDir);

    // Rutas base por defecto (absolutas)
    cfg.dataDirPath = defaultDataDir(mode);
    cfg.backupDirPath = defaultBackupDir(mode);
    cfg.logDirPath = defaultLogDir(mode);
    cfg.runtimeDirPath = defaultRuntimeDir(mode);

    // Cargar archivo launcher.conf si existe (solo parámetros no sensibles)
    if (QFileInfo::exists(cfg.configFilePath)) {
        QSettings ini(cfg.configFilePath, QSettings::IniFormat);
        const QString section = modeToString(mode);

        auto readVal = [&](const QString &key, const QVariant &def) -> QVariant {
            if (ini.contains(section + QLatin1Char('/') + key))
                return ini.value(section + QLatin1Char('/') + key);
            if (ini.contains(QStringLiteral("general/") + key))
                return ini.value(QStringLiteral("general/") + key);
            return def;
        };

        const QString cfgHost = readVal(QStringLiteral("bind_host"), cfg.bindHost).toString().trimmed();
        if (isValidBindHost(cfgHost))
            cfg.bindHost = cfgHost;

        const int cfgPort = readVal(QStringLiteral("port"), int(cfg.port)).toInt();
        if (cfgPort > 0 && cfgPort <= 65535)
            cfg.port = quint16(cfgPort);

        cfg.enableDiscovery = readVal(QStringLiteral("discovery"), cfg.enableDiscovery).toBool();
        cfg.enableMdns = readVal(QStringLiteral("mdns"), cfg.enableMdns).toBool();
        cfg.enableHotspot = readVal(QStringLiteral("hotspot"), cfg.enableHotspot).toBool();

        cfg.healthCheckIntervalMs = qBound(50, readVal(QStringLiteral("health_interval_ms"), cfg.healthCheckIntervalMs).toInt(), 5000);
        cfg.startupTimeoutMs = qBound(1000, readVal(QStringLiteral("startup_timeout_ms"), cfg.startupTimeoutMs).toInt(), 120000);
        cfg.shutdownTimeoutMs = qBound(1000, readVal(QStringLiteral("shutdown_timeout_ms"), cfg.shutdownTimeoutMs).toInt(), 60000);
        cfg.tokioWorkerThreads = qBound(1, readVal(QStringLiteral("tokio_workers"), cfg.tokioWorkerThreads).toInt(), 16);
        cfg.backupRetentionCount = qBound(1, readVal(QStringLiteral("backup_retention"), cfg.backupRetentionCount).toInt(), 90);

        const int logMb = readVal(QStringLiteral("max_log_mb"), int(cfg.maxLogFileBytes / (1024 * 1024))).toInt();
        cfg.maxLogFileBytes = qint64(qBound(1, logMb, 100)) * 1024 * 1024;
        cfg.maxLogFiles = qBound(1, readVal(QStringLiteral("max_log_files"), cfg.maxLogFiles).toInt(), 20);

        const QString anchor = QFileInfo(cfg.configFilePath).absolutePath();
        const QString cfgBackend = readVal(QStringLiteral("backend_bin"), QString()).toString();
        const QString cfgClient = readVal(QStringLiteral("client_bin"), QString()).toString();
        const QString cfgStatic = readVal(QStringLiteral("static_dir"), QString()).toString();
        const QString cfgData = readVal(QStringLiteral("data_dir"), QString()).toString();
        const QString cfgBackup = readVal(QStringLiteral("backup_dir"), QString()).toString();
        const QString cfgLog = readVal(QStringLiteral("log_dir"), QString()).toString();
        const QString cfgRuntime = readVal(QStringLiteral("runtime_dir"), QString()).toString();

        if (!cfgBackend.isEmpty()) cfg.backendBinaryPath = resolveAbsolutePath(cfgBackend, anchor);
        if (!cfgClient.isEmpty()) cfg.clientBinaryPath = resolveAbsolutePath(cfgClient, anchor);
        if (!cfgStatic.isEmpty()) cfg.staticDirPath = resolveAbsolutePath(cfgStatic, anchor);
        if (!cfgData.isEmpty()) cfg.dataDirPath = resolveAbsolutePath(cfgData, anchor);
        if (!cfgBackup.isEmpty()) cfg.backupDirPath = resolveAbsolutePath(cfgBackup, anchor);
        if (!cfgLog.isEmpty()) cfg.logDirPath = resolveAbsolutePath(cfgLog, anchor);
        if (!cfgRuntime.isEmpty()) cfg.runtimeDirPath = resolveAbsolutePath(cfgRuntime, anchor);
    }

    // Sobrescrituras por variables de entorno explícitas (útiles en despliegue y pruebas)
    const auto applyEnvPath = [&](const char *varName, QString &target) {
        const QString v = qEnvironmentVariable(varName).trimmed();
        if (!v.isEmpty())
            target = resolveAbsolutePath(v, appDir);
    };
    applyEnvPath("REP_SERVER_BIN", cfg.backendBinaryPath);
    applyEnvPath("REP_CLIENT_BIN", cfg.clientBinaryPath);
    applyEnvPath("REP_STATIC_DIR", cfg.staticDirPath);
    applyEnvPath("REP_HOME", cfg.dataDirPath);
    applyEnvPath("REP_BACKUP_DIR", cfg.backupDirPath);
    applyEnvPath("REP_LOG_DIR", cfg.logDirPath);
    applyEnvPath("REP_RUNTIME_DIR", cfg.runtimeDirPath);

    const QString envHost = qEnvironmentVariable("REP_HOST").trimmed();
    if (isValidBindHost(envHost))
        cfg.bindHost = envHost;

    const QString envPort = qEnvironmentVariable("REP_PORT").trimmed();
    if (!envPort.isEmpty()) {
        bool ok = false;
        const int p = envPort.toInt(&ok);
        if (ok && p > 0 && p <= 65535)
            cfg.port = quint16(p);
    }

    // B-1: Seguridad estricta en Modo Escritorio: restringir cualquier dirección no-loopback
    // proveniente de launcher.conf o entorno a 127.0.0.1 y desactivar descubrimiento LAN.
    // Solo el flag CLI explícito --allow-non-loopback-desktop permite exponer en modo escritorio.
    if (mode == LauncherMode::Desktop && !isLoopbackHost(cfg.bindHost)) {
        cfg.bindHost = QStringLiteral("127.0.0.1");
        cfg.enableDiscovery = false;
        cfg.enableMdns = false;
        cfg.enableHotspot = false;
    }

    // Autodescubrimiento de binarios y static/ cuando no fueron fijados explícitamente
    if (cfg.backendBinaryPath.isEmpty())
        cfg.backendBinaryPath = discoverBackendBinary(appDir);
    if (cfg.clientBinaryPath.isEmpty())
        cfg.clientBinaryPath = discoverClientBinary(appDir);
    if (cfg.staticDirPath.isEmpty())
        cfg.staticDirPath = discoverStaticDir(appDir, cfg.backendBinaryPath);

    return cfg;
}

bool ConfigManager::save(const LauncherConfig &cfg, QString *errorOut)
{
    if (cfg.configFilePath.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Ruta de configuración vacía");
        return false;
    }

    const QFileInfo fi(cfg.configFilePath);
    QDir parentDir(fi.absolutePath());
    if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear el directorio de configuración: %1").arg(fi.absolutePath());
        return false;
    }
    hardenDirPermissions(fi.absolutePath());

    // Escritura atómica con QSaveFile (sin contraseñas ni tokens jamás)
    QSaveFile file(cfg.configFilePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo abrir %1 para escritura: %2").arg(cfg.configFilePath, file.errorString());
        return false;
    }

    const QString section = modeToString(cfg.mode);
    QString content;
    content += QStringLiteral("# Configuración de rep-launcher (sin credenciales ni secretos)\n");
    content += QStringLiteral("[%1]\n").arg(section);
    content += QStringLiteral("bind_host=%1\n").arg(cfg.bindHost);
    content += QStringLiteral("port=%1\n").arg(cfg.port);
    content += QStringLiteral("discovery=%1\n").arg(cfg.enableDiscovery ? QStringLiteral("true") : QStringLiteral("false"));
    content += QStringLiteral("mdns=%1\n").arg(cfg.enableMdns ? QStringLiteral("true") : QStringLiteral("false"));
    content += QStringLiteral("hotspot=%1\n").arg(cfg.enableHotspot ? QStringLiteral("true") : QStringLiteral("false"));
    content += QStringLiteral("health_interval_ms=%1\n").arg(cfg.healthCheckIntervalMs);
    content += QStringLiteral("startup_timeout_ms=%1\n").arg(cfg.startupTimeoutMs);
    content += QStringLiteral("shutdown_timeout_ms=%1\n").arg(cfg.shutdownTimeoutMs);
    content += QStringLiteral("tokio_workers=%1\n").arg(cfg.tokioWorkerThreads);
    content += QStringLiteral("max_log_mb=%1\n").arg(qMax<qint64>(1, cfg.maxLogFileBytes / (1024 * 1024)));
    content += QStringLiteral("max_log_files=%1\n").arg(cfg.maxLogFiles);
    content += QStringLiteral("backup_retention=%1\n").arg(cfg.backupRetentionCount);
    if (!cfg.backendBinaryPath.isEmpty())
        content += QStringLiteral("backend_bin=%1\n").arg(cfg.backendBinaryPath);
    if (!cfg.clientBinaryPath.isEmpty())
        content += QStringLiteral("client_bin=%1\n").arg(cfg.clientBinaryPath);
    if (!cfg.staticDirPath.isEmpty())
        content += QStringLiteral("static_dir=%1\n").arg(cfg.staticDirPath);
    content += QStringLiteral("data_dir=%1\n").arg(cfg.dataDirPath);
    content += QStringLiteral("backup_dir=%1\n").arg(cfg.backupDirPath);
    content += QStringLiteral("log_dir=%1\n").arg(cfg.logDirPath);
    content += QStringLiteral("runtime_dir=%1\n").arg(cfg.runtimeDirPath);

    if (file.write(content.toUtf8()) < 0 || !file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("Error guardando configuración atómicamente: %1").arg(file.errorString());
        return false;
    }

    hardenFilePermissions(cfg.configFilePath);
    return true;
}

bool ConfigManager::ensureSecureDirectories(const LauncherConfig &cfg, QString *errorOut)
{
    const QStringList dirs = {
        cfg.dataDirPath,
        QDir(cfg.dataDirPath).filePath(QStringLiteral("datos")),
        QDir(cfg.dataDirPath).filePath(QStringLiteral("uploads")),
        cfg.backupDirPath,
        cfg.logDirPath,
        cfg.runtimeDirPath,
    };

    for (const QString &d : dirs) {
        if (d.isEmpty()) {
            if (errorOut)
                *errorOut = QStringLiteral("Se encontró una ruta de directorio vacía en la configuración");
            return false;
        }
        QDir dir(d);
        if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
            if (errorOut)
                *errorOut = QStringLiteral("No se pudo crear el directorio seguro: %1").arg(d);
            return false;
        }
        hardenDirPermissions(d);
    }

    // Endurecer archivos críticos existentes (SQLite + WAL/SHM + secretos)
    const QString db = cfg.sqliteDbPath();
    hardenFilePermissions(db);
    hardenFilePermissions(db + QStringLiteral("-wal"));
    hardenFilePermissions(db + QStringLiteral("-shm"));
    hardenFilePermissions(QDir(cfg.dataDirPath).filePath(QStringLiteral("jwt.secret")));
    hardenFilePermissions(QDir(cfg.dataDirPath).filePath(QStringLiteral("servidor.id")));

    return true;
}

bool ConfigManager::validatePathsForStart(const LauncherConfig &cfg, bool requireClient, QString *errorOut)
{
    if (!isValidBindHost(cfg.bindHost)) {
        if (errorOut)
            *errorOut = QStringLiteral("Dirección de enlace inválida: %1").arg(cfg.bindHost);
        return false;
    }
    if (cfg.port == 0) {
        if (errorOut)
            *errorOut = QStringLiteral("El puerto TCP configurado no puede ser 0");
        return false;
    }
    if (requireClient && !isExecutableFile(cfg.clientBinaryPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se encontró el ejecutable del cliente appRep en: %1")
                            .arg(cfg.clientBinaryPath.isEmpty() ? QStringLiteral("(sin resolver)") : cfg.clientBinaryPath);
        return false;
    }
    return true;
}

QProcessEnvironment ConfigManager::buildBackendEnvironment(const LauncherConfig &cfg)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("REP_PROFILE"), QStringLiteral("local"));
    env.insert(QStringLiteral("REP_HOME"), cfg.dataDirPath);
    env.insert(QStringLiteral("STORAGE_DIR"), QDir(cfg.dataDirPath).filePath(QStringLiteral("uploads")));
    if (!cfg.staticDirPath.isEmpty())
        env.insert(QStringLiteral("STATIC_DIR"), cfg.staticDirPath);

    // Enlace de red estricto según modo (Desktop=127.0.0.1, Server=0.0.0.0/IP configurada)
    env.insert(QStringLiteral("SERVER_HOST"), cfg.bindHost);
    env.insert(QStringLiteral("SERVER_PORT"), QString::number(cfg.port));
    env.insert(QStringLiteral("REP_DESCUBRIMIENTO"), cfg.enableDiscovery ? QStringLiteral("true") : QStringLiteral("false"));
    env.insert(QStringLiteral("REP_MDNS"), cfg.enableMdns ? QStringLiteral("true") : QStringLiteral("false"));
    env.insert(QStringLiteral("REP_HOTSPOT"), cfg.enableHotspot ? QStringLiteral("true") : QStringLiteral("false"));

    // Adaptación al hardware detectado (Celeron N4500 2C / 8 GB u otros equipos)
    env.insert(QStringLiteral("TOKIO_WORKER_THREADS"), QString::number(cfg.tokioWorkerThreads));
    if (!env.contains(QStringLiteral("RUST_LOG")))
        env.insert(QStringLiteral("RUST_LOG"), QStringLiteral("info"));

    // Evitar que variables externas de BD MySQL interfieran con el perfil embebido local
    env.remove(QStringLiteral("DATABASE_URL"));
    env.remove(QStringLiteral("DB_HOST"));
    env.remove(QStringLiteral("DB_PASSWORD"));

    return env;
}

QProcessEnvironment ConfigManager::buildClientEnvironment(const LauncherConfig &cfg)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // Aprovechar la prioridad existente de ApiConfig::baseUrl() sin alterar QSettings del usuario
    env.insert(QStringLiteral("REP_API_URL"), cfg.clientApiUrl());
    return env;
}

} // namespace RepLauncher
