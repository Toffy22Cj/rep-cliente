#include "LauncherController.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTimer>

namespace RepLauncher {

LauncherController::LauncherController(LauncherConfig config, QObject *parent)
    : QObject(parent)
    , m_config(std::move(config))
    , m_logger(m_config.logDirPath, m_config.maxLogFileBytes, m_config.maxLogFiles)
    , m_processManager(&m_logger, this)
    , m_monitor(this)
{
    connect(&m_processManager, &ProcessManager::clientExited,
            this, &LauncherController::onClientExited);
    connect(&m_processManager, &ProcessManager::backendExited,
            this, &LauncherController::onBackendExited);
}

LauncherController::~LauncherController()
{
    m_monitor.cancelWait();
    if (m_backendOwned && m_processManager.isBackendRunning())
        m_processManager.stopBackendGracefully(m_config.shutdownTimeoutMs);
    if (m_config.mode == LauncherMode::Server && m_backendOwned)
        removeServerState();
    if (m_lockFile)
        m_lockFile->unlock();
}

void LauncherController::setState(LauncherState s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged(s);
}

void LauncherController::fail(ExitCode code, const QString &reason)
{
    if (m_finished)
        return;

    m_shuttingDown = true;
    m_monitor.cancelWait();
    m_lastError = reason;
    m_logger.error(QStringLiteral("LauncherController"), reason);

    // Limpieza estrictamente limitada a los procesos que este launcher posee
    if (m_processManager.isClientOwned() && m_processManager.isClientRunning())
        m_processManager.stopClientGracefully(m_config.shutdownTimeoutMs);
    if (m_backendOwned && m_processManager.isBackendRunning())
        m_processManager.stopBackendGracefully(m_config.shutdownTimeoutMs);

    if (m_config.mode == LauncherMode::Server && m_backendOwned)
        removeServerState();
    m_backendOwned = false;

    if (m_lockFile)
        m_lockFile->unlock();

    m_exitCode = code;
    m_finished = true;
    setState(LauncherState::Failed);
    emit finished(static_cast<int>(code), reason);
}

void LauncherController::complete(ExitCode code, const QString &message)
{
    if (m_finished)
        return;

    m_monitor.cancelWait();
    if (m_lockFile)
        m_lockFile->unlock();

    m_exitCode = code;
    m_finished = true;
    setState(LauncherState::Stopped);
    if (!message.isEmpty())
        m_logger.info(QStringLiteral("LauncherController"), message);
    emit finished(static_cast<int>(code), message);
}

void LauncherController::start()
{
    if (m_finished)
        return;

    QString err;
    if (!ConfigManager::ensureSecureDirectories(m_config, &err)) {
        fail(ExitCode::ConfigError, err);
        return;
    }

    m_logger.configure(m_config.logDirPath, m_config.maxLogFileBytes, m_config.maxLogFiles);
    m_logger.info(QStringLiteral("LauncherController"),
                  QStringLiteral("Iniciando rep-launcher modo=%1 host=%2 puerto=%3 perfil_hw=%4 (%5 cores, %6 MB RAM)")
                      .arg(modeToString(m_config.mode),
                           m_config.bindHost)
                      .arg(m_config.port)
                      .arg(m_config.hardware.tier)
                      .arg(m_config.hardware.logicalCores)
                      .arg(m_config.hardware.totalRamMb));

    const bool requireClient = (m_config.mode == LauncherMode::Desktop) || m_config.launchClientInServerMode;
    if (!ConfigManager::validatePathsForStart(m_config, requireClient, &err)) {
        fail(ExitCode::ConfigError, err);
        return;
    }

    // 1. Prevención estricta de instancias duplicadas (lock separado por modo)
    setState(LauncherState::AcquiringLock);
    m_lockFile = std::make_unique<QLockFile>(m_config.lockFilePath());
    m_lockFile->setStaleLockTime(0); // Solo recupera locks de PIDs muertos
    if (!m_lockFile->tryLock(0)) {
        qint64 pid = 0;
        QString host, app;
        m_lockFile->getLockInfo(&pid, &host, &app);
        fail(ExitCode::AlreadyRunning,
             QStringLiteral("Ya existe una instancia activa de rep-launcher en modo %1 (PID=%2)")
                 .arg(modeToString(m_config.mode))
                 .arg(pid));
        return;
    }

    // 2. Comprobar si ya existe un backend REP sano (o un servicio ajeno) en el puerto
    setState(LauncherState::CheckingExistingBackend);
    m_monitor.probeOnce(m_config.localProbeBaseUrl(), 1500,
                        [this](const ProbeResult &probe) { onInitialProbeFinished(probe); });
}

void LauncherController::onInitialProbeFinished(const ProbeResult &probe)
{
    if (m_shuttingDown || m_finished)
        return;

    if (probe.status == ProbeStatus::ForeignService) {
        fail(ExitCode::ForeignPortConflict,
             QStringLiteral("El puerto %1 está ocupado por otro servicio que no es REP: %2")
                 .arg(m_config.port)
                 .arg(probe.detail));
        return;
    }

    // M-5: Si REP ya ocupa el puerto en estado degradado (HTTP 503), no intentar iniciar
    // un segundo backend ni tocar el proceso existente; diagnosticar explícitamente.
    if (probe.status == ProbeStatus::RepUnhealthy) {
        m_backendOwned = false;
        fail(ExitCode::BackendUnhealthy,
             QStringLiteral("El puerto %1 ya está ocupado por un servidor REP degradado (%2). "
                            "No se iniciará una instancia duplicada ni se detendrá el proceso existente.")
                 .arg(m_config.port)
                 .arg(probe.detail));
        return;
    }

    if (probe.status == ProbeStatus::RepHealthy) {
        m_backendOwned = false;
        if (m_config.mode == LauncherMode::Server) {
            // En modo servidor nunca iniciamos un duplicado ni secuestramos un servicio existente
            m_logger.warn(QStringLiteral("LauncherController"),
                          QStringLiteral("Ya existe un backend REP operativo en %1 (%2). No se iniciará otro.")
                              .arg(m_config.localProbeBaseUrl().toString(), probe.detail));
            if (m_config.launchClientInServerMode) {
                QString clientErr;
                const QProcessEnvironment clientEnv = ConfigManager::buildClientEnvironment(m_config);
                m_processManager.startClientDetached(
                    m_config.clientBinaryPath, {}, clientEnv,
                    QFileInfo(m_config.clientBinaryPath).absolutePath(), nullptr, &clientErr);
            }
            fail(ExitCode::AlreadyRunning,
                 QStringLiteral("Ya existe un servidor REP activo en el puerto %1 (%2)")
                     .arg(m_config.port)
                     .arg(probe.serverName));
            return;
        }

        // Modo Escritorio: respetamos el backend institucional/externo existente (owned=false)
        m_logger.info(QStringLiteral("LauncherController"),
                      QStringLiteral("Backend REP ya activo en %1 (%2). Se reutilizará sin asumir propiedad.")
                          .arg(m_config.localProbeBaseUrl().toString(), probe.detail));
        proceedAfterBackendReady(probe);
        return;
    }

    // Unreachable o RepUnhealthy -> necesitamos iniciar nuestro propio rep-server
    launchOwnedBackend();
}

void LauncherController::launchOwnedBackend()
{
    setState(LauncherState::StartingBackend);

    if (m_config.backendBinaryPath.isEmpty() || !QFileInfo(m_config.backendBinaryPath).isExecutable()) {
        fail(ExitCode::BackendStartFailed,
             QStringLiteral("No se encontró el ejecutable de rep-server en: %1")
                 .arg(m_config.backendBinaryPath.isEmpty() ? QStringLiteral("(sin resolver)") : m_config.backendBinaryPath));
        return;
    }

    const QProcessEnvironment backendEnv = ConfigManager::buildBackendEnvironment(m_config);
    QString err;
    if (!m_processManager.startBackend(m_config.backendBinaryPath, {}, backendEnv, m_config.dataDirPath, &err)) {
        fail(ExitCode::BackendStartFailed, err);
        return;
    }

    m_backendOwned = true;
    setState(LauncherState::WaitingBackendHealth);
    m_logger.info(QStringLiteral("LauncherController"),
                  QStringLiteral("Esperando disponibilidad de rep-server en %1 (timeout=%2 ms)")
                      .arg(m_config.localProbeBaseUrl().toString())
                      .arg(m_config.startupTimeoutMs));

    m_monitor.waitUntilReady(
        m_config.localProbeBaseUrl(),
        m_config.healthCheckIntervalMs,
        m_config.startupTimeoutMs,
        [this]() { return m_processManager.isBackendRunning(); },
        [this](const ProbeResult &probe, bool timedOut, bool backendDied) {
            onBackendWaitFinished(probe, timedOut, backendDied);
        });
}

void LauncherController::onBackendWaitFinished(const ProbeResult &probe, bool timedOut, bool backendDied)
{
    if (m_shuttingDown || m_finished)
        return;

    if (probe.status == ProbeStatus::RepHealthy) {
        // Endurecer archivos SQLite/secretos creados en el primer arranque
        ConfigManager::ensureSecureDirectories(m_config);
        proceedAfterBackendReady(probe);
        return;
    }

    if (probe.status == ProbeStatus::ForeignService) {
        fail(ExitCode::ForeignPortConflict,
             QStringLiteral("Conflicto en puerto %1 durante arranque: %2").arg(m_config.port).arg(probe.detail));
        return;
    }

    if (backendDied) {
        fail(ExitCode::BackendStartFailed,
             QStringLiteral("rep-server finalizó inesperadamente durante el arranque: %1").arg(probe.detail));
        return;
    }

    if (timedOut) {
        fail(ExitCode::BackendHealthTimeout,
             QStringLiteral("Tiempo de espera agotado (%1 ms) esperando health check de rep-server en %2")
                 .arg(m_config.startupTimeoutMs)
                 .arg(m_config.localProbeBaseUrl().toString()));
        return;
    }

    fail(ExitCode::BackendStartFailed,
         QStringLiteral("El backend REP no quedó operativo: %1").arg(probe.detail));
}

void LauncherController::proceedAfterBackendReady(const ProbeResult &probe)
{
    emit backendReady(probe, m_backendOwned);

    if (m_config.mode == LauncherMode::Server) {
        if (!writeServerState(probe)) {
            fail(ExitCode::ConfigError, QStringLiteral("No se pudo escribir el archivo de estado del servidor"));
            return;
        }

        // En Modo Servidor la interfaz gráfica es opcional y totalmente desacoplada del backend
        if (m_config.launchClientInServerMode) {
            QString clientErr;
            qint64 clientPid = 0;
            const QProcessEnvironment clientEnv = ConfigManager::buildClientEnvironment(m_config);
            if (!m_processManager.startClientDetached(
                    m_config.clientBinaryPath, {}, clientEnv,
                    QFileInfo(m_config.clientBinaryPath).absolutePath(), &clientPid, &clientErr)) {
                m_logger.warn(QStringLiteral("LauncherController"),
                              QStringLiteral("No se pudo abrir appRep en modo servidor (--with-client): %1").arg(clientErr));
            } else {
                emit clientStarted(clientPid);
            }
        }

        setState(LauncherState::Running);
        m_logger.info(QStringLiteral("LauncherController"),
                      QStringLiteral("Modo Servidor operativo (PID=%1, %2:%3, id=%4). Supervisión delegada a systemd.")
                          .arg(m_processManager.backendPid())
                          .arg(m_config.bindHost)
                          .arg(m_config.port)
                          .arg(probe.serverId));
        scheduleNonBlockingUpdateCheck();
        return;
    }

    // Modo Escritorio: iniciar appRep con REP_API_URL inyectada (sin tocar QSettings)
    setState(LauncherState::StartingClient);
    const QProcessEnvironment clientEnv = ConfigManager::buildClientEnvironment(m_config);
    QString clientErr;
    if (!m_processManager.startClient(
            m_config.clientBinaryPath,
            {},
            clientEnv,
            QFileInfo(m_config.clientBinaryPath).absolutePath(),
            &clientErr)) {
        fail(ExitCode::ClientStartFailed, clientErr);
        return;
    }

    emit clientStarted(m_processManager.clientPid());
    setState(LauncherState::Running);
    m_logger.info(QStringLiteral("LauncherController"),
                  QStringLiteral("Modo Escritorio activo (appRep PID=%1, backendOwned=%2)")
                      .arg(m_processManager.clientPid())
                      .arg(m_backendOwned ? QStringLiteral("true") : QStringLiteral("false")));
    scheduleNonBlockingUpdateCheck();
}

void LauncherController::scheduleNonBlockingUpdateCheck()
{
    // Principio 1: la disponibilidad de REP tiene prioridad sobre las actualizaciones.
    // Solo se ejecuta de forma asíncrona tras estar Running, si existe update.conf y rep-updater.
    if (qEnvironmentVariable("REP_DISABLE_UPDATE_CHECK") == QLatin1String("1"))
        return;

    const QString updateConf = qEnvironmentVariable("REP_UPDATE_CONFIG").trimmed();
    const QString defaultConf = (m_config.mode == LauncherMode::Server)
                                    ? QStringLiteral("/etc/rep/update.conf")
                                    : QDir(QFileInfo(m_config.configFilePath).absolutePath()).filePath(QStringLiteral("update.conf"));
    const QString confPath = !updateConf.isEmpty() ? updateConf : defaultConf;
    if (!QFileInfo::exists(confPath))
        return;

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList updaterCandidates = {
        qEnvironmentVariable("REP_UPDATER_BIN").trimmed(),
        QStringLiteral("/opt/rep/updater/rep-updater"),
        QDir(appDir).filePath(QStringLiteral("rep-updater")),
        QStringLiteral("/opt/rep/bin/rep-updater"),
    };
    QString updaterBin;
    for (const QString &c : updaterCandidates) {
        if (!c.isEmpty() && QFileInfo(c).isExecutable()) {
            updaterBin = QFileInfo(c).absoluteFilePath();
            break;
        }
    }
    if (updaterBin.isEmpty())
        return;

    m_updateCheckProc = new QProcess(this);
    QTimer *guard = new QTimer(m_updateCheckProc);
    guard->setSingleShot(true);
    connect(guard, &QTimer::timeout, m_updateCheckProc, [proc = m_updateCheckProc]() {
        if (proc && proc->state() != QProcess::NotRunning)
            proc->terminate();
    });
    connect(m_updateCheckProc, &QProcess::finished, this, [this, guard](int code, QProcess::ExitStatus) {
        guard->stop();
        const QByteArray out = m_updateCheckProc ? m_updateCheckProc->readAllStandardOutput() : QByteArray();
        if (m_updateCheckProc) {
            m_updateCheckProc->deleteLater();
            m_updateCheckProc = nullptr;
        }
        const bool avail = (code == 10);
        const QString summary = avail
                                    ? QStringLiteral("Actualización disponible (rep-updater código 10)")
                                    : (code == 0 ? QStringLiteral("REP actualizado")
                                                 : QStringLiteral("Comprobación omitida/sin conexión (código=%1)").arg(code));
        if (avail)
            m_logger.info(QStringLiteral("LauncherController"), summary);
        else
            Q_UNUSED(out);
        emit updateCheckCompleted(avail, summary);
    });

    m_updateCheckProc->start(updaterBin, {QStringLiteral("--config"), confPath, QStringLiteral("check"), QStringLiteral("--json")});
    guard->start(15000);
}

void LauncherController::onClientExited(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (m_shuttingDown || m_finished)
        return;

    m_logger.info(QStringLiteral("LauncherController"),
                  QStringLiteral("appRep finalizó (código=%1, crash=%2)")
                      .arg(exitCode)
                      .arg(exitStatus == QProcess::CrashExit ? QStringLiteral("true") : QStringLiteral("false")));

    m_shuttingDown = true;
    setState(LauncherState::ShuttingDown);

    // Regla crítica: SOLO detenemos el backend si este launcher lo inició (owned=true)
    if (m_backendOwned && m_processManager.isBackendRunning()) {
        m_logger.info(QStringLiteral("LauncherController"),
                      QStringLiteral("Deteniendo rep-server propio tras cierre de appRep..."));
        m_processManager.stopBackendGracefully(m_config.shutdownTimeoutMs);
        m_backendOwned = false;
    } else {
        m_logger.info(QStringLiteral("LauncherController"),
                      QStringLiteral("El backend no es propiedad de esta sesión; permanece activo."));
    }

    complete(ExitCode::Ok, QStringLiteral("Sesión de escritorio finalizada ordenadamente"));
}

void LauncherController::onBackendExited(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (m_shuttingDown || m_finished)
        return;

    // Durante WaitingBackendHealth lo maneja waitUntilReady
    if (m_state == LauncherState::WaitingBackendHealth || m_state == LauncherState::StartingBackend)
        return;

    m_backendOwned = false;
    if (m_config.mode == LauncherMode::Server)
        removeServerState();

    const QString reason = QStringLiteral("rep-server terminó inesperadamente (código=%1, crash=%2)")
                               .arg(exitCode)
                               .arg(exitStatus == QProcess::CrashExit ? QStringLiteral("true") : QStringLiteral("false"));
    m_logger.error(QStringLiteral("LauncherController"), reason);
    emit backendUnexpectedExit(exitCode);

    // En Modo Servidor NO hacemos bucle de reinicio redundante: salimos con error para que systemd reinicie.
    // En Modo Escritorio cerramos el cliente controlado y notificamos error.
    m_shuttingDown = true;
    fail(ExitCode::BackendCrashed, reason);
}

void LauncherController::requestShutdown()
{
    if (m_shuttingDown || m_finished)
        return;

    m_shuttingDown = true;
    m_monitor.cancelWait();
    setState(LauncherState::ShuttingDown);
    m_logger.info(QStringLiteral("LauncherController"), QStringLiteral("Solicitud de cierre ordenado recibida"));

    if (m_processManager.isClientOwned() && m_processManager.isClientRunning())
        m_processManager.stopClientGracefully(m_config.shutdownTimeoutMs);

    if (m_backendOwned && m_processManager.isBackendRunning()) {
        m_processManager.stopBackendGracefully(m_config.shutdownTimeoutMs);
        if (m_config.mode == LauncherMode::Server)
            removeServerState();
        m_backendOwned = false;
    }

    complete(ExitCode::Ok, QStringLiteral("Cierre ordenado completado"));
}

bool LauncherController::writeServerState(const ProbeResult &probe)
{
    const QString path = m_config.serverStateFilePath();
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;

    const qint64 launcherPid = QCoreApplication::applicationPid();
    QJsonObject obj;
    obj.insert(QStringLiteral("launcherPid"), launcherPid);
    obj.insert(QStringLiteral("launcherStartTicks"), QString::number(ProcessManager::readProcessStartTimeTicks(launcherPid)));
    obj.insert(QStringLiteral("launcherBinary"), QCoreApplication::applicationFilePath());
    obj.insert(QStringLiteral("backendPid"), m_processManager.backendPid());
    obj.insert(QStringLiteral("backendStartTicks"), QString::number(m_processManager.backendStartTicks()));
    obj.insert(QStringLiteral("backendBinary"), m_config.backendBinaryPath);
    obj.insert(QStringLiteral("bindHost"), m_config.bindHost);
    obj.insert(QStringLiteral("port"), int(m_config.port));
    obj.insert(QStringLiteral("serverId"), probe.serverId);
    obj.insert(QStringLiteral("serverName"), probe.serverName);
    obj.insert(QStringLiteral("dataDir"), m_config.dataDirPath);

    if (f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented)) < 0 || !f.commit())
        return false;

    ConfigManager::hardenFilePermissions(path);
    return true;
}

void LauncherController::removeServerState()
{
    QFile::remove(m_config.serverStateFilePath());
}

LauncherController::ServerStateData LauncherController::readServerState() const
{
    ServerStateData d;
    QFile f(m_config.serverStateFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return d;

    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    if (obj.isEmpty())
        return d;

    d.launcherPid = obj.value(QStringLiteral("launcherPid")).toVariant().toLongLong();
    d.launcherStartTicks = obj.value(QStringLiteral("launcherStartTicks")).toString().toULongLong();
    d.launcherBinary = obj.value(QStringLiteral("launcherBinary")).toString();
    d.backendPid = obj.value(QStringLiteral("backendPid")).toVariant().toLongLong();
    d.backendStartTicks = obj.value(QStringLiteral("backendStartTicks")).toString().toULongLong();
    d.backendBinary = obj.value(QStringLiteral("backendBinary")).toString();
    d.bindHost = obj.value(QStringLiteral("bindHost")).toString();
    d.port = quint16(obj.value(QStringLiteral("port")).toInt());
    d.serverId = obj.value(QStringLiteral("serverId")).toString();
    d.serverName = obj.value(QStringLiteral("serverName")).toString();
    d.dataDir = obj.value(QStringLiteral("dataDir")).toString();
    d.valid = (d.backendPid > 1 && d.backendStartTicks > 0 && !d.backendBinary.isEmpty());
    return d;
}

ServerStatusReport LauncherController::queryServerStatus(int probeTimeoutMs)
{
    ServerStatusReport rep;
    rep.bindHost = m_config.bindHost;
    rep.port = m_config.port;
    rep.dataDir = m_config.dataDirPath;

    const ServerStateData st = readServerState();
    rep.stateFilePresent = st.valid;
    if (st.valid) {
        rep.launcherPid = st.launcherPid;
        rep.backendPid = st.backendPid;
        rep.managedLauncherAlive = ProcessManager::isVerifiedProcess(
            st.launcherPid, st.launcherStartTicks, st.launcherBinary);
        rep.managedBackendAlive = ProcessManager::isVerifiedProcess(
            st.backendPid, st.backendStartTicks, st.backendBinary);
    }

    QEventLoop loop;
    QTimer guard;
    guard.setSingleShot(true);
    connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);

    m_monitor.probeOnce(m_config.localProbeBaseUrl(), probeTimeoutMs, [&](const ProbeResult &p) {
        rep.httpProbe = p;
        loop.quit();
    });
    guard.start(probeTimeoutMs + 1000);
    loop.exec();

    if (rep.managedBackendAlive && rep.httpProbe.status == ProbeStatus::RepHealthy) {
        rep.summary = QStringLiteral("ACTIVO (gestionado por rep-launcher, backend PID=%1, %2)")
                          .arg(rep.backendPid)
                          .arg(rep.httpProbe.detail);
    } else if (rep.httpProbe.status == ProbeStatus::RepHealthy) {
        rep.summary = QStringLiteral("ACTIVO (instancia externa no gestionada por este estado: %1)")
                          .arg(rep.httpProbe.detail);
    } else if (rep.httpProbe.status == ProbeStatus::ForeignService) {
        rep.summary = QStringLiteral("CONFLICTO: puerto %1 ocupado por servicio ajeno (%2)")
                          .arg(m_config.port)
                          .arg(rep.httpProbe.detail);
    } else {
        rep.summary = QStringLiteral("DETENIDO");
    }

    return rep;
}

bool LauncherController::stopManagedServer(QString *messageOut)
{
    const ServerStateData st = readServerState();
    if (!st.valid) {
        if (messageOut)
            *messageOut = QStringLiteral("No existe un archivo de estado válido de un servidor gestionado por rep-launcher. No se detendrá ningún proceso.");
        return false;
    }

    const bool launcherVerified = ProcessManager::isVerifiedProcess(
        st.launcherPid, st.launcherStartTicks, st.launcherBinary);
    const bool backendVerified = ProcessManager::isVerifiedProcess(
        st.backendPid, st.backendStartTicks, st.backendBinary);

    if (!launcherVerified && !backendVerified) {
        removeServerState();
        if (messageOut)
            *messageOut = QStringLiteral("Los procesos registrados en server.state ya no están activos o no coinciden en identidad. Estado limpiado sin enviar señales.");
        return false;
    }

    // Preferimos señalar al launcher propietario para que ejecute su secuencia completa de apagado
    QString stopErr;
    if (launcherVerified) {
        if (!ProcessManager::stopVerifiedProcess(
                st.launcherPid, st.launcherStartTicks, st.launcherBinary,
                m_config.shutdownTimeoutMs + 2000, &stopErr)) {
            if (messageOut)
                *messageOut = stopErr;
            return false;
        }
        // Si el backend siguiera vivo pese al cierre del launcher, detenerlo verificando identidad
        if (ProcessManager::isVerifiedProcess(st.backendPid, st.backendStartTicks, st.backendBinary)) {
            if (!ProcessManager::stopVerifiedProcess(
                    st.backendPid, st.backendStartTicks, st.backendBinary,
                    m_config.shutdownTimeoutMs, &stopErr)) {
                if (messageOut)
                    *messageOut = stopErr;
                return false;
            }
        }
    } else {
        // Launcher ya no existe, pero el backend verificado de nuestra sesión sigue activo
        if (!ProcessManager::stopVerifiedProcess(
                st.backendPid, st.backendStartTicks, st.backendBinary,
                m_config.shutdownTimeoutMs, &stopErr)) {
            if (messageOut)
                *messageOut = stopErr;
            return false;
        }
    }

    removeServerState();
    if (messageOut)
        *messageOut = QStringLiteral("Servidor REP gestionado (PID=%1) detenido ordenadamente.").arg(st.backendPid);
    return true;
}

BackupResult LauncherController::performBackup()
{
    QString dirErr;
    if (!ConfigManager::ensureSecureDirectories(m_config, &dirErr)) {
        BackupResult r;
        r.errorMessage = dirErr;
        return r;
    }

    // M-4: Aislamiento estricto por dataDir: solo consideramos el estado gestionado activo
    // si server.state apunta al mismo directorio de datos que se va a respaldar.
    const auto canonicalDir = [](const QString &p) -> QString {
        return p.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    };
    const QString targetDataDir = canonicalDir(m_config.dataDirPath);
    const ServerStateData st = readServerState();
    const bool stateMatchesTargetData = st.valid && (canonicalDir(st.dataDir) == targetDataDir);
    const bool managedForThisDataAlive = stateMatchesTargetData &&
                                         ProcessManager::isVerifiedProcess(
                                             st.backendPid, st.backendStartTicks, st.backendBinary);

    // Solo sondeamos HTTP local cuando el estado corresponde a este dataDir o no hay un estado
    // de otro dataDir ocupando otro servicio distinto en el mismo runtimeDir.
    bool httpLiveForThisData = false;
    if (!st.valid || stateMatchesTargetData || st.port != m_config.port) {
        QEventLoop loop;
        QTimer guard;
        guard.setSingleShot(true);
        connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
        ProbeResult httpProbe;
        m_monitor.probeOnce(m_config.localProbeBaseUrl(), 1500, [&](const ProbeResult &p) {
            httpProbe = p;
            loop.quit();
        });
        guard.start(2500);
        loop.exec();
        httpLiveForThisData = (httpProbe.status == ProbeStatus::RepHealthy ||
                               httpProbe.status == ProbeStatus::RepUnhealthy);
    }

    const bool backendRunning = managedForThisDataAlive || httpLiveForThisData;

    m_logger.info(QStringLiteral("LauncherController"),
                  QStringLiteral("Iniciando respaldo SQLite (%1) desde %2 hacia %3")
                      .arg(backendRunning ? QStringLiteral("online/WAL") : QStringLiteral("en frío"),
                           m_config.sqliteDbPath(),
                           m_config.backupDirPath));

    BackupResult res = SqliteBackupManager::createBackup(
        m_config.sqliteDbPath(),
        m_config.backupDirPath,
        backendRunning,
        m_config.backupRetentionCount);

    if (res.ok) {
        m_logger.info(QStringLiteral("LauncherController"),
                      QStringLiteral("Respaldo verificado creado en %1 (%2 páginas)")
                          .arg(res.backupFilePath)
                          .arg(res.pagesCopied));
    } else {
        m_logger.error(QStringLiteral("LauncherController"),
                       QStringLiteral("Error creando respaldo SQLite: %1").arg(res.errorMessage));
    }

    return res;
}

} // namespace RepLauncher
