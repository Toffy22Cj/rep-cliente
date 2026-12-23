#include <QtTest>

#include "DataProtectionManager.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <sqlite3.h>

using namespace RepUpdater;

namespace {

bool writeSql(const QString &path, const QByteArray &sql)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(sql) == sql.size());
    f.close();
    return ok;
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
    void backupOnlineMigracionExitosaIdempotenciaFallidaYRestauracion()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString dbPath = root.filePath(QStringLiteral("datos/rep.db"));
        const QString bakDir = root.filePath(QStringLiteral("backups"));
        const QString stateDir = root.filePath(QStringLiteral("state"));
        const QString migDir = root.filePath(QStringLiteral("migrations"));
        QDir().mkpath(QFileInfo(dbPath).absolutePath());

        // 1. Crear BD inicial en modo WAL con datos escolares
        sqlite3 *liveDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(dbPath).constData(), &liveDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(liveDb, "PRAGMA journal_mode=WAL; CREATE TABLE estudiantes(id INTEGER PRIMARY KEY, nombre TEXT);"
                                      "INSERT INTO estudiantes(nombre) VALUES ('Laura'), ('Mateo');", nullptr, nullptr, nullptr), SQLITE_OK);

        DataProtectionManager dpm;

        // 2. Respaldo online con WAL activo + SHA-256 + registro last-backup.json
        const ProtectedBackupRecord hotRec = dpm.createVerifiedBackup(dbPath, bakDir, true, 5, stateDir);
        QVERIFY2(hotRec.ok, qPrintable(hotRec.errorMessage));
        QCOMPARE(hotRec.onlineMode, true);
        QCOMPARE(hotRec.sha256.size(), 64);
        QVERIFY(QFileInfo::exists(QDir(stateDir).filePath(QStringLiteral("last-backup.json"))));
        sqlite3_close(liveDb);

        // 3. Migración versionada exitosa (con backup previo + dry-run sobre copia)
        QVERIFY(writeSql(QDir(migDir).filePath(QStringLiteral("0001_add_notas.sql")),
                         "CREATE TABLE notas_extra(id INTEGER PRIMARY KEY, valor REAL NOT NULL);"
                         "INSERT INTO notas_extra(valor) VALUES (4.8);"));
        const MigrationResult m1 = dpm.applyMigrations(dbPath, migDir, bakDir, false, true, 5);
        QVERIFY2(m1.ok, qPrintable(m1.errorMessage));
        QCOMPARE(m1.dryRunPassed, true);
        QCOMPARE(m1.backupCreated, true);
        QCOMPARE(m1.appliedVersions, QStringList{QStringLiteral("0001_add_notas.sql")});
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM notas_extra;"), 1);
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 2);

        // 4. Idempotencia: re-ejecutar no vuelve a aplicar 0001
        const MigrationResult m1Repeat = dpm.applyMigrations(dbPath, migDir, bakDir, false, false, 5);
        QVERIFY(m1Repeat.ok);
        QVERIFY(m1Repeat.appliedVersions.isEmpty());
        QCOMPARE(m1Repeat.skippedVersions, QStringList{QStringLiteral("0001_add_notas.sql")});

        // 5. Migración fallida (SQL inválido): falla en dry-run y deja la BD de producción intacta
        QVERIFY(writeSql(QDir(migDir).filePath(QStringLiteral("0002_bad.sql")),
                         "ALTER TABLE estudiantes ADD COLUMN grado INT; ESTO_ES_SQL_INVALIDO;"));
        const MigrationResult mBad = dpm.applyMigrations(dbPath, migDir, bakDir, false, true, 5);
        QCOMPARE(mBad.ok, false);
        QCOMPARE(mBad.dryRunPassed, false);
        QCOMPARE(mBad.failedVersion, QStringLiteral("0002_bad.sql"));
        QCOMPARE(DataProtectionManager::listAppliedMigrations(dbPath), QStringList{QStringLiteral("0001_add_notas.sql")});
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 2);

        // 6. Restauración explícita desde el respaldo previo a migraciones (verificando SHA-256)
        QString restoreErr;
        QVERIFY(!dpm.restoreFromBackup(hotRec.backupPath, dbPath, QStringLiteral("0000_sha_invalido"), &restoreErr));
        QVERIFY2(dpm.restoreFromBackup(hotRec.backupPath, dbPath, hotRec.sha256, &restoreErr), qPrintable(restoreErr));
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM estudiantes;"), 2);
        // Tras restaurar el backup previo a la migración 0001, notas_extra ya no existe (rollback de BD explícito)
        QCOMPARE(queryCount(dbPath, "SELECT COUNT(*) FROM notas_extra;"), -1);
    }
};

QTEST_MAIN(TestDataProtection)
#include "tst_dataprotection.moc"
