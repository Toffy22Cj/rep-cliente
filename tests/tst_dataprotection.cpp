#include <QtTest>

#include "DataProtectionManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <sqlite3.h>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

QString writeExecScript(const QString &path, const QByteArray &body)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(body);
        f.close();
    }
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(path).constData(), 0755);
#endif
    return path;
}

int queryCount(const QString &dbPath, const char *sql)
{
    sqlite3 *db = nullptr;
    if (sqlite3_open_v2(QFile::encodeName(dbPath).constData(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
        return -1;
    sqlite3_stmt *stmt = nullptr;
    int val = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW)
        val = sqlite3_column_int(stmt, 0);
    if (stmt)
        sqlite3_finalize(stmt);
    sqlite3_close(db);
    return val;
}

} // namespace

class TestDataProtection : public QObject
{
    Q_OBJECT

private slots:
    void backupOnlineDryRunSqlxYRestauracionProtegida()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString dbPath = root.filePath(QStringLiteral("datos/rep.db"));
        const QString bakDir = root.filePath(QStringLiteral("backups"));
        const QString stateDir = root.filePath(QStringLiteral("state"));
        QDir().mkpath(QFileInfo(dbPath).absolutePath());

        // 1. Crear BD inicial en modo WAL con esquema compatible con _sqlx_migrations
        sqlite3 *liveDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(dbPath).constData(), &liveDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(
                     liveDb,
                     "PRAGMA journal_mode=WAL;"
                     "CREATE TABLE _sqlx_migrations(version BIGINT PRIMARY KEY, description TEXT NOT NULL, "
                     "installed_on TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP, success BOOLEAN NOT NULL, "
                     "checksum BLOB NOT NULL, execution_time BIGINT NOT NULL);"
                     "INSERT INTO _sqlx_migrations(version, description, success, checksum, execution_time) "
                     "VALUES (1, 'init', 1, X'0102', 0);"
                     "CREATE TABLE estudiantes(id INTEGER PRIMARY KEY, nombre TEXT);"
                     "INSERT INTO estudiantes(nombre) VALUES ('Laura'), ('Mateo');",
                     nullptr, nullptr, nullptr),
                 SQLITE_OK);

        DataProtectionManager dpm;

        // 2. Respaldo online con WAL activo + SHA-256 + registro last-backup.json
        const ProtectedBackupRecord hotRec = dpm.createVerifiedBackup(dbPath, bakDir, true, 5, stateDir);
        QVERIFY2(hotRec.ok, qPrintable(hotRec.errorMessage));
        QCOMPARE(hotRec.onlineMode, true);
        QCOMPARE(hotRec.sha256.size(), 64);
        QVERIFY(QFileInfo::exists(QDir(stateDir).filePath(QStringLiteral("last-backup.json"))));
        sqlite3_close(liveDb);

        QCOMPARE(DataProtectionManager::listSqlxMigrations(dbPath), QStringList{QStringLiteral("1_init")});

        // 3. Dry-run SQLx exitoso con binario candidato (`--migrate-only`) sobre copia aislada
        const QString okCandidate = writeExecScript(
            root.filePath(QStringLiteral("bin/rep-server-ok")),
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            "if [[ \"${1:-}\" != \"--migrate-only\" ]]; then exit 2; fi\n"
            "db=\"${DATABASE_URL#sqlite://}\"\n"
            "db=\"${db%%\\?*}\"\n"
            "sqlite3 \"$db\" \"INSERT INTO _sqlx_migrations(version, description, success, checksum, execution_time) VALUES (2, 'add_notas', 1, X'0304', 1); CREATE TABLE notas_extra(id INT);\"\n"
            "exit 0\n");

        const MigrationDryRunResult dryOk = dpm.dryRunMigrationsWithCandidate(
            dbPath, okCandidate, bakDir, false, true, 5);
        QVERIFY2(dryOk.ok, qPrintable(dryOk.errorMessage));
        QCOMPARE(dryOk.dryRunPassed, true);
        QCOMPARE(dryOk.backupCreated, true);
        QCOMPARE(dryOk.beforeSqlxVersions, QStringList{QStringLiteral("1_init")});
        QCOMPARE(dryOk.afterSqlxVersions,
                 (QStringList{QStringLiteral("1_init"), QStringLiteral("2_add_notas")}));
        // La BD de producción NO fue tocada durante el dry-run
        QCOMPARE(DataProtectionManager::listSqlxMigrations(dbPath), QStringList{QStringLiteral("1_init")});
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM notas_extra;"), -1);

        // 4. Dry-run SQLx fallido con candidato roto: falla y mantiene producción intacta
        const QString badCandidate = writeExecScript(
            root.filePath(QStringLiteral("bin/rep-server-bad")),
            "#!/usr/bin/env bash\necho 'SQLx migration checksum mismatch' >&2\nexit 1\n");

        const MigrationDryRunResult dryBad = dpm.dryRunMigrationsWithCandidate(
            dbPath, badCandidate, bakDir, false, true, 5);
        QCOMPARE(dryBad.ok, false);
        QCOMPARE(dryBad.dryRunPassed, false);
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 2);

        // 5. Restauración rechazada si backendRunning=true o SHA-256 inválido; exitosa con backend detenido
        QString restoreErr;
        QVERIFY(!dpm.restoreFromBackup(hotRec.backupPath, dbPath, hotRec.sha256, /*backendRunning=*/true, &restoreErr));
        QVERIFY(!dpm.restoreFromBackup(hotRec.backupPath, dbPath, QStringLiteral("0000_sha_invalido"), false, &restoreErr));

        // Alterar BD real y comprobar restauración atómica desde respaldo verificado
        sqlite3 *mutDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(dbPath).constData(), &mutDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(mutDb, "DELETE FROM estudiantes;", nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(mutDb);
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 0);

        QVERIFY2(dpm.restoreFromBackup(hotRec.backupPath, dbPath, hotRec.sha256, /*backendRunning=*/false, &restoreErr),
                 qPrintable(restoreErr));
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 2);
    }

    void corrupcionBaseDeDatosEscriturasConcurrentesWALYRetencion()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());
        DataProtectionManager dpm;

        // 1. Base de datos corrupta: verifyDatabase y createVerifiedBackup deben fallar sin dejar .tmp
        const QString corruptPath = root.filePath(QStringLiteral("corrupt/rep.db"));
        const QString bakDir = root.filePath(QStringLiteral("backups"));
        QDir().mkpath(QFileInfo(corruptPath).absolutePath());
        {
            QFile f(corruptPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("ESTO NO ES UN ARCHIVO SQLITE VALIDO 1234567890");
            f.close();
        }
        QString details;
        QVERIFY(!dpm.verifyDatabase(corruptPath, &details));
        const ProtectedBackupRecord corruptBak = dpm.createVerifiedBackup(corruptPath, bakDir, false, 3);
        QCOMPARE(corruptBak.ok, false);
        QVERIFY(QDir(bakDir).entryList({QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden).isEmpty());
        // restoreFromBackup también rechaza restaurar un respaldo corrupto
        QString restErr;
        QVERIFY(!dpm.restoreFromBackup(corruptPath, root.filePath(QStringLiteral("target/rep.db")), {}, false, &restErr));

        // 2. Escrituras concurrentes en WAL mientras se generan múltiples backups con retención=2
        const QString walDb = root.filePath(QStringLiteral("wal/rep.db"));
        QDir().mkpath(QFileInfo(walDb).absolutePath());
        sqlite3 *writer = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(walDb).constData(), &writer), SQLITE_OK);
        sqlite3_busy_timeout(writer, 5000);
        QCOMPARE(sqlite3_exec(writer, "PRAGMA journal_mode=WAL; CREATE TABLE registros(id INTEGER PRIMARY KEY, v INT);", nullptr, nullptr, nullptr), SQLITE_OK);

        for (int i = 1; i <= 4; ++i) {
            const QByteArray sql = QStringLiteral("INSERT INTO registros(v) VALUES (%1);").arg(i).toUtf8();
            QCOMPARE(sqlite3_exec(writer, sql.constData(), nullptr, nullptr, nullptr), SQLITE_OK);
            const ProtectedBackupRecord rec = dpm.createVerifiedBackup(walDb, bakDir, /*backendRunning=*/true, /*retentionCount=*/2);
            QVERIFY2(rec.ok, qPrintable(rec.errorMessage));
            QVERIFY(dpm.verifyDatabase(rec.backupPath));
            QTest::qWait(5);
        }
        sqlite3_close(writer);

        // Retención estricta: solo deben quedar 2 backups en bakDir
        const QStringList remaining = QDir(bakDir).entryList({QStringLiteral("rep-backup-*.db")}, QDir::Files);
        QCOMPARE(remaining.size(), 2);
    }
};

QTEST_MAIN(TestDataProtection)
#include "tst_dataprotection.moc"
