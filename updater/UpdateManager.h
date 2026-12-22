#ifndef REP_UPDATER_UPDATEMANAGER_H
#define REP_UPDATER_UPDATEMANAGER_H

#include "BackendMonitor.h"
#include "BuildManager.h"
#include "ChangeAnalyzer.h"
#include "DataProtectionManager.h"
#include "GitManager.h"
#include "LogManager.h"
#include "ReleaseManager.h"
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
 * Registro estructurado de una transacción de actualización (Sección 16).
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

    bool rollbackPerformed = false;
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
    QUrl healthCheckBaseUrl;         // Si es válida, verifica /actuator/health + /api/public/servidor tras activar

    // Hook opcional para reiniciar/arrancar la versión recién activada (systemd o prueba automatizada)
    std::function<bool(const QString &releaseId, QString *errorOut)> restartServiceHook;

    bool runBackendTests = true;
    bool runClientTests = true;
    bool cargoOffline = false;
    bool cargoLocked = true;
    quint64 minFreeDiskMb = 512;
    QString cargoBin = QStringLiteral("cargo");
    QString cmakeBin = QStringLiteral("cmake");
    QString ctestBin = QStringLiteral("ctest");
};

/**
 * Orquestador central de REP Update System.
 * Implementa la máquina de estados explícita (Sección 10), bloqueo anti-concurrencia
 * (`updater.lock`), persistencia de estado (`state.json` / `history.json`), recuperación
 * tras cortes inesperados y rollback automático si falla la activación o el health check.
 */
class UpdateManager
{
public:
    explicit UpdateManager(UpdateConfig config, RepLauncher::LogManager *logger = nullptr);

    /** Ejecuta una transacción completa de verificación, preparación, compilación y (opcionalmente) activación. */
    UpdateTransactionRecord runUpdate(const UpdateRunOptions &opts);

    /** Ejecuta rollback explícito a la versión anterior y registra el evento en el historial. */
    UpdateTransactionRecord performManualRollback(const QString &currentLinkPath,
                                                  const std::function<bool(const QString &, QString *)> &restartHook = {},
                                                  const QUrl &healthCheckUrl = {});

    /** Solicita cancelación segura de la compilación/transacción en curso. */
    void cancel();

    /** Comprueba si quedó una transacción interrumpida en state.json tras un apagado inesperado. */
    bool hasInterruptedTransaction(UpdateTransactionRecord *recordOut = nullptr) const;
    UpdateTransactionRecord readLastState() const;
    QList<UpdateTransactionRecord> readHistory() const;

    QString lockFilePath() const;
    QString stateFilePath() const;
    QString historyFilePath() const;

private:
    void transitionTo(UpdateTransactionRecord &rec, UpdateState newState, const QString &reason = {}) const;
    bool saveState(const UpdateTransactionRecord &rec) const;
    bool appendHistory(const UpdateTransactionRecord &rec) const;
    bool verifyHealthWithMonitor(const QUrl &baseUrl, int timeoutMs, QString *detailOut) const;

    static QJsonObject recordToJson(const UpdateTransactionRecord &rec);
    static UpdateTransactionRecord recordFromJson(const QJsonObject &obj);

    UpdateConfig m_config;
    RepLauncher::LogManager *m_logger = nullptr;
    GitManager m_git;
    BuildManager m_builder;
    DataProtectionManager m_data;
};

} // namespace RepUpdater

#endif // REP_UPDATER_UPDATEMANAGER_H
