#ifndef REP_LAUNCHER_LAUNCHERCONTROLLER_H
#define REP_LAUNCHER_LAUNCHERCONTROLLER_H

#include "BackendMonitor.h"
#include "ConfigManager.h"
#include "LogManager.h"
#include "ProcessManager.h"
#include "SqliteBackupManager.h"

#include <QLockFile>
#include <QObject>
#include <QString>
#include <memory>

namespace RepLauncher {

enum class LauncherState
{
    Idle,
    AcquiringLock,
    CheckingExistingBackend,
    StartingBackend,
    WaitingBackendHealth,
    StartingClient,
    Running,
    ShuttingDown,
    Stopped,
    Failed
};

enum class ExitCode : int
{
    Ok = 0,
    ConfigError = 2,
    AlreadyRunning = 3,
    ForeignPortConflict = 4,
    BackendStartFailed = 5,
    BackendHealthTimeout = 6,
    ClientStartFailed = 7,
    BackendCrashed = 8,
    BackupFailed = 9,
    StopFailed = 10,
    BackendUnhealthy = 11
};

struct ServerStatusReport
{
    bool stateFilePresent = false;
    bool managedLauncherAlive = false;
    bool managedBackendAlive = false;
    qint64 launcherPid = 0;
    qint64 backendPid = 0;
    ProbeResult httpProbe;
    QString bindHost;
    quint16 port = 0;
    QString dataDir;
    QString summary;
};

/**
 * Orquestador central del ciclo de vida de REP (`rep-server` + `appRep`).
 *
 * Mantiene una separación estricta entre:
 *  - Modo Escritorio: backend en 127.0.0.1 sin descubrimiento LAN; lanza appRep; solo detiene
 *    el backend si este launcher lo inició (nunca detiene un backend institucional preexistente).
 *  - Modo Servidor: backend en 0.0.0.0 con descubrimiento LAN; independiente de la GUI;
 *    delega supervisión/reinicio a systemd (sin bucle redundante de reinicio interno).
 */
class LauncherController : public QObject
{
    Q_OBJECT
public:
    explicit LauncherController(LauncherConfig config, QObject *parent = nullptr);
    ~LauncherController() override;

    /** Inicia el ciclo de vida según config.mode (Desktop o Server). */
    void start();

    /** Solicita cierre ordenado (invocado desde SIGINT/SIGTERM o pruebas). */
    void requestShutdown();

    /** Comandos de operación síncronos/bloqueantes cortos para CLI y pruebas. */
    ServerStatusReport queryServerStatus(int probeTimeoutMs = 2000);
    bool stopManagedServer(QString *messageOut = nullptr);
    BackupResult performBackup();

    LauncherState state() const { return m_state; }
    ExitCode exitCode() const { return m_exitCode; }
    QString lastError() const { return m_lastError; }
    bool isBackendOwned() const { return m_backendOwned; }
    const LauncherConfig &config() const { return m_config; }

signals:
    void stateChanged(RepLauncher::LauncherState newState);
    void backendReady(const RepLauncher::ProbeResult &info, bool ownedByLauncher);
    void clientStarted(qint64 pid);
    void backendUnexpectedExit(int exitCode);
    void updateCheckCompleted(bool updateAvailable, const QString &summary);
    void finished(int exitCode, const QString &message);

private:
    void scheduleNonBlockingUpdateCheck();
    void setState(LauncherState s);
    void fail(ExitCode code, const QString &reason);
    void complete(ExitCode code, const QString &message);

    void onInitialProbeFinished(const ProbeResult &probe);
    void launchOwnedBackend();
    void onBackendWaitFinished(const ProbeResult &probe, bool timedOut, bool backendDied);
    void proceedAfterBackendReady(const ProbeResult &probe);
    void onClientExited(int exitCode, QProcess::ExitStatus exitStatus);
    void onBackendExited(int exitCode, QProcess::ExitStatus exitStatus);

    bool writeServerState(const ProbeResult &probe);
    void removeServerState();

    struct ServerStateData
    {
        bool valid = false;
        qint64 launcherPid = 0;
        quint64 launcherStartTicks = 0;
        QString launcherBinary;
        qint64 backendPid = 0;
        quint64 backendStartTicks = 0;
        QString backendBinary;
        QString bindHost;
        quint16 port = 0;
        QString serverId;
        QString serverName;
        QString dataDir;
    };
    ServerStateData readServerState() const;

    LauncherConfig m_config;
    LogManager m_logger;
    ProcessManager m_processManager;
    BackendMonitor m_monitor;
    std::unique_ptr<QLockFile> m_lockFile;

    LauncherState m_state = LauncherState::Idle;
    ExitCode m_exitCode = ExitCode::Ok;
    QString m_lastError;
    bool m_backendOwned = false;
    bool m_shuttingDown = false;
    bool m_finished = false;
    QProcess *m_updateCheckProc = nullptr;
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_LAUNCHERCONTROLLER_H
