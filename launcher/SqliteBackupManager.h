#ifndef REP_LAUNCHER_SQLITEBACKUPMANAGER_H
#define REP_LAUNCHER_SQLITEBACKUPMANAGER_H

#include <QString>

namespace RepLauncher {

struct BackupResult
{
    bool ok = false;
    bool onlineMode = false;
    QString backupFilePath;
    QString errorMessage;
    int pagesCopied = 0;
    int totalPages = 0;
};

/**
 * Respaldo profesional de SQLite utilizando la API oficial de Backup Online de SQLite
 * (`sqlite3_backup_init` / `sqlite3_backup_step` / `sqlite3_backup_finish`), verificación
 * de integridad (`PRAGMA integrity_check`) y escritura atómica con permisos POSIX 0600.
 *
 * Nunca realiza copias crudas de archivos de una base de datos potencialmente activa.
 */
class SqliteBackupManager
{
public:
    /**
     * Crea una copia de seguridad consistente y verificada de `sourceDbPath` en `backupDir`.
     *
     * - Si `backendRunning == true`: ejecuta backup online paso a paso (64 páginas por paso)
     *   respetando el modo WAL y evitando bloquear las escrituras de `rep-server`.
     * - Si `backendRunning == false`: valida primero `PRAGMA integrity_check` sobre el origen,
     *   realiza copia con la API de backup sobre archivo temporal 0600, vuelve a validar
     *   integridad sobre el destino, ejecuta `fsync` y renombra atómicamente.
     */
    static BackupResult createBackup(const QString &sourceDbPath,
                                     const QString &backupDir,
                                     bool backendRunning,
                                     int retentionCount = 7);

    /** Ejecuta `PRAGMA integrity_check` sobre un archivo SQLite. */
    static bool verifyIntegrity(const QString &dbPath, QString *detailsOut = nullptr);

private:
    static void pruneOldBackups(const QString &backupDir, int retentionCount);
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_SQLITEBACKUPMANAGER_H
