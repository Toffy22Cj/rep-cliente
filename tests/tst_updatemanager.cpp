#include <QtTest>

#include "UpdateManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>
#include <sqlite3.h>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

bool runGit(const QString &cwd, const QStringList &args)
{
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_AUTHOR_NAME"), QStringLiteral("REP"));
    env.insert(QStringLiteral("GIT_AUTHOR_EMAIL"), QStringLiteral("rep@local"));
    env.insert(QStringLiteral("GIT_COMMITTER_NAME"), QStringLiteral("REP"));
    env.insert(QStringLiteral("GIT_COMMITTER_EMAIL"), QStringLiteral("rep@local"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("git"), args);
    return p.waitForStarted(5000) && p.waitForFinished(20000) && p.exitCode() == 0;
}

bool writeFile(const QString &path, const QByteArray &data, bool exec = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(data) == data.size());
    f.close();
#ifdef Q_OS_UNIX
    if (exec)
        ::chmod(QFile::encodeName(path).constData(), 0755);
#else
    Q_UNUSED(exec);
#endif
    return ok;
}

} // namespace

class TestUpdateManager : public QObject
{
    Q_OBJECT

private slots:
    // 1. Flujo completo: Git commit -> staging -> CMake build -> ReleaseManager -> HealthCheck -> SUCCESS + history + rollback ante fallo
    void cicloCompletoExitoYRollbackAutomaticoPorHealthCheck()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString bare = root.filePath(QStringLiteral("client.git"));
        const QString seed = root.filePath(QStringLiteral("seed"));
        const QString local = root.filePath(QStringLiteral("local-client"));

        QVERIFY(runGit(tmp.path(), {QStringLiteral("init"), QStringLiteral("--bare"), QStringLiteral("-b"), QStringLiteral("main"), bare}));
        QVERIFY(runGit(tmp.path(), {QStringLiteral("init"), QStringLiteral("-b"), QStringLiteral("main"), seed}));
        QVERIFY(runGit(seed, {QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), bare}));

        const QByteArray cmake = R"CMAKE(
cmake_minimum_required(VERSION 3.16)
project(MiniClient LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
option(REP_BUILD_LAUNCHER "" ON)
option(REP_BUILD_UPDATER "" ON)
option(REP_BUILD_TESTS "" OFF)
add_executable(appRep main.cpp)
)CMAKE";
        QVERIFY(writeFile(QDir(seed).filePath(QStringLiteral("CMakeLists.txt")), cmake));
        QVERIFY(writeFile(QDir(seed).filePath(QStringLiteral("main.cpp")), "int main(){ return 0; }\n"));
        QVERIFY(runGit(seed, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGit(seed, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("v1")}));
        QVERIFY(runGit(seed, {QStringLiteral("push"), QStringLiteral("-u"), QStringLiteral("origin"), QStringLiteral("main")}));
        QVERIFY(runGit(tmp.path(), {QStringLiteral("clone"), QStringLiteral("-b"), QStringLiteral("main"), bare, local}));

        // Crear BD SQLite para comprobar que sobrevive intacta a actualización y rollback
        const QString dbPath = root.filePath(QStringLiteral("data/datos/rep.db"));
        const QString bakDir = root.filePath(QStringLiteral("backups"));
        QDir().mkpath(QFileInfo(dbPath).absolutePath());
        sqlite3 *db = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(dbPath).constData(), &db), SQLITE_OK);
        QCOMPARE(sqlite3_exec(db, "CREATE TABLE alumnos(id INT); INSERT INTO alumnos VALUES (101);", nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);

        UpdateConfig cfg;
        cfg.topology = RepoTopology::MultiRepo;
        cfg.versionsDir = root.filePath(QStringLiteral("opt/versions"));
        cfg.stagingDir = root.filePath(QStringLiteral("opt/staging"));
        cfg.stateDir = root.filePath(QStringLiteral("var/update-state"));
        cfg.logDir = root.filePath(QStringLiteral("var/log"));
        cfg.maxJobs = 2;
        cfg.rollbackEnabled = true;
        cfg.repositories = {
            {QStringLiteral("cliente"), local, bare, QStringLiteral("origin"), QStringLiteral("main")},
        };
        const QString currentLink = root.filePath(QStringLiteral("opt/current"));

        // Push v2 al remoto
        QVERIFY(writeFile(QDir(seed).filePath(QStringLiteral("main.cpp")), "int main(){ return 0; } // v2\n"));
        QVERIFY(runGit(seed, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGit(seed, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("v2")}));
        QVERIFY(runGit(seed, {QStringLiteral("push"), QStringLiteral("origin"), QStringLiteral("main")}));

        UpdateManager mgr(cfg);
        UpdateRunOptions opts;
        opts.activate = true;
        opts.currentLinkPath = currentLink;
        opts.sqliteDbPath = dbPath;
        opts.backupDir = bakDir;
        opts.runBackendTests = false;
        opts.runClientTests = false;
        opts.minFreeDiskMb = 10;

        // A. Actualización exitosa a v2
        const UpdateTransactionRecord r1 = mgr.runUpdate(opts);
        QCOMPARE(r1.state, UpdateState::Success);
        QVERIFY(!r1.activatedReleaseId.isEmpty());
        QVERIFY(!r1.backupPath.isEmpty());
        QVERIFY(QFileInfo::exists(QDir(currentLink).filePath(QStringLiteral("bin/appRep"))));
        QCOMPARE(mgr.readHistory().size(), 1);

        const QString v2Release = r1.activatedReleaseId;

        // B. Push v3 y simular fallo en restartServiceHook -> debe disparar ROLLBACK automático a v2!
        QVERIFY(writeFile(QDir(seed).filePath(QStringLiteral("main.cpp")), "int main(){ return 0; } // v3\n"));
        QVERIFY(runGit(seed, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGit(seed, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("v3")}));
        QVERIFY(runGit(seed, {QStringLiteral("push"), QStringLiteral("origin"), QStringLiteral("main")}));

        QStringList hookCalls;
        opts.restartServiceHook = [&](const QString &relId, QString *errOut) -> bool {
            hookCalls.append(relId);
            if (relId != v2Release) {
                if (errOut) *errOut = QStringLiteral("Fallo simulado de arranque en v3");
                return false;
            }
            return true;
        };

        const UpdateTransactionRecord r2 = mgr.runUpdate(opts);
        QCOMPARE(r2.state, UpdateState::Rollback);
        QCOMPARE(r2.rollbackPerformed, true);
        QCOMPARE(r2.restoredReleaseId, v2Release);
        QCOMPARE(hookCalls.size(), 2); // intentó v3, falló y reinició v2

        ReleaseManager rm(cfg.versionsDir, currentLink);
        QCOMPARE(rm.activeReleaseId(), v2Release);
        QCOMPARE(mgr.readHistory().size(), 2);
        QVERIFY(DataProtectionManager().verifyDatabase(dbPath));
    }

    // 2. Prevención de concurrencia (updater.lock) + detección de transacción interrumpida
    void concurrenciaYRecuperacionDeTransaccionInterrumpida()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        UpdateConfig cfg;
        cfg.stateDir = root.filePath(QStringLiteral("state"));
        cfg.versionsDir = root.filePath(QStringLiteral("versions"));
        cfg.stagingDir = root.filePath(QStringLiteral("staging"));
        QDir().mkpath(cfg.stateDir);

        UpdateManager mgr(cfg);

        // Simular otro proceso manteniendo updater.lock
        QLockFile externalLock(mgr.lockFilePath());
        QVERIFY(externalLock.tryLock(0));
        const UpdateTransactionRecord blocked = mgr.runUpdate({});
        QCOMPARE(blocked.state, UpdateState::ActivationFailed);
        QVERIFY(blocked.failureReason.contains(QStringLiteral("updater.lock")));
        externalLock.unlock();

        // Simular apagado inesperado dejando state.json en estado no terminal BUILDING
        QJsonObject crashed;
        crashed.insert(QStringLiteral("transactionId"), QStringLiteral("tx-interrupted-99"));
        crashed.insert(QStringLiteral("state"), QStringLiteral("BUILDING"));
        QVERIFY(writeFile(mgr.stateFilePath(), QJsonDocument(crashed).toJson()));

        UpdateTransactionRecord detected;
        QVERIFY(mgr.hasInterruptedTransaction(&detected));
        QCOMPARE(detected.transactionId, QStringLiteral("tx-interrupted-99"));
        QCOMPARE(detected.state, UpdateState::Building);
    }
};

QTEST_MAIN(TestUpdateManager)
#include "tst_updatemanager.moc"
