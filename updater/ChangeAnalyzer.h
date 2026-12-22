#ifndef REP_UPDATER_CHANGEANALYZER_H
#define REP_UPDATER_CHANGEANALYZER_H

#include "GitManager.h"
#include "UpdateConfig.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace RepUpdater {

/**
 * Resultado del análisis de impacto sobre los componentes de REP a partir de los
 * archivos modificados por Git. Determina con precisión qué debe recompilarse y qué
 * queda explícitamente excluido (documentación y aplicación móvil Android).
 */
struct ChangeImpact
{
    bool rebuildBackend = false;
    bool rebuildDesktopClient = false;
    bool selfUpdateLauncher = false;
    bool selfUpdateUpdater = false;
    bool runMigrations = false;
    bool sharedContractChanged = false;
    bool configOrPackagingChanged = false;
    bool mobileChanged = false;
    bool docsOnly = false;

    QStringList backendFiles;
    QStringList desktopFiles;
    QStringList launcherFiles;
    QStringList updaterFiles;
    QStringList migrationFiles;
    QStringList sharedContractFiles;
    QStringList configFiles;
    QStringList ignoredMobileFiles;
    QStringList ignoredDocFiles;
    QStringList ignoredTestFiles;

    bool requiresAnyBuildOrAction() const
    {
        return rebuildBackend || rebuildDesktopClient || selfUpdateLauncher ||
               selfUpdateUpdater || runMigrations;
    }

    QString summary() const;
};

/**
 * Clasifica cambios de Git según la estructura real de REP (backend Rust) y rep-cliente
 * (cliente Qt 6 escritorio, launcher/, updater/, android/ y qml/movil/), soportando tanto
 * topología multi-repo como monorepo.
 */
class ChangeAnalyzer
{
public:
    static ChangeImpact analyze(RepoTopology topology,
                                const QList<GitCheckResult> &repoResults);

    static ChangeImpact analyzeRepoFiles(const QString &repoName,
                                         RepoTopology topology,
                                         const QList<ChangedFile> &files);

private:
    static void classifyPath(const QString &repoName,
                             RepoTopology topology,
                             const QString &rawPath,
                             ChangeImpact &impact);
    static void classifyBackendPath(const QString &relPath, ChangeImpact &impact);
    static void classifyClientPath(const QString &relPath, ChangeImpact &impact);
    static bool isDocumentationPath(const QString &relPath);
    static bool isMobilePath(const QString &relPath);
};

} // namespace RepUpdater

#endif // REP_UPDATER_CHANGEANALYZER_H
