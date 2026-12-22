#ifndef REP_UPDATER_DATAPROTECTIONMANAGER_H
#define REP_UPDATER_DATAPROTECTIONMANAGER_H

#include "LogManager.h"
#include "SqliteBackupManager.h"

#include <QString>
#include <QStringList>

namespace RepUpdater {

struct ProtectedBackupRecord
{
    bool ok = false;
    bool onlineMode = false;
    QString backupPath;
    QString sha256;
    int pagesCopied = 0;
    QString createdAtUtc;
    QString errorMessage;
};

struct MigrationResult
{
    bool ok = false;
    bool dryRunPassed = false;
    bool backupCreated = false;
    ProtectedBackupRecord backup;
    QStringList appliedVersions;
    QStringList skippedVersions;
    QString failedVersion;
    QString errorMessage;
};

/**
 * Protege los datos escolares en SQLite durante las actualizaciones:
 *  - Reutiliza directamente `RepLauncher::SqliteBackupManager` (cero duplicación de backup).
 *  - Calcula y registra el hash SHA-256 de cada respaldo verificado.
 *  - Ejecuta migraciones SQL versionadas primero en dry-run sobre una copia del respaldo y solo
 *    después de forma transaccional (`BEGIN IMMEDIATE ... COMMIT`) en la base real.
 *  - Mantiene la restauración de BD como operación explícita y separada del rollback de binarios.
 */
class DataProtectionManager
{
public:
    explicit DataProtectionManager(RepLauncher::LogManager *logger = nullptr);

    /** Verifica existencia e integridad (`PRAGMA integrity_check`) de la base SQLite. */
    bool verifyDatabase(const QString &dbPath, QString *detailsOut = nullptr) const;

    /** Crea respaldo consistente (online WAL o en frío), verifica integridad y calcula SHA-256. */
    ProtectedBackupRecord createVerifiedBackup(const QString &dbPath,
                                               const QString &backupDir,
                                               bool backendRunning,
                                               int retentionCount = 7,
                                               const QString &stateDirForRecord = {}) const;

    /**
     * Aplica migraciones `.sql` pendientes de `migrationsDir` sobre `dbPath`:
     *  1. Crea respaldo verificado (si `requireBackup`).
     *  2. Prueba TODAS las migraciones pendientes sobre una copia temporal (dry-run) + integrity_check.
     *  3. Solo si el dry-run es 100 % válido, aplica transaccionalmente sobre `dbPath` + integrity_check.
     */
    MigrationResult applyMigrations(const QString &dbPath,
                                    const QString &migrationsDir,
                                    const QString &backupDir,
                                    bool backendRunning,
                                    bool requireBackup = true,
                                    int retentionCount = 7) const;

    /**
     * Restauración explícita y atómica de SQLite desde un respaldo verificado (separada del rollback
     * de ejecutables; requiere backend detenido).
     */
    bool restoreFromBackup(const QString &backupPath,
                           const QString &targetDbPath,
                           const QString &expectedSha256 = {},
                           QString *errorOut = nullptr) const;

    /** Consulta la lista de versiones de migración ya registradas en la BD. */
    static QStringList listAppliedMigrations(const QString &dbPath, QString *errorOut = nullptr);

private:
    static bool runPendingMigrationsOnDb(const QString &dbPath,
                                         const QStringList &sqlFiles,
                                         QStringList *appliedOut,
                                         QStringList *skippedOut,
                                         QString *failedVersionOut,
                                         QString *errorOut);

    RepLauncher::LogManager *m_logger = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_DATAPROTECTIONMANAGER_H
