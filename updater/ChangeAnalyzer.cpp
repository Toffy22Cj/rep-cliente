#include "ChangeAnalyzer.h"

#include <QDir>

namespace RepUpdater {

QString ChangeImpact::summary() const
{
    QStringList actions;
    if (rebuildBackend) actions << QStringLiteral("backend");
    if (rebuildDesktopClient) actions << QStringLiteral("desktop");
    if (selfUpdateLauncher) actions << QStringLiteral("launcher(self-update)");
    if (selfUpdateUpdater) actions << QStringLiteral("updater(self-update)");
    if (runMigrations) actions << QStringLiteral("migraciones");
    if (actions.isEmpty()) {
        if (mobileChanged && ignoredDocFiles.isEmpty())
            return QStringLiteral("sin reconstrucción automática (solo cambios móviles)");
        if (docsOnly)
            return QStringLiteral("sin reconstrucción (solo documentación)");
        return QStringLiteral("sin reconstrucción requerida");
    }
    return QStringLiteral("acciones requeridas: ") + actions.join(QStringLiteral(", "));
}

bool ChangeAnalyzer::isDocumentationPath(const QString &relPath)
{
    const QString p = relPath.trimmed();
    if (p.startsWith(QStringLiteral("docs/"), Qt::CaseInsensitive) ||
        p.startsWith(QStringLiteral("doc/"), Qt::CaseInsensitive)) {
        return true;
    }
    if (p.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive) ||
        p == QLatin1String("LICENSE") ||
        p == QLatin1String(".gitignore")) {
        return true;
    }
    return false;
}

bool ChangeAnalyzer::isMobilePath(const QString &relPath)
{
    const QString p = relPath.trimmed();
    return p.startsWith(QStringLiteral("android/")) ||
           p.startsWith(QStringLiteral("qml/movil/")) ||
           p.startsWith(QStringLiteral("mobile/")) ||
           p.startsWith(QStringLiteral("movil/")) ||
           p == QLatin1String("docs/ANDROID.md");
}

void ChangeAnalyzer::classifyBackendPath(const QString &relPath, ChangeImpact &impact)
{
    if (relPath == QLatin1String("CMakeLists.txt")) {
        // El CMake raíz controla appRep, rep-launcher y rep-updater (evaluar ANTES de docs)
        impact.rebuildDesktopClient = true;
        impact.selfUpdateLauncher = true;
        impact.selfUpdateUpdater = true;
        impact.desktopFiles.append(relPath);
        impact.launcherFiles.append(relPath);
        impact.updaterFiles.append(relPath);
        return;
    }
    if (isDocumentationPath(relPath)) {
        impact.ignoredDocFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("tests/"))) {
        impact.ignoredTestFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("migrations/"))) {
        impact.runMigrations = true;
        impact.rebuildBackend = true; // migrations/sqlite/0001_init.sql se incrusta en tiempo de compilación
        impact.migrationFiles.append(relPath);
        impact.backendFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("src/")) ||
        relPath.startsWith(QStringLiteral("static/")) ||
        relPath == QLatin1String("Cargo.toml") ||
        relPath == QLatin1String("Cargo.lock") ||
        relPath == QLatin1String("build.rs")) {
        impact.rebuildBackend = true;
        impact.backendFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("empaquetado/")) || relPath.endsWith(QStringLiteral(".service"))) {
        impact.configOrPackagingChanged = true;
        impact.configFiles.append(relPath);
        return;
    }

    // Por seguridad conservadora, archivos no clasificados en backend disparan reconstrucción del backend
    impact.rebuildBackend = true;
    impact.backendFiles.append(relPath);
}

void ChangeAnalyzer::classifyClientPath(const QString &relPath, ChangeImpact &impact)
{
    // Regla obligatoria: la aplicación móvil nunca dispara compilaciones automáticas de escritorio/backend
    if (isMobilePath(relPath)) {
        impact.mobileChanged = true;
        impact.ignoredMobileFiles.append(relPath);
        return;
    }
    if (relPath == QLatin1String("CMakeLists.txt")) {
        // El CMake raíz controla appRep, rep-launcher y rep-updater (evaluar ANTES de docs)
        impact.rebuildDesktopClient = true;
        impact.selfUpdateLauncher = true;
        impact.selfUpdateUpdater = true;
        impact.desktopFiles.append(relPath);
        impact.launcherFiles.append(relPath);
        impact.updaterFiles.append(relPath);
        return;
    }
    if (isDocumentationPath(relPath)) {
        impact.ignoredDocFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("tests/"))) {
        impact.ignoredTestFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("updater/"))) {
        impact.selfUpdateUpdater = true;
        impact.updaterFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("launcher/"))) {
        impact.selfUpdateLauncher = true;
        impact.launcherFiles.append(relPath);
        // repupdatercore reutiliza módulos compartidos de replaunchercore (ConfigManager, LogManager, SqliteBackupManager, BackendMonitor)
        if (relPath.contains(QLatin1String("SqliteBackupManager")) ||
            relPath.contains(QLatin1String("LogManager")) ||
            relPath.contains(QLatin1String("BackendMonitor")) ||
            relPath.contains(QLatin1String("ConfigManager"))) {
            impact.selfUpdateUpdater = true;
        }
        return;
    }
    if (relPath.startsWith(QStringLiteral("api/")) ||
        relPath.startsWith(QStringLiteral("core/")) ||
        relPath.startsWith(QStringLiteral("models/")) ||
        relPath.startsWith(QStringLiteral("viewmodels/")) ||
        relPath.startsWith(QStringLiteral("qml/")) ||
        relPath == QLatin1String("main.cpp")) {
        impact.rebuildDesktopClient = true;
        impact.desktopFiles.append(relPath);
        return;
    }
    if (relPath.startsWith(QStringLiteral("empaquetado/"))) {
        impact.configOrPackagingChanged = true;
        impact.configFiles.append(relPath);
        return;
    }

    // Conservador para código fuente no categorizado dentro del cliente
    impact.rebuildDesktopClient = true;
    impact.desktopFiles.append(relPath);
}

void ChangeAnalyzer::classifyPath(const QString &repoName,
                                  RepoTopology topology,
                                  const QString &rawPath,
                                  ChangeImpact &impact)
{
    QString path = QDir::cleanPath(rawPath.trimmed());
    while (path.startsWith(QLatin1String("./")))
        path.remove(0, 2);
    if (path.isEmpty())
        return;

    // Contratos compartidos: reconstruyen tanto backend como cliente de escritorio
    if (path.startsWith(QStringLiteral("shared/")) ||
        path.startsWith(QStringLiteral("contracts/")) ||
        path.startsWith(QStringLiteral("contratos/"))) {
        impact.sharedContractChanged = true;
        impact.rebuildBackend = true;
        impact.rebuildDesktopClient = true;
        impact.sharedContractFiles.append(path);
        return;
    }

    if (topology == RepoTopology::Monorepo || repoName == QLatin1String("monorepo")) {
        if (isMobilePath(path)) {
            impact.mobileChanged = true;
            impact.ignoredMobileFiles.append(path);
            return;
        }
        if (path.startsWith(QStringLiteral("backend/"))) {
            classifyBackendPath(path.mid(8), impact);
            return;
        }
        if (path.startsWith(QStringLiteral("cliente/"))) {
            classifyClientPath(path.mid(8), impact);
            return;
        }
        if (path.startsWith(QStringLiteral("launcher/"))) {
            classifyClientPath(path, impact);
            return;
        }
        if (path.startsWith(QStringLiteral("updater/"))) {
            classifyClientPath(path, impact);
            return;
        }
        if (path.startsWith(QStringLiteral("migrations/"))) {
            classifyBackendPath(path, impact);
            return;
        }
        if (isDocumentationPath(path)) {
            impact.ignoredDocFiles.append(path);
            return;
        }
        if (path.startsWith(QStringLiteral("config/")) || path.startsWith(QStringLiteral("empaquetado/"))) {
            impact.configOrPackagingChanged = true;
            impact.configFiles.append(path);
            return;
        }
        // Raíz compartida desconocida en monorepo -> conservador
        impact.rebuildBackend = true;
        impact.rebuildDesktopClient = true;
        impact.sharedContractFiles.append(path);
        return;
    }

    // Topología MultiRepo: "backend" (REP) vs "cliente" (rep-cliente)
    if (repoName == QLatin1String("backend"))
        classifyBackendPath(path, impact);
    else
        classifyClientPath(path, impact);
}

ChangeImpact ChangeAnalyzer::analyzeRepoFiles(const QString &repoName,
                                              RepoTopology topology,
                                              const QList<ChangedFile> &files)
{
    ChangeImpact impact;
    for (const ChangedFile &cf : files) {
        classifyPath(repoName, topology, cf.path, impact);
        if (!cf.oldPath.isEmpty())
            classifyPath(repoName, topology, cf.oldPath, impact);
    }

    impact.docsOnly = !impact.requiresAnyBuildOrAction() &&
                      !impact.mobileChanged &&
                      !impact.configOrPackagingChanged &&
                      !impact.ignoredDocFiles.isEmpty();
    return impact;
}

ChangeImpact ChangeAnalyzer::analyze(RepoTopology topology,
                                     const QList<GitCheckResult> &repoResults)
{
    ChangeImpact combined;
    for (const GitCheckResult &r : repoResults) {
        if (r.status != GitStatus::UpdateAvailable)
            continue;
        for (const ChangedFile &cf : r.changedFiles) {
            classifyPath(r.repoName, topology, cf.path, combined);
            if (!cf.oldPath.isEmpty())
                classifyPath(r.repoName, topology, cf.oldPath, combined);
        }
    }

    combined.docsOnly = !combined.requiresAnyBuildOrAction() &&
                        !combined.mobileChanged &&
                        !combined.configOrPackagingChanged &&
                        !combined.ignoredDocFiles.isEmpty();
    return combined;
}

} // namespace RepUpdater
