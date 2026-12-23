#include "SelfUpdateManager.h"
#include "BuildManager.h"
#include "ProcessManager.h"
#include "UpdateConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepUpdater {

namespace {

void fsyncPath(const QString &path, bool isDir)
{
#ifdef Q_OS_UNIX
    const int fd = ::open(QFile::encodeName(path).constData(), isDir ? (O_RDONLY | O_DIRECTORY) : O_RDONLY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#else
    Q_UNUSED(path);
    Q_UNUSED(isDir);
#endif
}

} // namespace

SelfUpdateManager::SelfUpdateManager(RepLauncher::LogManager *logger)
    : m_logger(logger)
{
}

bool SelfUpdateManager::runSmokeCommand(const QString &binaryPath,
                                        const QStringList &args,
                                        int timeoutMs,
                                        QString *errorOut)
{
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    p.setProcessEnvironment(env);
    p.start(binaryPath, args);
    if (!p.waitForStarted(3000)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar %1 para verificación: %2").arg(binaryPath, p.errorString());
        return false;
    }
    if (!p.waitForFinished(qMax(1000, timeoutMs))) {
        p.terminate();
        if (!p.waitForFinished(1500))
            p.kill();
        if (errorOut)
            *errorOut = QStringLiteral("Timeout verificando %1").arg(binaryPath);
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Verificación de %1 falló (código=%2): %3")
                            .arg(binaryPath)
                            .arg(p.exitCode())
                            .arg(QString::fromUtf8(p.readAllStandardError()).trimmed());
        }
        return false;
    }
    return true;
}

bool SelfUpdateManager::atomicReplaceExecutable(const QString &srcPath,
                                                const QString &dstPath,
                                                QString *errorOut)
{
    const QFileInfo dstInfo(dstPath);
    if (!QDir().mkpath(dstInfo.absolutePath())) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear directorio destino: %1").arg(dstInfo.absolutePath());
        return false;
    }

    const QString tmpPath = QDir(dstInfo.absolutePath()).filePath(
        QStringLiteral(".%1.new.%2").arg(dstInfo.fileName()).arg(QCoreApplication::applicationPid()));
    QFile::remove(tmpPath);
    if (!QFile::copy(srcPath, tmpPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("Error copiando candidato a archivo temporal: %1").arg(tmpPath);
        return false;
    }

#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(tmpPath).constData(), 0755);
    fsyncPath(tmpPath, false);
    if (::rename(QFile::encodeName(tmpPath).constData(), QFile::encodeName(dstPath).constData()) != 0) {
        QFile::remove(tmpPath);
        if (errorOut)
            *errorOut = QStringLiteral("Error reemplazando ejecutable atómicamente: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    ::chmod(QFile::encodeName(dstPath).constData(), 0755);
    fsyncPath(dstInfo.absolutePath(), true);
#else
    QFile::remove(dstPath);
    if (!QFile::rename(tmpPath, dstPath)) {
        QFile::remove(tmpPath);
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo renombrar ejecutable destino");
        return false;
    }
#endif
    return true;
}

bool SelfUpdateManager::restorePreviousBinary(const QString &targetBinaryPath, QString *errorOut) const
{
    const QString prevPath = targetBinaryPath + QStringLiteral(".prev");
    if (!QFileInfo::exists(prevPath)) {
        if (errorOut)
            *errorOut = QStringLiteral("No existe respaldo .prev para restaurar: %1").arg(prevPath);
        return false;
    }
    return atomicReplaceExecutable(prevPath, targetBinaryPath, errorOut);
}

SelfUpdateResult SelfUpdateManager::applySelfUpdate(const SelfUpdateRequest &req) const
{
    SelfUpdateResult res;

    if (!UpdateConfig::isSafeAbsolutePath(req.candidateBinaryPath) ||
        !UpdateConfig::isSafeAbsolutePath(req.targetBinaryPath)) {
        res.errorMessage = QStringLiteral("Rutas de self-update inválidas o no absolutas");
        return res;
    }

    // 1. Validar candidato ANTES de tocar el ejecutable instalado
    const QFileInfo candInfo(req.candidateBinaryPath);
    if (!candInfo.exists() || !candInfo.isFile() || !candInfo.isExecutable()) {
        res.errorMessage = QStringLiteral("Candidato de self-update inexistente o no ejecutable: %1").arg(req.candidateBinaryPath);
        return res;
    }

    QString hashErr;
    const QString actualSha = BuildManager::computeFileSha256(req.candidateBinaryPath, &hashErr);
    if (actualSha.isEmpty()) {
        res.errorMessage = hashErr;
        return res;
    }
    if (!req.expectedSha256.trimmed().isEmpty() &&
        actualSha.compare(req.expectedSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        res.errorMessage = QStringLiteral("SHA-256 del candidato no coincide con el hash esperado");
        return res;
    }
    res.activatedSha256 = actualSha;

    QString missingLibs;
    if (!BuildManager::checkDynamicLibraries(req.candidateBinaryPath, &missingLibs)) {
        res.errorMessage = QStringLiteral("El candidato tiene librerías dinámicas faltantes: %1").arg(missingLibs);
        return res;
    }

    if (!req.preCheckArgs.isEmpty()) {
        QString smokeErr;
        if (!runSmokeCommand(req.candidateBinaryPath, req.preCheckArgs, req.verifyTimeoutMs, &smokeErr)) {
            res.errorMessage = QStringLiteral("Candidato rechazado antes de activar: %1").arg(smokeErr);
            return res;
        }
    }

    // 2. Esperar terminación controlada del proceso objetivo (verificando identidad PID + starttime)
    if (req.runningPid > 1 && req.runningStartTicks > 0) {
        if (RepLauncher::ProcessManager::isVerifiedProcess(req.runningPid, req.runningStartTicks, req.targetBinaryPath)) {
            if (req.requestControlledStop) {
                QString stopErr;
                if (!RepLauncher::ProcessManager::stopVerifiedProcess(
                        req.runningPid, req.runningStartTicks, req.targetBinaryPath,
                        req.waitStopTimeoutMs, &stopErr)) {
                    res.errorMessage = QStringLiteral("No se pudo detener ordenadamente %1 (PID=%2): %3")
                                           .arg(req.componentName)
                                           .arg(req.runningPid)
                                           .arg(stopErr);
                    return res;
                }
            } else {
                res.errorMessage = QStringLiteral("El proceso %1 (PID=%2) sigue en ejecución")
                                       .arg(req.componentName)
                                       .arg(req.runningPid);
                return res;
            }
        }
    }

    // 3. Preservar versión anterior como .prev antes de activar
    const QString prevPath = req.targetBinaryPath + QStringLiteral(".prev");
    const bool hadPrevious = QFileInfo::exists(req.targetBinaryPath);
    if (hadPrevious) {
        QString prevErr;
        if (!atomicReplaceExecutable(req.targetBinaryPath, prevPath, &prevErr)) {
            res.errorMessage = QStringLiteral("No se pudo guardar copia .prev: %1").arg(prevErr);
            return res;
        }
        res.backupPrevPath = prevPath;
    }

    // 4. Reemplazo atómico del ejecutable
    QString swapErr;
    if (!atomicReplaceExecutable(req.candidateBinaryPath, req.targetBinaryPath, &swapErr)) {
        res.errorMessage = swapErr;
        return res;
    }

    // 5. Verificar funcionamiento tras la activación; si falla, restaurar .prev automáticamente
    QString postErr;
    const bool verifyOk = req.postActivateVerifyArgs.isEmpty()
                              ? true
                              : runSmokeCommand(req.targetBinaryPath, req.postActivateVerifyArgs,
                                                req.verifyTimeoutMs, &postErr);
    if (!verifyOk) {
        if (hadPrevious) {
            QString rbErr;
            if (restorePreviousBinary(req.targetBinaryPath, &rbErr)) {
                res.rolledBack = true;
                if (m_logger)
                    m_logger->warn(QStringLiteral("SelfUpdateManager"),
                                   QStringLiteral("Self-update de %1 falló (%2); restaurada versión previa %3")
                                       .arg(req.componentName, postErr, prevPath));
            }
        }
        res.errorMessage = QStringLiteral("Verificación post-activación falló (%1)%2")
                               .arg(postErr, res.rolledBack ? QStringLiteral(" — rollback completado") : QString());
        return res;
    }

    // 6. Reiniciar el ejecutable actualizado si fue solicitado (p. ej. Launcher de escritorio)
    if (req.relaunchDetached) {
        qint64 newPid = 0;
        if (!QProcess::startDetached(req.targetBinaryPath, req.relaunchArgs,
                                     QFileInfo(req.targetBinaryPath).absolutePath(), &newPid)) {
            if (hadPrevious && restorePreviousBinary(req.targetBinaryPath))
                res.rolledBack = true;
            res.errorMessage = QStringLiteral("No se pudo relanzar %1 tras actualizar").arg(req.targetBinaryPath);
            return res;
        }
        res.relaunchedPid = newPid;
    }

    res.ok = true;
    if (m_logger)
        m_logger->info(QStringLiteral("SelfUpdateManager"),
                       QStringLiteral("Self-update de %1 completado (sha256=%2)")
                           .arg(req.componentName, res.activatedSha256.left(16)));
    return res;
}

} // namespace RepUpdater
