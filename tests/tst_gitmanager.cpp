#include <QtTest>

#include "ChangeAnalyzer.h"
#include "GitManager.h"
#include "UpdateConfig.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

bool runGitCmd(const QString &cwd, const QStringList &args, QString *out = nullptr, QString *err = nullptr)
{
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_AUTHOR_NAME"), QStringLiteral("REP Test"));
    env.insert(QStringLiteral("GIT_AUTHOR_EMAIL"), QStringLiteral("test@rep.local"));
    env.insert(QStringLiteral("GIT_COMMITTER_NAME"), QStringLiteral("REP Test"));
    env.insert(QStringLiteral("GIT_COMMITTER_EMAIL"), QStringLiteral("test@rep.local"));
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    p.setProcessEnvironment(env);
    if (!cwd.isEmpty())
        p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("git"), args);
    if (!p.waitForStarted(5000) || !p.waitForFinished(20000))
        return false;
    if (out)
        *out = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    if (err)
        *err = QString::fromUtf8(p.readAllStandardError()).trimmed();
    return p.exitCode() == 0;
}

bool writeTextFile(const QString &path, const QByteArray &content)
{
    const QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(content) == content.size());
    f.close();
    return ok;
}

struct GitFixture
{
    QString bareRemote;
    QString localRepo;
    QString seedWork;
    QString initialCommit;

    bool init(const QTemporaryDir &tmp)
    {
        const QDir root(tmp.path());
        bareRemote = root.filePath(QStringLiteral("remote.git"));
        seedWork = root.filePath(QStringLiteral("seed"));
        localRepo = root.filePath(QStringLiteral("local"));

        if (!runGitCmd(tmp.path(), {QStringLiteral("init"), QStringLiteral("--bare"), QStringLiteral("-b"), QStringLiteral("main"), bareRemote}))
            return false;
        if (!runGitCmd(tmp.path(), {QStringLiteral("init"), QStringLiteral("-b"), QStringLiteral("main"), seedWork}))
            return false;
        if (!runGitCmd(seedWork, {QStringLiteral("remote"), QStringLiteral("add"), QStringLiteral("origin"), bareRemote}))
            return false;
        if (!writeTextFile(QDir(seedWork).filePath(QStringLiteral("README.md")), "# REP\n"))
            return false;
        if (!writeTextFile(QDir(seedWork).filePath(QStringLiteral("src/main.rs")), "fn main() {}\n"))
            return false;
        if (!runGitCmd(seedWork, {QStringLiteral("add"), QStringLiteral(".")}))
            return false;
        if (!runGitCmd(seedWork, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("initial commit")}))
            return false;
        if (!runGitCmd(seedWork, {QStringLiteral("push"), QStringLiteral("-u"), QStringLiteral("origin"), QStringLiteral("main")}))
            return false;
        if (!runGitCmd(seedWork, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &initialCommit))
            return false;
        if (!runGitCmd(tmp.path(), {QStringLiteral("clone"), QStringLiteral("-b"), QStringLiteral("main"), bareRemote, localRepo}))
            return false;
        return true;
    }

    RepoTarget target(const QString &name = QStringLiteral("backend")) const
    {
        RepoTarget t;
        t.name = name;
        t.localPath = localRepo;
        t.expectedRemoteUrl = bareRemote;
        t.remoteName = QStringLiteral("origin");
        t.branch = QStringLiteral("main");
        return t;
    }
};

} // namespace

class TestGitManager : public QObject
{
    Q_OBJECT

private slots:
    // 1 y 4. Repositorio existente sin actualizaciones
    void repositorioExistenteSinActualizaciones()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        GitManager gm;
        const GitCheckResult res = gm.checkForUpdates(fx.target());
        QCOMPARE(res.status, GitStatus::UpToDate);
        QCOMPARE(res.currentBranch, QStringLiteral("main"));
        QCOMPARE(res.localCommit, fx.initialCommit);
        QCOMPARE(res.remoteCommit, fx.initialCommit);
        QVERIFY(res.changedFiles.isEmpty());
    }

    // 2. Repositorio inexistente (directorio faltante o sin .git)
    void repositorioInexistente()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        GitManager gm;
        RepoTarget missing;
        missing.name = QStringLiteral("backend");
        missing.localPath = root.filePath(QStringLiteral("no-existe"));
        missing.expectedRemoteUrl = QStringLiteral("https://example.invalid/rep.git");
        QCOMPARE(gm.checkForUpdates(missing).status, GitStatus::RepoMissing);

        const QString plainDir = root.filePath(QStringLiteral("sin-git"));
        QVERIFY(QDir().mkpath(plainDir));
        missing.localPath = plainDir;
        QCOMPARE(gm.checkForUpdates(missing).status, GitStatus::RepoMissing);
    }

    // 3. Sin conexión remota
    void sinConexionRemota()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Puerto 1 en loopback con HTTPS rechaza inmediatamente la conexión TCP (manteniendo http:// bloqueado)
        const QString unreachableUrl = QStringLiteral("https://127.0.0.1:1/rep.git");
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), unreachableUrl}));

        RepoTarget t = fx.target();
        t.expectedRemoteUrl = unreachableUrl;

        GitManager gm;
        const GitCheckResult res = gm.checkForUpdates(t, 5000);
        QCOMPARE(res.status, GitStatus::NoConnection);

        // Verificar además que un transporte inseguro (http://) es rechazado como InvalidRemote
        const QString insecureUrl = QStringLiteral("http://127.0.0.1:1/rep.git");
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("origin"), insecureUrl}));
        t.expectedRemoteUrl = insecureUrl;
        QCOMPARE(gm.checkForUpdates(t, 5000).status, GitStatus::InvalidRemote);
    }

    // 5. Nuevos commits + detección exacta de archivos (A, M, D, R)
    void nuevosCommitsYDeteccionDeArchivos()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Publicar nuevo commit en seedWork -> push origin main
        QVERIFY(QDir(fx.seedWork).mkpath(QStringLiteral("docs")));
        QVERIFY(writeTextFile(QDir(fx.seedWork).filePath(QStringLiteral("src/main.rs")), "fn main() { println!(\"v2\"); }\n"));
        QVERIFY(writeTextFile(QDir(fx.seedWork).filePath(QStringLiteral("migrations/sqlite/0002_update.sql")), "CREATE TABLE t2(id INT);\n"));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("mv"), QStringLiteral("README.md"), QStringLiteral("docs/README.md")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("add"), QStringLiteral("-A")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("feat: v2 + migration")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("push"), QStringLiteral("origin"), QStringLiteral("main")}));

        QString expectedRemote;
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &expectedRemote));

        GitManager gm;
        const GitCheckResult res = gm.checkForUpdates(fx.target());
        QCOMPARE(res.status, GitStatus::UpdateAvailable);
        QCOMPARE(res.localCommit, fx.initialCommit);
        QCOMPARE(res.remoteCommit, expectedRemote);
        QCOMPARE(res.fastForwardPossible, true);
        QCOMPARE(res.changedFiles.size(), 3);

        // Confirmar que HEAD local NO se modificó automáticamente
        QString stillHead;
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &stillHead));
        QCOMPARE(stillHead, fx.initialCommit);

        // Confirmar impacto en ChangeAnalyzer
        const ChangeImpact impact = ChangeAnalyzer::analyze(RepoTopology::MultiRepo, {res});
        QCOMPARE(impact.rebuildBackend, true);
        QCOMPARE(impact.runMigrations, true);
        QCOMPARE(impact.rebuildDesktopClient, false);
        QCOMPARE(impact.migrationFiles.size(), 1);
    }

    // 6. Modificaciones locales inesperadas (tracked y untracked) -> rechazadas sin tocar datos locales
    void modificacionesLocalesInesperadas()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Archivo rastreado modificado localmente
        const QString tracked = QDir(fx.localRepo).filePath(QStringLiteral("src/main.rs"));
        QVERIFY(writeTextFile(tracked, "// cambio local no autorizado\n"));

        GitManager gm;
        const GitCheckResult resTracked = gm.checkForUpdates(fx.target());
        QCOMPARE(resTracked.status, GitStatus::LocalChanges);
        QVERIFY(!resTracked.dirtyFiles.isEmpty());

        // Verificar que GitManager NO ejecutó reset --hard ni borró el archivo local
        QFile f(tracked);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("cambio local no autorizado"));
        f.close();

        // Restaurar rastreado y probar archivo sin seguimiento (untracked)
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("checkout"), QStringLiteral("--"), QStringLiteral("src/main.rs")}));
        QVERIFY(writeTextFile(QDir(fx.localRepo).filePath(QStringLiteral("archivo_extra.tmp")), "local\n"));

        const GitCheckResult resUntracked = gm.checkForUpdates(fx.target());
        QCOMPARE(resUntracked.status, GitStatus::LocalChanges);
    }

    // 7. Remoto incorrecto y rama incorrecta (nunca cambia de rama automáticamente)
    void remotoIncorrectoYRamaIncorrecta()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        GitManager gm;

        // Remoto esperado distinto del configurado
        RepoTarget wrongRemote = fx.target();
        wrongRemote.expectedRemoteUrl = QStringLiteral("git@github.com:OtroOrg/otro-repo.git");
        QCOMPARE(gm.checkForUpdates(wrongRemote).status, GitStatus::InvalidRemote);

        // Rama local distinta a main
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("checkout"), QStringLiteral("-b"), QStringLiteral("develop")}));
        const GitCheckResult resBranch = gm.checkForUpdates(fx.target());
        QCOMPARE(resBranch.status, GitStatus::WrongBranch);
        QCOMPARE(resBranch.currentBranch, QStringLiteral("develop"));

        // Confirmar que NO cambió automáticamente de vuelta a main
        QString cur;
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("HEAD")}, &cur));
        QCOMPARE(cur, QStringLiteral("develop"));
    }

    // 8. Conflicto de referencias (historial divergente) -> RefConflict, nunca reset --hard
    void conflictoDeReferenciasHistorialDivergente()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Commit remoto en origin/main
        QVERIFY(writeTextFile(QDir(fx.seedWork).filePath(QStringLiteral("src/main.rs")), "// remoto\n"));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("remoto")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("push"), QStringLiteral("origin"), QStringLiteral("main")}));

        // Commit local divergente en localRepo
        QVERIFY(writeTextFile(QDir(fx.localRepo).filePath(QStringLiteral("src/local_only.rs")), "// local\n"));
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("local divergente")}));

        QString localDivCommit;
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &localDivCommit));

        GitManager gm;
        const GitCheckResult res = gm.checkForUpdates(fx.target());
        QCOMPARE(res.status, GitStatus::RefConflict);
        QCOMPARE(res.fastForwardPossible, false);

        // Verificar que el commit local se conservó intacto (sin reset --hard)
        QString afterHead;
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &afterHead));
        QCOMPARE(afterHead, localDivCommit);
    }

    // 9. Repositorio corrupto
    void repositorioCorrupto()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Corromper .git/HEAD
        QVERIFY(writeTextFile(QDir(fx.localRepo).filePath(QStringLiteral(".git/HEAD")), "corrupto-sin-ref\n"));

        GitManager gm;
        const GitCheckResult res = gm.checkForUpdates(fx.target());
        QCOMPARE(res.status, GitStatus::RepoCorrupted);
    }

    // Seguridad: hooks Git maliciosos nunca se ejecutan + exportCommitToDirectory + advanceFastForwardOnly
    void exportacionInmutableFastForwardYProteccionHooks()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        // Instalar un hook post-merge malicioso en .git/hooks que dejaría una marca si llegara a ejecutarse
        const QString hookMarker = QDir(tmp.path()).filePath(QStringLiteral("HOOK_EJECUTADO"));
        const QString hookPath = QDir(fx.localRepo).filePath(QStringLiteral(".git/hooks/post-merge"));
        QVERIFY(writeTextFile(hookPath, QStringLiteral("#!/bin/sh\ntouch '%1'\n").arg(hookMarker).toUtf8()));
#ifdef Q_OS_UNIX
        ::chmod(QFile::encodeName(hookPath).constData(), 0755);
#endif

        // Nuevo commit en remoto
        QVERIFY(writeTextFile(QDir(fx.seedWork).filePath(QStringLiteral("src/lib.rs")), "pub const V: u32 = 2;\n"));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("feat: v2")}));
        QVERIFY(runGitCmd(fx.seedWork, {QStringLiteral("push"), QStringLiteral("origin"), QStringLiteral("main")}));

        GitManager gm;
        const GitCheckResult check = gm.checkForUpdates(fx.target());
        QCOMPARE(check.status, GitStatus::UpdateAvailable);

        // Exportar commit objetivo a staging sin modificar localRepo
        const QString staging = QDir(tmp.path()).filePath(QStringLiteral("staging-tx1"));
        QString err;
        QVERIFY2(gm.exportCommitToDirectory(fx.localRepo, check.remoteCommit, staging, &err), qPrintable(err));
        QVERIFY(QFileInfo::exists(QDir(staging).filePath(QStringLiteral("src/lib.rs"))));
        QVERIFY(!QFileInfo::exists(QDir(staging).filePath(QStringLiteral(".git"))));

        // Avanzar rama con --ff-only
        QVERIFY2(gm.advanceFastForwardOnly(fx.target(), check.localCommit, check.remoteCommit, &err), qPrintable(err));
        QString newHead;
        QVERIFY(runGitCmd(fx.localRepo, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &newHead));
        QCOMPARE(newHead, check.remoteCommit);

        // El hook post-merge jamás debió ejecutarse (core.hooksPath=/dev/null)
        QVERIFY2(!QFileInfo::exists(hookMarker), "Un hook no confiable del repositorio fue ejecutado!");

        // Rechazar avance si expectedFromCommit ya no coincide con HEAD
        QVERIFY(!gm.advanceFastForwardOnly(fx.target(), check.localCommit, check.remoteCommit, &err));
    }

    // 10. Reglas de reconstrucción de ChangeAnalyzer (MultiRepo y Monorepo, móvil y docs excluidos)
    void analisisDeCambiosMultiRepoYMonorepo()
    {
        // A. Solo backend
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("backend"), RepoTopology::MultiRepo,
                {{QStringLiteral("M"), QStringLiteral("src/routes/notas.rs"), {}}});
            QCOMPARE(i.rebuildBackend, true);
            QCOMPARE(i.rebuildDesktopClient, false);
            QCOMPARE(i.selfUpdateLauncher, false);
            QCOMPARE(i.selfUpdateUpdater, false);
            QCOMPARE(i.runMigrations, false);
        }

        // B. Solo cliente escritorio
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("cliente"), RepoTopology::MultiRepo,
                {{QStringLiteral("M"), QStringLiteral("qml/pages/LoginPage.qml"), {}}});
            QCOMPARE(i.rebuildBackend, false);
            QCOMPARE(i.rebuildDesktopClient, true);
            QCOMPARE(i.selfUpdateLauncher, false);
            QCOMPARE(i.selfUpdateUpdater, false);
        }

        // C. Cambios exclusivos de aplicación móvil -> CERO reconstrucciones automáticas
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("cliente"), RepoTopology::MultiRepo,
                {
                    {QStringLiteral("M"), QStringLiteral("android/AndroidManifest.xml"), {}},
                    {QStringLiteral("M"), QStringLiteral("qml/movil/LoginMovil.qml"), {}},
                    {QStringLiteral("M"), QStringLiteral("docs/ANDROID.md"), {}},
                });
            QCOMPARE(i.mobileChanged, true);
            QCOMPARE(i.requiresAnyBuildOrAction(), false);
            QCOMPARE(i.rebuildBackend, false);
            QCOMPARE(i.rebuildDesktopClient, false);
            QCOMPARE(i.selfUpdateLauncher, false);
            QCOMPARE(i.selfUpdateUpdater, false);
            QCOMPARE(i.ignoredMobileFiles.size(), 3);
        }

        // D. Cambios exclusivos de documentación -> docsOnly=true, CERO reconstrucciones
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("backend"), RepoTopology::MultiRepo,
                {
                    {QStringLiteral("M"), QStringLiteral("README.md"), {}},
                    {QStringLiteral("A"), QStringLiteral("docs/GUIA.md"), {}},
                });
            QCOMPARE(i.docsOnly, true);
            QCOMPARE(i.requiresAnyBuildOrAction(), false);
        }

        // E. Cambio en launcher compartido (SqliteBackupManager) -> self-update launcher Y updater (no desktop ni backend)
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("cliente"), RepoTopology::MultiRepo,
                {{QStringLiteral("M"), QStringLiteral("launcher/SqliteBackupManager.cpp"), {}}});
            QCOMPARE(i.selfUpdateLauncher, true);
            QCOMPARE(i.selfUpdateUpdater, true);
            QCOMPARE(i.rebuildDesktopClient, false);
            QCOMPARE(i.rebuildBackend, false);
        }

        // F. Cambio exclusivo en updater -> solo selfUpdateUpdater
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("cliente"), RepoTopology::MultiRepo,
                {{QStringLiteral("M"), QStringLiteral("updater/GitManager.cpp"), {}}});
            QCOMPARE(i.selfUpdateUpdater, true);
            QCOMPARE(i.selfUpdateLauncher, false);
            QCOMPARE(i.rebuildDesktopClient, false);
        }

        // G. Monorepo con contratos compartidos + migraciones + móvil
        {
            const ChangeImpact i = ChangeAnalyzer::analyzeRepoFiles(
                QStringLiteral("monorepo"), RepoTopology::Monorepo,
                {
                    {QStringLiteral("M"), QStringLiteral("shared/api_contract.json"), {}},
                    {QStringLiteral("A"), QStringLiteral("backend/migrations/sqlite/0002_idx.sql"), {}},
                    {QStringLiteral("M"), QStringLiteral("cliente/android/AndroidManifest.xml"), {}},
                });
            QCOMPARE(i.sharedContractChanged, true);
            QCOMPARE(i.rebuildBackend, true);
            QCOMPARE(i.rebuildDesktopClient, true);
            QCOMPARE(i.runMigrations, true);
            QCOMPARE(i.mobileChanged, true);
        }
    }

    // 11. Persistencia y seguridad de UpdateConfig (MultiRepo y Monorepo + path traversal)
    void persistenciaUpdateConfigYSeguridad()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        QVERIFY(!UpdateConfig::isSafeAbsolutePath(QStringLiteral("relativa/ruta")));
        QVERIFY(!UpdateConfig::isSafeAbsolutePath(QStringLiteral("/opt/rep/../etc/passwd")));
        QVERIFY(UpdateConfig::isSafeAbsolutePath(QStringLiteral("/opt/rep/source/backend")));

        // Guardar y recargar configuración MultiRepo
        UpdateConfig cfg;
        cfg.configFilePath = root.filePath(QStringLiteral("etc/update.conf"));
        cfg.topology = RepoTopology::MultiRepo;
        cfg.fetchTimeoutSec = 90;
        cfg.maxJobs = 2;
        cfg.repositories = {
            {QStringLiteral("backend"), root.filePath(QStringLiteral("src/backend")), QStringLiteral("git@github.com:Toffy22Cj/REP.git"), QStringLiteral("origin"), QStringLiteral("main")},
            {QStringLiteral("cliente"), root.filePath(QStringLiteral("src/cliente")), QStringLiteral("git@github.com:Toffy22Cj/rep-cliente.git"), QStringLiteral("origin"), QStringLiteral("main")},
        };
        QString err;
        QVERIFY2(UpdateConfig::save(cfg, &err), qPrintable(err));

#ifdef Q_OS_UNIX
        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(cfg.configFilePath).constData(), &st), 0);
        QCOMPARE(int(st.st_mode & 0777), 0600);
#endif

        const UpdateConfig reloaded = UpdateConfig::load(cfg.configFilePath, root.path());
        QCOMPARE(reloaded.topology, RepoTopology::MultiRepo);
        QCOMPARE(reloaded.fetchTimeoutSec, 90);
        QCOMPARE(reloaded.automaticActivation, false);
        QCOMPARE(reloaded.buildMobile, false);
        QCOMPARE(reloaded.repositories.size(), 2);
        QCOMPARE(reloaded.repositories.at(0).name, QStringLiteral("backend"));
        QCOMPARE(reloaded.repositories.at(1).name, QStringLiteral("cliente"));

        // Probar compatibilidad directa con el INI monorepo de la Sección 15
        const QString monoIni = root.filePath(QStringLiteral("etc/mono.conf"));
        QVERIFY(writeTextFile(monoIni,
            "[git]\nremote=origin\nbranch=main\nrepository=/opt/rep/source\nfetch_timeout=60\n"
            "[update]\nautomatic_activation=false\n[build]\nmax_jobs=2\nbuild_mobile=true\n"));
        const UpdateConfig monoCfg = UpdateConfig::load(monoIni, root.path());
        QCOMPARE(monoCfg.topology, RepoTopology::Monorepo);
        QCOMPARE(monoCfg.repositories.size(), 1);
        QCOMPARE(monoCfg.repositories.first().localPath, QStringLiteral("/opt/rep/source"));
        // build_mobile siempre queda deshabilitado en v1 por principio arquitectónico
        QCOMPARE(monoCfg.buildMobile, false);
    }

    // 14. Seguridad P1: prevención de inyección de opciones Git y clasificación real de CMakeLists.txt
    void prevencionInyeccionOpcionesGitYClasificacionCMakeLists()
    {
        QVERIFY(!GitManager::isValidGitRefName(QStringLiteral("--upload-pack=evil")));
        QVERIFY(!GitManager::isValidGitRefName(QStringLiteral("-origin")));
        QVERIFY(!GitManager::isValidGitRefName(QStringLiteral("main..dev")));
        QVERIFY(!GitManager::isValidGitRefName(QStringLiteral("main@{0}")));
        QVERIFY(GitManager::isValidGitRefName(QStringLiteral("origin")));
        QVERIFY(GitManager::isValidGitRefName(QStringLiteral("main")));
        QVERIFY(GitManager::isValidGitRefName(QStringLiteral("release/1.0")));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        GitFixture fx;
        QVERIFY(fx.init(tmp));

        RepoTarget evil = fx.target();
        evil.remoteName = QStringLiteral("--upload-pack=sh");
        GitManager gm;
        const GitCheckResult res = gm.verifyRepository(evil);
        QCOMPARE(res.status, GitStatus::InvalidRemote);

        // Regresión P1: CMakeLists.txt NO debe ignorarse como documentación (.txt)
        const QList<ChangedFile> cmakeChange = {{QStringLiteral("M"), QStringLiteral("CMakeLists.txt"), {}}};
        const ChangeImpact imp = ChangeAnalyzer::analyzeRepoFiles(
            QStringLiteral("cliente"), RepoTopology::MultiRepo, cmakeChange);
        QCOMPARE(imp.rebuildDesktopClient, true);
        QCOMPARE(imp.selfUpdateLauncher, true);
        QCOMPARE(imp.selfUpdateUpdater, true);
        QCOMPARE(imp.docsOnly, false);
    }
};

QTEST_MAIN(TestGitManager)
#include "tst_gitmanager.moc"
