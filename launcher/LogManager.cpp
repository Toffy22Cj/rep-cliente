#include "LogManager.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QRegularExpression>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace RepLauncher {

LogManager::LogManager(QString logDir, qint64 maxFileBytes, int maxBackupFiles)
    : m_logDir(std::move(logDir))
    , m_maxFileBytes(qMax<qint64>(64 * 1024, maxFileBytes))
    , m_maxBackupFiles(qBound(1, maxBackupFiles, 20))
{
}

void LogManager::configure(const QString &logDir, qint64 maxFileBytes, int maxBackupFiles)
{
    QMutexLocker locker(&m_mutex);
    m_logDir = QDir::cleanPath(logDir);
    m_maxFileBytes = qMax<qint64>(64 * 1024, maxFileBytes);
    m_maxBackupFiles = qBound(1, maxBackupFiles, 20);
}

QString LogManager::filePathFor(const QString &streamName) const
{
    if (m_logDir.isEmpty())
        return {};
    return QDir(m_logDir).filePath(streamName + QStringLiteral(".log"));
}

void LogManager::info(const QString &component, const QString &message)
{
    writeLine(QStringLiteral("rep-launcher"), QStringLiteral("INFO"), component, message);
}

void LogManager::warn(const QString &component, const QString &message)
{
    writeLine(QStringLiteral("rep-launcher"), QStringLiteral("WARN"), component, message);
}

void LogManager::error(const QString &component, const QString &message)
{
    writeLine(QStringLiteral("rep-launcher"), QStringLiteral("ERROR"), component, message);
}

void LogManager::appendProcessOutput(const QString &streamName, const QByteArray &rawChunk)
{
    if (rawChunk.isEmpty())
        return;

    const QString text = QString::fromUtf8(rawChunk);
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty())
            writeLine(streamName, QStringLiteral("PROC"), streamName, trimmed);
    }
}

QString LogManager::sanitize(const QString &input)
{
    QString out = input;

    // 1. Cabecera Authorization: Bearer <token>
    static const QRegularExpression reBearer(
        QStringLiteral(R"((Authorization\s*:\s*Bearer\s+)[^\s"']+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(reBearer, QStringLiteral("\\1[REDACTED]"));

    // 2. Tokens JWT compactos (header.payload.signature)
    static const QRegularExpression reJwt(
        QStringLiteral(R"(\beyJ[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,}\b)"));
    out.replace(reJwt, QStringLiteral("[REDACTED_JWT]"));

    // 3. Pares clave=valor o JSON con campos sensibles (password, contraseña, secret, token, api_key)
    static const QRegularExpression reKv(
        QStringLiteral(R"((["']?(?:password|passwd|contrase[nñ]a|jwt_secret|secret|token|api_?key|admin_initial_password)["']?\s*[:=]\s*["']?)([^,\s}"'&]+))"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(reKv, QStringLiteral("\\1[REDACTED]"));

    // 4. Líneas de contraseña provisional de primer acceso del backend
    static const QRegularExpression reProvisional(
        QStringLiteral(R"((contrase[nñ]a\s+provisional[^:]*:\s*)\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(reProvisional, QStringLiteral("\\1[REDACTED]"));

    return out;
}

void LogManager::writeLine(const QString &streamName, const QString &level,
                           const QString &component, const QString &message)
{
    QMutexLocker locker(&m_mutex);
    if (m_logDir.isEmpty())
        return;

    QDir dir(m_logDir);
    if (!dir.exists()) {
        if (!dir.mkpath(QStringLiteral(".")))
            return;
#ifdef Q_OS_UNIX
        ::chmod(QFile::encodeName(m_logDir).constData(), 0700);
#endif
    }

    const QString path = dir.filePath(streamName + QStringLiteral(".log"));
    rotateIfNeededLocked(path);

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return;

    applyFilePermissions(path);

    const QString timestamp = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const QString safeMsg = sanitize(message);
    const QByteArray record = QStringLiteral("%1 [%2] [%3] %4\n")
                                  .arg(timestamp, level, component, safeMsg)
                                  .toUtf8();
    file.write(record);
    file.flush();
}

void LogManager::rotateIfNeededLocked(const QString &filePath) const
{
    QFileInfo info(filePath);
    if (!info.exists() || info.size() < m_maxFileBytes)
        return;

    // Eliminar la rotación más antigua y desplazar .N-1 -> .N
    const QString oldest = QStringLiteral("%1.%2").arg(filePath).arg(m_maxBackupFiles);
    QFile::remove(oldest);

    for (int i = m_maxBackupFiles - 1; i >= 1; --i) {
        const QString src = QStringLiteral("%1.%2").arg(filePath).arg(i);
        const QString dst = QStringLiteral("%1.%2").arg(filePath).arg(i + 1);
        if (QFile::exists(src)) {
            QFile::remove(dst);
            QFile::rename(src, dst);
        }
    }

    const QString firstRotated = filePath + QStringLiteral(".1");
    QFile::remove(firstRotated);
    if (QFile::rename(filePath, firstRotated))
        applyFilePermissions(firstRotated);
}

void LogManager::applyFilePermissions(const QString &filePath)
{
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(filePath).constData(), 0600);
#else
    QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
}

} // namespace RepLauncher
