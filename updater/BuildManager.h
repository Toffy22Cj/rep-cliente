#ifndef REP_UPDATER_BUILDMANAGER_H
#define REP_UPDATER_BUILDMANAGER_H

#include "ChangeAnalyzer.h"
#include "LogManager.h"
#include "UpdateConfig.h"

#include <QList>
#include <QMutex>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <atomic>

namespace RepUpdater {

struct ArtifactInfo
{
    QString component;  // "rep-server", "appRep", "rep-launcher", "rep-updater"
    QString stagedPath; // Ruta absoluta dentro de staging/transaction-XXX/artifacts/
    QString sha256;
    qint64 sizeBytes = 0;
};

struct BuildRequest
{
    QString transactionId;
    QString transactionDir;           // p. ej. /opt/rep/staging/transaction-001
    QString backendSourceDir;         // Copia inmutable del commit backend
    QString clientSourceDir;          // Copia inmutable del commit cliente
    QString persistentCargoTargetDir; // Opcional: caché incremental fuera de producción
    QString persistentCmakeBuildDir;  // Opcional: caché incremental CMake fuera de producción

    ChangeImpact impact;
    UpdateConfig config;

    bool runBackendTests = true;
    bool runClientTests = true;
    bool cargoOffline = false;
    bool cargoLocked = true;
    quint64 minFreeDiskMb = 512;
    int commandTimeoutMs = 1800000; // 30 min máx. para equipos modestos (Celeron N4500)

    // Sobrescribibles en pruebas automatizadas
    QString cargoBin = QStringLiteral("cargo");
    QString cmakeBin = QStringLiteral("cmake");
    QString ctestBin = QStringLiteral("ctest");
};

struct BuildResult
{
    bool ok = false;
    bool cancelled = false;
    bool insufficientDisk = false;
    bool missingDependency = false;

    QList<ArtifactInfo> artifacts;
    QString stagedStaticDir;
    QStringList builtComponents;
    QStringList skippedComponents;
    QString buildLogDir;
    QString errorMessage;
};

/**
 * Compila únicamente los componentes afectados de forma aislada en staging/,
 * con soporte incremental, control de concurrencia (max_jobs), validación de
 * espacio libre, verificación de dependencias dinámicas (ldd), hashes SHA-256
 * y cancelación segura.
 */
class BuildManager
{
public:
    explicit BuildManager(RepLauncher::LogManager *logger = nullptr);

    BuildResult build(const BuildRequest &req);

    /** Solicita cancelación segura de la compilación en curso. */
    void cancel();
    bool isCancelled() const { return m_cancelled.load(); }
    void resetCancel() { m_cancelled.store(false); }

    static QString computeFileSha256(const QString &filePath, QString *errorOut = nullptr);
    static bool checkDynamicLibraries(const QString &binaryPath, QString *missingOut = nullptr);
    static bool hasEnoughDiskSpace(const QString &path, quint64 minMb, quint64 *availableMbOut = nullptr);

private:
    struct ExecOutcome
    {
        bool started = false;
        bool cancelled = false;
        bool timedOut = false;
        int exitCode = -1;
        QString errorSummary;
    };

    ExecOutcome runCommand(const QString &program,
                           const QStringList &args,
                           const QString &workingDir,
                           const QProcessEnvironment &env,
                           const QString &logStream,
                           int timeoutMs);

    bool buildBackend(const BuildRequest &req, const QString &artifactsBinDir,
                      const QString &artifactsShareDir, BuildResult &res);
    bool buildClientTargets(const BuildRequest &req, const QStringList &targets,
                            const QString &artifactsBinDir, BuildResult &res);
    bool stageExecutableArtifact(const QString &srcBinary, const QString &componentName,
                                 const QString &artifactsBinDir, BuildResult &res);

    static bool copyDirectoryRecursive(const QString &srcDir, const QString &dstDir, QString *errorOut);

    RepLauncher::LogManager *m_logger = nullptr;
    RepLauncher::LogManager m_txLogger;
    std::atomic<bool> m_cancelled{false};
    QMutex m_procMutex;
    QProcess *m_activeProcess = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_BUILDMANAGER_H
