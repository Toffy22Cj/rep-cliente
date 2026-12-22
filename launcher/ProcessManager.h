#ifndef REP_LAUNCHER_PROCESSMANAGER_H
#define REP_LAUNCHER_PROCESSMANAGER_H

#include "LogManager.h"

#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace RepLauncher {

/**
 * Administra el ciclo de vida de los procesos hijos (`rep-server` y `appRep`) con
 * seguimiento estricto de propiedad, redirección sanitizada de logs y cierre ordenado
 * en dos fases (SIGTERM -> espera -> SIGKILL).
 *
 * También provee verificación de identidad de procesos Linux vía `/proc/<pid>`
 * (tiempo de inicio + ejecutable/cmdline) para impedir señalar PIDs reciclados o ajenos.
 */
class ProcessManager : public QObject
{
    Q_OBJECT
public:
    explicit ProcessManager(LogManager *logger, QObject *parent = nullptr);
    ~ProcessManager() override;

    bool startBackend(const QString &binaryPath,
                      const QStringList &arguments,
                      const QProcessEnvironment &env,
                      const QString &workingDir,
                      QString *errorOut = nullptr);

    bool startClient(const QString &binaryPath,
                     const QStringList &arguments,
                     const QProcessEnvironment &env,
                     const QString &workingDir,
                     QString *errorOut = nullptr);

    /** Lanza el cliente desacoplado (usado en Modo Servidor con --with-client). */
    bool startClientDetached(const QString &binaryPath,
                             const QStringList &arguments,
                             const QProcessEnvironment &env,
                             const QString &workingDir,
                             qint64 *pidOut = nullptr,
                             QString *errorOut = nullptr);

    /**
     * Detiene ordenadamente el backend SOLO si este ProcessManager es su propietario.
     * Retorna true si quedó detenido o no estaba bajo nuestra propiedad.
     */
    bool stopBackendGracefully(int timeoutMs);

    /** Detiene ordenadamente el cliente SOLO si este ProcessManager es su propietario. */
    bool stopClientGracefully(int timeoutMs);

    bool isBackendRunning() const;
    bool isClientRunning() const;
    bool isBackendOwned() const { return m_backendOwned; }
    bool isClientOwned() const { return m_clientOwned; }

    qint64 backendPid() const;
    qint64 clientPid() const;
    quint64 backendStartTicks() const { return m_backendStartTicks; }

    // Helpers de verificación de identidad en Linux (/proc/<pid>)
    static quint64 readProcessStartTimeTicks(qint64 pid);
    static QString readProcessExecutable(qint64 pid);
    static QString readProcessCmdline(qint64 pid);
    static bool isProcessAlive(qint64 pid);
    static bool isVerifiedProcess(qint64 pid, quint64 expectedStartTicks, const QString &expectedBinary);
    static bool stopVerifiedProcess(qint64 pid,
                                    quint64 expectedStartTicks,
                                    const QString &expectedBinary,
                                    int timeoutMs,
                                    QString *errorOut = nullptr);

signals:
    void backendExited(int exitCode, QProcess::ExitStatus exitStatus);
    void clientExited(int exitCode, QProcess::ExitStatus exitStatus);

private:
    bool stopManagedProcess(QProcess &proc, bool &ownedFlag, const QString &name, int timeoutMs);

    LogManager *m_logger = nullptr;
    QProcess m_backend;
    QProcess m_client;
    bool m_backendOwned = false;
    bool m_clientOwned = false;
    quint64 m_backendStartTicks = 0;
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_PROCESSMANAGER_H
