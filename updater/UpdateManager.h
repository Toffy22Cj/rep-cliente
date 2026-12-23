#ifndef REP_UPDATER_UPDATEMANAGER_H
#define REP_UPDATER_UPDATEMANAGER_H

#include "BackendMonitor.h"
#include "BuildManager.h"
#include "ChangeAnalyzer.h"
#include "DataProtectionManager.h"
#include "GitManager.h"
#include "LogManager.h"
#include "ReleaseManager.h"
#include "SelfUpdateManager.h"
#include "UpdateConfig.h"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>

namespace RepUpdater {

enum class UpdateState
{
    Idle,
    Checking,
    Fetching,
    Analyzing,
    Preparing,
    Building,
    Validating,
    BackupRequired,
    Activating,
    HealthCheck,
    Success,
    Rollback,
    NoConnection,
    NoUpdates,
    LocalChanges,
    BuildFailed,
    ValidationFailed,
    BackupFailed,
    MigrationFailed,
    ActivationFailed,
    UpdateCancelled
};

QString updateStateToString(UpdateState state);
bool isTerminalState(UpdateState state);

/**
 * Registro estructurado de una transacción de actualización.
 * Persistido en `<stateDir>/state.json` y `<stateDir>/history.json` sin secretos ni PII.
 */
struct UpdateTransactionRecord
{
    QString transactionId;
    QString startedAtUtc;
    QString finishedAtUtc;
    UpdateState state = UpdateState::Idle;

    QMap<QString, QString> previousCommits;
    QMap<QString, QString> targetCommits;
    QStringList affectedComponents;
    QString buildSummary;
    QString validationSummary;

    QString backupPath;
    QString backupSha256;
    QString previousReleaseId;
    QString activatedReleaseId;
    bool selfUpdatePending = false;
    bool selfUpdateCompleted = false;

    bool rollbackPerformed = false;
    bool databaseRestoredOnRollback = false;
    QString restoredReleaseId;
    QString failureReason;
};

struct UpdateRunOptions
{
    bool activate = false;           // true = aplicar y activar; false = preparar/validar en staging sin activar
    bool backendRunning = false;
    QString sqliteDbPath;
    QString backupDir;
    QString currentLinkPath;         // p. ej. /opt/rep/current
    QUrl healthCheckBaseUrl;         // Si es válida, coordina mantenimiento + /actuator/health + /api/public/servidor

    // Coordinación de ventana de mantenimiento persistente (/run/rep/maintenance.json + token local)
    QString maintenanceMarkerPath;
    QString maintenanceTokenPath;
    int drainTimeoutMs = 15000;

    // Hooks de ciclo de vida del servicio y respaldo delegado (usuario `rep` / `systemd`)
    std::function<bool(QString *backupPathOut, QString *errorOut)> backupCommandHook;
    std::function<bool(const QString &releaseId, QString *errorOut)> stopServiceHook;
    std::function<bool(const QString &releaseId, QString *errorOut)> startServiceHook;
    std::function<bool(const QString &releaseId, QString *errorOut)> restartServiceHook;

    // Integración de SelfUpdateManager para `rep-updater` tras confirmar salud del release
    bool enableSelfUpdate = true;
    QString updaterTargetBinaryPath;

    bool runBackendTests = true;
    bool runClientTests = true;
    bool cargoOffline = false;
    bool cargoLocked = true;
    quint64 minFreeDiskMb = 2048;
    QString cargoBin = QStringLiteral("cargo");
    QString cmakeBin = QStringLiteral("cmake");
    QString ctestBin = QStringLiteral("ctest");
};

/**
 * Orquestador central de REP Update System.
 * Implementa la máquina de estados explícita, bloqueo anti-concurrencia (`updater.lock`),
 * coordinación de mantenimiento con marcador persistente, dry-run SQLx con binario candidato,
 * activación atómica `/opt/rep/current`, health check real, rollback automático y self-update.
 */
class UpdateManager
{
public:
    explicit UpdateManager(UpdateConfig config, RepLauncher::LogManager *logger = nullptr);

    /** Ejecuta una transacción completa de verificación, preparación, compilación y (opcionalmente) activación. */
    UpdateTransactionRecord runUpdate(const UpdateRunOptions &opts);

    /** Ejecuta rollback explícito a la versión anterior y registra el evento en el historial. */
    UpdateTransactionRecord performManualRollback(
        const QString &currentLinkPath,
        const std::function<bool(const QString &, QString *)> &restartHook = {},
        const QUrl &healthCheckUrl = {},
        const QString &maintenanceMarkerPath = {},
        const QString &maintenanceTokenPath = {});

    /** Recuperación manual tras interrupción: retira marcador y desactiva modo mantenimiento en backend. */
    bool exitMaintenanceRecovery(const QString &markerPath,
                                 const QUrl &baseUrl,
                                 const QString &tokenPath,
                                 QString *detailOut = nullptr) const;

    /** Solicita cancelación segura de la compilación/transacción en curso. */
    void cancel();

    /** Comprueba si quedó una transacción interrumpida en state.json tras un apagado inesperado. */
    bool hasInterruptedTransaction(UpdateTransactionRecord *recordOut = nullptr) const;
    UpdateTransactionRecord readLastState() const;
    QList<UpdateTransactionRecord> readHistory() const;

    QString lockFilePath() const;
    QString stateFilePath() const;
    QString historyFilePath() const;

    static bool writeMaintenanceMarker(const QString &markerPath,
                                       const QString &txId,
                                       const QString &phase,
                                       const QString &reason,
                                       QString *errorOut = nullptr);
    static bool removeMaintenanceMarker(const QString &markerPath);
    /** Limpia directorios staging/tx-* huérfanos o finalizados (nunca borra staging/cache). */
    static int cleanupStagingTransactions(const QString &stagingDir, const QString &keepTxId = {});

private:
    void transitionTo(UpdateTransactionRecord &rec, UpdateState newState, const QString &reason = {}) const;
    bool saveState(const UpdateTransactionRecord &rec) const;
    bool appendHistory(const UpdateTransactionRecord &rec) const;
    bool verifyHealthWithMonitor(const QUrl &baseUrl, int timeoutMs, QString *detailOut) const;
    bool setBackendMaintenance(const QUrl &baseUrl,
                               const QString &tokenPath,
                               bool enabled,
                               int drainTimeoutMs,
                               bool *drainedOut,
                               QString *detailOut) const;

    static QJsonObject recordToJson(const UpdateTransactionRecord &rec);
    static UpdateTransactionRecord recordFromJson(const QJsonObject &obj);

    UpdateConfig m_config;
    RepLauncher::LogManager *m_logger = nullptr;
    GitManager m_git;
    BuildManager m_builder;
    DataProtectionManager m_data;
    SelfUpdateManager m_selfUpdate;
};

} // namespace RepUpdater

#endif // REP_UPDATER_UPDATEMANAGER_H
