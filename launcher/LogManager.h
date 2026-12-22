#ifndef REP_LAUNCHER_LOGMANAGER_H
#define REP_LAUNCHER_LOGMANAGER_H

#include <QMutex>
#include <QString>

namespace RepLauncher {

/**
 * Registro de eventos en archivo con rotación por tamaño, permisos POSIX estrictos
 * (0700 directorio / 0600 archivos) y sanitización automática para evitar fugas de
 * contraseñas, tokens JWT, cabeceras Authorization o secretos en disco.
 */
class LogManager
{
public:
    LogManager() = default;
    LogManager(QString logDir, qint64 maxFileBytes, int maxBackupFiles);

    void configure(const QString &logDir, qint64 maxFileBytes, int maxBackupFiles);

    void info(const QString &component, const QString &message);
    void warn(const QString &component, const QString &message);
    void error(const QString &component, const QString &message);

    /** Registra la salida estándar/error de un proceso hijo en su archivo dedicado. */
    void appendProcessOutput(const QString &streamName, const QByteArray &rawChunk);

    /** Enmascara secretos, tokens JWT, contraseñas y cabeceras Authorization. */
    static QString sanitize(const QString &input);

    QString logDir() const { return m_logDir; }
    QString filePathFor(const QString &streamName) const;

private:
    void writeLine(const QString &streamName, const QString &level,
                   const QString &component, const QString &message);
    void rotateIfNeededLocked(const QString &filePath) const;
    static void applyFilePermissions(const QString &filePath);

    mutable QMutex m_mutex;
    QString m_logDir;
    qint64 m_maxFileBytes = 5 * 1024 * 1024;
    int m_maxBackupFiles = 3;
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_LOGMANAGER_H
