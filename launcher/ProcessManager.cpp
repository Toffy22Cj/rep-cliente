#include "ProcessManager.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <csignal>
#include <cstring>
#include <unistd.h>
#endif

namespace RepLauncher {

ProcessManager::ProcessManager(LogManager *logger, QObject *parent)
    : QObject(parent)
    , m_logger(logger)
{
    connect(&m_backend, &QProcess::readyReadStandardOutput, this, [this]() {
        if (m_logger)
            m_logger->appendProcessOutput(QStringLiteral("rep-server"), m_backend.readAllStandardOutput());
    });
    connect(&m_backend, &QProcess::readyReadStandardError, this, [this]() {
        if (m_logger)
            m_logger->appendProcessOutput(QStringLiteral("rep-server"), m_backend.readAllStandardError());
    });
    connect(&m_backend, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        if (m_logger) {
            m_logger->appendProcessOutput(QStringLiteral("rep-server"), m_backend.readAllStandardOutput());
            m_logger->appendProcessOutput(QStringLiteral("rep-server"), m_backend.readAllStandardError());
        }
        m_backendOwned = false;
        m_backendStartTicks = 0;
        emit backendExited(exitCode, status);
    });

    connect(&m_client, &QProcess::readyReadStandardOutput, this, [this]() {
        if (m_logger)
            m_logger->appendProcessOutput(QStringLiteral("rep-cliente"), m_client.readAllStandardOutput());
    });
    connect(&m_client, &QProcess::readyReadStandardError, this, [this]() {
        if (m_logger)
            m_logger->appendProcessOutput(QStringLiteral("rep-cliente"), m_client.readAllStandardError());
    });
    connect(&m_client, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        if (m_logger) {
            m_logger->appendProcessOutput(QStringLiteral("rep-cliente"), m_client.readAllStandardOutput());
            m_logger->appendProcessOutput(QStringLiteral("rep-cliente"), m_client.readAllStandardError());
        }
        m_clientOwned = false;
        emit clientExited(exitCode, status);
    });
}

ProcessManager::~ProcessManager()
{
    // Defensa en profundidad: nunca dejar hijos huérfanos bajo nuestra propiedad
    if (m_clientOwned && m_client.state() != QProcess::NotRunning)
        stopClientGracefully(2000);
    if (m_backendOwned && m_backend.state() != QProcess::NotRunning)
        stopBackendGracefully(3000);
}

bool ProcessManager::startBackend(const QString &binaryPath,
                                  const QStringList &arguments,
                                  const QProcessEnvironment &env,
                                  const QString &workingDir,
                                  QString *errorOut)
{
    if (isBackendRunning()) {
        if (errorOut)
            *errorOut = QStringLiteral("El backend ya está en ejecución bajo este ProcessManager");
        return false;
    }

    const QFileInfo fi(binaryPath);
    if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) {
        if (errorOut)
            *errorOut = QStringLiteral("Ejecutable de backend inválido o sin permiso de ejecución: %1").arg(binaryPath);
        return false;
    }

    m_backend.setProgram(fi.absoluteFilePath());
    m_backend.setArguments(arguments);
    m_backend.setProcessEnvironment(env);
    if (!workingDir.isEmpty())
        m_backend.setWorkingDirectory(workingDir);

    m_backend.start();
    if (!m_backend.waitForStarted(5000)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar rep-server (%1): %2")
                            .arg(fi.absoluteFilePath(), m_backend.errorString());
        m_backendOwned = false;
        m_backendStartTicks = 0;
        return false;
    }

    m_backendOwned = true;
    m_backendStartTicks = readProcessStartTimeTicks(m_backend.processId());
    if (m_logger)
        m_logger->info(QStringLiteral("ProcessManager"),
                       QStringLiteral("rep-server iniciado (PID=%1)").arg(m_backend.processId()));
    return true;
}

bool ProcessManager::startClient(const QString &binaryPath,
                                 const QStringList &arguments,
                                 const QProcessEnvironment &env,
                                 const QString &workingDir,
                                 QString *errorOut)
{
    if (isClientRunning()) {
        if (errorOut)
            *errorOut = QStringLiteral("El cliente ya está en ejecución bajo este ProcessManager");
        return false;
    }

    const QFileInfo fi(binaryPath);
    if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) {
        if (errorOut)
            *errorOut = QStringLiteral("Ejecutable del cliente inválido o sin permiso de ejecución: %1").arg(binaryPath);
        return false;
    }

    m_client.setProgram(fi.absoluteFilePath());
    m_client.setArguments(arguments);
    m_client.setProcessEnvironment(env);
    if (!workingDir.isEmpty())
        m_client.setWorkingDirectory(workingDir);

    m_client.start();
    if (!m_client.waitForStarted(5000)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar appRep (%1): %2")
                            .arg(fi.absoluteFilePath(), m_client.errorString());
        m_clientOwned = false;
        return false;
    }

    m_clientOwned = true;
    if (m_logger)
        m_logger->info(QStringLiteral("ProcessManager"),
                       QStringLiteral("appRep iniciado (PID=%1)").arg(m_client.processId()));
    return true;
}

bool ProcessManager::startClientDetached(const QString &binaryPath,
                                         const QStringList &arguments,
                                         const QProcessEnvironment &env,
                                         const QString &workingDir,
                                         qint64 *pidOut,
                                         QString *errorOut)
{
    const QFileInfo fi(binaryPath);
    if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) {
        if (errorOut)
            *errorOut = QStringLiteral("Ejecutable del cliente inválido: %1").arg(binaryPath);
        return false;
    }

    QProcess detached;
    detached.setProgram(fi.absoluteFilePath());
    detached.setArguments(arguments);
    detached.setProcessEnvironment(env);
    if (!workingDir.isEmpty())
        detached.setWorkingDirectory(workingDir);

    qint64 pid = 0;
    if (!detached.startDetached(&pid)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar appRep desacoplado (%1)").arg(fi.absoluteFilePath());
        return false;
    }

    if (pidOut)
        *pidOut = pid;
    if (m_logger)
        m_logger->info(QStringLiteral("ProcessManager"),
                       QStringLiteral("appRep iniciado desacoplado (PID=%1)").arg(pid));
    return true;
}

bool ProcessManager::stopBackendGracefully(int timeoutMs)
{
    return stopManagedProcess(m_backend, m_backendOwned, QStringLiteral("rep-server"), timeoutMs);
}

bool ProcessManager::stopClientGracefully(int timeoutMs)
{
    return stopManagedProcess(m_client, m_clientOwned, QStringLiteral("appRep"), timeoutMs);
}

bool ProcessManager::stopManagedProcess(QProcess &proc, bool &ownedFlag, const QString &name, int timeoutMs)
{
    if (!ownedFlag)
        return true;

    if (proc.state() == QProcess::NotRunning) {
        ownedFlag = false;
        return true;
    }

    const qint64 pid = proc.processId();
    if (m_logger)
        m_logger->info(QStringLiteral("ProcessManager"),
                       QStringLiteral("Enviando SIGTERM a %1 (PID=%2, timeout=%3 ms)").arg(name).arg(pid).arg(timeoutMs));

    proc.terminate();
    if (proc.waitForFinished(qMax(500, timeoutMs))) {
        ownedFlag = false;
        if (m_logger)
            m_logger->info(QStringLiteral("ProcessManager"),
                           QStringLiteral("%1 cerrado ordenadamente (código=%2)").arg(name).arg(proc.exitCode()));
        return true;
    }

    if (m_logger)
        m_logger->warn(QStringLiteral("ProcessManager"),
                       QStringLiteral("%1 (PID=%2) no respondió a SIGTERM; escalando a SIGKILL").arg(name).arg(pid));
    proc.kill();
    const bool killed = proc.waitForFinished(3000);
    ownedFlag = false;
    return killed;
}

bool ProcessManager::isBackendRunning() const
{
    return m_backend.state() != QProcess::NotRunning;
}

bool ProcessManager::isClientRunning() const
{
    return m_client.state() != QProcess::NotRunning;
}

qint64 ProcessManager::backendPid() const
{
    return isBackendRunning() ? m_backend.processId() : 0;
}

qint64 ProcessManager::clientPid() const
{
    return isClientRunning() ? m_client.processId() : 0;
}

quint64 ProcessManager::readProcessStartTimeTicks(qint64 pid)
{
    if (pid <= 1)
        return 0;

    QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!statFile.open(QIODevice::ReadOnly))
        return 0;

    const QByteArray raw = statFile.readAll();
    // El campo 2 (comm) puede contener espacios y paréntesis: buscamos el último ')'
    const int rparen = raw.lastIndexOf(')');
    if (rparen < 0 || rparen + 2 >= raw.size())
        return 0;

    const QList<QByteArray> fields = raw.mid(rparen + 2).trimmed().split(' ');
    // Tras ') ', fields[0] es campo 3 (state), así que campo 22 (starttime) está en índice 19
    if (fields.size() <= 19)
        return 0;

    bool ok = false;
    const quint64 ticks = fields.at(19).toULongLong(&ok);
    return ok ? ticks : 0;
}

QString ProcessManager::readProcessExecutable(qint64 pid)
{
    if (pid <= 1)
        return {};
    return QFileInfo(QStringLiteral("/proc/%1/exe").arg(pid)).symLinkTarget();
}

QString ProcessManager::readProcessCmdline(qint64 pid)
{
    if (pid <= 1)
        return {};
    QFile f(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QByteArray raw = f.readAll();
    raw.replace('\0', ' ');
    return QString::fromUtf8(raw).trimmed();
}

bool ProcessManager::isProcessAlive(qint64 pid)
{
    if (pid <= 1)
        return false;
#ifdef Q_OS_UNIX
    if (::kill(static_cast<pid_t>(pid), 0) != 0 && errno != EPERM)
        return false;
    // Verificar que no sea un zombie ('Z')
    QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
    if (statFile.open(QIODevice::ReadOnly)) {
        const QByteArray raw = statFile.readAll();
        const int rparen = raw.lastIndexOf(')');
        if (rparen >= 0 && rparen + 2 < raw.size() && raw.at(rparen + 2) == 'Z')
            return false;
    }
    return true;
#else
    Q_UNUSED(pid);
    return false;
#endif
}

bool ProcessManager::isVerifiedProcess(qint64 pid, quint64 expectedStartTicks, const QString &expectedBinary)
{
    if (pid <= 1 || expectedStartTicks == 0 || expectedBinary.trimmed().isEmpty())
        return false;
    if (!isProcessAlive(pid))
        return false;

    const quint64 actualTicks = readProcessStartTimeTicks(pid);
    if (actualTicks == 0 || actualTicks != expectedStartTicks)
        return false;

    const QString expectedAbs = QFileInfo(expectedBinary).absoluteFilePath();
    const QString expectedBase = QFileInfo(expectedBinary).fileName();
    const QString exe = readProcessExecutable(pid);
    const QString cmd = readProcessCmdline(pid);

    // Acepta coincidencia exacta del binario (/proc/pid/exe) o presencia en cmdline (scripts/intérpretes)
    if (!exe.isEmpty()) {
        // Linux añade " (deleted)" si el binario fue reemplazado en caliente
        QString cleanExe = exe;
        if (cleanExe.endsWith(QStringLiteral(" (deleted)")))
            cleanExe.chop(10);
        if (cleanExe == expectedAbs || QFileInfo(cleanExe).fileName() == expectedBase)
            return true;
    }
    return cmd.contains(expectedAbs) || cmd.contains(expectedBase);
}

bool ProcessManager::stopVerifiedProcess(qint64 pid,
                                         quint64 expectedStartTicks,
                                         const QString &expectedBinary,
                                         int timeoutMs,
                                         QString *errorOut)
{
    if (!isVerifiedProcess(pid, expectedStartTicks, expectedBinary)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se puede detener PID %1: la identidad o propiedad del proceso no coincide")
                            .arg(pid);
        return false;
    }

#ifdef Q_OS_UNIX
    if (::kill(static_cast<pid_t>(pid), SIGTERM) != 0) {
        if (errno == ESRCH)
            return true;
        if (errorOut)
            *errorOut = QStringLiteral("Error enviando SIGTERM a PID %1: %2")
                            .arg(pid)
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    const int limit = qMax(500, timeoutMs);
    while (timer.elapsed() < limit) {
        if (!isVerifiedProcess(pid, expectedStartTicks, expectedBinary))
            return true;
        QThread::msleep(50);
    }

    // Solo escalamos a SIGKILL si la identidad sigue coincidiendo exactamente
    if (isVerifiedProcess(pid, expectedStartTicks, expectedBinary)) {
        ::kill(static_cast<pid_t>(pid), SIGKILL);
        QElapsedTimer killTimer;
        killTimer.start();
        while (killTimer.elapsed() < 2000) {
            if (!isVerifiedProcess(pid, expectedStartTicks, expectedBinary))
                return true;
            QThread::msleep(50);
        }
    }

    if (errorOut)
        *errorOut = QStringLiteral("El proceso PID %1 no terminó tras SIGTERM/SIGKILL").arg(pid);
    return false;
#else
    Q_UNUSED(timeoutMs);
    if (errorOut)
        *errorOut = QStringLiteral("Detención por PID solo implementada en sistemas POSIX/Linux");
    return false;
#endif
}

} // namespace RepLauncher
