#ifndef REP_UPDATER_SELFUPDATEMANAGER_H
#define REP_UPDATER_SELFUPDATEMANAGER_H

#include "LogManager.h"

#include <QString>
#include <QStringList>

namespace RepUpdater {

struct SelfUpdateRequest
{
    QString componentName;        // "rep-launcher" o "rep-updater"
    QString candidateBinaryPath;  // Nuevo ejecutable validado en staging/release
    QString targetBinaryPath;     // Ejecutable instalado a reemplazar atómicamente
    QString expectedSha256;       // Opcional: verificación estricta de integridad

    // Si el proceso destino está en ejecución (p. ej. rep-launcher):
    qint64 runningPid = 0;
    quint64 runningStartTicks = 0;
    bool requestControlledStop = true;
    int waitStopTimeoutMs = 8000;

    // Argumentos de verificación post-activación (p. ej. "info" o "--version")
    QStringList preCheckArgs = {QStringLiteral("--version")};
    QStringList postActivateVerifyArgs = {QStringLiteral("info")};
    int verifyTimeoutMs = 5000;

    // Si es true, reinicia el ejecutable desacoplado tras verificarlo (p. ej. Modo Escritorio)
    bool relaunchDetached = false;
    QStringList relaunchArgs;
};

struct SelfUpdateResult
{
    bool ok = false;
    bool rolledBack = false;
    QString backupPrevPath;
    QString activatedSha256;
    qint64 relaunchedPid = 0;
    QString errorMessage;
};

/**
 * Administra la actualización fuera de proceso y recuperable de `rep-launcher` y `rep-updater`.
 *
 * Garantías (Secciones 3.6 y 11):
 *  - Nunca reemplaza un ejecutable activo sin validar primero integridad, dependencias `ldd`
 *    y prueba de humo (`--version`).
 *  - Espera la terminación controlada del Launcher verificando PID + `starttime` + binario.
 *  - Intercambia atómicamente vía archivo temporal + `fsync` + `rename`, preservando `.prev`.
 *  - Verifica funcionamiento post-activación y restaura automáticamente `.prev` si falla.
 *  - Sin dependencia circular: `rep-updater` puede actualizarse y recuperarse de forma autónoma.
 */
class SelfUpdateManager
{
public:
    explicit SelfUpdateManager(RepLauncher::LogManager *logger = nullptr);

    SelfUpdateResult applySelfUpdate(const SelfUpdateRequest &req) const;

    /** Restaura explícitamente `<targetBinaryPath>.prev` sobre `<targetBinaryPath>`. */
    bool restorePreviousBinary(const QString &targetBinaryPath, QString *errorOut = nullptr) const;

private:
    static bool runSmokeCommand(const QString &binaryPath,
                                const QStringList &args,
                                int timeoutMs,
                                QString *errorOut);
    static bool atomicReplaceExecutable(const QString &srcPath,
                                        const QString &dstPath,
                                        QString *errorOut);

    RepLauncher::LogManager *m_logger = nullptr;
};

} // namespace RepUpdater

#endif // REP_UPDATER_SELFUPDATEMANAGER_H
