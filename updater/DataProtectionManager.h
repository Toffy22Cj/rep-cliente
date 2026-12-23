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

struct MigrationDryRunResult
{
    bool ok = false;
    bool dryRunPassed = false;
    bool backupCreated = false;
    ProtectedBackupRecord backup;
    QStringList beforeSqlxVersions;
    QStringList afterSqlxVersions;
    QString errorMessage;
};

/**
 * Protege los datos escolares en SQLite durante las actualizaciones (compatible con SQLx):
 *  - Reutiliza directamente `RepLauncher::SqliteBackupManager` (cero duplicación de backup).
 *  - NO ejecuta SQL directamente sobre la BD de producción ni mantiene una tabla paralela;
 *    el único motor de migraciones es SQLx (`_sqlx_migrations`) dentro de `rep-server`.
 *  - Valida migraciones en dry-run ejecutando el binario candidato `rep-server --migrate-only`
 *    contra una copia temporal del respaldo y comprobando `PRAGMA integrity_check`.
 *  - Mantiene la restauración de BD como operación atómica separada (exigiendo backend detenido).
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
     * Valida en dry-run las migraciones SQLx del binario candidato `rep-server` sobre una copia
     * temporal aislada del respaldo, sin modificar nunca la BD de producción:
     *  1. Crea respaldo verificado (si `requireBackup`).
     *  2. Copia el respaldo a un directorio temporal aislado.
     *  3. Ejecuta `<candidateServerBin> --migrate-only` sobre esa copia temporal.
     *  4. Verifica `PRAGMA integrity_check` y lee las versiones en `_sqlx_migrations`.
     */
    MigrationDryRunResult dryRunMigrationsWithCandidate(const QString &dbPath,
                                                        const QString &candidateServerBin,
                                                        const QString &backupDir,
                                                        bool backendRunning,
                                                        bool requireBackup = true,
                                                        int retentionCount = 7,
                                                        int timeoutMs = 30000) const;

    /**
     * Restauración explícita y atómica de SQLite desde un respaldo verificado.
     * Rechaza la operación si `backendRunning == true` para evitar corrupción por inodos abiertos.
     */
    bool restoreFromBackup(const QString &backupPath,
                           const QString &targetDbPath,
                           const QString &expectedSha256 = {},
                           bool backendRunning = false,
                           QString *errorOut = nullptr) const;

    /** Consulta en modo solo lectura las versiones registradas en `_sqlx_migrations`. */
    static QStringList listSqlxMigrations(const QString &dbPath, QString *errorOut = nullptr);

private:
    RepLauncher::LogManager *m_logger = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_DATAPROTECTIONMANAGER_H
