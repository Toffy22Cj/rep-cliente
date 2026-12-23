#include "BuildManager.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QStandardPaths>
#include <QStorageInfo>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace RepUpdater {

namespace {

bool isCommandAvailable(const QString &program)
{
    if (program.trimmed().isEmpty())
        return false;
    if (QDir::isAbsolutePath(program)) {
        const QFileInfo fi(program);
        return fi.exists() && fi.isFile() && fi.isExecutable();
    }
    return !QStandardPaths::findExecutable(program).isEmpty();
}

void setExecutableMode(const QString &path)
{
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(path).constData(), 0755);
#else
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                                    QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                                    QFileDevice::ReadOther | QFileDevice::ExeOther);
#endif
}

} // namespace

BuildManager::BuildManager(RepLauncher::LogManager *logger)
    : m_logger(logger)
{
}

void BuildManager::cancel()
{
    m_cancelled.store(true);
    QMutexLocker locker(&m_procMutex);
    if (m_activeProcess && m_activeProcess->state() != QProcess::NotRunning)
        m_activeProcess->terminate();
}

QString BuildManager::computeFileSha256(const QString &filePath, QString *errorOut)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo abrir %1 para calcular SHA-256: %2").arg(filePath, f.errorString());
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) {
        if (errorOut)
            *errorOut = QStringLiteral("Error leyendo %1 para calcular SHA-256").arg(filePath);
        return {};
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool BuildManager::checkDynamicLibraries(const QString &binaryPath, QString *missingOut)
{
    const QString lddPath = QStandardPaths::findExecutable(QStringLiteral("ldd"));
    if (lddPath.isEmpty())
        return true;

    QProcess p;
    p.start(lddPath, {binaryPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(10000)) {
        if (missingOut)
            *missingOut = QStringLiteral("No se pudo ejecutar o expiró ldd sobre %1").arg(binaryPath);
        return false;
    }

    // Binarios estáticos o scripts devuelven "not a dynamic executable": válido
    const QString out = QString::fromUtf8(p.readAllStandardOutput()) + QString::fromUtf8(p.readAllStandardError());
    QStringList missing;
    for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        if (line.contains(QLatin1String("not found"), Qt::CaseInsensitive))
            missing.append(line.trimmed());
    }
    if (!missing.isEmpty()) {
        if (missingOut)
            *missingOut = missing.join(QStringLiteral("; "));
        return false;
    }
    return true;
}

bool BuildManager::hasEnoughDiskSpace(const QString &path, quint64 minMb, quint64 *availableMbOut)
{
    QString checkPath = path;
    while (!checkPath.isEmpty() && !QFileInfo::exists(checkPath)) {
        const QString parent = QFileInfo(checkPath).absolutePath();
        if (parent == checkPath)
            break;
        checkPath = parent;
    }

    const QStorageInfo storage(checkPath);
    if (!storage.isValid()) {
        if (availableMbOut)
            *availableMbOut = 0;
        return false;
    }
    const quint64 availMb = storage.bytesAvailable() > 0
                                ? static_cast<quint64>(storage.bytesAvailable()) / (1024ULL * 1024ULL)
                                : 0ULL;
    if (availableMbOut)
        *availableMbOut = availMb;
    return availMb >= minMb;
}

bool BuildManager::copyDirectoryRecursive(const QString &srcDir, const QString &dstDir, QString *errorOut)
{
    QDir src(srcDir);
    if (!src.exists()) {
        if (errorOut)
            *errorOut = QStringLiteral("Directorio fuente inexistente: %1").arg(srcDir);
        return false;
    }
    QDir dst(dstDir);
    if (dst.exists() && !dst.removeRecursively()) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo limpiar destino: %1").arg(dstDir);
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear destino: %1").arg(dstDir);
        return false;
    }

    const QFileInfoList entries = src.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries);
    for (const QFileInfo &entry : entries) {
        const QString targetPath = QDir(dstDir).filePath(entry.fileName());
        if (entry.isDir()) {
            if (!copyDirectoryRecursive(entry.absoluteFilePath(), targetPath, errorOut))
                return false;
        } else {
            if (!QFile::copy(entry.absoluteFilePath(), targetPath)) {
                if (errorOut)
                    *errorOut = QStringLiteral("Error copiando %1 a %2").arg(entry.absoluteFilePath(), targetPath);
                return false;
            }
        }
    }
    return true;
}

BuildManager::ExecOutcome BuildManager::runCommand(const QString &program,
                                                   const QStringList &args,
                                                   const QString &workingDir,
                                                   const QProcessEnvironment &env,
                                                   const QString &logStream,
                                                   int timeoutMs)
{
    ExecOutcome out;
    if (m_cancelled.load()) {
        out.cancelled = true;
        out.errorSummary = QStringLiteral("Compilación cancelada antes de iniciar %1").arg(program);
        return out;
    }

    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    proc.setProcessEnvironment(env);
    if (!workingDir.isEmpty())
        proc.setWorkingDirectory(workingDir);
    proc.setProcessChannelMode(QProcess::MergedChannels);

    {
        QMutexLocker locker(&m_procMutex);
        m_activeProcess = &proc;
    }

    proc.start();
    if (!proc.waitForStarted(5000)) {
        QMutexLocker locker(&m_procMutex);
        m_activeProcess = nullptr;
        out.started = false;
        out.errorSummary = QStringLiteral("No se pudo iniciar '%1': %2").arg(program, proc.errorString());
        return out;
    }
    out.started = true;

    QString lastLines;
    QElapsedTimer timer;
    timer.start();

    while (proc.state() != QProcess::NotRunning) {
        if (proc.waitForReadyRead(100)) {
            const QByteArray chunk = proc.readAll();
            if (!chunk.isEmpty()) {
                m_txLogger.appendProcessOutput(logStream, chunk);
                lastLines = QString::fromUtf8(chunk).right(600).trimmed();
            }
        }
        if (m_cancelled.load()) {
            out.cancelled = true;
            proc.terminate();
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(1500);
            }
            break;
        }
        if (timer.elapsed() > timeoutMs) {
            out.timedOut = true;
            proc.terminate();
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(1500);
            }
            break;
        }
    }

    const QByteArray tail = proc.readAll();
    if (!tail.isEmpty()) {
        m_txLogger.appendProcessOutput(logStream, tail);
        lastLines = QString::fromUtf8(tail).right(600).trimmed();
    }

    {
        QMutexLocker locker(&m_procMutex);
        m_activeProcess = nullptr;
    }

    out.exitCode = proc.exitCode();
    if (out.cancelled)
        out.errorSummary = QStringLiteral("Operación cancelada durante %1").arg(program);
    else if (out.timedOut)
        out.errorSummary = QStringLiteral("Timeout (%1 ms) ejecutando %2").arg(timeoutMs).arg(program);
    else if (out.exitCode != 0)
        out.errorSummary = QStringLiteral("%1 falló con código %2: %3").arg(program).arg(out.exitCode).arg(lastLines);

    return out;
}

bool BuildManager::stageExecutableArtifact(const QString &srcBinary,
                                           const QString &componentName,
                                           const QString &artifactsBinDir,
                                           BuildResult &res)
{
    const QFileInfo fi(srcBinary);
    if (!fi.exists() || !fi.isFile()) {
        res.errorMessage = QStringLiteral("Artefacto compilado no encontrado para %1: %2").arg(componentName, srcBinary);
        return false;
    }

    QString missingLibs;
    if (!checkDynamicLibraries(fi.absoluteFilePath(), &missingLibs)) {
        res.missingDependency = true;
        res.errorMessage = QStringLiteral("Artefacto %1 tiene librerías dinámicas faltantes: %2").arg(componentName, missingLibs);
        return false;
    }

    const QString dstPath = QDir(artifactsBinDir).filePath(componentName);
    QFile::remove(dstPath);
    if (!QFile::copy(fi.absoluteFilePath(), dstPath)) {
        res.errorMessage = QStringLiteral("No se pudo copiar artefacto %1 a staging: %2").arg(componentName, dstPath);
        return false;
    }
    setExecutableMode(dstPath);

    QString hashErr;
    const QString sha = computeFileSha256(dstPath, &hashErr);
    if (sha.isEmpty()) {
        res.errorMessage = hashErr;
        return false;
    }

    ArtifactInfo info;
    info.component = componentName;
    info.stagedPath = dstPath;
    info.sha256 = sha;
    info.sizeBytes = QFileInfo(dstPath).size();
    res.artifacts.append(info);
    res.builtComponents.append(componentName);
    return true;
}

bool BuildManager::buildBackend(const BuildRequest &req,
                                const QString &artifactsBinDir,
                                const QString &artifactsShareDir,
                                BuildResult &res)
{
    if (!isCommandAvailable(req.cargoBin)) {
        res.missingDependency = true;
        res.errorMessage = QStringLiteral("Herramienta Cargo no encontrada: %1").arg(req.cargoBin);
        return false;
    }

    const QString manifest = QDir(req.backendSourceDir).filePath(QStringLiteral("Cargo.toml"));
    if (!QFileInfo::exists(manifest)) {
        res.errorMessage = QStringLiteral("No se encontró Cargo.toml en %1").arg(req.backendSourceDir);
        return false;
    }

    const QString targetDir = !req.persistentCargoTargetDir.isEmpty()
                                  ? req.persistentCargoTargetDir
                                  : QDir(req.transactionDir).filePath(QStringLiteral("build-backend"));
    QDir().mkpath(targetDir);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("CARGO_TARGET_DIR"), targetDir);

    QStringList buildArgs = {
        QStringLiteral("build"),
        QStringLiteral("--release"),
        QStringLiteral("--jobs"),
        QString::number(qBound(1, req.config.maxJobs, 16)),
        QStringLiteral("--manifest-path"),
        manifest,
    };
    if (req.cargoLocked)
        buildArgs.append(QStringLiteral("--locked"));
    if (req.cargoOffline)
        buildArgs.append(QStringLiteral("--offline"));

    const ExecOutcome buildOut = runCommand(req.cargoBin, buildArgs, req.backendSourceDir, env,
                                            QStringLiteral("build-backend"), req.commandTimeoutMs);
    if (!buildOut.started || buildOut.cancelled || buildOut.timedOut || buildOut.exitCode != 0) {
        res.cancelled = buildOut.cancelled;
        res.errorMessage = buildOut.errorSummary;
        return false;
    }

    if (req.runBackendTests) {
        QStringList testArgs = {
            QStringLiteral("test"),
            QStringLiteral("--jobs"),
            QString::number(qBound(1, req.config.maxJobs, 16)),
            QStringLiteral("--manifest-path"),
            manifest,
        };
        if (req.cargoOffline)
            testArgs.append(QStringLiteral("--offline"));

        const ExecOutcome testOut = runCommand(req.cargoBin, testArgs, req.backendSourceDir, env,
                                               QStringLiteral("test-backend"), req.commandTimeoutMs);
        if (!testOut.started || testOut.cancelled || testOut.timedOut || testOut.exitCode != 0) {
            res.cancelled = testOut.cancelled;
            res.errorMessage = QStringLiteral("Pruebas del backend fallaron: %1").arg(testOut.errorSummary);
            return false;
        }
    }

    const QString builtBin = QDir(targetDir).filePath(QStringLiteral("release/rep-server"));
    if (!stageExecutableArtifact(builtBin, QStringLiteral("rep-server"), artifactsBinDir, res))
        return false;

    const QString staticSrc = QDir(req.backendSourceDir).filePath(QStringLiteral("static"));
    if (QFileInfo::exists(QDir(staticSrc).filePath(QStringLiteral("admin/index.html")))) {
        const QString staticDst = QDir(artifactsShareDir).filePath(QStringLiteral("rep-server/static"));
        QString copyErr;
        if (!copyDirectoryRecursive(staticSrc, staticDst, &copyErr)) {
            res.errorMessage = copyErr;
            return false;
        }
        res.stagedStaticDir = staticDst;
    }

    return true;
}

bool BuildManager::buildClientTargets(const BuildRequest &req,
                                      const QStringList &targets,
                                      const QString &artifactsBinDir,
                                      BuildResult &res)
{
    if (!isCommandAvailable(req.cmakeBin)) {
        res.missingDependency = true;
        res.errorMessage = QStringLiteral("Herramienta CMake no encontrada: %1").arg(req.cmakeBin);
        return false;
    }

    const QString cmakeLists = QDir(req.clientSourceDir).filePath(QStringLiteral("CMakeLists.txt"));
    if (!QFileInfo::exists(cmakeLists)) {
        res.errorMessage = QStringLiteral("No se encontró CMakeLists.txt en %1").arg(req.clientSourceDir);
        return false;
    }

    const QString buildDir = !req.persistentCmakeBuildDir.isEmpty()
                                 ? req.persistentCmakeBuildDir
                                 : QDir(req.transactionDir).filePath(QStringLiteral("build-desktop"));
    // Si un buildDir persistente apunta a otro directorio fuente en CMakeCache.txt,
    // CMake fallaría con "source does not match": invalidar caché de forma segura.
    const QString cacheFile = QDir(buildDir).filePath(QStringLiteral("CMakeCache.txt"));
    if (QFileInfo::exists(cacheFile)) {
        QFile cf(cacheFile);
        if (cf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QString content = QString::fromUtf8(cf.readAll());
            const QString expectedLine = QStringLiteral("CMAKE_HOME_DIRECTORY:INTERNAL=%1")
                                             .arg(QDir::cleanPath(req.clientSourceDir));
            if (!content.contains(expectedLine)) {
                QDir(buildDir).removeRecursively();
            }
        }
    }
    QDir().mkpath(buildDir);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));

    const QStringList cfgArgs = {
        QStringLiteral("-S"), req.clientSourceDir,
        QStringLiteral("-B"), buildDir,
        QStringLiteral("-DCMAKE_BUILD_TYPE=Release"),
        QStringLiteral("-DREP_BUILD_LAUNCHER=ON"),
        QStringLiteral("-DREP_BUILD_UPDATER=ON"),
        QStringLiteral("-DREP_BUILD_TESTS=%1").arg(req.runClientTests ? QStringLiteral("ON") : QStringLiteral("OFF")),
    };

    const ExecOutcome cfgOut = runCommand(req.cmakeBin, cfgArgs, req.clientSourceDir, env,
                                          QStringLiteral("build-desktop"), req.commandTimeoutMs);
    if (!cfgOut.started || cfgOut.cancelled || cfgOut.timedOut || cfgOut.exitCode != 0) {
        res.cancelled = cfgOut.cancelled;
        res.errorMessage = QStringLiteral("Error configurando CMake: %1").arg(cfgOut.errorSummary);
        return false;
    }

    QStringList buildArgs = {
        QStringLiteral("--build"), buildDir,
        QStringLiteral("--parallel"), QString::number(qBound(1, req.config.maxJobs, 16)),
    };
    if (!req.runClientTests) {
        buildArgs.append(QStringLiteral("--target"));
        buildArgs.append(targets);
    }

    const ExecOutcome bldOut = runCommand(req.cmakeBin, buildArgs, req.clientSourceDir, env,
                                          QStringLiteral("build-desktop"), req.commandTimeoutMs);
    if (!bldOut.started || bldOut.cancelled || bldOut.timedOut || bldOut.exitCode != 0) {
        res.cancelled = bldOut.cancelled;
        res.errorMessage = QStringLiteral("Error compilando targets Qt/C++: %1").arg(bldOut.errorSummary);
        return false;
    }

    if (req.runClientTests) {
        if (!isCommandAvailable(req.ctestBin)) {
            res.missingDependency = true;
            res.errorMessage = QStringLiteral("Herramienta CTest no encontrada: %1").arg(req.ctestBin);
            return false;
        }
        const ExecOutcome testOut = runCommand(
            req.ctestBin,
            {QStringLiteral("--test-dir"), buildDir, QStringLiteral("--output-on-failure")},
            buildDir, env, QStringLiteral("test-desktop"), req.commandTimeoutMs);
        if (!testOut.started || testOut.cancelled || testOut.timedOut || testOut.exitCode != 0) {
            res.cancelled = testOut.cancelled;
            res.errorMessage = QStringLiteral("Pruebas CTest fallaron: %1").arg(testOut.errorSummary);
            return false;
        }
    }

    for (const QString &t : targets) {
        const QString builtPath = QDir(buildDir).filePath(t);
        if (!stageExecutableArtifact(builtPath, t, artifactsBinDir, res))
            return false;
    }

    return true;
}

BuildResult BuildManager::build(const BuildRequest &req)
{
    BuildResult res;
    resetCancel();

    if (!UpdateConfig::isSafeAbsolutePath(req.transactionDir)) {
        res.errorMessage = QStringLiteral("Directorio de staging inseguro o no absoluto: %1").arg(req.transactionDir);
        return res;
    }

    // 1. Verificar espacio libre en disco antes de compilar (Sección 13)
    quint64 availMb = 0;
    if (!hasEnoughDiskSpace(req.transactionDir, req.minFreeDiskMb, &availMb)) {
        res.insufficientDisk = true;
        res.errorMessage = QStringLiteral("Espacio en disco insuficiente para compilar en %1 (disponible=%2 MB, mínimo=%3 MB)")
                               .arg(req.transactionDir)
                               .arg(availMb)
                               .arg(req.minFreeDiskMb);
        return res;
    }

    const QString logsDir = QDir(req.transactionDir).filePath(QStringLiteral("logs"));
    const QString artifactsBinDir = QDir(req.transactionDir).filePath(QStringLiteral("artifacts/bin"));
    const QString artifactsShareDir = QDir(req.transactionDir).filePath(QStringLiteral("artifacts/share"));
    QDir().mkpath(logsDir);
    QDir().mkpath(artifactsBinDir);
    QDir().mkpath(artifactsShareDir);
    res.buildLogDir = logsDir;
    m_txLogger.configure(logsDir, req.config.maxLogBytes, req.config.logRetention);

    // 2. Determinar exactamente qué componentes requieren compilación (móvil nunca se compila automáticamente)
    const bool doBackend = req.impact.rebuildBackend && req.config.buildBackend;
    QStringList cmakeTargets;
    if (req.impact.rebuildDesktopClient && req.config.buildDesktop)
        cmakeTargets.append(QStringLiteral("appRep"));
    if (req.impact.selfUpdateLauncher && req.config.buildLauncher)
        cmakeTargets.append(QStringLiteral("rep-launcher"));
    if (req.impact.selfUpdateUpdater && req.config.buildUpdater)
        cmakeTargets.append(QStringLiteral("rep-updater"));

    if (req.impact.mobileChanged)
        res.skippedComponents.append(QStringLiteral("mobile(manual)"));
    if (!doBackend)
        res.skippedComponents.append(QStringLiteral("rep-server"));
    if (!cmakeTargets.contains(QStringLiteral("appRep")))
        res.skippedComponents.append(QStringLiteral("appRep"));

    if (!doBackend && cmakeTargets.isEmpty()) {
        res.ok = true;
        if (m_logger)
            m_logger->info(QStringLiteral("BuildManager"),
                           QStringLiteral("Transacción %1: sin componentes por compilar").arg(req.transactionId));
        return res;
    }

    if (m_logger) {
        m_logger->info(QStringLiteral("BuildManager"),
                       QStringLiteral("Iniciando compilación aislada tx=%1 (backend=%2, targets_cmake=[%3], max_jobs=%4)")
                           .arg(req.transactionId)
                           .arg(doBackend ? QStringLiteral("sí") : QStringLiteral("no"),
                                cmakeTargets.join(QStringLiteral(",")))
                           .arg(req.config.maxJobs));
    }

    if (doBackend) {
        if (!buildBackend(req, artifactsBinDir, artifactsShareDir, res))
            return res;
    }

    if (!cmakeTargets.isEmpty()) {
        if (!buildClientTargets(req, cmakeTargets, artifactsBinDir, res))
            return res;
    }

    res.ok = true;
    return res;
}

} // namespace RepUpdater
