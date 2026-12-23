#ifndef REP_UPDATER_GITMANAGER_H
#define REP_UPDATER_GITMANAGER_H

#include "LogManager.h"
#include "UpdateConfig.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace RepUpdater {

enum class GitStatus
{
    UpToDate,         // HEAD == origin/main
    UpdateAvailable,  // origin/main avanza en fast-forward sobre HEAD
    NoConnection,     // Error de red, DNS o timeout en git fetch
    AuthError,        // Error de autenticación SSH/HTTPS
    RepoMissing,      // Directorio o repositorio .git inexistente
    RepoCorrupted,    // Repositorio inconsistente o dañado
    InvalidRemote,    // Remoto inexistente o URL distinta a la esperada
    WrongBranch,      // Rama actual != rama administrada (p. ej. main) o HEAD desacoplado
    LocalChanges,     // Modificaciones locales o archivos sin seguimiento
    RefConflict,      // Historial divergente (HEAD no es ancestro de origin/main)
    SignatureInvalid, // Commit objetivo sin firma válida (cuando verifyCommitSignatures=true)
    CommandError      // Error inesperado de Git CLI o binario git ausente
};

QString gitStatusToString(GitStatus status);

struct ChangedFile
{
    QString statusCode; // "A", "M", "D", "R100", "C100", etc.
    QString path;       // Ruta afectada (destino en caso de renombre)
    QString oldPath;    // Ruta anterior si hubo renombre/copia
};

struct GitCheckResult
{
    GitStatus status = GitStatus::CommandError;
    QString repoName;
    QString repoPath;
    QString currentBranch;
    QString remoteUrl;
    QString localCommit;
    QString remoteCommit;
    QList<ChangedFile> changedFiles;
    QStringList dirtyFiles;
    bool fastForwardPossible = false;
    QString message;
};

/**
 * Administra repositorios Git locales utilizando exclusivamente Git CLI.
 *
 * Garantías de seguridad e integridad:
 *  - No usa GitHub API ni servicios externos.
 *  - Deshabilita hooks del repositorio (`-c core.hooksPath=/dev/null`) en cada invocación.
 *  - Deshabilita prompts interactivos (`GIT_TERMINAL_PROMPT=0`).
 *  - Nunca cambia automáticamente de rama ni ejecuta `git reset --hard`.
 *  - Rechaza actualizaciones si existen modificaciones locales, remoto inválido o historial divergente.
 */
class GitManager
{
public:
    explicit GitManager(RepLauncher::LogManager *logger = nullptr);

    /** Verifica integridad local, remoto esperado, rama administrada y limpieza del working tree. */
    GitCheckResult verifyRepository(const RepoTarget &target) const;

    /**
     * Ejecuta el flujo completo de comprobación remota:
     *   1. verifyRepository()
     *   2. git fetch --no-tags <remote> <branch>
     *   3. git rev-parse HEAD / <remote>/<branch>
     *   4. git merge-base --is-ancestor HEAD <remote>/<branch> (rechaza divergencias)
     *   5. git verify-commit (opcional si verifySignature=true)
     *   6. git diff --name-status HEAD <remote>/<branch>
     */
    GitCheckResult checkForUpdates(const RepoTarget &target,
                                   int fetchTimeoutMs = 120000,
                                   bool verifySignature = false) const;

    /** Obtiene la lista exacta de archivos modificados entre dos commits. */
    bool diffCommits(const QString &repoPath,
                     const QString &fromCommit,
                     const QString &toCommit,
                     QList<ChangedFile> *filesOut,
                     QString *errorOut = nullptr) const;

    /**
     * Exporta un commit exacto e inmutable a un directorio de staging mediante `git archive`,
     * sin modificar el repositorio local ni el directorio de producción.
     */
    bool exportCommitToDirectory(const QString &repoPath,
                                 const QString &commitHash,
                                 const QString &destinationDir,
                                 QString *errorOut = nullptr) const;

    /**
     * Sincroniza la rama administrada exclusivamente mediante fast-forward controlado
     * (`git merge --ff-only`), verificando previamente que HEAD coincida con expectedFromCommit
     * y que el repositorio siga limpio. Nunca ejecuta `git reset --hard`.
     */
    bool advanceFastForwardOnly(const RepoTarget &target,
                                const QString &expectedFromCommit,
                                const QString &targetCommit,
                                QString *errorOut = nullptr) const;

    static QList<ChangedFile> parseNameStatusOutput(const QString &output);
    static bool isValidCommitHash(const QString &hash);
    /** Valida nombres de remoto o rama Git contra inyección de opciones (no permite '-' inicial ni '..'). */
    static bool isValidGitRefName(const QString &name);

private:
    struct CmdResult
    {
        bool started = false;
        bool timedOut = false;
        int exitCode = -1;
        QString stdOut;
        QString stdErr;
    };

    CmdResult runGit(const QString &repoPath,
                     const QStringList &args,
                     int timeoutMs,
                     bool allowLocalFileProtocol = false) const;

    static bool isLocalFilesystemUrl(const QString &url);
    static GitStatus classifyFetchError(const QString &stdErr, bool timedOut);

    RepLauncher::LogManager *m_logger = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_GITMANAGER_H
