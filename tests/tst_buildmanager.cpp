#include <QtTest>

#include "BuildManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

bool writeFile(const QString &path, const QByteArray &content, bool exec = false)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = (f.write(content) == content.size());
    f.close();
#ifdef Q_OS_UNIX
    if (exec)
        ::chmod(QFile::encodeName(path).constData(), 0755);
#else
    Q_UNUSED(exec);
#endif
    return ok;
}

// Crea un proyecto CMake C++17 real y ligero con los targets appRep, rep-launcher y rep-updater
bool createMinimalCmakeProject(const QString &srcDir, bool broken = false)
{
    const QByteArray cmake = R"CMAKE(
cmake_minimum_required(VERSION 3.16)
project(RepMiniBuild LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
option(REP_BUILD_LAUNCHER "" ON)
option(REP_BUILD_UPDATER "" ON)
option(REP_BUILD_TESTS "" OFF)
add_executable(appRep appRep.cpp)
add_executable(rep-launcher rep_launcher.cpp)
add_executable(rep-updater rep_updater.cpp)
)CMAKE";

    const QByteArray goodMain = "#include <iostream>\nint main(){ std::cout << \"ok\\n\"; return 0; }\n";
    const QByteArray badMain = "int main(){ ESTO_NO_COMPILA_INTENCIONALMENTE }\n";

    return writeFile(QDir(srcDir).filePath(QStringLiteral("CMakeLists.txt")), cmake) &&
           writeFile(QDir(srcDir).filePath(QStringLiteral("appRep.cpp")), broken ? badMain : goodMain) &&
           writeFile(QDir(srcDir).filePath(QStringLiteral("rep_launcher.cpp")), goodMain) &&
           writeFile(QDir(srcDir).filePath(QStringLiteral("rep_updater.cpp")), goodMain);
}

// Crea un stub cargo determinista (para probar argumentos --release --locked --jobs, pruebas, fallo y cancelación)
QString createCargoStub(const QDir &dir, const QString &name, const QByteArray &scriptBody)
{
    const QString path = dir.filePath(name);
    if (!writeFile(path, scriptBody, true))
        return {};
    return path;
}

} // namespace

class TestBuildManager : public QObject
{
    Q_OBJECT

private slots:
    // 1. Solo cliente modificado -> compila SOLO appRep con CMake real, genera SHA-256 y pasa ldd
    void soloClienteCompilaUnicamenteAppRep()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString clientSrc = root.filePath(QStringLiteral("src-cliente"));
        QVERIFY(createMinimalCmakeProject(clientSrc, false));

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-client-only");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-client-only"));
        req.clientSourceDir = clientSrc;
        req.config.maxJobs = 2;
        req.impact.rebuildDesktopClient = true;
        req.runClientTests = false;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QVERIFY2(res.ok, qPrintable(res.errorMessage));
        QCOMPARE(res.builtComponents, QStringList{QStringLiteral("appRep")});
        QCOMPARE(res.artifacts.size(), 1);
        QCOMPARE(res.artifacts.first().component, QStringLiteral("appRep"));
        QCOMPARE(res.artifacts.first().sha256.size(), 64);
        QVERIFY(QFileInfo(res.artifacts.first().stagedPath).isExecutable());
        // No compiló rep-launcher ni rep-updater innecesariamente
        QVERIFY(!QFileInfo::exists(QDir(req.transactionDir).filePath(QStringLiteral("artifacts/bin/rep-launcher"))));
    }

    // 2. Solo backend modificado -> invoca cargo con --release --locked --jobs 2, copia rep-server y static/
    void soloBackendCompilaYEmpaquetaStatic()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString backendSrc = root.filePath(QStringLiteral("src-backend"));
        QVERIFY(writeFile(QDir(backendSrc).filePath(QStringLiteral("Cargo.toml")), "[package]\nname=\"rep-server\"\n"));
        QVERIFY(writeFile(QDir(backendSrc).filePath(QStringLiteral("static/admin/index.html")), "<html>admin</html>"));

        const QString argsLog = root.filePath(QStringLiteral("cargo_args.txt"));
        const QString cargoStub = createCargoStub(
            root, QStringLiteral("fake-cargo"),
            QStringLiteral(R"SH(#!/usr/bin/env bash
set -euo pipefail
echo "$@" >> "%1"
if [[ "$1" == "build" ]]; then
  mkdir -p "$CARGO_TARGET_DIR/release"
  cat > "$CARGO_TARGET_DIR/release/rep-server" <<'EOF'
#!/usr/bin/env bash
echo "rep-server stub"
EOF
  chmod 0755 "$CARGO_TARGET_DIR/release/rep-server"
fi
exit 0
)SH").arg(argsLog).toUtf8());
        QVERIFY(!cargoStub.isEmpty());

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-backend-only");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-backend-only"));
        req.backendSourceDir = backendSrc;
        req.cargoBin = cargoStub;
        req.config.maxJobs = 2;
        req.impact.rebuildBackend = true;
        req.runBackendTests = true;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QVERIFY2(res.ok, qPrintable(res.errorMessage));
        QCOMPARE(res.builtComponents, QStringList{QStringLiteral("rep-server")});
        QCOMPARE(res.artifacts.size(), 1);
        QVERIFY(QFileInfo::exists(QDir(res.stagedStaticDir).filePath(QStringLiteral("admin/index.html"))));

        QFile logF(argsLog);
        QVERIFY(logF.open(QIODevice::ReadOnly));
        const QString invocations = QString::fromUtf8(logF.readAll());
        QVERIFY(invocations.contains(QStringLiteral("build --release --jobs 2")));
        QVERIFY(invocations.contains(QStringLiteral("--locked")));
        QVERIFY(invocations.contains(QStringLiteral("test --jobs 2")));
    }

    // 3. Cambios exclusivos de móvil -> cero compilaciones, éxito inmediato
    void cambiosExclusivosMovilNoCompilaNada()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-mobile-only");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-mobile-only"));
        req.impact.mobileChanged = true;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QVERIFY(res.ok);
        QVERIFY(res.builtComponents.isEmpty());
        QVERIFY(res.skippedComponents.contains(QStringLiteral("mobile(manual)")));
    }

    // 4. Compilación fallida (error de sintaxis C++) -> retorna ok=false con log persistido
    void compilacionFallidaRegistraLogs()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString clientSrc = root.filePath(QStringLiteral("src-broken"));
        QVERIFY(createMinimalCmakeProject(clientSrc, true));

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-broken");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-broken"));
        req.clientSourceDir = clientSrc;
        req.impact.rebuildDesktopClient = true;
        req.runClientTests = false;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QCOMPARE(res.ok, false);
        QVERIFY(!res.errorMessage.isEmpty());
        QVERIFY(QFileInfo::exists(QDir(res.buildLogDir).filePath(QStringLiteral("build-desktop.log"))));
    }

    // 5. Falta de dependencia (herramienta cargo inexistente)
    void faltaDeDependenciaDetectada()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-nodep");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-nodep"));
        req.backendSourceDir = root.filePath(QStringLiteral("src-b"));
        req.cargoBin = root.filePath(QStringLiteral("cargo-que-no-existe"));
        req.impact.rebuildBackend = true;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QCOMPARE(res.ok, false);
        QCOMPARE(res.missingDependency, true);
    }

    // 6. Espacio en disco insuficiente
    void espacioInsuficienteRechazadoAntesDeCompilar()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-nodisk");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-nodisk"));
        req.impact.rebuildBackend = true;
        // 100 millones de MB (~100 TB): siempre superior al espacio disponible
        req.minFreeDiskMb = 100ULL * 1024ULL * 1024ULL;

        BuildManager bm;
        const BuildResult res = bm.build(req);
        QCOMPARE(res.ok, false);
        QCOMPARE(res.insufficientDisk, true);
    }

    // 7. Interrupción / cancelación segura durante compilación
    void cancelacionSeguraDuranteCompilacion()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString backendSrc = root.filePath(QStringLiteral("src-slow"));
        QVERIFY(writeFile(QDir(backendSrc).filePath(QStringLiteral("Cargo.toml")), "[package]\nname=\"rep-server\"\n"));
        const QString slowCargo = createCargoStub(
            root, QStringLiteral("slow-cargo"),
            "#!/usr/bin/env bash\nsleep 10\n");

        BuildRequest req;
        req.transactionId = QStringLiteral("tx-cancel");
        req.transactionDir = root.filePath(QStringLiteral("staging/tx-cancel"));
        req.backendSourceDir = backendSrc;
        req.cargoBin = slowCargo;
        req.impact.rebuildBackend = true;
        req.minFreeDiskMb = 10;

        BuildManager bm;
        QThread *canceller = QThread::create([&bm]() {
            QThread::msleep(300);
            bm.cancel();
        });
        canceller->start();

        const BuildResult res = bm.build(req);
        canceller->wait();
        delete canceller;

        QCOMPARE(res.ok, false);
        QCOMPARE(res.cancelled, true);
    }
};

QTEST_MAIN(TestBuildManager)
#include "tst_buildmanager.moc"
