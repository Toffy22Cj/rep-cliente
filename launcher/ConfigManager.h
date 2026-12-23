#ifndef REP_LAUNCHER_CONFIGMANAGER_H
#define REP_LAUNCHER_CONFIGMANAGER_H

#include <QProcessEnvironment>
#include <QString>
#include <QUrl>

namespace RepLauncher {

enum class LauncherMode
{
    Desktop,
    Server
};

QString modeToString(LauncherMode mode);
bool parseMode(const QString &text, LauncherMode *out);

/**
 * Perfil de hardware detectado automáticamente del equipo anfitrión.
 * Permite adaptar timeouts, intervalo de health check, rotación de logs y concurrencia
 * del backend a equipos de recursos acotados (p. ej. Intel Celeron N4500 2C / 8 GB RAM)
 * o servidores de mayor capacidad sin requerir ajuste manual.
 */
struct HardwareProfile
{
    int logicalCores = 2;
    quint64 totalRamMb = 4096;
    QString cpuModel;
    QString tier = QStringLiteral("low"); // "low", "medium", "high"

    int recommendedHealthIntervalMs = 250;
    int recommendedStartupTimeoutMs = 15000;
    int recommendedShutdownTimeoutMs = 8000;
    int recommendedTokioWorkers = 2;
    int recommendedMaxLogMb = 5;
    int recommendedMaxLogFiles = 3;

    static HardwareProfile detect();
    static HardwareProfile fromSpecs(int logicalCores, quint64 totalRamMb, const QString &cpuModel = {});
};

/**
 * Configuración efectiva y resuelta (siempre en rutas absolutas, sin secretos ni tokens).
 */
struct LauncherConfig
{
    LauncherMode mode = LauncherMode::Desktop;
    QString bindHost = QStringLiteral("127.0.0.1");
    quint16 port = 8080;

    bool enableDiscovery = false;
    bool enableMdns = false;
    bool enableHotspot = false;
    bool launchClientInServerMode = false;

    int healthCheckIntervalMs = 250;
    int startupTimeoutMs = 15000;
    int shutdownTimeoutMs = 8000;
    qint64 maxLogFileBytes = 5 * 1024 * 1024;
    int maxLogFiles = 3;
    int tokioWorkerThreads = 2;
    int backupRetentionCount = 7;

    // Rutas absolutas (nunca relativas al directorio de trabajo)
    QString configFilePath;
    QString backendBinaryPath;
    QString clientBinaryPath;
    QString staticDirPath;
    QString dataDirPath;    // REP_HOME
    QString backupDirPath;
    QString logDirPath;
    QString runtimeDirPath; // Locks y server.state

    HardwareProfile hardware;

    QString sqliteDbPath() const;
    QUrl localProbeBaseUrl() const;
    QString clientApiUrl() const;
    QString lockFilePath() const;
    QString serverStateFilePath() const;
};

/**
 * Administra la configuración, resolución determinista de rutas, adaptación al hardware,
 * permisos POSIX de directorios/datos y construcción de entornos limpios para los procesos.
 */
class ConfigManager
{
public:
    static LauncherConfig load(LauncherMode mode,
                               const QString &configOverridePath = {},
                               const QString &appDirOverride = {},
                               const HardwareProfile *hardwareOverride = nullptr);

    /** Persiste la configuración (sin credenciales ni secretos) con permisos 0600. */
    static bool save(const LauncherConfig &cfg, QString *errorOut = nullptr);

    /** Crea directorios de datos/logs/backups/runtime (0700) y endurece SQLite/secretos (0600). */
    static bool ensureSecureDirectories(const LauncherConfig &cfg, QString *errorOut = nullptr);

    /** Valida que el host, puerto y rutas obligatorias sean coherentes antes de arrancar. */
    static bool validatePathsForStart(const LauncherConfig &cfg, bool requireClient, QString *errorOut = nullptr);

    /** Entorno limpio para rep-server según el modo (Desktop=127.0.0.1, Server=0.0.0.0). */
    static QProcessEnvironment buildBackendEnvironment(const LauncherConfig &cfg);

    /** Entorno para appRep inyectando REP_API_URL sin modificar QSettings del usuario. */
    static QProcessEnvironment buildClientEnvironment(const LauncherConfig &cfg);

    /** Normaliza una ruta contra appDir (nunca contra cwd) si llega como relativa. */
    static QString resolveAbsolutePath(const QString &rawPath, const QString &anchorDir);

    static bool isValidBindHost(const QString &host);
    static bool isLoopbackHost(const QString &host);
    static void hardenFilePermissions(const QString &filePath);
    static void hardenDirPermissions(const QString &dirPath);

    /** Ruta del archivo de configuración de sistema en Modo Servidor (/etc/rep/launcher.conf). */
    static QString defaultSystemServerConfigPath();

private:
    static QString defaultConfigPath(LauncherMode mode);
    static QString defaultDataDir(LauncherMode mode);
    static QString defaultBackupDir(LauncherMode mode);
    static QString defaultLogDir(LauncherMode mode);
    static QString defaultRuntimeDir(LauncherMode mode);

    static QString discoverBackendBinary(const QString &appDir);
    static QString discoverClientBinary(const QString &appDir);
    static QString discoverStaticDir(const QString &appDir, const QString &backendBin);
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_CONFIGMANAGER_H
