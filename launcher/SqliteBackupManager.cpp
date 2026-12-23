#include "SqliteBackupManager.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <sqlite3.h>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepLauncher {

namespace {

bool fsyncFilePath(const QString &path)
{
#ifdef Q_OS_UNIX
    const QByteArray native = QFile::encodeName(path);
    const int fd = ::open(native.constData(), O_RDONLY);
    if (fd < 0)
        return false;
    const int rc = ::fsync(fd);
    ::close(fd);
    return rc == 0;
#else
    Q_UNUSED(path);
    return true;
#endif
}

void fsyncDirectory(const QString &dirPath)
{
#ifdef Q_OS_UNIX
    const QByteArray native = QFile::encodeName(dirPath);
    const int fd = ::open(native.constData(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#else
    Q_UNUSED(dirPath);
#endif
}

bool createPrivateTempFile(const QString &tempPath, QString *errorOut)
{
#ifdef Q_OS_UNIX
    const QByteArray native = QFile::encodeName(tempPath);
    const int fd = ::open(native.constData(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear el archivo temporal de respaldo: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    ::fchmod(fd, 0600);
    ::close(fd);
    return true;
#else
    QFile f(tempPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        if (errorOut)
            *errorOut = f.errorString();
        return false;
    }
    f.close();
    QFile::setPermissions(tempPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
#endif
}

bool runIntegrityCheck(sqlite3 *db, QString *detailsOut)
{
    sqlite3_stmt *stmt = nullptr;
    const int rc = sqlite3_prepare_v2(db, "PRAGMA integrity_check;", -1, &stmt, nullptr);
    if (rc != SQLITE_OK || !stmt) {
        if (detailsOut)
            *detailsOut = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }

    QStringList results;
    int stepRc = SQLITE_OK;
    while ((stepRc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const unsigned char *txt = sqlite3_column_text(stmt, 0);
        if (txt)
            results.append(QString::fromUtf8(reinterpret_cast<const char *>(txt)));
    }
    sqlite3_finalize(stmt);

    if (stepRc != SQLITE_DONE) {
        if (detailsOut)
            *detailsOut = QString::fromUtf8(sqlite3_errmsg(db));
        return false;
    }

    const bool ok = (results.size() == 1 && results.first().compare(QStringLiteral("ok"), Qt::CaseInsensitive) == 0);
    if (detailsOut)
        *detailsOut = results.join(QStringLiteral("; "));
    return ok;
}

} // namespace

bool SqliteBackupManager::verifyIntegrity(const QString &dbPath, QString *detailsOut)
{
    const QFileInfo info(dbPath);
    if (!info.exists() || !info.isFile()) {
        if (detailsOut)
            *detailsOut = QStringLiteral("El archivo de base de datos no existe: %1").arg(dbPath);
        return false;
    }

    sqlite3 *db = nullptr;
    const QByteArray native = QFile::encodeName(info.absoluteFilePath());
    const int rc = sqlite3_open_v2(native.constData(), &db, SQLITE_OPEN_READONLY, nullptr);
    if (rc != SQLITE_OK || !db) {
        if (detailsOut)
            *detailsOut = db ? QString::fromUtf8(sqlite3_errmsg(db))
                             : QStringLiteral("No se pudo abrir la base de datos SQLite");
        if (db)
            sqlite3_close(db);
        return false;
    }

    sqlite3_busy_timeout(db, 5000);
    const bool ok = runIntegrityCheck(db, detailsOut);
    sqlite3_close(db);
    return ok;
}

BackupResult SqliteBackupManager::createBackup(const QString &sourceDbPath,
                                               const QString &backupDir,
                                               bool backendRunning,
                                               int retentionCount)
{
    BackupResult result;
    result.onlineMode = backendRunning;

    const QFileInfo srcInfo(sourceDbPath);
    if (!srcInfo.exists() || !srcInfo.isFile()) {
        result.errorMessage = QStringLiteral("No existe la base de datos SQLite en: %1").arg(sourceDbPath);
        return result;
    }

    QDir bDir(backupDir);
    if (!bDir.exists() && !bDir.mkpath(QStringLiteral("."))) {
        result.errorMessage = QStringLiteral("No se pudo crear el directorio de respaldos: %1").arg(backupDir);
        return result;
    }
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(bDir.absolutePath()).constData(), 0700);
#endif

    // En modo en frío (backend detenido), validamos integridad del origen antes de copiar
    if (!backendRunning) {
        QString integrityDetails;
        if (!verifyIntegrity(srcInfo.absoluteFilePath(), &integrityDetails)) {
            result.errorMessage = QStringLiteral("La base de datos de origen falló la verificación de integridad: %1")
                                      .arg(integrityDetails);
            return result;
        }
    }

    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    const QString finalName = QStringLiteral("rep-backup-%1.db").arg(stamp);
    const QString finalPath = bDir.filePath(finalName);
    const QString tempPath = bDir.filePath(QStringLiteral(".%1.%2.tmp")
                                               .arg(finalName)
                                               .arg(QCoreApplication::applicationPid()));

    QString tempErr;
    if (!createPrivateTempFile(tempPath, &tempErr)) {
        result.errorMessage = tempErr;
        return result;
    }

    auto cleanupTemp = [&tempPath]() {
        QFile::remove(tempPath);
        QFile::remove(tempPath + QStringLiteral("-wal"));
        QFile::remove(tempPath + QStringLiteral("-shm"));
    };

    sqlite3 *srcDb = nullptr;
    sqlite3 *dstDb = nullptr;

    const QByteArray srcNative = QFile::encodeName(srcInfo.absoluteFilePath());
    const QByteArray dstNative = QFile::encodeName(tempPath);

    if (sqlite3_open_v2(srcNative.constData(), &srcDb, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK || !srcDb) {
        result.errorMessage = QStringLiteral("Error abriendo origen SQLite: %1")
                                  .arg(srcDb ? QString::fromUtf8(sqlite3_errmsg(srcDb)) : QStringLiteral("sin memoria"));
        if (srcDb)
            sqlite3_close(srcDb);
        cleanupTemp();
        return result;
    }
    sqlite3_busy_timeout(srcDb, 5000);

    if (sqlite3_open_v2(dstNative.constData(), &dstDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK || !dstDb) {
        result.errorMessage = QStringLiteral("Error creando destino SQLite: %1")
                                  .arg(dstDb ? QString::fromUtf8(sqlite3_errmsg(dstDb)) : QStringLiteral("sin memoria"));
        if (dstDb)
            sqlite3_close(dstDb);
        sqlite3_close(srcDb);
        cleanupTemp();
        return result;
    }
    sqlite3_busy_timeout(dstDb, 5000);

    sqlite3_backup *backup = sqlite3_backup_init(dstDb, "main", srcDb, "main");
    if (!backup) {
        result.errorMessage = QStringLiteral("Error iniciando API sqlite3_backup: %1")
                                  .arg(QString::fromUtf8(sqlite3_errmsg(dstDb)));
        sqlite3_close(dstDb);
        sqlite3_close(srcDb);
        cleanupTemp();
        return result;
    }

    // Copiar en bloques de 64 páginas para no bloquear escrituras concurrentes en modo online (WAL)
    constexpr int kPagesPerStep = 64;
    constexpr int kMaxBusyRetries = 200; // ~2 s acumulados ante contención alta
    int busyRetries = 0;
    int stepRc = SQLITE_OK;

    do {
        stepRc = sqlite3_backup_step(backup, kPagesPerStep);
        result.totalPages = sqlite3_backup_pagecount(backup);
        result.pagesCopied = result.totalPages - sqlite3_backup_remaining(backup);

        if (stepRc == SQLITE_BUSY || stepRc == SQLITE_LOCKED) {
            if (++busyRetries > kMaxBusyRetries)
                break;
            sqlite3_sleep(10);
        } else if (stepRc == SQLITE_OK && backendRunning) {
            // Breve pausa cooperativa en hardware de 2 núcleos (Celeron N4500)
            sqlite3_sleep(5);
        }
    } while (stepRc == SQLITE_OK || stepRc == SQLITE_BUSY || stepRc == SQLITE_LOCKED);

    const int finishRc = sqlite3_backup_finish(backup);
    sqlite3_close(srcDb);

    if (stepRc != SQLITE_DONE || finishRc != SQLITE_OK) {
        result.errorMessage = QStringLiteral("Fallo en backup SQLite (step=%1, finish=%2): %3")
                                  .arg(stepRc)
                                  .arg(finishRc)
                                  .arg(QString::fromUtf8(sqlite3_errmsg(dstDb)));
        sqlite3_close(dstDb);
        cleanupTemp();
        return result;
    }

    // Verificar integridad completa sobre el archivo respaldado antes de promoverlo
    QString dstIntegrity;
    const bool integrityOk = runIntegrityCheck(dstDb, &dstIntegrity);
    sqlite3_close(dstDb);

    if (!integrityOk) {
        result.errorMessage = QStringLiteral("El respaldo generado no superó PRAGMA integrity_check: %1")
                                  .arg(dstIntegrity);
        cleanupTemp();
        return result;
    }

    // Sincronizar a disco, asegurar permisos 0600 y renombrar atómicamente
    fsyncFilePath(tempPath);
#ifdef Q_OS_UNIX
    ::chmod(dstNative.constData(), 0600);
    const QByteArray finalNative = QFile::encodeName(finalPath);
    if (::rename(dstNative.constData(), finalNative.constData()) != 0) {
        result.errorMessage = QStringLiteral("No se pudo renombrar atómicamente el respaldo: %1")
                                  .arg(QString::fromLocal8Bit(std::strerror(errno)));
        cleanupTemp();
        return result;
    }
    ::chmod(finalNative.constData(), 0600);
    fsyncDirectory(bDir.absolutePath());
#else
    if (!QFile::rename(tempPath, finalPath)) {
        result.errorMessage = QStringLiteral("No se pudo mover el respaldo a su destino final");
        cleanupTemp();
        return result;
    }
    QFile::setPermissions(finalPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif

    pruneOldBackups(bDir.absolutePath(), retentionCount);

    result.ok = true;
    result.backupFilePath = finalPath;
    return result;
}

void SqliteBackupManager::pruneOldBackups(const QString &backupDir, int retentionCount)
{
    if (retentionCount <= 0)
        return;

    QDir dir(backupDir);
    const QFileInfoList files = dir.entryInfoList(
        {QStringLiteral("rep-backup-*.db")},
        QDir::Files | QDir::NoSymLinks,
        QDir::Name | QDir::Reversed);

    for (int i = retentionCount; i < files.size(); ++i)
        QFile::remove(files.at(i).absoluteFilePath());
}

} // namespace RepLauncher
