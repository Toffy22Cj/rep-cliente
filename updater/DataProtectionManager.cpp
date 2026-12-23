#include "DataProtectionManager.h"
#include "BuildManager.h"
#include "ConfigManager.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QTemporaryDir>
#include <sqlite3.h>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepUpdater {

namespace {

bool execSql(sqlite3 *db, const QByteArray &sql, QString *errorOut)
{
    char *errMsg = nullptr;
    const int rc = sqlite3_exec(db, sql.constData(), nullptr, nullptr, &errMsg);
    if (rc != SQLITE_OK) {
        if (errorOut)
            *errorOut = errMsg ? QString::fromUtf8(errMsg) : QString::fromUtf8(sqlite3_errmsg(db));
        if (errMsg)
            sqlite3_free(errMsg);
        return false;
    }
    return true;
}

bool ensureMigrationsTable(sqlite3 *db, QString *errorOut)
{
    static const QByteArray kSql =
        "CREATE TABLE IF NOT EXISTS _rep_schema_migrations ("
        "version TEXT PRIMARY KEY NOT NULL,"
        "checksum TEXT NOT NULL,"
        "applied_at TEXT NOT NULL"
        ");";
    return execSql(db, kSql, errorOut);
}

bool loadAppliedMap(sqlite3 *db, QMap<QString, QString> *mapOut, QString *errorOut)
{
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT version, checksum FROM _rep_schema_migrations ORDER BY version ASC;",
                           -1, &stmt, nullptr) != SQLITE_OK) {
        if (errorOut)
            *errorOut = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto *v = sqlite3_column_text(stmt, 0);
        const auto *c = sqlite3_column_text(stmt, 1);
        if (v && c)
            mapOut->insert(QString::fromUtf8(reinterpret_cast<const char *>(v)),
                           QString::fromUtf8(reinterpret_cast<const char *>(c)));
    }
    sqlite3_finalize(stmt);
    return true;
}

void fsyncPath(const QString &p, bool isDir = false)
{
#ifdef Q_OS_UNIX
    const int flags = isDir ? (O_RDONLY | O_DIRECTORY) : O_RDONLY;
    const int fd = ::open(QFile::encodeName(p).constData(), flags);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#else
    Q_UNUSED(p);
    Q_UNUSED(isDir);
#endif
}

} // namespace

DataProtectionManager::DataProtectionManager(RepLauncher::LogManager *logger)
    : m_logger(logger)
{
}

bool DataProtectionManager::verifyDatabase(const QString &dbPath, QString *detailsOut) const
{
    return RepLauncher::SqliteBackupManager::verifyIntegrity(dbPath, detailsOut);
}

ProtectedBackupRecord DataProtectionManager::createVerifiedBackup(const QString &dbPath,
                                                                  const QString &backupDir,
                                                                  bool backendRunning,
                                                                  int retentionCount,
                                                                  const QString &stateDirForRecord) const
{
    ProtectedBackupRecord rec;
    rec.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    const RepLauncher::BackupResult raw = RepLauncher::SqliteBackupManager::createBackup(
        dbPath, backupDir, backendRunning, retentionCount);
    rec.onlineMode = raw.onlineMode;
    rec.pagesCopied = raw.pagesCopied;
    if (!raw.ok) {
        rec.errorMessage = raw.errorMessage;
        return rec;
    }

    QString hashErr;
    const QString sha = BuildManager::computeFileSha256(raw.backupFilePath, &hashErr);
    if (sha.isEmpty()) {
        rec.errorMessage = hashErr;
        return rec;
    }

    rec.ok = true;
    rec.backupPath = raw.backupFilePath;
    rec.sha256 = sha;

    if (!stateDirForRecord.isEmpty()) {
        QDir().mkpath(stateDirForRecord);
        RepLauncher::ConfigManager::hardenDirPermissions(stateDirForRecord);
        QJsonObject obj;
        obj.insert(QStringLiteral("backupPath"), rec.backupPath);
        obj.insert(QStringLiteral("sha256"), rec.sha256);
        obj.insert(QStringLiteral("onlineMode"), rec.onlineMode);
        obj.insert(QStringLiteral("pagesCopied"), rec.pagesCopied);
        obj.insert(QStringLiteral("createdAtUtc"), rec.createdAtUtc);
        const QString recPath = QDir(stateDirForRecord).filePath(QStringLiteral("last-backup.json"));
        QSaveFile f(recPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text) &&
            f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented)) >= 0 &&
            f.commit()) {
            RepLauncher::ConfigManager::hardenFilePermissions(recPath);
        }
    }

    if (m_logger)
        m_logger->info(QStringLiteral("DataProtectionManager"),
                       QStringLiteral("Backup verificado (%1): %2 sha256=%3")
                           .arg(rec.onlineMode ? QStringLiteral("online/WAL") : QStringLiteral("frío"),
                                rec.backupPath, rec.sha256.left(16)));
    return rec;
}

QStringList DataProtectionManager::listAppliedMigrations(const QString &dbPath, QString *errorOut)
{
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(QFile::encodeName(dbPath).constData(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !db) {
        if (errorOut)
            *errorOut = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QStringLiteral("No se pudo abrir SQLite");
        if (db)
            sqlite3_close(db);
        return {};
    }
    QMap<QString, QString> applied;
    loadAppliedMap(db, &applied, nullptr);
    sqlite3_close(db);
    return applied.keys();
}

bool DataProtectionManager::runPendingMigrationsOnDb(const QString &dbPath,
                                                     const QStringList &sqlFiles,
                                                     QStringList *appliedOut,
                                                     QStringList *skippedOut,
                                                     QString *failedVersionOut,
                                                     QString *errorOut)
{
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(QFile::encodeName(dbPath).constData(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK || !db) {
        if (errorOut)
            *errorOut = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QStringLiteral("No se pudo abrir SQLite");
        if (db)
            sqlite3_close(db);
        return false;
    }
    sqlite3_busy_timeout(db, 5000);

    if (!execSql(db, "PRAGMA foreign_keys = ON;", errorOut) || !ensureMigrationsTable(db, errorOut)) {
        sqlite3_close(db);
        return false;
    }

    QMap<QString, QString> alreadyApplied;
    if (!loadAppliedMap(db, &alreadyApplied, errorOut)) {
        sqlite3_close(db);
        return false;
    }

    for (const QString &filePath : sqlFiles) {
        const QString version = QFileInfo(filePath).fileName();
        QString hashErr;
        const QString checksum = BuildManager::computeFileSha256(filePath, &hashErr);
        if (checksum.isEmpty()) {
            if (failedVersionOut) *failedVersionOut = version;
            if (errorOut) *errorOut = hashErr;
            sqlite3_close(db);
            return false;
        }

        if (alreadyApplied.contains(version)) {
            if (alreadyApplied.value(version) != checksum) {
                if (failedVersionOut) *failedVersionOut = version;
                if (errorOut) {
                    *errorOut = QStringLiteral("La migración ya aplicada '%1' fue alterada (checksum distinto)")
                                    .arg(version);
                }
                sqlite3_close(db);
                return false;
            }
            if (skippedOut)
                skippedOut->append(version);
            continue;
        }

        QFile sqlFile(filePath);
        if (!sqlFile.open(QIODevice::ReadOnly)) {
            if (failedVersionOut) *failedVersionOut = version;
            if (errorOut) *errorOut = QStringLiteral("No se pudo leer migración %1").arg(filePath);
            sqlite3_close(db);
            return false;
        }
        const QByteArray sqlContent = sqlFile.readAll();
        sqlFile.close();

        if (!execSql(db, "BEGIN IMMEDIATE;", errorOut)) {
            if (failedVersionOut) *failedVersionOut = version;
            sqlite3_close(db);
            return false;
        }

        QString migErr;
        if (!execSql(db, sqlContent, &migErr)) {
            execSql(db, "ROLLBACK;", nullptr);
            if (failedVersionOut) *failedVersionOut = version;
            if (errorOut)
                *errorOut = QStringLiteral("Error aplicando migración '%1': %2").arg(version, migErr);
            sqlite3_close(db);
            return false;
        }

        // Registrar versión aplicada dentro de la misma transacción
        sqlite3_stmt *ins = nullptr;
        const int prepRc = sqlite3_prepare_v2(
            db, "INSERT INTO _rep_schema_migrations(version, checksum, applied_at) VALUES(?1, ?2, ?3);",
            -1, &ins, nullptr);
        if (prepRc != SQLITE_OK || !ins) {
            execSql(db, "ROLLBACK;", nullptr);
            if (failedVersionOut) *failedVersionOut = version;
            if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db));
            sqlite3_close(db);
            return false;
        }
        const QByteArray vUtf = version.toUtf8();
        const QByteArray cUtf = checksum.toUtf8();
        const QByteArray tsUtf = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8();
        sqlite3_bind_text(ins, 1, vUtf.constData(), vUtf.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, cUtf.constData(), cUtf.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, tsUtf.constData(), tsUtf.size(), SQLITE_TRANSIENT);
        const int stepRc = sqlite3_step(ins);
        sqlite3_finalize(ins);

        if (stepRc != SQLITE_DONE || !execSql(db, "COMMIT;", errorOut)) {
            execSql(db, "ROLLBACK;", nullptr);
            if (failedVersionOut) *failedVersionOut = version;
            if (errorOut && errorOut->isEmpty())
                *errorOut = QString::fromUtf8(sqlite3_errmsg(db));
            sqlite3_close(db);
            return false;
        }

        if (appliedOut)
            appliedOut->append(version);
    }

    sqlite3_close(db);
    return true;
}

MigrationResult DataProtectionManager::applyMigrations(const QString &dbPath,
                                                       const QString &migrationsDir,
                                                       const QString &backupDir,
                                                       bool backendRunning,
                                                       bool requireBackup,
                                                       int retentionCount) const
{
    MigrationResult res;

    QDir mDir(migrationsDir);
    if (!mDir.exists()) {
        res.errorMessage = QStringLiteral("Directorio de migraciones inexistente: %1").arg(migrationsDir);
        return res;
    }

    QStringList sqlFiles;
    const QFileInfoList entries = mDir.entryInfoList({QStringLiteral("*.sql")}, QDir::Files, QDir::Name);
    for (const QFileInfo &fi : entries)
        sqlFiles.append(fi.absoluteFilePath());

    if (sqlFiles.isEmpty()) {
        res.ok = true;
        res.dryRunPassed = true;
        return res;
    }

    // 1. Backup obligatorio antes de cualquier migración (Sección 8.1)
    if (requireBackup) {
        res.backup = createVerifiedBackup(dbPath, backupDir, backendRunning, retentionCount);
        if (!res.backup.ok) {
            res.errorMessage = QStringLiteral("Backup previo a migración fallido: %1").arg(res.backup.errorMessage);
            return res;
        }
        res.backupCreated = true;
    }

    // 2. Dry-run obligatorio sobre una copia temporal aislada (Sección 8.2)
    QTemporaryDir dryTmp;
    if (!dryTmp.isValid()) {
        res.errorMessage = QStringLiteral("No se pudo crear directorio temporal para dry-run de migraciones");
        return res;
    }
    const QString dryDbPath = QDir(dryTmp.path()).filePath(QStringLiteral("dryrun.db"));
    if (res.backupCreated) {
        if (!QFile::copy(res.backup.backupPath, dryDbPath)) {
            res.errorMessage = QStringLiteral("No se pudo copiar respaldo para dry-run");
            return res;
        }
    } else {
        const auto tmpBak = RepLauncher::SqliteBackupManager::createBackup(dbPath, dryTmp.path(), backendRunning, 1);
        if (!tmpBak.ok || !QFile::copy(tmpBak.backupFilePath, dryDbPath)) {
            res.errorMessage = QStringLiteral("No se pudo preparar copia temporal para dry-run");
            return res;
        }
    }

    QStringList dryApplied, drySkipped;
    QString dryFailed, dryErr;
    if (!runPendingMigrationsOnDb(dryDbPath, sqlFiles, &dryApplied, &drySkipped, &dryFailed, &dryErr)) {
        res.failedVersion = dryFailed;
        res.errorMessage = QStringLiteral("Dry-run de migración fallido (BD de producción intacta): %1").arg(dryErr);
        return res;
    }

    QString dryInt;
    if (!verifyDatabase(dryDbPath, &dryInt)) {
        res.errorMessage = QStringLiteral("Copia dry-run falló PRAGMA integrity_check: %1").arg(dryInt);
        return res;
    }
    res.dryRunPassed = true;

    // Si todas las migraciones ya estaban aplicadas, no tocamos la BD real
    if (dryApplied.isEmpty()) {
        res.ok = true;
        res.skippedVersions = drySkipped;
        return res;
    }

    // 3. Aplicar transaccionalmente en la base real
    if (!runPendingMigrationsOnDb(dbPath, sqlFiles, &res.appliedVersions, &res.skippedVersions,
                                  &res.failedVersion, &res.errorMessage)) {
        return res;
    }

    // 4. Verificación final de integridad y permisos 0600
    QString postInt;
    if (!verifyDatabase(dbPath, &postInt)) {
        res.errorMessage = QStringLiteral("La BD tras migrar falló PRAGMA integrity_check: %1").arg(postInt);
        return res;
    }
    RepLauncher::ConfigManager::hardenFilePermissions(dbPath);
    res.ok = true;
    return res;
}

bool DataProtectionManager::restoreFromBackup(const QString &backupPath,
                                              const QString &targetDbPath,
                                              const QString &expectedSha256,
                                              QString *errorOut) const
{
    if (!QFileInfo::exists(backupPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("Archivo de respaldo inexistente: %1").arg(backupPath);
        return false;
    }

    if (!expectedSha256.trimmed().isEmpty()) {
        const QString actualSha = BuildManager::computeFileSha256(backupPath);
        if (actualSha.compare(expectedSha256.trimmed(), Qt::CaseInsensitive) != 0) {
            if (errorOut)
                *errorOut = QStringLiteral("El respaldo no coincide con el SHA-256 esperado");
            return false;
        }
    }

    QString intDetails;
    if (!verifyDatabase(backupPath, &intDetails)) {
        if (errorOut)
            *errorOut = QStringLiteral("El respaldo no supera PRAGMA integrity_check: %1").arg(intDetails);
        return false;
    }

    const QFileInfo dstInfo(targetDbPath);
    QDir().mkpath(dstInfo.absolutePath());
    RepLauncher::ConfigManager::hardenDirPermissions(dstInfo.absolutePath());

    const QString tmpDst = QDir(dstInfo.absolutePath()).filePath(
        QStringLiteral(".%1.restore.%2.tmp").arg(dstInfo.fileName()).arg(QCoreApplication::applicationPid()));
    QFile::remove(tmpDst);
    if (!QFile::copy(backupPath, tmpDst)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo copiar respaldo a archivo temporal de restauración");
        return false;
    }
    RepLauncher::ConfigManager::hardenFilePermissions(tmpDst);
    fsyncPath(tmpDst, false);

    // Retirar WAL/SHM obsoletos antes de promover el archivo restaurado
    QFile::remove(targetDbPath + QStringLiteral("-wal"));
    QFile::remove(targetDbPath + QStringLiteral("-shm"));

#ifdef Q_OS_UNIX
    if (::rename(QFile::encodeName(tmpDst).constData(), QFile::encodeName(targetDbPath).constData()) != 0) {
        QFile::remove(tmpDst);
        if (errorOut)
            *errorOut = QStringLiteral("Error promoviendo BD restaurada: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    RepLauncher::ConfigManager::hardenFilePermissions(targetDbPath);
    fsyncPath(dstInfo.absolutePath(), true);
#else
    QFile::remove(targetDbPath);
    if (!QFile::rename(tmpDst, targetDbPath)) {
        QFile::remove(tmpDst);
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo renombrar archivo restaurado");
        return false;
    }
#endif

    return verifyDatabase(targetDbPath, errorOut);
}

} // namespace RepUpdater
