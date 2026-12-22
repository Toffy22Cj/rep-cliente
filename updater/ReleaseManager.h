#ifndef REP_UPDATER_RELEASEMANAGER_H
#define REP_UPDATER_RELEASEMANAGER_H

#include "BuildManager.h"
#include "LogManager.h"

#include <QMap>
#include <QString>
#include <QStringList>

namespace RepUpdater {

struct ReleaseManifest
{
    bool valid = false;
    QString releaseId;
    QString transactionId;
    QString createdAtUtc;
    QString previousReleaseId;
    QMap<QString, QString> commits;          // repoName -> commitHash
    QMap<QString, QString> artifactSha256;   // component -> sha256
    bool hasStatic = false;
};

/**
 * Administra versiones inmutables instaladas bajo `<versionsDir>/release-<id>/` y el
 * enlace simbólico atómico `<installRoot>/current -> versions/release-<id>`.
 *
 * Garantías:
 *  - Activación atómica POSIX (`symlink` temporal + `rename` + `fsync`): cero reemplazos parciales.
 *  - Carry-forward de artefactos no modificados desde `current` para actualizaciones independientes.
 *  - Verificación de existencia, permisos, dependencias `ldd` y hash SHA-256 antes de activar.
 *  - Rollback atómico a la versión anterior sin tocar nunca los datos SQLite.
 *  - Limpieza segura que jamás elimina la versión activa ni la versión de rollback.
 */
class ReleaseManager
{
public:
    ReleaseManager(QString versionsDir,
                   QString currentLinkPath,
                   RepLauncher::LogManager *logger = nullptr);

    /** Crea una nueva versión inmutable combinando los artefactos compilados + carry-forward de `current`. */
    bool createRelease(const QString &releaseId,
                       const QString &transactionId,
                       const QMap<QString, QString> &commits,
                       const BuildResult &buildResult,
                       ReleaseManifest *manifestOut = nullptr,
                       QString *errorOut = nullptr) const;

    /** Valida integridad completa (manifiesto, binarios ejecutables, SHA-256 y `ldd`). */
    bool validateRelease(const QString &releaseId, QString *errorOut = nullptr) const;

    /** Activa una versión validada cambiando el enlace simbólico `current` de forma atómica. */
    bool activateRelease(const QString &releaseId, QString *errorOut = nullptr) const;

    /** Revierte atómicamente `current` a `previousReleaseId` (o versión válida anterior). */
    bool rollbackToPrevious(QString *restoredReleaseIdOut = nullptr, QString *errorOut = nullptr) const;

    /** Elimina versiones antiguas conservando `current`, `previous` y hasta `keepPreviousVersions` adicionales. */
    int pruneOldReleases(int keepPreviousVersions, QString *errorOut = nullptr) const;

    QString activeReleaseId() const;
    QString releaseDirPath(const QString &releaseId) const;
    QString currentLinkPath() const { return m_currentLinkPath; }
    QStringList listReleases() const;
    ReleaseManifest readManifest(const QString &releaseId) const;

private:
    static bool isValidReleaseId(const QString &id);
    static bool atomicSymlinkReplace(const QString &linkPath, const QString &targetRelativeOrAbs, QString *errorOut);
    static bool copyDirRecursive(const QString &src, const QString &dst, QString *errorOut);

    QString m_versionsDir;
    QString m_currentLinkPath;
    RepLauncher::LogManager *m_logger = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_RELEASEMANAGER_H
