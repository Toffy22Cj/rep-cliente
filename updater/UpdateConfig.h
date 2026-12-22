#ifndef REP_UPDATER_UPDATECONFIG_H
#define REP_UPDATER_UPDATECONFIG_H

#include <QList>
#include <QString>

namespace RepUpdater {

enum class RepoTopology
{
    MultiRepo, // Por defecto: dos repositorios independientes (backend=REP + cliente=rep-cliente)
    Monorepo   // Opcional: repositorio unificado (/opt/rep/source con backend/, cliente/, launcher/, updater/)
};

QString topologyToString(RepoTopology topology);
bool parseTopology(const QString &text, RepoTopology *out);

/**
 * Definición de un repositorio Git administrado por GitManager.
 * Nunca cambia automáticamente de rama y valida estrictamente el remoto esperado.
 */
struct RepoTarget
{
    QString name;              // "backend", "cliente" o "monorepo"
    QString localPath;         // Ruta absoluta sin traversal ("..")
    QString expectedRemoteUrl; // URL exacta o normalizada esperada para el remoto (vacío solo si se desactiva validación explícita)
    QString remoteName = QStringLiteral("origin");
    QString branch = QStringLiteral("main");
};

/**
 * Configuración completa del REP Update System (compatible con /etc/rep/update.conf).
 * Nunca almacena contraseñas, tokens ni claves privadas.
 */
struct UpdateConfig
{
    QString configFilePath;

    // [git]
    RepoTopology topology = RepoTopology::MultiRepo;
    QString defaultRemote = QStringLiteral("origin");
    QString defaultBranch = QStringLiteral("main");
    int fetchTimeoutSec = 120;
    bool verifyCommitSignatures = false;
    QList<RepoTarget> repositories;

    // [update]
    bool enabled = true;
    bool checkOnStart = true;
    bool allowOffline = true;
    bool automaticBuild = true;
    bool automaticActivation = false; // Deshabilitada por defecto hasta validación completa en hardware real

    // [build]
    int maxJobs = 2; // Conservador para Intel Celeron N4500 (2 núcleos); adaptable por hardware
    bool buildBackend = true;
    bool buildDesktop = true;
    bool buildLauncher = true;
    bool buildUpdater = true;
    bool buildMobile = false; // La app móvil permanece fuera del proceso automático

    // [release]
    int keepPreviousVersions = 2;
    bool rollbackEnabled = true;
    int healthCheckTimeoutSec = 60;

    // [backup]
    bool backupRequiredBeforeMigration = true;
    bool verifyIntegrity = true;

    // [paths] (rutas absolutas separadas de producción y datos)
    QString versionsDir = QStringLiteral("/opt/rep/versions");
    QString stagingDir = QStringLiteral("/opt/rep/staging");
    QString stateDir = QStringLiteral("/var/lib/rep/update-state");
    QString logDir = QStringLiteral("/var/log/rep/updater");

    // [logging]
    bool loggingEnabled = true;
    qint64 maxLogBytes = 10 * 1024 * 1024;
    int logRetention = 5;

    /** Carga update.conf (o construye valores por defecto seguros y adaptados al hardware). */
    static UpdateConfig load(const QString &configOverridePath = {},
                             const QString &anchorDirOverride = {});

    /** Persiste update.conf atómicamente con permisos 0600 (sin credenciales ni secretos). */
    static bool save(const UpdateConfig &cfg, QString *errorOut = nullptr);

    /** Valida que una ruta sea absoluta, limpia y libre de componentes de path traversal. */
    static bool isSafeAbsolutePath(const QString &path);

    /** Normaliza URLs Git para comparación segura (quita barra final y sufijo opcional .git). */
    static QString normalizeRemoteUrl(const QString &url);

    static QString defaultConfigPath();
};

} // namespace RepUpdater

#endif // REP_UPDATER_UPDATECONFIG_H
