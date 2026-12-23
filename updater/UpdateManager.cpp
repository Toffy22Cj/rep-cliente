#include "UpdateManager.h"
#include "ConfigManager.h"
#include "ProcessManager.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QTimer>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RepUpdater {

QString updateStateToString(UpdateState state)
{
    switch (state) {
    case UpdateState::Idle: return QStringLiteral("IDLE");
    case UpdateState::Checking: return QStringLiteral("CHECKING");
    case UpdateState::Fetching: return QStringLiteral("FETCHING");
    case UpdateState::Analyzing: return QStringLiteral("ANALYZING");
    case UpdateState::Preparing: return QStringLiteral("PREPARING");
    case UpdateState::Building: return QStringLiteral("BUILDING");
    case UpdateState::Validating: return QStringLiteral("VALIDATING");
    case UpdateState::BackupRequired: return QStringLiteral("BACKUP_REQUIRED");
    case UpdateState::Activating: return QStringLiteral("ACTIVATING");
    case UpdateState::HealthCheck: return QStringLiteral("HEALTH_CHECK");
    case UpdateState::Success: return QStringLiteral("SUCCESS");
    case UpdateState::Rollback: return QStringLiteral("ROLLBACK");
    case UpdateState::NoConnection: return QStringLiteral("NO_CONNECTION");
    case UpdateState::NoUpdates: return QStringLiteral("NO_UPDATES");
    case UpdateState::LocalChanges: return QStringLiteral("LOCAL_CHANGES");
    case UpdateState::BuildFailed: return QStringLiteral("BUILD_FAILED");
    case UpdateState::ValidationFailed: return QStringLiteral("VALIDATION_FAILED");
    case UpdateState::BackupFailed: return QStringLiteral("BACKUP_FAILED");
    case UpdateState::MigrationFailed: return QStringLiteral("MIGRATION_FAILED");
    case UpdateState::ActivationFailed: return QStringLiteral("ACTIVATION_FAILED");
    case UpdateState::UpdateCancelled: return QStringLiteral("UPDATE_CANCELLED");
    }
    return QStringLiteral("IDLE");
}

bool isTerminalState(UpdateState state)
{
    switch (state) {
    case UpdateState::Idle:
    case UpdateState::Success:
    case UpdateState::Rollback:
    case UpdateState::NoConnection:
    case UpdateState::NoUpdates:
    case UpdateState::LocalChanges:
    case UpdateState::BuildFailed:
    case UpdateState::ValidationFailed:
    case UpdateState::BackupFailed:
    case UpdateState::MigrationFailed:
    case UpdateState::ActivationFailed:
    case UpdateState::UpdateCancelled:
        return true;
    default:
        return false;
    }
}

namespace {

UpdateState parseUpdateState(const QString &s)
{
    const QString u = s.trimmed().toUpper();
    static const QList<UpdateState> all = {
        UpdateState::Idle, UpdateState::Checking, UpdateState::Fetching, UpdateState::Analyzing,
        UpdateState::Preparing, UpdateState::Building, UpdateState::Validating, UpdateState::BackupRequired,
        UpdateState::Activating, UpdateState::HealthCheck, UpdateState::Success, UpdateState::Rollback,
        UpdateState::NoConnection, UpdateState::NoUpdates, UpdateState::LocalChanges, UpdateState::BuildFailed,
        UpdateState::ValidationFailed, UpdateState::BackupFailed, UpdateState::MigrationFailed,
        UpdateState::ActivationFailed, UpdateState::UpdateCancelled,
    };
    for (UpdateState st : all) {
        if (updateStateToString(st) == u)
            return st;
    }
    return UpdateState::Idle;
}

QString readTrimmedTextFile(const QString &path)
{
    if (path.isEmpty())
        return {};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QString::fromUtf8(f.readAll()).trimmed();
}

} // namespace

UpdateManager::UpdateManager(UpdateConfig config, RepLauncher::LogManager *logger)
    : m_config(std::move(config))
    , m_logger(logger)
    , m_git(logger)
    , m_builder(logger)
    , m_data(logger)
    , m_selfUpdate(logger)
{
}

void UpdateManager::cancel()
{
    m_builder.cancel();
}

QString UpdateManager::lockFilePath() const
{
    return QDir(m_config.stateDir).filePath(QStringLiteral("updater.lock"));
}

QString UpdateManager::stateFilePath() const
{
    return QDir(m_config.stateDir).filePath(QStringLiteral("state.json"));
}

QString UpdateManager::historyFilePath() const
{
    return QDir(m_config.stateDir).filePath(QStringLiteral("history.json"));
}

bool UpdateManager::writeMaintenanceMarker(const QString &markerPath,
                                           const QString &txId,
                                           const QString &phase,
                                           const QString &reason,
                                           QString *errorOut)
{
    if (markerPath.trimmed().isEmpty())
        return true;
    const QFileInfo fi(markerPath);
    QDir().mkpath(fi.absolutePath());

    QJsonObject obj;
    obj.insert(QStringLiteral("transactionId"), txId);
    obj.insert(QStringLiteral("updaterPid"), static_cast<qint64>(QCoreApplication::applicationPid()));
    obj.insert(QStringLiteral("updaterStartTicks"),
               static_cast<qint64>(RepLauncher::ProcessManager::readProcessStartTimeTicks(
                   QCoreApplication::applicationPid())));
    obj.insert(QStringLiteral("createdAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    obj.insert(QStringLiteral("phase"), phase);
    obj.insert(QStringLiteral("reason"), reason);

    QSaveFile f(markerPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text) ||
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented)) < 0 ||
        !f.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("No se pudo escribir marcador de mantenimiento %1: %2")
                            .arg(markerPath, f.errorString());
        return false;
    }
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(markerPath).constData(), 0640);
#endif
    return true;
}

bool UpdateManager::removeMaintenanceMarker(const QString &markerPath)
{
    if (markerPath.trimmed().isEmpty() || !QFileInfo::exists(markerPath))
        return true;
    return QFile::remove(markerPath);
}

int UpdateManager::cleanupStagingTransactions(const QString &stagingDir, const QString &keepTxId)
{
    if (stagingDir.trimmed().isEmpty() || !UpdateConfig::isSafeAbsolutePath(stagingDir))
        return 0;
    QDir dir(stagingDir);
    if (!dir.exists())
        return 0;

    int removed = 0;
    const QStringList entries = dir.entryList({QStringLiteral("tx-*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : entries) {
        if (!keepTxId.isEmpty() && name == keepTxId)
            continue;
        if (QDir(dir.filePath(name)).removeRecursively())
            ++removed;
    }
    return removed;
}

QJsonObject UpdateManager::recordToJson(const UpdateTransactionRecord &rec)
{
    auto mapToObj = [](const QMap<QString, QString> &m) {
        QJsonObject o;
        for (auto it = m.begin(); it != m.end(); ++it)
            o.insert(it.key(), it.value());
        return o;
    };

    QJsonObject obj;
    obj.insert(QStringLiteral("transactionId"), rec.transactionId);
    obj.insert(QStringLiteral("startedAtUtc"), rec.startedAtUtc);
    obj.insert(QStringLiteral("finishedAtUtc"), rec.finishedAtUtc);
    obj.insert(QStringLiteral("state"), updateStateToString(rec.state));
    obj.insert(QStringLiteral("previousCommits"), mapToObj(rec.previousCommits));
    obj.insert(QStringLiteral("targetCommits"), mapToObj(rec.targetCommits));
    obj.insert(QStringLiteral("affectedComponents"), QJsonArray::fromStringList(rec.affectedComponents));
    obj.insert(QStringLiteral("buildSummary"), rec.buildSummary);
    obj.insert(QStringLiteral("validationSummary"), rec.validationSummary);
    obj.insert(QStringLiteral("backupPath"), rec.backupPath);
    obj.insert(QStringLiteral("backupSha256"), rec.backupSha256);
    obj.insert(QStringLiteral("previousReleaseId"), rec.previousReleaseId);
    obj.insert(QStringLiteral("activatedReleaseId"), rec.activatedReleaseId);
    obj.insert(QStringLiteral("selfUpdatePending"), rec.selfUpdatePending);
    obj.insert(QStringLiteral("selfUpdateCompleted"), rec.selfUpdateCompleted);
    obj.insert(QStringLiteral("rollbackPerformed"), rec.rollbackPerformed);
    obj.insert(QStringLiteral("databaseRestoredOnRollback"), rec.databaseRestoredOnRollback);
    obj.insert(QStringLiteral("restoredReleaseId"), rec.restoredReleaseId);
    obj.insert(QStringLiteral("failureReason"), rec.failureReason);
    return obj;
}

UpdateTransactionRecord UpdateManager::recordFromJson(const QJsonObject &obj)
{
    auto objToMap = [](const QJsonObject &o) {
        QMap<QString, QString> m;
        for (auto it = o.begin(); it != o.end(); ++it)
            m.insert(it.key(), it.value().toString());
        return m;
    };

    UpdateTransactionRecord rec;
    rec.transactionId = obj.value(QStringLiteral("transactionId")).toString();
    rec.startedAtUtc = obj.value(QStringLiteral("startedAtUtc")).toString();
    rec.finishedAtUtc = obj.value(QStringLiteral("finishedAtUtc")).toString();
    rec.state = parseUpdateState(obj.value(QStringLiteral("state")).toString());
    rec.previousCommits = objToMap(obj.value(QStringLiteral("previousCommits")).toObject());
    rec.targetCommits = objToMap(obj.value(QStringLiteral("targetCommits")).toObject());
    for (const QJsonValue &v : obj.value(QStringLiteral("affectedComponents")).toArray())
        rec.affectedComponents.append(v.toString());
    rec.buildSummary = obj.value(QStringLiteral("buildSummary")).toString();
    rec.validationSummary = obj.value(QStringLiteral("validationSummary")).toString();
    rec.backupPath = obj.value(QStringLiteral("backupPath")).toString();
    rec.backupSha256 = obj.value(QStringLiteral("backupSha256")).toString();
    rec.previousReleaseId = obj.value(QStringLiteral("previousReleaseId")).toString();
    rec.activatedReleaseId = obj.value(QStringLiteral("activatedReleaseId")).toString();
    rec.selfUpdatePending = obj.value(QStringLiteral("selfUpdatePending")).toBool();
    rec.selfUpdateCompleted = obj.value(QStringLiteral("selfUpdateCompleted")).toBool();
    rec.rollbackPerformed = obj.value(QStringLiteral("rollbackPerformed")).toBool();
    rec.databaseRestoredOnRollback = obj.value(QStringLiteral("databaseRestoredOnRollback")).toBool();
    rec.restoredReleaseId = obj.value(QStringLiteral("restoredReleaseId")).toString();
    rec.failureReason = obj.value(QStringLiteral("failureReason")).toString();
    return rec;
}

bool UpdateManager::saveState(const UpdateTransactionRecord &rec) const
{
    QDir().mkpath(m_config.stateDir);
    RepLauncher::ConfigManager::hardenDirPermissions(m_config.stateDir);

    QSaveFile f(stateFilePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text) ||
        f.write(QJsonDocument(recordToJson(rec)).toJson(QJsonDocument::Indented)) < 0 ||
        !f.commit()) {
        return false;
    }
    RepLauncher::ConfigManager::hardenFilePermissions(stateFilePath());
    return true;
}

bool UpdateManager::appendHistory(const UpdateTransactionRecord &rec) const
{
    QDir().mkpath(m_config.stateDir);
    RepLauncher::ConfigManager::hardenDirPermissions(m_config.stateDir);

    QJsonArray arr;
    QFile existing(historyFilePath());
    if (existing.open(QIODevice::ReadOnly))
        arr = QJsonDocument::fromJson(existing.readAll()).array();
    existing.close();

    arr.append(recordToJson(rec));
    while (arr.size() > 100)
        arr.removeFirst();

    QSaveFile f(historyFilePath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text) ||
        f.write(QJsonDocument(arr).toJson(QJsonDocument::Indented)) < 0 ||
        !f.commit()) {
        return false;
    }
    RepLauncher::ConfigManager::hardenFilePermissions(historyFilePath());
    return true;
}

void UpdateManager::transitionTo(UpdateTransactionRecord &rec, UpdateState newState, const QString &reason) const
{
    rec.state = newState;
    if (!reason.isEmpty())
        rec.failureReason = reason;
    if (isTerminalState(newState))
        rec.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    saveState(rec);
    if (m_logger) {
        m_logger->info(QStringLiteral("UpdateManager"),
                       QStringLiteral("tx=%1 -> %2%3")
                           .arg(rec.transactionId,
                                updateStateToString(newState),
                                reason.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(reason)));
    }
}

UpdateTransactionRecord UpdateManager::readLastState() const
{
    QFile f(stateFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return recordFromJson(QJsonDocument::fromJson(f.readAll()).object());
}

bool UpdateManager::hasInterruptedTransaction(UpdateTransactionRecord *recordOut) const
{
    const UpdateTransactionRecord last = readLastState();
    const bool interrupted = !last.transactionId.isEmpty() && !isTerminalState(last.state);
    if (recordOut && interrupted)
        *recordOut = last;
    return interrupted;
}

QList<UpdateTransactionRecord> UpdateManager::readHistory() const
{
    QList<UpdateTransactionRecord> list;
    QFile f(historyFilePath());
    if (!f.open(QIODevice::ReadOnly))
        return list;
    const QJsonArray arr = QJsonDocument::fromJson(f.readAll()).array();
    for (const QJsonValue &v : arr)
        list.append(recordFromJson(v.toObject()));
    return list;
}

bool UpdateManager::verifyHealthWithMonitor(const QUrl &baseUrl, int timeoutMs, QString *detailOut) const
{
    if (!baseUrl.isValid() || baseUrl.isEmpty())
        return true;

    RepLauncher::BackendMonitor monitor;
    QEventLoop loop;
    bool healthy = false;
    QString detail;

    monitor.waitUntilReady(
        baseUrl,
        200,
        qMax(1000, timeoutMs),
        []() { return true; },
        [&](const RepLauncher::ProbeResult &p, bool timedOut, bool) {
            healthy = (!timedOut && p.status == RepLauncher::ProbeStatus::RepHealthy);
            detail = timedOut ? QStringLiteral("Timeout en health check post-activación") : p.detail;
            loop.quit();
        });
    loop.exec();

    if (detailOut)
        *detailOut = detail;
    return healthy;
}

bool UpdateManager::setBackendMaintenance(const QUrl &baseUrl,
                                          const QString &tokenPath,
                                          bool enabled,
                                          int drainTimeoutMs,
                                          bool *drainedOut,
                                          QString *detailOut) const
{
    if (drainedOut)
        *drainedOut = true;
    if (!baseUrl.isValid() || baseUrl.isEmpty())
        return true;

    QUrl url(baseUrl);
    QString basePath = url.path();
    while (basePath.endsWith(QLatin1Char('/')))
        basePath.chop(1);
    url.setPath(basePath + QStringLiteral("/api/admin/system/maintenance"));

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(qMax(5000, drainTimeoutMs + 5000));
    const QString token = readTrimmedTextFile(tokenPath);
    if (!token.isEmpty())
        req.setRawHeader("X-Rep-Maintenance-Token", token.toUtf8());

    QJsonObject payload;
    payload.insert(QStringLiteral("enabled"), enabled);
    if (enabled)
        payload.insert(QStringLiteral("drainTimeoutMs"), qBound(100, drainTimeoutMs, 120000));

    QNetworkAccessManager nam;
    QNetworkReply *reply = nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    const auto err = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (err != QNetworkReply::NoError || status < 200 || status >= 300) {
        if (detailOut)
            *detailOut = QStringLiteral("Error comunicando mantenimiento HTTP %1: %2 %3")
                             .arg(status)
                             .arg(errStr, QString::fromUtf8(body).left(200));
        return false;
    }

    const QJsonObject resp = QJsonDocument::fromJson(body).object();
    const bool drained = resp.value(QStringLiteral("drained")).toBool(true);
    if (drainedOut)
        *drainedOut = drained;
    if (detailOut) {
        *detailOut = QStringLiteral("maintenance=%1 drained=%2 inFlight=%3")
                         .arg(resp.value(QStringLiteral("maintenance")).toBool() ? QStringLiteral("true") : QStringLiteral("false"),
                              drained ? QStringLiteral("true") : QStringLiteral("false"))
                         .arg(resp.value(QStringLiteral("inFlightRequests")).toInt());
    }
    return true;
}

bool UpdateManager::exitMaintenanceRecovery(const QString &markerPath,
                                            const QUrl &baseUrl,
                                            const QString &tokenPath,
                                            QString *detailOut) const
{
    removeMaintenanceMarker(markerPath);
    if (baseUrl.isValid() && !baseUrl.isEmpty()) {
        bool drained = true;
        return setBackendMaintenance(baseUrl, tokenPath, false, 5000, &drained, detailOut);
    }
    return true;
}

UpdateTransactionRecord UpdateManager::runUpdate(const UpdateRunOptions &opts)
{
    UpdateTransactionRecord rec;
    rec.transactionId = QStringLiteral("tx-%1").arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    rec.startedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    QDir().mkpath(m_config.stateDir);
    RepLauncher::ConfigManager::hardenDirPermissions(m_config.stateDir);

    // 0. Lock exclusivo anti-concurrencia (staleLockTime=1h evita bloqueo permanente tras crash+reciclaje PID)
    QLockFile lock(lockFilePath());
    lock.setStaleLockTime(3600000);
    if (!lock.tryLock(0)) {
        rec.state = UpdateState::ActivationFailed;
        rec.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        rec.failureReason = QStringLiteral("Ya existe otra operación de actualización en curso (updater.lock ocupado)");
        return rec;
    }

    // Recuperación automática de transacciones interrumpidas: limpiar staging/tx-* huérfanos
    UpdateTransactionRecord prevInterrupted;
    if (hasInterruptedTransaction(&prevInterrupted)) {
        const int cleaned = cleanupStagingTransactions(m_config.stagingDir);
        if (m_logger) {
            m_logger->warn(QStringLiteral("UpdateManager"),
                           QStringLiteral("Recuperando transacción interrumpida %1 (estado=%2); limpiados %3 staging/tx-*")
                               .arg(prevInterrupted.transactionId, updateStateToString(prevInterrupted.state))
                               .arg(cleaned));
        }
    }

    auto finishAndArchive = [&](UpdateState finalState, const QString &reason = {}) -> UpdateTransactionRecord {
        transitionTo(rec, finalState, reason);
        appendHistory(rec);
        cleanupStagingTransactions(m_config.stagingDir);
        lock.unlock();
        return rec;
    };

    if (!m_config.enabled)
        return finishAndArchive(UpdateState::UpdateCancelled, QStringLiteral("Actualizaciones deshabilitadas en update.conf"));

    // 1. CHECKING & FETCHING
    transitionTo(rec, UpdateState::Checking);
    transitionTo(rec, UpdateState::Fetching);

    QList<GitCheckResult> gitResults;
    bool anyUpdate = false;
    for (const RepoTarget &repo : m_config.repositories) {
        const GitCheckResult r = m_git.checkForUpdates(repo, m_config.fetchTimeoutSec * 1000, m_config.verifyCommitSignatures);
        if (!r.localCommit.isEmpty())
            rec.previousCommits.insert(repo.name, r.localCommit);
        if (!r.remoteCommit.isEmpty())
            rec.targetCommits.insert(repo.name, r.remoteCommit);

        if (r.status == GitStatus::NoConnection)
            return finishAndArchive(UpdateState::NoConnection, r.message);
        if (r.status == GitStatus::LocalChanges)
            return finishAndArchive(UpdateState::LocalChanges, r.message);
        if (r.status != GitStatus::UpToDate && r.status != GitStatus::UpdateAvailable)
            return finishAndArchive(UpdateState::ValidationFailed, r.message);

        if (r.status == GitStatus::UpdateAvailable)
            anyUpdate = true;
        gitResults.append(r);
    }

    if (!anyUpdate)
        return finishAndArchive(UpdateState::NoUpdates, QStringLiteral("Todos los repositorios están actualizados"));

    // 2. ANALYZING
    transitionTo(rec, UpdateState::Analyzing);
    const ChangeImpact impact = ChangeAnalyzer::analyze(m_config.topology, gitResults);
    if (impact.rebuildBackend) rec.affectedComponents.append(QStringLiteral("backend"));
    if (impact.rebuildDesktopClient) rec.affectedComponents.append(QStringLiteral("desktop"));
    if (impact.selfUpdateLauncher) rec.affectedComponents.append(QStringLiteral("launcher"));
    if (impact.selfUpdateUpdater) rec.affectedComponents.append(QStringLiteral("updater"));
    if (impact.runMigrations) rec.affectedComponents.append(QStringLiteral("migrations"));
    rec.selfUpdatePending = (impact.selfUpdateLauncher || impact.selfUpdateUpdater);

    if (!impact.requiresAnyBuildOrAction()) {
        if (opts.activate) {
            for (const GitCheckResult &gr : gitResults) {
                if (gr.status != GitStatus::UpdateAvailable)
                    continue;
                for (const RepoTarget &rt : m_config.repositories) {
                    if (rt.name == gr.repoName) {
                        QString ffErr;
                        m_git.advanceFastForwardOnly(rt, gr.localCommit, gr.remoteCommit, &ffErr);
                    }
                }
            }
        }
        rec.buildSummary = impact.summary();
        return finishAndArchive(UpdateState::Success);
    }

    // 3. PREPARING — exportar commits exactos e inmutables a staging/transaction-XXX/source
    transitionTo(rec, UpdateState::Preparing);
    const QString txDir = QDir(m_config.stagingDir).filePath(rec.transactionId);
    const QString srcDir = QDir(txDir).filePath(QStringLiteral("source"));
    QDir().mkpath(srcDir);

    QString backendSrcDir;
    QString clientSrcDir;
    for (const GitCheckResult &gr : gitResults) {
        const QString targetCommit = !gr.remoteCommit.isEmpty() ? gr.remoteCommit : gr.localCommit;
        const QString subDst = (m_config.topology == RepoTopology::Monorepo)
                                   ? srcDir
                                   : QDir(srcDir).filePath(gr.repoName);
        QString expErr;
        if (!m_git.exportCommitToDirectory(gr.repoPath, targetCommit, subDst, &expErr))
            return finishAndArchive(UpdateState::BuildFailed, expErr);

        if (m_config.topology == RepoTopology::Monorepo) {
            backendSrcDir = QDir(srcDir).filePath(QStringLiteral("backend"));
            clientSrcDir = QDir(srcDir).filePath(QStringLiteral("cliente"));
        } else if (gr.repoName == QLatin1String("backend")) {
            backendSrcDir = subDst;
        } else {
            clientSrcDir = subDst;
        }
    }

    // 4. BUILDING (con caché incremental persistente en staging/cache/ para Intel Celeron N4500)
    transitionTo(rec, UpdateState::Building);
    BuildRequest breq;
    breq.transactionId = rec.transactionId;
    breq.transactionDir = txDir;
    breq.backendSourceDir = backendSrcDir;
    breq.clientSourceDir = clientSrcDir;
    breq.persistentCargoTargetDir = QDir(m_config.stagingDir).filePath(QStringLiteral("cache/cargo-target"));
    breq.persistentCmakeBuildDir = QDir(m_config.stagingDir).filePath(QStringLiteral("cache/cmake-build"));
    breq.impact = impact;
    breq.config = m_config;
    breq.runBackendTests = opts.runBackendTests;
    breq.runClientTests = opts.runClientTests;
    breq.cargoOffline = opts.cargoOffline;
    breq.cargoLocked = opts.cargoLocked;
    breq.minFreeDiskMb = opts.minFreeDiskMb;
    breq.cargoBin = opts.cargoBin;
    breq.cmakeBin = opts.cmakeBin;
    breq.ctestBin = opts.ctestBin;

    const BuildResult bres = m_builder.build(breq);
    if (!bres.ok) {
        rec.buildSummary = bres.errorMessage;
        return finishAndArchive(bres.cancelled ? UpdateState::UpdateCancelled : UpdateState::BuildFailed,
                                bres.errorMessage);
    }
    rec.buildSummary = QStringLiteral("Compilados: ") + bres.builtComponents.join(QStringLiteral(", "));

    // 5. VALIDATING — empaquetar versión inmutable y validar SHA-256 + ldd
    transitionTo(rec, UpdateState::Validating);
    const QString currentLink = !opts.currentLinkPath.isEmpty()
                                    ? opts.currentLinkPath
                                    : QDir(QFileInfo(m_config.versionsDir).absolutePath()).filePath(QStringLiteral("current"));
    ReleaseManager releases(m_config.versionsDir, currentLink, m_logger);
    rec.previousReleaseId = releases.activeReleaseId();

    const QString releaseId = QStringLiteral("release-%1")
                                  .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    ReleaseManifest manifest;
    QString relErr;
    if (!releases.createRelease(releaseId, rec.transactionId, rec.targetCommits, bres, &manifest, &relErr) ||
        !releases.validateRelease(releaseId, &relErr)) {
        rec.validationSummary = relErr;
        return finishAndArchive(UpdateState::ValidationFailed, relErr);
    }
    rec.validationSummary = QStringLiteral("Versión %1 validada (%2 artefactos SHA-256 OK)")
                                .arg(releaseId)
                                .arg(manifest.artifactSha256.size());

    if (!opts.activate) {
        rec.activatedReleaseId = QStringLiteral("(pendiente: %1)").arg(releaseId);
        return finishAndArchive(UpdateState::Success);
    }

    // 6. DRY-RUN SQLx con el binario candidato sobre copia aislada (si BD es accesible y hay migraciones)
    const bool hasDirectDb = !opts.sqliteDbPath.isEmpty() && QFileInfo(opts.sqliteDbPath).isReadable();
    const QString candidateServerBin = QDir(releases.releaseDirPath(releaseId)).filePath(QStringLiteral("bin/rep-server"));
    const QStringList beforeSqlx = hasDirectDb ? DataProtectionManager::listSqlxMigrations(opts.sqliteDbPath) : QStringList{};

    if (hasDirectDb && impact.runMigrations && QFileInfo(candidateServerBin).isExecutable()) {
        transitionTo(rec, UpdateState::BackupRequired);
        const MigrationDryRunResult dry = m_data.dryRunMigrationsWithCandidate(
            opts.sqliteDbPath,
            candidateServerBin,
            opts.backupDir,
            opts.backendRunning,
            m_config.backupRequiredBeforeMigration,
            7);
        if (dry.backupCreated) {
            rec.backupPath = dry.backup.backupPath;
            rec.backupSha256 = dry.backup.sha256;
        }
        if (!dry.ok) {
            return finishAndArchive(dry.backupCreated ? UpdateState::MigrationFailed : UpdateState::BackupFailed,
                                    dry.errorMessage);
        }
    }

    // 7. ENTRADA EN MANTENIMIENTO (marcador persistente + drenado atómico HTTP)
    const auto abortBeforeStop = [&](UpdateState st, const QString &reason) -> UpdateTransactionRecord {
        removeMaintenanceMarker(opts.maintenanceMarkerPath);
        if (opts.backendRunning && opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
            bool ignored = false;
            setBackendMaintenance(opts.healthCheckBaseUrl, opts.maintenanceTokenPath, false, 5000, &ignored, nullptr);
        }
        return finishAndArchive(st, reason);
    };

    QString markerErr;
    if (!writeMaintenanceMarker(opts.maintenanceMarkerPath, rec.transactionId,
                                QStringLiteral("draining"),
                                QStringLiteral("Ventana de actualización %1").arg(releaseId),
                                &markerErr)) {
        return finishAndArchive(UpdateState::ActivationFailed, markerErr);
    }

    if (opts.backendRunning && opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
        bool drained = false;
        QString maintDetail;
        if (!setBackendMaintenance(opts.healthCheckBaseUrl, opts.maintenanceTokenPath, true,
                                   opts.drainTimeoutMs, &drained, &maintDetail)) {
            return abortBeforeStop(UpdateState::ActivationFailed,
                                   QStringLiteral("No se pudo activar modo mantenimiento en backend: %1").arg(maintDetail));
        }
        if (!drained) {
            return abortBeforeStop(UpdateState::UpdateCancelled,
                                   QStringLiteral("Timeout drenando operaciones activas (%1); actualización pospuesta").arg(maintDetail));
        }
    }

    // 8. BACKUP OBLIGATORIO (delegado vía usuario `rep` o directo si aún no se creó)
    if (rec.backupPath.isEmpty()) {
        if (opts.backupCommandHook) {
            transitionTo(rec, UpdateState::BackupRequired);
            QString delegatedBakPath, bakErr;
            if (!opts.backupCommandHook(&delegatedBakPath, &bakErr))
                return abortBeforeStop(UpdateState::BackupFailed, bakErr);
            rec.backupPath = delegatedBakPath;
        } else if (hasDirectDb && !opts.backupDir.isEmpty()) {
            transitionTo(rec, UpdateState::BackupRequired);
            const ProtectedBackupRecord bak = m_data.createVerifiedBackup(
                opts.sqliteDbPath, opts.backupDir, opts.backendRunning, 7, m_config.stateDir);
            if (!bak.ok)
                return abortBeforeStop(UpdateState::BackupFailed, bak.errorMessage);
            rec.backupPath = bak.backupPath;
            rec.backupSha256 = bak.sha256;
        }
    }

    // 9. PARADA SEGURA DEL BACKEND + ACTIVACIÓN ATÓMICA DE `/opt/rep/current`
    transitionTo(rec, UpdateState::Activating);
    writeMaintenanceMarker(opts.maintenanceMarkerPath, rec.transactionId,
                           QStringLiteral("activating"),
                           QStringLiteral("Activando %1").arg(releaseId));

    if (opts.stopServiceHook) {
        QString stopErr;
        if (!opts.stopServiceHook(releaseId, &stopErr))
            return abortBeforeStop(UpdateState::ActivationFailed,
                                   QStringLiteral("Error deteniendo servicio antes de activar: %1").arg(stopErr));
    }

    QString actErr;
    if (!releases.activateRelease(releaseId, &actErr)) {
        // Si falló antes de cambiar el symlink, intentar arrancar el servicio previo;
        // solo retirar el marcador si el servicio previo logra recuperarse.
        bool prevRecovered = true;
        if (opts.startServiceHook && !rec.previousReleaseId.isEmpty()) {
            QString dummy;
            prevRecovered = opts.startServiceHook(rec.previousReleaseId, &dummy);
        }
        if (prevRecovered)
            return abortBeforeStop(UpdateState::ActivationFailed, actErr);
        return finishAndArchive(UpdateState::ActivationFailed, actErr);
    }
    rec.activatedReleaseId = releaseId;

    // 10. INICIO DEL SERVICIO (el backend arranca en modo mantenimiento y ejecuta migraciones SQLx) + HEALTH CHECK
    transitionTo(rec, UpdateState::HealthCheck);
    writeMaintenanceMarker(opts.maintenanceMarkerPath, rec.transactionId,
                           QStringLiteral("health_check"),
                           QStringLiteral("Verificando salud de %1").arg(releaseId));

    bool healthOk = true;
    QString healthErr;
    if (opts.startServiceHook) {
        if (!opts.startServiceHook(releaseId, &healthErr))
            healthOk = false;
    } else if (opts.restartServiceHook) {
        if (!opts.restartServiceHook(releaseId, &healthErr))
            healthOk = false;
    }

    if (healthOk && opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
        healthOk = verifyHealthWithMonitor(opts.healthCheckBaseUrl, m_config.healthCheckTimeoutSec * 1000, &healthErr);
    }

    if (!healthOk) {
        // ROLLBACK AUTOMÁTICO (mantiene marcador durante toda la recuperación)
        writeMaintenanceMarker(opts.maintenanceMarkerPath, rec.transactionId,
                               QStringLiteral("rollback"),
                               QStringLiteral("Revertiendo por fallo de salud: %1").arg(healthErr));

        if (m_config.rollbackEnabled && !rec.previousReleaseId.isEmpty()) {
            if (opts.stopServiceHook) {
                QString dummy;
                opts.stopServiceHook(releaseId, &dummy);
            }

            QString restoredId, rbErr;
            if (releases.rollbackToPrevious(&restoredId, &rbErr)) {
                rec.rollbackPerformed = true;
                rec.restoredReleaseId = restoredId;

                // Solo restaurar BD si:
                //  1. La ventana de mantenimiento estuvo protegida con marcador (cero tráfico de usuarios)
                //  2. Existen cambios de esquema SQLx o daño físico detectado antes de pasar health check
                const bool maintenanceProtected = !opts.maintenanceMarkerPath.trimmed().isEmpty();
                if (maintenanceProtected && hasDirectDb && !rec.backupPath.isEmpty()) {
                    const QStringList afterFailedSqlx = DataProtectionManager::listSqlxMigrations(opts.sqliteDbPath);
                    QString intErr;
                    const bool dbDamaged = !m_data.verifyDatabase(opts.sqliteDbPath, &intErr);
                    if (dbDamaged || afterFailedSqlx != beforeSqlx) {
                        QString restoreErr;
                        if (m_data.restoreFromBackup(rec.backupPath, opts.sqliteDbPath, rec.backupSha256,
                                                     /*backendRunning=*/false, &restoreErr)) {
                            rec.databaseRestoredOnRollback = true;
                        } else if (m_logger) {
                            m_logger->error(QStringLiteral("UpdateManager"),
                                            QStringLiteral("No se pudo restaurar BD tras rollback: %1").arg(restoreErr));
                        }
                    }
                }

                bool prevStarted = true;
                QString prevStartErr;
                if (opts.startServiceHook)
                    prevStarted = opts.startServiceHook(restoredId, &prevStartErr);
                else if (opts.restartServiceHook)
                    prevStarted = opts.restartServiceHook(restoredId, &prevStartErr);

                bool prevHealthy = prevStarted;
                if (prevHealthy && opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
                    QString prevHealthErr;
                    prevHealthy = verifyHealthWithMonitor(opts.healthCheckBaseUrl,
                                                          m_config.healthCheckTimeoutSec * 1000, &prevHealthErr);
                }

                // Solo retirar el marcador si la versión restaurada superó el health check
                if (prevHealthy) {
                    removeMaintenanceMarker(opts.maintenanceMarkerPath);
                    if (opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
                        bool ignored = false;
                        setBackendMaintenance(opts.healthCheckBaseUrl, opts.maintenanceTokenPath,
                                              false, 5000, &ignored, nullptr);
                    }
                }

                return finishAndArchive(
                    UpdateState::Rollback,
                    QStringLiteral("Health check falló (%1); rollback restauró %2%3")
                        .arg(healthErr, restoredId,
                             rec.databaseRestoredOnRollback ? QStringLiteral(" + BD restaurada") : QString()));
            }
        }
        return finishAndArchive(UpdateState::ActivationFailed,
                                QStringLiteral("Health check post-activación falló: %1").arg(healthErr));
    }

    // 11. SELF-UPDATE DE `rep-updater` (solo después de confirmar salud del release/backend)
    if (opts.enableSelfUpdate && impact.selfUpdateUpdater && !opts.updaterTargetBinaryPath.isEmpty()) {
        const QString stagedUpdater = QDir(releases.releaseDirPath(releaseId)).filePath(QStringLiteral("bin/rep-updater"));
        if (QFileInfo(stagedUpdater).isExecutable()) {
            SelfUpdateRequest sreq;
            sreq.componentName = QStringLiteral("rep-updater");
            sreq.candidateBinaryPath = stagedUpdater;
            sreq.targetBinaryPath = opts.updaterTargetBinaryPath;
            sreq.expectedSha256 = manifest.artifactSha256.value(QStringLiteral("rep-updater"));
            sreq.preCheckArgs = {QStringLiteral("--version")};
            sreq.postActivateVerifyArgs = {QStringLiteral("info")};
            const SelfUpdateResult sres = m_selfUpdate.applySelfUpdate(sreq);
            rec.selfUpdateCompleted = sres.ok;
            if (!sres.ok && m_logger) {
                m_logger->warn(QStringLiteral("UpdateManager"),
                               QStringLiteral("Self-update de rep-updater falló (release activo intacto): %1")
                                   .arg(sres.errorMessage));
            }
        }
    }

    // 12. RETIRAR MARCADOR Y SALIR DE MANTENIMIENTO (solo tras health check OK)
    removeMaintenanceMarker(opts.maintenanceMarkerPath);
    if (opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
        bool ignored = false;
        setBackendMaintenance(opts.healthCheckBaseUrl, opts.maintenanceTokenPath, false, 5000, &ignored, nullptr);
    }

    // 13. Sincronizar repositorios locales en fast-forward solo tras verificación exitosa
    for (const GitCheckResult &gr : gitResults) {
        if (gr.status != GitStatus::UpdateAvailable)
            continue;
        for (const RepoTarget &rt : m_config.repositories) {
            if (rt.name == gr.repoName) {
                QString ffErr;
                m_git.advanceFastForwardOnly(rt, gr.localCommit, gr.remoteCommit, &ffErr);
            }
        }
    }

    releases.pruneOldReleases(m_config.keepPreviousVersions);
    return finishAndArchive(UpdateState::Success);
}

UpdateTransactionRecord UpdateManager::performManualRollback(
    const QString &currentLinkPath,
    const std::function<bool(const QString &, QString *)> &restartHook,
    const QUrl &healthCheckUrl,
    const QString &maintenanceMarkerPath,
    const QString &maintenanceTokenPath)
{
    UpdateTransactionRecord rec;
    rec.transactionId = QStringLiteral("rb-%1").arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    rec.startedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    QDir().mkpath(m_config.stateDir);
    QLockFile lock(lockFilePath());
    lock.setStaleLockTime(3600000);
    if (!lock.tryLock(0)) {
        rec.state = UpdateState::ActivationFailed;
        rec.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        rec.failureReason = QStringLiteral("Otra operación de actualización está en curso");
        return rec;
    }

    ReleaseManager releases(m_config.versionsDir, currentLinkPath, m_logger);
    rec.previousReleaseId = releases.activeReleaseId();

    writeMaintenanceMarker(maintenanceMarkerPath, rec.transactionId,
                           QStringLiteral("rollback"), QStringLiteral("Rollback manual"));

    QString restoredId, err;
    if (!releases.rollbackToPrevious(&restoredId, &err)) {
        removeMaintenanceMarker(maintenanceMarkerPath);
        transitionTo(rec, UpdateState::ActivationFailed, err);
        appendHistory(rec);
        lock.unlock();
        return rec;
    }

    rec.rollbackPerformed = true;
    rec.restoredReleaseId = restoredId;
    rec.activatedReleaseId = restoredId;

    if (restartHook && !restartHook(restoredId, &err)) {
        transitionTo(rec, UpdateState::ActivationFailed, err);
        appendHistory(rec);
        lock.unlock();
        return rec;
    }
    if (healthCheckUrl.isValid() && !healthCheckUrl.isEmpty() &&
        !verifyHealthWithMonitor(healthCheckUrl, m_config.healthCheckTimeoutSec * 1000, &err)) {
        transitionTo(rec, UpdateState::ActivationFailed, err);
        appendHistory(rec);
        lock.unlock();
        return rec;
    }

    removeMaintenanceMarker(maintenanceMarkerPath);
    if (healthCheckUrl.isValid() && !healthCheckUrl.isEmpty()) {
        bool ignored = false;
        setBackendMaintenance(healthCheckUrl, maintenanceTokenPath, false, 5000, &ignored, nullptr);
    }

    transitionTo(rec, UpdateState::Rollback, QStringLiteral("Rollback manual completado hacia %1").arg(restoredId));
    appendHistory(rec);
    lock.unlock();
    return rec;
}

} // namespace RepUpdater
