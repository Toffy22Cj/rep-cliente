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
#include <QProcess>
#include <QProcessEnvironment>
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

QStringList DataProtectionManager::listSqlxMigrations(const QString &dbPath, QString *errorOut)
{
    QStringList versions;
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(QFile::encodeName(dbPath).constData(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !db) {
        if (errorOut)
            *errorOut = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QStringLiteral("No se pudo abrir SQLite");
        if (db)
            sqlite3_close(db);
        return versions;
    }

    sqlite3_stmt *stmt = nullptr;
    const int rc = sqlite3_prepare_v2(
        db,
        "SELECT version, description FROM _sqlx_migrations WHERE success = 1 ORDER BY version ASC;",
        -1, &stmt, nullptr);
    if (rc == SQLITE_OK && stmt) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const qint64 ver = sqlite3_column_int64(stmt, 0);
            const auto *desc = sqlite3_column_text(stmt, 1);
            const QString descStr = desc ? QString::fromUtf8(reinterpret_cast<const char *>(desc)) : QString();
            versions.append(descStr.isEmpty() ? QString::number(ver)
                                              : QStringLiteral("%1_%2").arg(ver).arg(descStr));
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return versions;
}

MigrationDryRunResult DataProtectionManager::dryRunMigrationsWithCandidate(
    const QString &dbPath,
    const QString &candidateServerBin,
    const QString &backupDir,
    bool backendRunning,
    bool requireBackup,
    int retentionCount,
    int timeoutMs) const
{
    MigrationDryRunResult res;

    const QFileInfo binInfo(candidateServerBin);
    if (!binInfo.exists() || !binInfo.isFile() || !binInfo.isExecutable()) {
        res.errorMessage = QStringLiteral("Binario candidato rep-server inexistente o no ejecutable: %1").arg(candidateServerBin);
        return res;
    }

    res.beforeSqlxVersions = listSqlxMigrations(dbPath);

    // 1. Backup obligatorio antes de cualquier prueba de migración
    if (requireBackup) {
        res.backup = createVerifiedBackup(dbPath, backupDir, backendRunning, retentionCount);
        if (!res.backup.ok) {
            res.errorMessage = QStringLiteral("Backup previo a migración fallido: %1").arg(res.backup.errorMessage);
            return res;
        }
        res.backupCreated = true;
    }

    // 2. Preparar copia temporal aislada de la BD (jamás se toca producción en el dry-run)
    QTemporaryDir dryTmp;
    if (!dryTmp.isValid()) {
        res.errorMessage = QStringLiteral("No se pudo crear directorio temporal para dry-run SQLx");
        return res;
    }
    const QString dryDbPath = QDir(dryTmp.path()).filePath(QStringLiteral("dryrun.db"));
    if (res.backupCreated) {
        if (!QFile::copy(res.backup.backupPath, dryDbPath)) {
            res.errorMessage = QStringLiteral("No se pudo copiar respaldo para dry-run SQLx");
            return res;
        }
    } else {
        const auto tmpBak = RepLauncher::SqliteBackupManager::createBackup(dbPath, dryTmp.path(), backendRunning, 1);
        if (!tmpBak.ok || !QFile::copy(tmpBak.backupFilePath, dryDbPath)) {
            res.errorMessage = QStringLiteral("No se pudo preparar copia temporal para dry-run SQLx");
            return res;
        }
    }

    // 3. Ejecutar el binario candidato real (`rep-server --migrate-only`) sobre la copia temporal
    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("DATABASE_URL"), QStringLiteral("sqlite://%1?mode=rwc").arg(dryDbPath));
    env.insert(QStringLiteral("REP_HOME"), dryTmp.path());
    env.insert(QStringLiteral("REP_DESCUBRIMIENTO"), QStringLiteral("false"));
    env.insert(QStringLiteral("REP_MDNS"), QStringLiteral("false"));
    env.insert(QStringLiteral("REP_HOTSPOT"), QStringLiteral("false"));
    proc.setProcessEnvironment(env);
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.start(binInfo.absoluteFilePath(), {QStringLiteral("--migrate-only")});

    if (!proc.waitForStarted(5000)) {
        res.errorMessage = QStringLiteral("No se pudo iniciar candidato para dry-run SQLx: %1").arg(proc.errorString());
        return res;
    }
    if (!proc.waitForFinished(qMax(2000, timeoutMs))) {
        proc.terminate();
        if (!proc.waitForFinished(2000))
            proc.kill();
        res.errorMessage = QStringLiteral("Timeout ejecutando dry-run SQLx (%1 ms)").arg(timeoutMs);
        return res;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString out = QString::fromUtf8(proc.readAll()).right(600).trimmed();
        res.errorMessage = QStringLiteral("Dry-run SQLx fallido (código=%1; BD de producción intacta): %2")
                               .arg(proc.exitCode())
                               .arg(out);
        return res;
    }

    // 4. Verificar integridad física de la copia tras las migraciones SQLx
    QString postInt;
    if (!verifyDatabase(dryDbPath, &postInt)) {
        res.errorMessage = QStringLiteral("Copia dry-run falló PRAGMA integrity_check tras migrar: %1").arg(postInt);
        return res;
    }

    res.afterSqlxVersions = listSqlxMigrations(dryDbPath);
    res.dryRunPassed = true;
    res.ok = true;
    if (m_logger)
        m_logger->info(QStringLiteral("DataProtectionManager"),
                       QStringLiteral("Dry-run SQLx exitoso (%1 -> %2 migraciones)")
                           .arg(res.beforeSqlxVersions.size())
                           .arg(res.afterSqlxVersions.size()));
    return res;
}

bool DataProtectionManager::restoreFromBackup(const QString &backupPath,
                                              const QString &targetDbPath,
                                              const QString &expectedSha256,
                                              bool backendRunning,
                                              QString *errorOut) const
{
    if (backendRunning) {
        if (errorOut)
            *errorOut = QStringLiteral("No se puede restaurar la base de datos mientras el backend está en ejecución");
        return false;
    }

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

    // Retirar WAL/SHM obsoletos antes de promover el archivo restaurado (backend garantizado detenido)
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
