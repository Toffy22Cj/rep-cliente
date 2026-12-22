#include <QtTest>

#include "BackendMonitor.h"
#include "ConfigManager.h"
#include "LauncherController.h"
#include "LogManager.h"
#include "ProcessManager.h"
#include "SqliteBackupManager.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <sqlite3.h>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepLauncher;

namespace {

quint16 findFreePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    const quint16 p = probe.serverPort();
    probe.close();
    return p;
}

QString writeExecutableScript(const QDir &dir, const QString &name, const QByteArray &content)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    f.write(content);
    f.close();
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(path).constData(), 0755);
#else
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#endif
    return path;
}

QJsonObject readJsonFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

bool waitForFile(const QString &path, int timeoutMs = 4000)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        if (QFileInfo::exists(path) && QFileInfo(path).size() > 0)
            return true;
        QTest::qWait(30);
    }
    return false;
}

// Script Python 3 que simula rep-server real:
// - Expone /actuator/health y /api/public/servidor (o modo silencioso / ajeno / crash)
// - Vuelca su entorno recibido a REP_TEST_ENV_OUT
// - Escribe marcador en REP_TEST_TERM_OUT al recibir SIGTERM
const QByteArray kFakeBackendScript = R"PY(#!/usr/bin/env python3
import http.server, json, os, signal, sys, threading, time

mode = os.environ.get("FAKE_BACKEND_MODE", "healthy")
port = int(os.environ.get("SERVER_PORT", "18080"))
bind_host = os.environ.get("SERVER_HOST", "127.0.0.1")
# En pruebas el servidor escucha en 127.0.0.1 aunque SERVER_HOST sea 0.0.0.0 para no abrir puertos LAN reales
listen_host = "127.0.0.1"
env_out = os.environ.get("FAKE_BACKEND_ENV_OUT", "")
term_out = os.environ.get("FAKE_BACKEND_TERM_OUT", "")
crash_after_ms = int(os.environ.get("FAKE_BACKEND_CRASH_MS", "0"))

if env_out:
    keys = [
        "SERVER_HOST", "SERVER_PORT", "REP_PROFILE", "REP_HOME", "STATIC_DIR",
        "REP_DESCUBRIMIENTO", "REP_MDNS", "REP_HOTSPOT", "TOKIO_WORKER_THREADS"
    ]
    data = {k: os.environ.get(k, "") for k in keys}
    data["pid"] = os.getpid()
    with open(env_out, "w", encoding="utf-8") as f:
        json.dump(data, f)

stop_event = threading.Event()
httpd_ref = [None]

def on_term(signum, frame):
    if term_out:
        with open(term_out, "w", encoding="utf-8") as f:
            f.write(f"SIGTERM:{signum}:{os.getpid()}\n")
    stop_event.set()
    if httpd_ref[0] is not None:
        threading.Thread(target=httpd_ref[0].shutdown, daemon=True).start()

signal.signal(signal.SIGTERM, on_term)
signal.signal(signal.SIGINT, on_term)

if mode == "silent":
    while not stop_event.is_set():
        time.sleep(0.05)
    sys.exit(0)

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if mode == "foreign":
            body = json.dumps({"service": "other-app", "ok": True}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/actuator/health":
            code = 200 if mode == "healthy" else 503
            body = json.dumps({"status": "UP" if mode == "healthy" else "DOWN"}).encode()
        elif self.path == "/api/public/servidor":
            code = 200
            body = json.dumps({
                "rep": "servidor",
                "id": "test-server-uuid-1234",
                "nombre": "REP Test Server",
                "version": "1.0.0",
                "puerto": port
            }).encode()
        else:
            code = 404
            body = b"{}"
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

class ReusableServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True

srv = ReusableServer((listen_host, port), Handler)
httpd_ref[0] = srv

if crash_after_ms > 0:
    def do_crash():
        time.sleep(crash_after_ms / 1000.0)
        os._exit(42)
    threading.Thread(target=do_crash, daemon=True).start()

print("FAKE_BACKEND_LISTENING", flush=True)
try:
    srv.serve_forever(poll_interval=0.05)
finally:
    srv.server_close()
sys.exit(0)
)PY";

// Script Python 3 que simula appRep:
// - Registra REP_API_URL recibida en FAKE_CLIENT_OUT
// - Espera FAKE_CLIENT_SLEEP_MS o SIGTERM y sale ordenadamente
const QByteArray kFakeClientScript = R"PY(#!/usr/bin/env python3
import json, os, signal, sys, time

out_path = os.environ.get("FAKE_CLIENT_OUT", "")
term_path = os.environ.get("FAKE_CLIENT_TERM_OUT", "")
sleep_ms = int(os.environ.get("FAKE_CLIENT_SLEEP_MS", "250"))

if out_path:
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump({
            "REP_API_URL": os.environ.get("REP_API_URL", ""),
            "pid": os.getpid()
        }, f)

running = True
def on_term(signum, frame):
    global running
    running = False
    if term_path:
        with open(term_path, "w", encoding="utf-8") as f:
            f.write(f"SIGTERM:{os.getpid()}\n")

signal.signal(signal.SIGTERM, on_term)
signal.signal(signal.SIGINT, on_term)

deadline = time.monotonic() + (sleep_ms / 1000.0)
while running and time.monotonic() < deadline:
    time.sleep(0.03)
sys.exit(0)
)PY";

} // namespace

class TestLauncher : public QObject
{
    Q_OBJECT

private:
    LauncherConfig makeBaseConfig(const QTemporaryDir &tmp,
                                  LauncherMode mode,
                                  quint16 port,
                                  const QString &backendBin,
                                  const QString &clientBin)
    {
        const QDir root(tmp.path());
        const QString staticDir = root.filePath(QStringLiteral("static"));
        QDir(staticDir).mkpath(QStringLiteral("admin"));
        QFile idx(QDir(staticDir).filePath(QStringLiteral("admin/index.html")));
        if (idx.open(QIODevice::WriteOnly)) {
            idx.write("<html>ok</html>");
            idx.close();
        }

        const HardwareProfile hw = HardwareProfile::fromSpecs(2, 8192, QStringLiteral("Intel Celeron N4500"));
        LauncherConfig cfg;
        cfg.mode = mode;
        cfg.hardware = hw;
        cfg.bindHost = (mode == LauncherMode::Server) ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1");
        cfg.port = port;
        cfg.enableDiscovery = (mode == LauncherMode::Server);
        cfg.enableMdns = (mode == LauncherMode::Server);
        cfg.enableHotspot = (mode == LauncherMode::Server);
        cfg.healthCheckIntervalMs = 80;
        cfg.startupTimeoutMs = 5000;
        cfg.shutdownTimeoutMs = 3000;
        cfg.tokioWorkerThreads = hw.recommendedTokioWorkers;
        cfg.configFilePath = root.filePath(QStringLiteral("config/launcher.conf"));
        cfg.backendBinaryPath = backendBin;
        cfg.clientBinaryPath = clientBin;
        cfg.staticDirPath = staticDir;
        cfg.dataDirPath = root.filePath(QStringLiteral("data"));
        cfg.backupDirPath = root.filePath(QStringLiteral("backups"));
        cfg.logDirPath = root.filePath(QStringLiteral("logs"));
        cfg.runtimeDirPath = root.filePath(QStringLiteral("run"));
        return cfg;
    }

    void clearTestEnv()
    {
        qunsetenv("FAKE_BACKEND_MODE");
        qunsetenv("FAKE_BACKEND_ENV_OUT");
        qunsetenv("FAKE_BACKEND_TERM_OUT");
        qunsetenv("FAKE_BACKEND_CRASH_MS");
        qunsetenv("FAKE_CLIENT_OUT");
        qunsetenv("FAKE_CLIENT_TERM_OUT");
        qunsetenv("FAKE_CLIENT_SLEEP_MS");
        qunsetenv("REP_SYSTEM_SERVER_CONFIG");
        qunsetenv("REP_LAUNCHER_CONFIG");
    }

private slots:
    void cleanup() { clearTestEnv(); }

    // 1 y 6. Inicio correcto + cierre normal + verificación de env vars y SIGTERM
    void inicioCorrectoYCierreNormal()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());

        const quint16 port = findFreePort();
        QVERIFY(port > 0);

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString backendEnvOut = dir.filePath(QStringLiteral("backend_env.json"));
        const QString backendTermOut = dir.filePath(QStringLiteral("backend_term.txt"));
        const QString clientOut = dir.filePath(QStringLiteral("client_env.json"));

        qputenv("FAKE_BACKEND_MODE", "healthy");
        qputenv("FAKE_BACKEND_ENV_OUT", backendEnvOut.toUtf8());
        qputenv("FAKE_BACKEND_TERM_OUT", backendTermOut.toUtf8());
        qputenv("FAKE_CLIENT_OUT", clientOut.toUtf8());
        qputenv("FAKE_CLIENT_SLEEP_MS", "350");

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        LauncherController controller(cfg);

        bool sawOwnedBackend = false;
        connect(&controller, &LauncherController::backendReady, this,
                [&](const ProbeResult &p, bool owned) {
                    sawOwnedBackend = (p.status == ProbeStatus::RepHealthy && owned);
                });

        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY2(finishedSpy.wait(10000), "LauncherController no finalizó a tiempo");

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::Ok));
        QVERIFY(sawOwnedBackend);

        // Verificar variables exactas inyectadas al backend (Modo Escritorio: 127.0.0.1, sin LAN)
        const QJsonObject bEnv = readJsonFile(backendEnvOut);
        QCOMPARE(bEnv.value(QStringLiteral("SERVER_HOST")).toString(), QStringLiteral("127.0.0.1"));
        QCOMPARE(bEnv.value(QStringLiteral("SERVER_PORT")).toString(), QString::number(port));
        QCOMPARE(bEnv.value(QStringLiteral("REP_PROFILE")).toString(), QStringLiteral("local"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_DESCUBRIMIENTO")).toString(), QStringLiteral("false"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_MDNS")).toString(), QStringLiteral("false"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_HOTSPOT")).toString(), QStringLiteral("false"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_HOME")).toString(), cfg.dataDirPath);
        QCOMPARE(bEnv.value(QStringLiteral("STATIC_DIR")).toString(), cfg.staticDirPath);
        QCOMPARE(bEnv.value(QStringLiteral("TOKIO_WORKER_THREADS")).toString(), QStringLiteral("2"));

        // Verificar que appRep recibió REP_API_URL apuntando al backend local
        const QJsonObject cEnv = readJsonFile(clientOut);
        QCOMPARE(cEnv.value(QStringLiteral("REP_API_URL")).toString(),
                 QStringLiteral("http://127.0.0.1:%1/api").arg(port));

        // Verificar que al cerrar appRep el launcher envió SIGTERM al backend propio
        QVERIFY2(waitForFile(backendTermOut, 2000), "El backend propio no recibió SIGTERM al cerrar appRep");
        const qint64 bPid = bEnv.value(QStringLiteral("pid")).toVariant().toLongLong();
        QVERIFY(!ProcessManager::isProcessAlive(bPid));
    }

    // 2. Backend no disponible (ejecutable inexistente)
    void backendNoDisponible()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString clientOut = dir.filePath(QStringLiteral("client_should_not_run.json"));
        qputenv("FAKE_CLIENT_OUT", clientOut.toUtf8());

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port,
                                            dir.filePath(QStringLiteral("no-existe-rep-server")), clientBin);
        LauncherController controller(cfg);
        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY(finishedSpy.wait(5000));

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::BackendStartFailed));
        QVERIFY2(!QFileInfo::exists(clientOut), "No debe iniciarse appRep si el backend no pudo arrancar");
    }

    // 3. Timeout del health check -> detiene el backend propio colgado
    void timeoutHealthCheck()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString backendEnvOut = dir.filePath(QStringLiteral("silent_env.json"));
        const QString backendTermOut = dir.filePath(QStringLiteral("silent_term.txt"));

        qputenv("FAKE_BACKEND_MODE", "silent");
        qputenv("FAKE_BACKEND_ENV_OUT", backendEnvOut.toUtf8());
        qputenv("FAKE_BACKEND_TERM_OUT", backendTermOut.toUtf8());

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        cfg.startupTimeoutMs = 900;
        cfg.healthCheckIntervalMs = 80;

        LauncherController controller(cfg);
        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY(finishedSpy.wait(8000));

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::BackendHealthTimeout));
        QVERIFY2(waitForFile(backendTermOut, 2000), "El backend propio colgado debe recibir SIGTERM tras timeout");
        const qint64 bPid = readJsonFile(backendEnvOut).value(QStringLiteral("pid")).toVariant().toLongLong();
        QVERIFY(bPid > 1);
        QVERIFY(!ProcessManager::isProcessAlive(bPid));
    }

    // 4. Backend ya activo -> reutilizado sin propiedad y NO detenido al cerrar appRep
    void backendYaActivoNoEsDetenido()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString extTermOut = dir.filePath(QStringLiteral("external_term.txt"));
        const QString clientOut = dir.filePath(QStringLiteral("client_env.json"));

        // Arrancar un backend REP externo independiente (institucional) antes del launcher
        QProcess externalBackend;
        QProcessEnvironment extEnv = QProcessEnvironment::systemEnvironment();
        extEnv.insert(QStringLiteral("FAKE_BACKEND_MODE"), QStringLiteral("healthy"));
        extEnv.insert(QStringLiteral("SERVER_PORT"), QString::number(port));
        extEnv.insert(QStringLiteral("FAKE_BACKEND_TERM_OUT"), extTermOut);
        externalBackend.setProcessEnvironment(extEnv);
        externalBackend.start(backendBin);
        QVERIFY(externalBackend.waitForStarted(4000));
        QVERIFY(externalBackend.waitForReadyRead(4000));

        qputenv("FAKE_CLIENT_OUT", clientOut.toUtf8());
        qputenv("FAKE_CLIENT_SLEEP_MS", "250");

        // El launcher incluso apunta a un backendBin inexistente para probar que NO intenta arrancar otro
        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port,
                                            dir.filePath(QStringLiteral("no-debe-ejecutarse")), clientBin);
        LauncherController controller(cfg);

        bool ownedFlag = true;
        connect(&controller, &LauncherController::backendReady, this,
                [&](const ProbeResult &p, bool owned) {
                    QCOMPARE(p.status, ProbeStatus::RepHealthy);
                    ownedFlag = owned;
                });

        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY(finishedSpy.wait(8000));

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::Ok));
        QCOMPARE(ownedFlag, false);
        QCOMPARE(readJsonFile(clientOut).value(QStringLiteral("REP_API_URL")).toString(),
                 QStringLiteral("http://127.0.0.1:%1/api").arg(port));

        // El backend externo institucional DEBE seguir vivo y sin SIGTERM
        QCOMPARE(externalBackend.state(), QProcess::Running);
        QVERIFY(!QFileInfo::exists(extTermOut));

        externalBackend.terminate();
        QVERIFY(externalBackend.waitForFinished(3000));
    }

    // Extra condición #3: Puerto ocupado por servicio HTTP ajeno (NO REP)
    void puertoOcupadoPorServicioAjeno()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);

        QProcess foreignSrv;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("FAKE_BACKEND_MODE"), QStringLiteral("foreign"));
        env.insert(QStringLiteral("SERVER_PORT"), QString::number(port));
        foreignSrv.setProcessEnvironment(env);
        foreignSrv.start(backendBin);
        QVERIFY(foreignSrv.waitForStarted(4000));
        QVERIFY(foreignSrv.waitForReadyRead(4000));

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        LauncherController controller(cfg);
        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY(finishedSpy.wait(6000));

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::ForeignPortConflict));
        // El servicio ajeno tampoco fue detenido
        QCOMPARE(foreignSrv.state(), QProcess::Running);

        foreignSrv.terminate();
        foreignSrv.waitForFinished(3000);
    }

    // 5. Fallo al iniciar el cliente -> detiene el backend propio limpiamente
    void falloAlIniciarClienteDetieneBackendPropio()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        // Script con intérprete inexistente: pasa validación de permisos pero falla execve al iniciar
        const QString brokenClient = writeExecutableScript(
            dir, QStringLiteral("broken-appRep"), QByteArray("#!/nonexistent/rep/interpreter\n"));
        const QString backendEnvOut = dir.filePath(QStringLiteral("b_env.json"));
        const QString backendTermOut = dir.filePath(QStringLiteral("b_term.txt"));

        qputenv("FAKE_BACKEND_MODE", "healthy");
        qputenv("FAKE_BACKEND_ENV_OUT", backendEnvOut.toUtf8());
        qputenv("FAKE_BACKEND_TERM_OUT", backendTermOut.toUtf8());

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, brokenClient);
        LauncherController controller(cfg);
        QSignalSpy finishedSpy(&controller, &LauncherController::finished);
        controller.start();
        QVERIFY(finishedSpy.wait(8000));

        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::ClientStartFailed));
        QVERIFY2(waitForFile(backendTermOut, 2000), "Al fallar appRep debe cerrarse ordenadamente el backend propio");
        const qint64 bPid = readJsonFile(backendEnvOut).value(QStringLiteral("pid")).toVariant().toLongLong();
        QVERIFY(!ProcessManager::isProcessAlive(bPid));
    }

    // 7. Cierre inesperado del backend durante la ejecución
    void cierreInesperadoBackend()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString clientTermOut = dir.filePath(QStringLiteral("client_term.txt"));

        qputenv("FAKE_BACKEND_MODE", "healthy");
        qputenv("FAKE_BACKEND_CRASH_MS", "500");
        qputenv("FAKE_CLIENT_SLEEP_MS", "10000");
        qputenv("FAKE_CLIENT_TERM_OUT", clientTermOut.toUtf8());

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        LauncherController controller(cfg);
        QSignalSpy crashSpy(&controller, &LauncherController::backendUnexpectedExit);
        QSignalSpy finishedSpy(&controller, &LauncherController::finished);

        controller.start();
        QVERIFY(finishedSpy.wait(8000));

        QCOMPARE(crashSpy.count(), 1);
        QCOMPARE(crashSpy.first().at(0).toInt(), 42);
        QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::BackendCrashed));
        QVERIFY2(waitForFile(clientTermOut, 2000), "El cliente debe cerrarse limpiamente tras caída del backend propio");
    }

    // 8. Prevención de instancias duplicadas (QLockFile por modo)
    void prevencionInstanciasDuplicadas()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);

        qputenv("FAKE_BACKEND_MODE", "healthy");
        qputenv("FAKE_CLIENT_SLEEP_MS", "10000");

        LauncherConfig cfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        LauncherController first(cfg);
        QSignalSpy firstReadySpy(&first, &LauncherController::clientStarted);
        QSignalSpy firstFinishedSpy(&first, &LauncherController::finished);

        first.start();
        QVERIFY(firstReadySpy.wait(6000));

        // Segunda instancia con el mismo runtimeDir debe fallar de inmediato con AlreadyRunning
        LauncherController second(cfg);
        QSignalSpy secondFinishedSpy(&second, &LauncherController::finished);
        second.start();
        if (secondFinishedSpy.isEmpty())
            QVERIFY(secondFinishedSpy.wait(3000));
        QCOMPARE(secondFinishedSpy.count(), 1);
        QCOMPARE(secondFinishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::AlreadyRunning));

        // Cierre ordenado de la primera instancia
        first.requestShutdown();
        if (firstFinishedSpy.isEmpty())
            QVERIFY(firstFinishedSpy.wait(6000));
        QCOMPARE(firstFinishedSpy.count(), 1);
        QCOMPARE(firstFinishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::Ok));
    }

    // 9. Modo servidor: independiente de GUI, status/stop verificados y separación de modo escritorio
    void modoServidorYControlVerificado()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString backendEnvOut = dir.filePath(QStringLiteral("srv_env.json"));
        const QString backendTermOut = dir.filePath(QStringLiteral("srv_term.txt"));
        const QString clientOut = dir.filePath(QStringLiteral("desktop_client.json"));

        qputenv("FAKE_BACKEND_MODE", "healthy");
        qputenv("FAKE_BACKEND_ENV_OUT", backendEnvOut.toUtf8());
        qputenv("FAKE_BACKEND_TERM_OUT", backendTermOut.toUtf8());

        LauncherConfig srvCfg = makeBaseConfig(tmp, LauncherMode::Server, port, backendBin, clientBin);
        LauncherController srvController(srvCfg);
        QSignalSpy srvReadySpy(&srvController, &LauncherController::backendReady);
        QSignalSpy srvFinishedSpy(&srvController, &LauncherController::finished);

        srvController.start();
        QVERIFY(srvReadySpy.wait(6000));
        QCOMPARE(srvController.state(), LauncherState::Running);

        // Verificar entorno de Modo Servidor (0.0.0.0 + descubrimiento habilitado)
        const QJsonObject bEnv = readJsonFile(backendEnvOut);
        QCOMPARE(bEnv.value(QStringLiteral("SERVER_HOST")).toString(), QStringLiteral("0.0.0.0"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_DESCUBRIMIENTO")).toString(), QStringLiteral("true"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_MDNS")).toString(), QStringLiteral("true"));
        QCOMPARE(bEnv.value(QStringLiteral("REP_HOTSPOT")).toString(), QStringLiteral("true"));

        // Verificar archivo server.state con permisos 0600 y comando status
        const QString statePath = srvCfg.serverStateFilePath();
        QVERIFY(QFileInfo::exists(statePath));
#ifdef Q_OS_UNIX
        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(statePath).constData(), &st), 0);
        QCOMPARE(int(st.st_mode & 0777), 0600);
#endif
        LauncherController statusClient(srvCfg);
        const ServerStatusReport status = statusClient.queryServerStatus();
        QVERIFY(status.stateFilePresent);
        QVERIFY(status.managedBackendAlive);
        QCOMPARE(status.httpProbe.status, ProbeStatus::RepHealthy);

        // Una sesión de Modo Escritorio se conecta al servidor institucional y al cerrarse NO lo detiene
        qputenv("FAKE_CLIENT_OUT", clientOut.toUtf8());
        qputenv("FAKE_CLIENT_SLEEP_MS", "200");
        LauncherConfig deskCfg = makeBaseConfig(tmp, LauncherMode::Desktop, port, backendBin, clientBin);
        LauncherController deskController(deskCfg);
        QSignalSpy deskFinishedSpy(&deskController, &LauncherController::finished);
        deskController.start();
        QVERIFY(deskFinishedSpy.wait(6000));
        QCOMPARE(deskFinishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::Ok));
        QCOMPARE(deskController.isBackendOwned(), false);
        QCOMPARE(srvController.state(), LauncherState::Running);
        QVERIFY(!QFileInfo::exists(backendTermOut));

        // Validar que stopManagedServer rechaza un server.state manipulado (PID/startTicks falsos)
        {
            LauncherConfig fakeStopCfg = srvCfg;
            fakeStopCfg.runtimeDirPath = dir.filePath(QStringLiteral("run-tampered"));
            QDir().mkpath(fakeStopCfg.runtimeDirPath);
            QFile tf(fakeStopCfg.serverStateFilePath());
            QVERIFY(tf.open(QIODevice::WriteOnly));
            tf.write(R"({"launcherPid":999999,"launcherStartTicks":"12345","launcherBinary":"/bin/false","backendPid":1,"backendStartTicks":"1","backendBinary":"/sbin/init"})");
            tf.close();
            LauncherController tamperedStop(fakeStopCfg);
            QString msg;
            QVERIFY2(!tamperedStop.stopManagedServer(&msg), "stopManagedServer debe rechazar identidad falsa/ajena");
        }

        // Cierre controlado del modo servidor vía requestShutdown (equivalente a SIGTERM de systemd)
        srvController.requestShutdown();
        if (srvFinishedSpy.isEmpty())
            QVERIFY(srvFinishedSpy.wait(6000));
        QCOMPARE(srvFinishedSpy.count(), 1);
        QCOMPARE(srvFinishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::Ok));
        QVERIFY2(waitForFile(backendTermOut, 2000), "Modo servidor debe enviar SIGTERM al backend en apagado");
        QVERIFY(!QFileInfo::exists(statePath));
    }

    // 10. Persistencia de configuración, adaptación al hardware, sanitización de logs y backup SQLite online/frío
    void persistenciaConfiguracionHardwareLogsYBackupSqlite()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());

        // A. Adaptación automática al hardware (Intel Celeron N4500 vs equipo potente)
        const HardwareProfile celeron = HardwareProfile::fromSpecs(2, 8192, QStringLiteral("Intel(R) Celeron(R) N4500"));
        QCOMPARE(celeron.tier, QStringLiteral("low"));
        QCOMPARE(celeron.recommendedTokioWorkers, 2);
        QCOMPARE(celeron.recommendedHealthIntervalMs, 250);
        QCOMPARE(celeron.recommendedStartupTimeoutMs, 15000);

        const HardwareProfile workstation = HardwareProfile::fromSpecs(8, 32768, QStringLiteral("Ryzen 7"));
        QCOMPARE(workstation.tier, QStringLiteral("high"));
        QCOMPARE(workstation.recommendedTokioWorkers, 8);
        QCOMPARE(workstation.recommendedHealthIntervalMs, 150);

        // B. Persistencia de launcher.conf (sin secretos) + permisos 0600 / 0700
        const QString cfgPath = dir.filePath(QStringLiteral("etc/launcher.conf"));
        LauncherConfig toSave = makeBaseConfig(tmp, LauncherMode::Server, 8091,
                                               dir.filePath(QStringLiteral("bin/rep-server")),
                                               dir.filePath(QStringLiteral("bin/appRep")));
        toSave.configFilePath = cfgPath;
        toSave.backupRetentionCount = 3;

        QString err;
        QVERIFY2(ConfigManager::save(toSave, &err), qPrintable(err));
        QVERIFY2(ConfigManager::ensureSecureDirectories(toSave, &err), qPrintable(err));

        QFile cfgFile(cfgPath);
        QVERIFY(cfgFile.open(QIODevice::ReadOnly));
        const QString cfgText = QString::fromUtf8(cfgFile.readAll());
        QVERIFY(!cfgText.contains(QStringLiteral("password"), Qt::CaseInsensitive));
        QVERIFY(!cfgText.contains(QStringLiteral("jwt_secret"), Qt::CaseInsensitive));

        const LauncherConfig reloaded = ConfigManager::load(LauncherMode::Server, cfgPath, dir.path(), &celeron);
        QCOMPARE(reloaded.port, quint16(8091));
        QCOMPARE(reloaded.bindHost, QStringLiteral("0.0.0.0"));
        QCOMPARE(reloaded.dataDirPath, toSave.dataDirPath);
        QCOMPARE(reloaded.backupRetentionCount, 3);
        QVERIFY(QDir::isAbsolutePath(reloaded.dataDirPath));
        QVERIFY(QDir::isAbsolutePath(reloaded.logDirPath));

#ifdef Q_OS_UNIX
        struct stat st {};
        QCOMPARE(::stat(QFile::encodeName(cfgPath).constData(), &st), 0);
        QCOMPARE(int(st.st_mode & 0777), 0600);
        QCOMPARE(::stat(QFile::encodeName(toSave.dataDirPath).constData(), &st), 0);
        QCOMPARE(int(st.st_mode & 0777), 0700);
#endif

        // C. Sanitización de logs (Authorization, JWT, password, contraseña provisional)
        const QString rawLog = QStringLiteral(
            "Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIyMiJ9.abcdef123456 "
            "password=SuperSecreta123 jwt_secret=clave48bytes Contraseña provisional: Temp9988!");
        const QString safe = LogManager::sanitize(rawLog);
        QVERIFY(!safe.contains(QStringLiteral("SuperSecreta123")));
        QVERIFY(!safe.contains(QStringLiteral("clave48bytes")));
        QVERIFY(!safe.contains(QStringLiteral("Temp9988!")));
        QVERIFY(!safe.contains(QStringLiteral("eyJhbGciOiJIUzI1NiJ9")));
        QVERIFY(safe.contains(QStringLiteral("[REDACTED]")));

        // D. Respaldo SQLite oficial (online con WAL activo y en frío con verificación + retención)
        const QString dbPath = toSave.sqliteDbPath();
        sqlite3 *liveDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(dbPath).constData(), &liveDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(liveDb, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr), SQLITE_OK);
        QCOMPARE(sqlite3_exec(liveDb, "CREATE TABLE estudiantes(id INTEGER PRIMARY KEY, nombre TEXT);", nullptr, nullptr, nullptr), SQLITE_OK);
        QCOMPARE(sqlite3_exec(liveDb, "INSERT INTO estudiantes(nombre) VALUES ('Ana'), ('Mateo');", nullptr, nullptr, nullptr), SQLITE_OK);

        // Respaldo EN CALIENTE (conexión WAL abierta sin cerrar)
        const BackupResult hotBackup = SqliteBackupManager::createBackup(dbPath, toSave.backupDirPath, true, 2);
        QVERIFY2(hotBackup.ok, qPrintable(hotBackup.errorMessage));
        QVERIFY(hotBackup.onlineMode);
        QVERIFY(QFileInfo::exists(hotBackup.backupFilePath));
        QString integrityMsg;
        QVERIFY2(SqliteBackupManager::verifyIntegrity(hotBackup.backupFilePath, &integrityMsg), qPrintable(integrityMsg));

        // Verificar que los datos de la tabla en WAL quedaron íntegros en el respaldo
        sqlite3 *verifyDb = nullptr;
        QCOMPARE(sqlite3_open_v2(QFile::encodeName(hotBackup.backupFilePath).constData(), &verifyDb, SQLITE_OPEN_READONLY, nullptr), SQLITE_OK);
        sqlite3_stmt *stmt = nullptr;
        QCOMPARE(sqlite3_prepare_v2(verifyDb, "SELECT COUNT(*) FROM estudiantes;", -1, &stmt, nullptr), SQLITE_OK);
        QCOMPARE(sqlite3_step(stmt), SQLITE_ROW);
        QCOMPARE(sqlite3_column_int(stmt, 0), 2);
        sqlite3_finalize(stmt);
        sqlite3_close(verifyDb);

#ifdef Q_OS_UNIX
        QCOMPARE(::stat(QFile::encodeName(hotBackup.backupFilePath).constData(), &st), 0);
        QCOMPARE(int(st.st_mode & 0777), 0600);
#endif

        // Cerrar conexión y probar respaldo EN FRÍO + retención (max 2)
        sqlite3_close(liveDb);
        QTest::qWait(20);
        const BackupResult cold1 = SqliteBackupManager::createBackup(dbPath, toSave.backupDirPath, false, 2);
        QVERIFY2(cold1.ok, qPrintable(cold1.errorMessage));
        QVERIFY(!cold1.onlineMode);
        QTest::qWait(20);
        const BackupResult cold2 = SqliteBackupManager::createBackup(dbPath, toSave.backupDirPath, false, 2);
        QVERIFY2(cold2.ok, qPrintable(cold2.errorMessage));

        const QFileInfoList remaining = QDir(toSave.backupDirPath).entryInfoList(
            {QStringLiteral("rep-backup-*.db")}, QDir::Files);
        QCOMPARE(remaining.size(), 2);
    }

    // 11. Regresión M-5: backend REP degradado (HTTP 503) no lanza duplicado ni detiene el existente
    void backendDegradadoNoIniciaDuplicado()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 port = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString degradedTermOut = dir.filePath(QStringLiteral("degraded_term.txt"));
        const QString clientOut = dir.filePath(QStringLiteral("client_should_not_run.json"));

        // Arrancar un REP existente respondiendo 503 DOWN en /actuator/health y 200 rep:servidor en /api/public/servidor
        QProcess degradedBackend;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("FAKE_BACKEND_MODE"), QStringLiteral("unhealthy"));
        env.insert(QStringLiteral("SERVER_PORT"), QString::number(port));
        env.insert(QStringLiteral("FAKE_BACKEND_TERM_OUT"), degradedTermOut);
        degradedBackend.setProcessEnvironment(env);
        degradedBackend.start(backendBin);
        QVERIFY(degradedBackend.waitForStarted(4000));
        QVERIFY(degradedBackend.waitForReadyRead(4000));

        qputenv("FAKE_CLIENT_OUT", clientOut.toUtf8());

        // Probar en ambos modos: desktop y server
        for (const LauncherMode m : {LauncherMode::Desktop, LauncherMode::Server}) {
            LauncherConfig cfg = makeBaseConfig(tmp, m, port, backendBin, clientBin);
            LauncherController controller(cfg);
            QSignalSpy finishedSpy(&controller, &LauncherController::finished);
            controller.start();
            if (finishedSpy.isEmpty())
                QVERIFY(finishedSpy.wait(6000));
            QCOMPARE(finishedSpy.count(), 1);
            QCOMPARE(finishedSpy.first().at(0).toInt(), static_cast<int>(ExitCode::BackendUnhealthy));
            QVERIFY2(finishedSpy.first().at(1).toString().contains(QStringLiteral("degradado"), Qt::CaseInsensitive),
                     qPrintable(finishedSpy.first().at(1).toString()));
            QCOMPARE(controller.isBackendOwned(), false);
        }

        // Ni se inició el cliente ni se tocó el backend degradado ajeno
        QVERIFY(!QFileInfo::exists(clientOut));
        QCOMPARE(degradedBackend.state(), QProcess::Running);
        QVERIFY(!QFileInfo::exists(degradedTermOut));

        degradedBackend.terminate();
        QVERIFY(degradedBackend.waitForFinished(3000));
    }

    // 12. Regresión M-4: performBackup() aísla dataDir aun compartiendo el mismo runtimeDir
    void backupAisladoPorDataDirYValidacionEnFrio()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());
        const quint16 livePort = findFreePort();
        const quint16 coldPort = findFreePort();

        const QString backendBin = writeExecutableScript(dir, QStringLiteral("fake-rep-server"), kFakeBackendScript);
        const QString clientBin = writeExecutableScript(dir, QStringLiteral("fake-appRep"), kFakeClientScript);
        const QString sharedRunDir = dir.filePath(QStringLiteral("shared-run"));

        // 1. Iniciar servidor activo en data-live usando shared-run
        qputenv("FAKE_BACKEND_MODE", "healthy");
        LauncherConfig liveCfg = makeBaseConfig(tmp, LauncherMode::Server, livePort, backendBin, clientBin);
        liveCfg.dataDirPath = dir.filePath(QStringLiteral("data-live"));
        liveCfg.backupDirPath = dir.filePath(QStringLiteral("bak-live"));
        liveCfg.runtimeDirPath = sharedRunDir;
        QVERIFY(ConfigManager::ensureSecureDirectories(liveCfg));

        sqlite3 *liveDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(liveCfg.sqliteDbPath()).constData(), &liveDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(liveDb, "PRAGMA journal_mode=WAL; CREATE TABLE k(v TEXT); INSERT INTO k VALUES('live');", nullptr, nullptr, nullptr), SQLITE_OK);

        LauncherController liveSrv(liveCfg);
        QSignalSpy liveReady(&liveSrv, &LauncherController::backendReady);
        QSignalSpy liveDone(&liveSrv, &LauncherController::finished);
        liveSrv.start();
        QVERIFY(liveReady.wait(6000));

        // 2. Respaldo sobre data-live (mismo dataDir que server.state) -> DEBE ser online
        {
            LauncherController liveBackupCtrl(liveCfg);
            const BackupResult r = liveBackupCtrl.performBackup();
            QVERIFY2(r.ok, qPrintable(r.errorMessage));
            QCOMPARE(r.onlineMode, true);
        }

        // 3. Respaldo sobre data-cold COMPARTIENDO el mismo runtimeDir -> DEBE ser en frío
        LauncherConfig coldCfg = makeBaseConfig(tmp, LauncherMode::Server, coldPort, backendBin, clientBin);
        coldCfg.dataDirPath = dir.filePath(QStringLiteral("data-cold"));
        coldCfg.backupDirPath = dir.filePath(QStringLiteral("bak-cold"));
        coldCfg.runtimeDirPath = sharedRunDir;
        QVERIFY(ConfigManager::ensureSecureDirectories(coldCfg));

        sqlite3 *coldDb = nullptr;
        QCOMPARE(sqlite3_open(QFile::encodeName(coldCfg.sqliteDbPath()).constData(), &coldDb), SQLITE_OK);
        QCOMPARE(sqlite3_exec(coldDb, "CREATE TABLE k(v TEXT); INSERT INTO k VALUES('cold');", nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(coldDb);

        {
            LauncherController coldBackupCtrl(coldCfg);
            const BackupResult r = coldBackupCtrl.performBackup();
            QVERIFY2(r.ok, qPrintable(r.errorMessage));
            QCOMPARE(r.onlineMode, false);
        }

        // 4. BD corrupta en data-cold-corrupt compartiendo sharedRunDir -> la validación previa en frío DEBE fallar
        LauncherConfig corruptCfg = coldCfg;
        corruptCfg.dataDirPath = dir.filePath(QStringLiteral("data-cold-corrupt"));
        corruptCfg.backupDirPath = dir.filePath(QStringLiteral("bak-corrupt"));
        QVERIFY(ConfigManager::ensureSecureDirectories(corruptCfg));
        QFile badDb(corruptCfg.sqliteDbPath());
        QVERIFY(badDb.open(QIODevice::WriteOnly));
        badDb.write("NO_ES_UNA_BASE_DE_DATOS_SQLITE_VALIDA_0123456789");
        badDb.close();

        {
            LauncherController corruptBackupCtrl(corruptCfg);
            const BackupResult r = corruptBackupCtrl.performBackup();
            QCOMPARE(r.ok, false);
            QCOMPARE(r.onlineMode, false);
            QVERIFY2(r.errorMessage.contains(QStringLiteral("integridad"), Qt::CaseInsensitive),
                     qPrintable(r.errorMessage));
        }

        sqlite3_close(liveDb);
        liveSrv.requestShutdown();
        if (liveDone.isEmpty())
            QVERIFY(liveDone.wait(6000));
    }

    // 13. Regresión M-6 y B-1: prioridad de /etc/rep/launcher.conf en Modo Servidor y loopback estricto en Escritorio
    void prioridadConfigServidorYRestriccionLoopbackEscritorio()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir dir(tmp.path());

        // Simular /etc/rep/launcher.conf legible en Modo Servidor sin pasar --config
        const QString sysCfg = dir.filePath(QStringLiteral("etc/rep/launcher.conf"));
        QDir().mkpath(QFileInfo(sysCfg).absolutePath());
        {
            QFile f(sysCfg);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("[server]\nbind_host=0.0.0.0\nport=8095\ndiscovery=true\n");
            f.close();
        }
        const QString explicitCfg = dir.filePath(QStringLiteral("custom/launcher.conf"));
        QDir().mkpath(QFileInfo(explicitCfg).absolutePath());
        {
            QFile f(explicitCfg);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write("[server]\nport=8096\n[desktop]\nbind_host=192.168.1.50\nport=8097\ndiscovery=true\nmdns=true\nhotspot=true\n");
            f.close();
        }

        qputenv("REP_SYSTEM_SERVER_CONFIG", sysCfg.toUtf8());

        // Modo Servidor sin --config -> prioriza sysCfg (/etc/rep/launcher.conf)
        const LauncherConfig srvDefault = ConfigManager::load(LauncherMode::Server, {}, dir.path());
        QCOMPARE(srvDefault.configFilePath, sysCfg);
        QCOMPARE(srvDefault.port, quint16(8095));

        // Modo Servidor con --config explícito -> respeta el override explícito
        const LauncherConfig srvExplicit = ConfigManager::load(LauncherMode::Server, explicitCfg, dir.path());
        QCOMPARE(srvExplicit.configFilePath, explicitCfg);
        QCOMPARE(srvExplicit.port, quint16(8096));

        // Modo Escritorio sin --config -> NO usa /etc/rep/launcher.conf
        const LauncherConfig deskDefault = ConfigManager::load(LauncherMode::Desktop, {}, dir.path());
        QVERIFY(deskDefault.configFilePath != sysCfg);
        QCOMPARE(deskDefault.bindHost, QStringLiteral("127.0.0.1"));

        // B-1: Modo Escritorio con IP LAN en [desktop] -> restringido a 127.0.0.1 sin descubrimiento LAN
        const LauncherConfig deskLanAttempt = ConfigManager::load(LauncherMode::Desktop, explicitCfg, dir.path());
        QCOMPARE(deskLanAttempt.port, quint16(8097));
        QCOMPARE(deskLanAttempt.bindHost, QStringLiteral("127.0.0.1"));
        QCOMPARE(deskLanAttempt.enableDiscovery, false);
        QCOMPARE(deskLanAttempt.enableMdns, false);
        QCOMPARE(deskLanAttempt.enableHotspot, false);
    }
};

QTEST_MAIN(TestLauncher)
#include "tst_launcher.moc"
