#include "ReleaseManager.h"
#include "UpdateConfig.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepUpdater {

namespace {

void fsyncDirPath(const QString &dirPath)
{
#ifdef Q_OS_UNIX
    const int fd = ::open(QFile::encodeName(dirPath).constData(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#else
    Q_UNUSED(dirPath);
#endif
}

void setExecPermissions(const QString &path)
{
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(path).constData(), 0755);
#else
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
#endif
}

} // namespace

ReleaseManager::ReleaseManager(QString versionsDir,
                               QString currentLinkPath,
                               RepLauncher::LogManager *logger)
    : m_versionsDir(QDir::cleanPath(std::move(versionsDir)))
    , m_currentLinkPath(QDir::cleanPath(std::move(currentLinkPath)))
    , m_logger(logger)
{
}

bool ReleaseManager::isValidReleaseId(const QString &id)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{1,80}$"));
    return re.match(id).hasMatch() && !id.contains(QStringLiteral(".."));
}

QString ReleaseManager::releaseDirPath(const QString &releaseId) const
{
    return QDir(m_versionsDir).filePath(releaseId);
}

QString ReleaseManager::activeReleaseId() const
{
    const QFileInfo fi(m_currentLinkPath);
    if (!fi.isSymLink())
        return {};
    const QString target = fi.symLinkTarget();
    if (target.isEmpty())
        return {};
    const QString name = QFileInfo(QDir::cleanPath(target)).fileName();
    return isValidReleaseId(name) ? name : QString();
}

QStringList ReleaseManager::listReleases() const
{
    QDir d(m_versionsDir);
    if (!d.exists())
        return {};
    QStringList dirs = d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    QStringList valid;
    for (const QString &name : dirs) {
        if (isValidReleaseId(name) && QFileInfo::exists(d.filePath(name + QStringLiteral("/manifest.json"))))
            valid.append(name);
    }
    return valid;
}

ReleaseManifest ReleaseManager::readManifest(const QString &releaseId) const
{
    ReleaseManifest m;
    if (!isValidReleaseId(releaseId))
        return m;
    QFile f(QDir(releaseDirPath(releaseId)).filePath(QStringLiteral("manifest.json")));
    if (!f.open(QIODevice::ReadOnly))
        return m;
    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    if (obj.isEmpty())
        return m;

    m.releaseId = obj.value(QStringLiteral("releaseId")).toString();
    m.transactionId = obj.value(QStringLiteral("transactionId")).toString();
    m.createdAtUtc = obj.value(QStringLiteral("createdAtUtc")).toString();
    m.previousReleaseId = obj.value(QStringLiteral("previousReleaseId")).toString();
    m.hasStatic = obj.value(QStringLiteral("hasStatic")).toBool();

    const QJsonObject commitsObj = obj.value(QStringLiteral("commits")).toObject();
    for (auto it = commitsObj.begin(); it != commitsObj.end(); ++it)
        m.commits.insert(it.key(), it.value().toString());

    const QJsonObject artObj = obj.value(QStringLiteral("artifacts")).toObject();
    for (auto it = artObj.begin(); it != artObj.end(); ++it)
        m.artifactSha256.insert(it.key(), it.value().toString());

    m.valid = (m.releaseId == releaseId && !m.artifactSha256.isEmpty());
    return m;
}

bool ReleaseManager::copyDirRecursive(const QString &src, const QString &dst, QString *errorOut)
{
    QDir srcDir(src);
    if (!srcDir.exists())
        return false;
    QDir().mkpath(dst);
    const QFileInfoList entries = srcDir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries);
    for (const QFileInfo &e : entries) {
        const QString target = QDir(dst).filePath(e.fileName());
        if (e.isDir()) {
            if (!copyDirRecursive(e.absoluteFilePath(), target, errorOut))
                return false;
        } else {
            QFile::remove(target);
            if (!QFile::copy(e.absoluteFilePath(), target)) {
                if (errorOut)
                    *errorOut = QStringLiteral("Error copiando %1 -> %2").arg(e.absoluteFilePath(), target);
                return false;
            }
        }
    }
    return true;
}

bool ReleaseManager::atomicSymlinkReplace(const QString &linkPath, const QString &targetPath, QString *errorOut)
{
#ifdef Q_OS_UNIX
    const QFileInfo fi(linkPath);
    const QString parentDir = fi.absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear directorio padre del enlace: %1").arg(parentDir);
        return false;
    }

    const QString tmpLink = QDir(parentDir).filePath(
        QStringLiteral(".%1.tmp.%2").arg(fi.fileName()).arg(QCoreApplication::applicationPid()));
    const QByteArray tmpNative = QFile::encodeName(tmpLink);
    const QByteArray linkNative = QFile::encodeName(linkPath);
    const QByteArray targetNative = QFile::encodeName(targetPath);

    ::unlink(tmpNative.constData());
    if (::symlink(targetNative.constData(), tmpNative.constData()) != 0) {
        if (errorOut)
            *errorOut = QStringLiteral("Error creando symlink temporal: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    if (::rename(tmpNative.constData(), linkNative.constData()) != 0) {
        ::unlink(tmpNative.constData());
        if (errorOut)
            *errorOut = QStringLiteral("Error intercambiando symlink atómicamente: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    fsyncDirPath(parentDir);
    return true;
#else
    Q_UNUSED(linkPath);
    Q_UNUSED(targetPath);
    if (errorOut)
        *errorOut = QStringLiteral("Intercambio atómico de symlinks requiere POSIX/Linux");
    return false;
#endif
}

bool ReleaseManager::createRelease(const QString &releaseId,
                                   const QString &transactionId,
                                   const QMap<QString, QString> &commits,
                                   const BuildResult &buildResult,
                                   ReleaseManifest *manifestOut,
                                   QString *errorOut) const
{
    if (!isValidReleaseId(releaseId)) {
        if (errorOut)
            *errorOut = QStringLiteral("Identificador de versión inválido: %1").arg(releaseId);
        return false;
    }
    if (!UpdateConfig::isSafeAbsolutePath(m_versionsDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("versionsDir inseguro: %1").arg(m_versionsDir);
        return false;
    }

    const QString relDir = releaseDirPath(releaseId);
    if (QFileInfo::exists(relDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("La versión '%1' ya existe (las versiones son inmutables)").arg(releaseId);
        return false;
    }

    const QString binDir = QDir(relDir).filePath(QStringLiteral("bin"));
    const QString staticDst = QDir(relDir).filePath(QStringLiteral("share/rep-server/static"));
    if (!QDir().mkpath(binDir)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear directorio de versión: %1").arg(binDir);
        return false;
    }

    auto cleanupOnError = [&relDir]() { QDir(relDir).removeRecursively(); };

    const QString prevId = activeReleaseId();
    const ReleaseManifest prevManifest = prevId.isEmpty() ? ReleaseManifest{} : readManifest(prevId);

    ReleaseManifest manifest;
    manifest.releaseId = releaseId;
    manifest.transactionId = transactionId;
    manifest.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    manifest.previousReleaseId = prevId;
    manifest.commits = prevManifest.commits;
    for (auto it = commits.begin(); it != commits.end(); ++it)
        manifest.commits.insert(it.key(), it.value());

    // 1. Carry-forward de artefactos de la versión activa anterior para componentes no recompilados
    QSet<QString> newComponents;
    for (const ArtifactInfo &a : buildResult.artifacts)
        newComponents.insert(a.component);

    if (prevManifest.valid) {
        const QString prevBinDir = QDir(releaseDirPath(prevId)).filePath(QStringLiteral("bin"));
        for (auto it = prevManifest.artifactSha256.begin(); it != prevManifest.artifactSha256.end(); ++it) {
            if (newComponents.contains(it.key()))
                continue;
            const QString srcBin = QDir(prevBinDir).filePath(it.key());
            const QString dstBin = QDir(binDir).filePath(it.key());
            if (QFileInfo::exists(srcBin)) {
                if (!QFile::copy(srcBin, dstBin)) {
                    cleanupOnError();
                    if (errorOut)
                        *errorOut = QStringLiteral("Error heredando artefacto '%1' desde %2").arg(it.key(), prevId);
                    return false;
                }
                setExecPermissions(dstBin);
                manifest.artifactSha256.insert(it.key(), it.value());
            }
        }
    }

    // 2. Copiar nuevos artefactos compilados y verificar su SHA-256
    for (const ArtifactInfo &a : buildResult.artifacts) {
        const QString dstBin = QDir(binDir).filePath(a.component);
        QFile::remove(dstBin);
        if (!QFile::copy(a.stagedPath, dstBin)) {
            cleanupOnError();
            if (errorOut)
                *errorOut = QStringLiteral("Error copiando artefacto '%1' a %2").arg(a.component, dstBin);
            return false;
        }
        setExecPermissions(dstBin);

        QString hashErr;
        const QString actualSha = BuildManager::computeFileSha256(dstBin, &hashErr);
        if (actualSha.isEmpty() || (!a.sha256.isEmpty() && actualSha != a.sha256)) {
            cleanupOnError();
            if (errorOut)
                *errorOut = QStringLiteral("Discrepancia SHA-256 copiando artefacto '%1'").arg(a.component);
            return false;
        }
        manifest.artifactSha256.insert(a.component, actualSha);
    }

    if (manifest.artifactSha256.isEmpty()) {
        cleanupOnError();
        if (errorOut)
            *errorOut = QStringLiteral("No hay artefactos ejecutables para incluir en la versión %1").arg(releaseId);
        return false;
    }

    // 3. Copiar recursos estáticos (nuevos o heredados de la versión previa)
    QString staticSrc = buildResult.stagedStaticDir;
    if (staticSrc.isEmpty() && prevManifest.valid && prevManifest.hasStatic)
        staticSrc = QDir(releaseDirPath(prevId)).filePath(QStringLiteral("share/rep-server/static"));

    if (!staticSrc.isEmpty() && QFileInfo::exists(staticSrc)) {
        if (!copyDirRecursive(staticSrc, staticDst, errorOut)) {
            cleanupOnError();
            return false;
        }
        manifest.hasStatic = true;
    }

    // 4. Escribir manifest.json atómicamente
    QJsonObject commitsObj;
    for (auto it = manifest.commits.begin(); it != manifest.commits.end(); ++it)
        commitsObj.insert(it.key(), it.value());
    QJsonObject artObj;
    for (auto it = manifest.artifactSha256.begin(); it != manifest.artifactSha256.end(); ++it)
        artObj.insert(it.key(), it.value());

    QJsonObject rootObj;
    rootObj.insert(QStringLiteral("releaseId"), manifest.releaseId);
    rootObj.insert(QStringLiteral("transactionId"), manifest.transactionId);
    rootObj.insert(QStringLiteral("createdAtUtc"), manifest.createdAtUtc);
    rootObj.insert(QStringLiteral("previousReleaseId"), manifest.previousReleaseId);
    rootObj.insert(QStringLiteral("hasStatic"), manifest.hasStatic);
    rootObj.insert(QStringLiteral("commits"), commitsObj);
    rootObj.insert(QStringLiteral("artifacts"), artObj);

    QSaveFile mf(QDir(relDir).filePath(QStringLiteral("manifest.json")));
    if (!mf.open(QIODevice::WriteOnly | QIODevice::Text) ||
        mf.write(QJsonDocument(rootObj).toJson(QJsonDocument::Indented)) < 0 ||
        !mf.commit()) {
        cleanupOnError();
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo guardar manifest.json de %1").arg(releaseId);
        return false;
    }

    manifest.valid = true;
    if (manifestOut)
        *manifestOut = manifest;
    if (m_logger)
        m_logger->info(QStringLiteral("ReleaseManager"),
                       QStringLiteral("Versión inmutable creada: %1 (%2 artefactos)")
                           .arg(releaseId)
                           .arg(manifest.artifactSha256.size()));
    return true;
}

bool ReleaseManager::validateRelease(const QString &releaseId, QString *errorOut) const
{
    const ReleaseManifest m = readManifest(releaseId);
    if (!m.valid) {
        if (errorOut)
            *errorOut = QStringLiteral("Manifiesto inválido o inexistente para la versión: %1").arg(releaseId);
        return false;
    }

    const QString binDir = QDir(releaseDirPath(releaseId)).filePath(QStringLiteral("bin"));
    for (auto it = m.artifactSha256.begin(); it != m.artifactSha256.end(); ++it) {
        const QString binPath = QDir(binDir).filePath(it.key());
        const QFileInfo fi(binPath);
        if (!fi.exists() || !fi.isFile() || !fi.isExecutable()) {
            if (errorOut)
                *errorOut = QStringLiteral("Artefacto ausente o no ejecutable en %1: %2").arg(releaseId, binPath);
            return false;
        }
        const QString actualSha = BuildManager::computeFileSha256(binPath);
        if (actualSha != it.value()) {
            if (errorOut)
                *errorOut = QStringLiteral("Integridad SHA-256 comprometida para %1 en %2").arg(it.key(), releaseId);
            return false;
        }
        QString missingLibs;
        if (!BuildManager::checkDynamicLibraries(binPath, &missingLibs)) {
            if (errorOut)
                *errorOut = QStringLiteral("Dependencias dinámicas faltantes para %1: %2").arg(it.key(), missingLibs);
            return false;
        }
    }

    if (m.hasStatic) {
        const QString idx = QDir(releaseDirPath(releaseId)).filePath(QStringLiteral("share/rep-server/static/admin/index.html"));
        if (!QFileInfo::exists(idx)) {
            if (errorOut)
                *errorOut = QStringLiteral("Recursos estáticos incompletos en %1 (falta admin/index.html)").arg(releaseId);
            return false;
        }
    }

    return true;
}

bool ReleaseManager::activateRelease(const QString &releaseId, QString *errorOut) const
{
    if (!validateRelease(releaseId, errorOut))
        return false;

    const QString absTarget = releaseDirPath(releaseId);
    const QString linkParent = QFileInfo(m_currentLinkPath).absolutePath();
    const QString relTarget = QDir(linkParent).relativeFilePath(absTarget);

    if (!atomicSymlinkReplace(m_currentLinkPath, relTarget, errorOut))
        return false;

    if (m_logger)
        m_logger->info(QStringLiteral("ReleaseManager"),
                       QStringLiteral("Versión activada atómicamente: %1 -> %2").arg(m_currentLinkPath, relTarget));
    return true;
}

bool ReleaseManager::rollbackToPrevious(QString *restoredReleaseIdOut, QString *errorOut) const
{
    const QString currentId = activeReleaseId();
    if (currentId.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("No hay una versión activa desde la cual revertir");
        return false;
    }

    const ReleaseManifest currentManifest = readManifest(currentId);
    QString targetId = currentManifest.previousReleaseId;
    if (targetId.isEmpty() || targetId == currentId || !QFileInfo::exists(releaseDirPath(targetId))) {
        // Fallback: buscar la versión válida más reciente distinta de currentId
        targetId.clear();
        for (const QString &cand : listReleases()) {
            if (cand != currentId && validateRelease(cand)) {
                targetId = cand;
                break;
            }
        }
    }

    if (targetId.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("No existe una versión anterior válida disponible para rollback");
        return false;
    }

    if (!activateRelease(targetId, errorOut))
        return false;

    if (restoredReleaseIdOut)
        *restoredReleaseIdOut = targetId;
    if (m_logger)
        m_logger->warn(QStringLiteral("ReleaseManager"),
                       QStringLiteral("Rollback ejecutado: %1 -> %2").arg(currentId, targetId));
    return true;
}

int ReleaseManager::pruneOldReleases(int keepPreviousVersions, QString *errorOut) const
{
    const QString currentId = activeReleaseId();
    const QString prevId = currentId.isEmpty() ? QString() : readManifest(currentId).previousReleaseId;

    QSet<QString> protectedIds;
    if (!currentId.isEmpty())
        protectedIds.insert(currentId);
    if (!prevId.isEmpty())
        protectedIds.insert(prevId);

    const QStringList all = listReleases(); // orden descendente (más nuevas primero)
    int keptNonCurrent = 0;
    int removed = 0;

    for (const QString &id : all) {
        if (protectedIds.contains(id)) {
            if (id != currentId)
                ++keptNonCurrent;
            continue;
        }
        if (keptNonCurrent < qMax(1, keepPreviousVersions)) {
            ++keptNonCurrent;
            continue;
        }
        if (QDir(releaseDirPath(id)).removeRecursively()) {
            ++removed;
        } else if (errorOut) {
            *errorOut = QStringLiteral("No se pudo eliminar versión antigua: %1").arg(id);
        }
    }
    return removed;
}

} // namespace RepUpdater
