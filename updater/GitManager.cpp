#include "GitManager.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>

namespace RepUpdater {

namespace {

constexpr int kLocalGitTimeoutMs = 30000;

} // namespace

QString gitStatusToString(GitStatus status)
{
    switch (status) {
    case GitStatus::UpToDate: return QStringLiteral("NO_UPDATES");
    case GitStatus::UpdateAvailable: return QStringLiteral("UPDATE_AVAILABLE");
    case GitStatus::NoConnection: return QStringLiteral("NO_CONNECTION");
    case GitStatus::AuthError: return QStringLiteral("AUTH_ERROR");
    case GitStatus::RepoMissing: return QStringLiteral("REPO_MISSING");
    case GitStatus::RepoCorrupted: return QStringLiteral("REPO_CORRUPTED");
    case GitStatus::InvalidRemote: return QStringLiteral("INVALID_REMOTE");
    case GitStatus::WrongBranch: return QStringLiteral("WRONG_BRANCH");
    case GitStatus::LocalChanges: return QStringLiteral("LOCAL_CHANGES");
    case GitStatus::RefConflict: return QStringLiteral("REF_CONFLICT");
    case GitStatus::SignatureInvalid: return QStringLiteral("SIGNATURE_INVALID");
    case GitStatus::CommandError: return QStringLiteral("COMMAND_ERROR");
    }
    return QStringLiteral("COMMAND_ERROR");
}

GitManager::GitManager(RepLauncher::LogManager *logger)
    : m_logger(logger)
{
}

bool GitManager::isValidCommitHash(const QString &hash)
{
    static const QRegularExpression reHex(QStringLiteral("^[0-9a-fA-F]{40,64}$"));
    return reHex.match(hash.trimmed()).hasMatch();
}

bool GitManager::isValidGitRefName(const QString &name)
{
    const QString t = name.trimmed();
    if (t.isEmpty() || t.startsWith(QLatin1Char('-')) || t.startsWith(QLatin1Char('/')) || t.endsWith(QLatin1Char('/')))
        return false;
    if (t.contains(QStringLiteral("..")) || t.contains(QStringLiteral("@{")) || t.contains(QStringLiteral("//")))
        return false;
    static const QRegularExpression reRef(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$"));
    return reRef.match(t).hasMatch();
}

bool GitManager::isLocalFilesystemUrl(const QString &url)
{
    const QString t = url.trimmed();
    return t.startsWith(QLatin1Char('/')) || t.startsWith(QStringLiteral("file://"), Qt::CaseInsensitive);
}

GitManager::CmdResult GitManager::runGit(const QString &repoPath,
                                         const QStringList &args,
                                         int timeoutMs,
                                         bool allowLocalFileProtocol) const
{
    CmdResult res;
    QProcess proc;

    // Seguridad (Sección 14): deshabilitar hooks del repositorio, prompts interactivos y protocolos arbitrarios
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    env.insert(QStringLiteral("GIT_ASKPASS"), QString());
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    env.insert(QStringLiteral("GIT_ALLOW_PROTOCOL"),
               allowLocalFileProtocol ? QStringLiteral("https:ssh:git:file")
                                      : QStringLiteral("https:ssh:git"));
    proc.setProcessEnvironment(env);

    QStringList fullArgs;
    fullArgs << QStringLiteral("-c") << QStringLiteral("core.hooksPath=/dev/null");
    if (!repoPath.isEmpty())
        fullArgs << QStringLiteral("-C") << repoPath;
    fullArgs.append(args);

    proc.start(QStringLiteral("git"), fullArgs);
    if (!proc.waitForStarted(5000)) {
        res.started = false;
        res.stdErr = QStringLiteral("No se pudo iniciar git CLI: %1").arg(proc.errorString());
        return res;
    }
    res.started = true;

    if (!proc.waitForFinished(qMax(1000, timeoutMs))) {
        res.timedOut = true;
        proc.terminate();
        if (!proc.waitForFinished(2000)) {
            proc.kill();
            proc.waitForFinished(1000);
        }
        res.stdOut = QString::fromUtf8(proc.readAllStandardOutput());
        res.stdErr = QString::fromUtf8(proc.readAllStandardError());
        if (res.stdErr.isEmpty())
            res.stdErr = QStringLiteral("Tiempo de espera agotado ejecutando git");
        return res;
    }

    res.exitCode = proc.exitCode();
    res.stdOut = QString::fromUtf8(proc.readAllStandardOutput());
    res.stdErr = QString::fromUtf8(proc.readAllStandardError());
    return res;
}

GitStatus GitManager::classifyFetchError(const QString &stdErr, bool timedOut)
{
    if (timedOut)
        return GitStatus::NoConnection;

    const QString low = stdErr.toLower();
    if (low.contains(QLatin1String("authentication failed")) ||
        low.contains(QLatin1String("permission denied")) ||
        low.contains(QLatin1String("publickey")) ||
        low.contains(QLatin1String("could not read username")) ||
        low.contains(QLatin1String("access denied")) ||
        low.contains(QLatin1String("401")) ||
        low.contains(QLatin1String("403"))) {
        return GitStatus::AuthError;
    }

    if (low.contains(QLatin1String("could not resolve host")) ||
        low.contains(QLatin1String("failed to connect")) ||
        low.contains(QLatin1String("unable to access")) ||
        low.contains(QLatin1String("connection refused")) ||
        low.contains(QLatin1String("network is unreachable")) ||
        low.contains(QLatin1String("temporary failure in name resolution")) ||
        low.contains(QLatin1String("timed out")) ||
        low.contains(QLatin1String("could not read from remote repository"))) {
        return GitStatus::NoConnection;
    }

    if (low.contains(QLatin1String("couldn't find remote ref")) ||
        low.contains(QLatin1String("does not appear to be a git repository")) ||
        (low.contains(QLatin1String("transport")) && low.contains(QLatin1String("not allowed")))) {
        return GitStatus::InvalidRemote;
    }

    return GitStatus::CommandError;
}

QList<ChangedFile> GitManager::parseNameStatusOutput(const QString &output)
{
    QList<ChangedFile> list;
    const QStringList lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QStringList cols = line.split(QLatin1Char('\t'));
        if (cols.size() < 2)
            continue;

        ChangedFile cf;
        cf.statusCode = cols.at(0).trimmed();
        if ((cf.statusCode.startsWith(QLatin1Char('R')) || cf.statusCode.startsWith(QLatin1Char('C'))) &&
            cols.size() >= 3) {
            cf.oldPath = cols.at(1).trimmed();
            cf.path = cols.at(2).trimmed();
        } else {
            cf.path = cols.at(1).trimmed();
        }
        if (!cf.path.isEmpty())
            list.append(cf);
    }
    return list;
}

GitCheckResult GitManager::verifyRepository(const RepoTarget &target) const
{
    GitCheckResult res;
    res.repoName = target.name;
    res.repoPath = target.localPath;

    if (!UpdateConfig::isSafeAbsolutePath(target.localPath)) {
        res.status = GitStatus::CommandError;
        res.message = QStringLiteral("Ruta de repositorio inválida o insegura: %1").arg(target.localPath);
        return res;
    }

    const QFileInfo dirInfo(target.localPath);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        res.status = GitStatus::RepoMissing;
        res.message = QStringLiteral("El directorio del repositorio no existe: %1").arg(target.localPath);
        return res;
    }

    if (!QFileInfo::exists(QDir(target.localPath).filePath(QStringLiteral(".git")))) {
        res.status = GitStatus::RepoMissing;
        res.message = QStringLiteral("El directorio no contiene un repositorio Git (.git): %1").arg(target.localPath);
        return res;
    }

    // 1. Verificar que el worktree y el almacén de objetos son válidos (detecta .git/HEAD corrupto)
    const CmdResult inside = runGit(target.localPath, {QStringLiteral("rev-parse"), QStringLiteral("--is-inside-work-tree")}, kLocalGitTimeoutMs);
    if (!inside.started) {
        res.status = GitStatus::CommandError;
        res.message = inside.stdErr;
        return res;
    }
    if (inside.exitCode != 0 || inside.stdOut.trimmed() != QLatin1String("true")) {
        res.status = GitStatus::RepoCorrupted;
        res.message = QStringLiteral("Repositorio Git inconsistente o corrupto: %1").arg(inside.stdErr.trimmed());
        return res;
    }

    const CmdResult headRes = runGit(target.localPath, {QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("HEAD^{commit}")}, kLocalGitTimeoutMs);
    if (headRes.exitCode != 0 || !isValidCommitHash(headRes.stdOut)) {
        res.status = GitStatus::RepoCorrupted;
        res.message = QStringLiteral("No se pudo resolver un commit HEAD válido: %1").arg(headRes.stdErr.trimmed());
        return res;
    }
    res.localCommit = headRes.stdOut.trimmed();

    const CmdResult fsck = runGit(target.localPath, {QStringLiteral("fsck"), QStringLiteral("--connectivity-only"), QStringLiteral("--no-progress")}, kLocalGitTimeoutMs);
    if (fsck.exitCode != 0) {
        res.status = GitStatus::RepoCorrupted;
        res.message = QStringLiteral("Falló la verificación de integridad del repositorio (git fsck): %1").arg(fsck.stdErr.trimmed());
        return res;
    }

    // 2. Verificar el remoto configurado y su URL esperada
    const QString remoteName = target.remoteName.isEmpty() ? QStringLiteral("origin") : target.remoteName;
    const QString managedBranch = target.branch.isEmpty() ? QStringLiteral("main") : target.branch;
    if (!isValidGitRefName(remoteName) || !isValidGitRefName(managedBranch)) {
        res.status = GitStatus::InvalidRemote;
        res.message = QStringLiteral("Nombre de remoto o rama inválido/inseguro: '%1' / '%2'")
                          .arg(remoteName, managedBranch);
        return res;
    }

    const CmdResult remoteRes = runGit(target.localPath, {QStringLiteral("remote"), QStringLiteral("get-url"), QStringLiteral("--"), remoteName}, kLocalGitTimeoutMs);
    if (remoteRes.exitCode != 0 || remoteRes.stdOut.trimmed().isEmpty()) {
        res.status = GitStatus::InvalidRemote;
        res.message = QStringLiteral("Remoto '%1' no configurado en %2").arg(remoteName, target.localPath);
        return res;
    }
    res.remoteUrl = remoteRes.stdOut.trimmed();

    if (!target.expectedRemoteUrl.trimmed().isEmpty()) {
        const QString actualNorm = UpdateConfig::normalizeRemoteUrl(res.remoteUrl);
        const QString expectedNorm = UpdateConfig::normalizeRemoteUrl(target.expectedRemoteUrl);
        if (actualNorm != expectedNorm) {
            res.status = GitStatus::InvalidRemote;
            res.message = QStringLiteral("URL de remoto '%1' no coincide (actual='%2', esperada='%3')")
                              .arg(remoteName, res.remoteUrl, target.expectedRemoteUrl);
            return res;
        }
    }

    // 3. Verificar que la rama actual coincide estrictamente con la rama administrada (nunca cambiar de rama)
    const CmdResult branchRes = runGit(target.localPath, {QStringLiteral("symbolic-ref"), QStringLiteral("--short"), QStringLiteral("HEAD")}, kLocalGitTimeoutMs);
    if (branchRes.exitCode != 0) {
        res.status = GitStatus::WrongBranch;
        res.message = QStringLiteral("Repositorio en HEAD desacoplado; se requiere la rama '%1'").arg(managedBranch);
        return res;
    }
    res.currentBranch = branchRes.stdOut.trimmed();
    if (res.currentBranch != managedBranch) {
        res.status = GitStatus::WrongBranch;
        res.message = QStringLiteral("Rama actual '%1' distinta de la rama administrada '%2'").arg(res.currentBranch, managedBranch);
        return res;
    }

    // 4. Detectar modificaciones locales inesperadas
    const CmdResult statusRes = runGit(target.localPath, {QStringLiteral("status"), QStringLiteral("--porcelain")}, kLocalGitTimeoutMs);
    if (statusRes.exitCode != 0) {
        res.status = GitStatus::RepoCorrupted;
        res.message = QStringLiteral("Error consultando git status: %1").arg(statusRes.stdErr.trimmed());
        return res;
    }
    const QStringList dirtyLines = statusRes.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (!dirtyLines.isEmpty()) {
        res.status = GitStatus::LocalChanges;
        res.dirtyFiles = dirtyLines;
        res.message = QStringLiteral("Existen %1 modificación(es) local(es) sin confirmar en %2; actualización rechazada")
                          .arg(dirtyLines.size())
                          .arg(target.name);
        return res;
    }

    res.status = GitStatus::UpToDate;
    res.message = QStringLiteral("Repositorio '%1' íntegro en rama '%2' (%3)")
                      .arg(target.name, res.currentBranch, res.localCommit.left(12));
    return res;
}

GitCheckResult GitManager::checkForUpdates(const RepoTarget &target,
                                           int fetchTimeoutMs,
                                           bool verifySignature) const
{
    GitCheckResult res = verifyRepository(target);
    if (res.status != GitStatus::UpToDate) {
        if (m_logger)
            m_logger->warn(QStringLiteral("GitManager"), res.message);
        return res;
    }

    const QString remoteName = target.remoteName.isEmpty() ? QStringLiteral("origin") : target.remoteName;
    const QString managedBranch = target.branch.isEmpty() ? QStringLiteral("main") : target.branch;
    const bool allowFileProto = isLocalFilesystemUrl(res.remoteUrl);

    if (m_logger) {
        m_logger->info(QStringLiteral("GitManager"),
                       QStringLiteral("[%1] Ejecutando git fetch --no-tags %2 %3")
                           .arg(target.name, remoteName, managedBranch));
    }

    // 1. Consulta remota controlada con timeout (separador '--' previene inyección de opciones)
    const CmdResult fetchRes = runGit(
        target.localPath,
        {QStringLiteral("fetch"), QStringLiteral("--no-tags"), QStringLiteral("--"), remoteName, managedBranch},
        fetchTimeoutMs,
        allowFileProto);

    if (!fetchRes.started || fetchRes.timedOut || fetchRes.exitCode != 0) {
        res.status = classifyFetchError(fetchRes.stdErr, fetchRes.timedOut);
        res.message = QStringLiteral("Error en git fetch (%1/%2): %3")
                          .arg(remoteName, managedBranch, fetchRes.stdErr.trimmed());
        if (m_logger)
            m_logger->warn(QStringLiteral("GitManager"), res.message);
        return res;
    }

    // 2. Comparar HEAD vs origin/main
    const QString remoteRef = QStringLiteral("%1/%2").arg(remoteName, managedBranch);
    const CmdResult remoteRev = runGit(
        target.localPath,
        {QStringLiteral("rev-parse"), QStringLiteral("--verify"), remoteRef + QStringLiteral("^{commit}")},
        kLocalGitTimeoutMs);
    if (remoteRev.exitCode != 0 || !isValidCommitHash(remoteRev.stdOut)) {
        res.status = GitStatus::InvalidRemote;
        res.message = QStringLiteral("No se pudo resolver la referencia remota %1: %2")
                          .arg(remoteRef, remoteRev.stdErr.trimmed());
        return res;
    }
    res.remoteCommit = remoteRev.stdOut.trimmed();

    if (res.localCommit == res.remoteCommit) {
        res.status = GitStatus::UpToDate;
        res.fastForwardPossible = false;
        res.message = QStringLiteral("[%1] Sin actualizaciones disponibles (%2)")
                          .arg(target.name, res.localCommit.left(12));
        if (m_logger)
            m_logger->info(QStringLiteral("GitManager"), res.message);
        return res;
    }

    // 3. Verificar que el avance sea fast-forward (HEAD es ancestro de origin/main)
    const CmdResult ancestorRes = runGit(
        target.localPath,
        {QStringLiteral("merge-base"), QStringLiteral("--is-ancestor"), res.localCommit, res.remoteCommit},
        kLocalGitTimeoutMs);
    if (ancestorRes.exitCode != 0) {
        res.status = GitStatus::RefConflict;
        res.fastForwardPossible = false;
        res.message = QStringLiteral("[%1] Conflicto de referencias: HEAD (%2) no es ancestro de %3 (%4); no se aplicará reset --hard")
                          .arg(target.name, res.localCommit.left(12), remoteRef, res.remoteCommit.left(12));
        if (m_logger)
            m_logger->warn(QStringLiteral("GitManager"), res.message);
        return res;
    }
    res.fastForwardPossible = true;

    // 4. Verificación opcional de firma criptográfica del commit objetivo (Sección 14)
    if (verifySignature) {
        const CmdResult sigRes = runGit(
            target.localPath,
            {QStringLiteral("verify-commit"), res.remoteCommit},
            kLocalGitTimeoutMs);
        if (sigRes.exitCode != 0) {
            res.status = GitStatus::SignatureInvalid;
            res.message = QStringLiteral("[%1] El commit objetivo %2 no posee una firma criptográfica válida: %3")
                              .arg(target.name, res.remoteCommit.left(12), sigRes.stdErr.trimmed());
            if (m_logger)
                m_logger->error(QStringLiteral("GitManager"), res.message);
            return res;
        }
    }

    // 5. Obtener lista exacta de archivos modificados entre HEAD y origin/main
    QString diffErr;
    if (!diffCommits(target.localPath, res.localCommit, res.remoteCommit, &res.changedFiles, &diffErr)) {
        res.status = GitStatus::CommandError;
        res.message = diffErr;
        return res;
    }

    res.status = GitStatus::UpdateAvailable;
    res.message = QStringLiteral("[%1] Actualización disponible: %2 -> %3 (%4 archivo(s) afectado(s))")
                      .arg(target.name, res.localCommit.left(12), res.remoteCommit.left(12))
                      .arg(res.changedFiles.size());
    if (m_logger)
        m_logger->info(QStringLiteral("GitManager"), res.message);
    return res;
}

bool GitManager::diffCommits(const QString &repoPath,
                             const QString &fromCommit,
                             const QString &toCommit,
                             QList<ChangedFile> *filesOut,
                             QString *errorOut) const
{
    if (!UpdateConfig::isSafeAbsolutePath(repoPath) || !isValidCommitHash(fromCommit) || !isValidCommitHash(toCommit)) {
        if (errorOut)
            *errorOut = QStringLiteral("Parámetros inválidos para diffCommits");
        return false;
    }

    const CmdResult diffRes = runGit(
        repoPath,
        {QStringLiteral("diff"), QStringLiteral("--name-status"), QStringLiteral("-M"), fromCommit, toCommit},
        kLocalGitTimeoutMs);
    if (diffRes.exitCode != 0) {
        if (errorOut)
            *errorOut = QStringLiteral("Error ejecutando git diff --name-status: %1").arg(diffRes.stdErr.trimmed());
        return false;
    }

    if (filesOut)
        *filesOut = parseNameStatusOutput(diffRes.stdOut);
    return true;
}

bool GitManager::exportCommitToDirectory(const QString &repoPath,
                                         const QString &commitHash,
                                         const QString &destinationDir,
                                         QString *errorOut) const
{
    if (!UpdateConfig::isSafeAbsolutePath(repoPath) ||
        !UpdateConfig::isSafeAbsolutePath(destinationDir) ||
        !isValidCommitHash(commitHash)) {
        if (errorOut)
            *errorOut = QStringLiteral("Parámetros inválidos o inseguros para exportCommitToDirectory");
        return false;
    }

    QDir dst(destinationDir);
    if (!dst.exists() && !dst.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo crear el directorio de staging: %1").arg(destinationDir);
        return false;
    }

    // Exportar mediante `git archive <commit>` canalizado a `tar -x -C <destinationDir>`
    // Garantiza una copia limpia, inmutable y sin .git del commit exacto fijado.
    QProcess gitProc;
    QProcess tarProc;

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    gitProc.setProcessEnvironment(env);
    tarProc.setProcessEnvironment(env);

    gitProc.setStandardOutputProcess(&tarProc);
    gitProc.start(QStringLiteral("git"),
                  {QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null"),
                   QStringLiteral("-C"), repoPath,
                   QStringLiteral("archive"), QStringLiteral("--format=tar"), commitHash});
    tarProc.start(QStringLiteral("tar"), {QStringLiteral("-x"), QStringLiteral("-C"), destinationDir});

    if (!gitProc.waitForStarted(5000) || !tarProc.waitForStarted(5000)) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo iniciar git archive / tar");
        gitProc.kill();
        tarProc.kill();
        return false;
    }

    const bool gitDone = gitProc.waitForFinished(60000);
    const bool tarDone = tarProc.waitForFinished(60000);
    if (!gitDone || !tarDone || gitProc.exitCode() != 0 || tarProc.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Fallo exportando commit %1 (git=%2, tar=%3): %4 %5")
                            .arg(commitHash.left(12))
                            .arg(gitProc.exitCode())
                            .arg(tarProc.exitCode())
                            .arg(QString::fromUtf8(gitProc.readAllStandardError()).trimmed(),
                                 QString::fromUtf8(tarProc.readAllStandardError()).trimmed());
        }
        return false;
    }

    return true;
}

bool GitManager::advanceFastForwardOnly(const RepoTarget &target,
                                        const QString &expectedFromCommit,
                                        const QString &targetCommit,
                                        QString *errorOut) const
{
    if (!isValidCommitHash(expectedFromCommit) || !isValidCommitHash(targetCommit)) {
        if (errorOut)
            *errorOut = QStringLiteral("Hash de commit inválido para avance fast-forward");
        return false;
    }

    const GitCheckResult pre = verifyRepository(target);
    if (pre.status != GitStatus::UpToDate) {
        if (errorOut)
            *errorOut = pre.message;
        return false;
    }

    if (pre.localCommit != expectedFromCommit) {
        if (errorOut) {
            *errorOut = QStringLiteral("HEAD cambió inesperadamente antes de sincronizar (esperado=%1, actual=%2)")
                            .arg(expectedFromCommit.left(12), pre.localCommit.left(12));
        }
        return false;
    }

    // Sincronización controlada únicamente mediante --ff-only (jamás reset --hard)
    const CmdResult mergeRes = runGit(
        target.localPath,
        {QStringLiteral("merge"), QStringLiteral("--ff-only"), targetCommit},
        kLocalGitTimeoutMs);
    if (mergeRes.exitCode != 0) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo avanzar en modo fast-forward a %1: %2")
                            .arg(targetCommit.left(12), mergeRes.stdErr.trimmed());
        return false;
    }

    if (m_logger) {
        m_logger->info(QStringLiteral("GitManager"),
                       QStringLiteral("[%1] Rama '%2' sincronizada (ff-only): %3 -> %4")
                           .arg(target.name, pre.currentBranch, expectedFromCommit.left(12), targetCommit.left(12)));
    }
    return true;
}

} // namespace RepUpdater
