#include "UpdateManager.h"
#include "ConfigManager.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QTimer>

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

} // namespace

UpdateManager::UpdateManager(UpdateConfig config, RepLauncher::LogManager *logger)
    : m_config(std::move(config))
    , m_logger(logger)
    , m_git(logger)
    , m_builder(logger)
    , m_data(logger)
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
    obj.insert(QStringLiteral("rollbackPerformed"), rec.rollbackPerformed);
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
    rec.rollbackPerformed = obj.value(QStringLiteral("rollbackPerformed")).toBool();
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
    // Limitar historial a las últimas 100 transacciones para acotar disco en Celeron N4500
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

UpdateTransactionRecord UpdateManager::runUpdate(const UpdateRunOptions &opts)
{
    UpdateTransactionRecord rec;
    rec.transactionId = QStringLiteral("tx-%1").arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    rec.startedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    QDir().mkpath(m_config.stateDir);
    RepLauncher::ConfigManager::hardenDirPermissions(m_config.stateDir);

    // 0. Lock exclusivo anti-concurrencia (Sección 12 y 14)
    QLockFile lock(lockFilePath());
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) {
        rec.state = UpdateState::ActivationFailed;
        rec.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        rec.failureReason = QStringLiteral("Ya existe otra operación de actualización en curso (updater.lock ocupado)");
        return rec;
    }

    auto finishAndArchive = [&](UpdateState finalState, const QString &reason = {}) -> UpdateTransactionRecord {
        transitionTo(rec, finalState, reason);
        appendHistory(rec);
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
        // Solo documentación o aplicación móvil: sincronizar fast-forward si se pidió activar, sin recompilar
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

    // 4. BUILDING
    transitionTo(rec, UpdateState::Building);
    BuildRequest breq;
    breq.transactionId = rec.transactionId;
    breq.transactionDir = txDir;
    breq.backendSourceDir = backendSrcDir;
    breq.clientSourceDir = clientSrcDir;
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

    // Si solo se pidió preparar/compilar (automatic_activation=false y sin --apply)
    if (!opts.activate) {
        rec.activatedReleaseId = QStringLiteral("(pendiente: %1)").arg(releaseId);
        return finishAndArchive(UpdateState::Success);
    }

    // 6. BACKUP_REQUIRED + MIGRACIONES (si existen datos SQLite y migraciones pendientes)
    const bool hasDb = !opts.sqliteDbPath.isEmpty() && QFileInfo::exists(opts.sqliteDbPath);
    if (hasDb && (impact.runMigrations || m_config.backupRequiredBeforeMigration)) {
        transitionTo(rec, UpdateState::BackupRequired);

        if (impact.runMigrations) {
            const QString migDir = QDir(backendSrcDir).filePath(QStringLiteral("migrations/sqlite"));
            if (QDir(migDir).exists()) {
                const MigrationResult mres = m_data.applyMigrations(
                    opts.sqliteDbPath, migDir, opts.backupDir,
                    opts.backendRunning, m_config.backupRequiredBeforeMigration, 7);
                if (mres.backupCreated) {
                    rec.backupPath = mres.backup.backupPath;
                    rec.backupSha256 = mres.backup.sha256;
                }
                if (!mres.ok)
                    return finishAndArchive(mres.backupCreated ? UpdateState::MigrationFailed : UpdateState::BackupFailed,
                                            mres.errorMessage);
            }
        } else if (!opts.backupDir.isEmpty()) {
            const ProtectedBackupRecord bak = m_data.createVerifiedBackup(
                opts.sqliteDbPath, opts.backupDir, opts.backendRunning, 7, m_config.stateDir);
            if (!bak.ok)
                return finishAndArchive(UpdateState::BackupFailed, bak.errorMessage);
            rec.backupPath = bak.backupPath;
            rec.backupSha256 = bak.sha256;
        }
    }

    // 7. ACTIVATING (intercambio atómico de enlace simbólico `current`)
    transitionTo(rec, UpdateState::Activating);
    QString actErr;
    if (!releases.activateRelease(releaseId, &actErr))
        return finishAndArchive(UpdateState::ActivationFailed, actErr);
    rec.activatedReleaseId = releaseId;

    // 8. HEALTH_CHECK (reinicio controlado + validación dual HTTP; rollback automático si falla)
    transitionTo(rec, UpdateState::HealthCheck);
    bool healthOk = true;
    QString healthErr;
    if (opts.restartServiceHook && !opts.restartServiceHook(releaseId, &healthErr)) {
        healthOk = false;
    } else if (opts.healthCheckBaseUrl.isValid() && !opts.healthCheckBaseUrl.isEmpty()) {
        healthOk = verifyHealthWithMonitor(opts.healthCheckBaseUrl, m_config.healthCheckTimeoutSec * 1000, &healthErr);
    }

    if (!healthOk) {
        if (m_config.rollbackEnabled && !rec.previousReleaseId.isEmpty()) {
            QString restoredId, rbErr;
            if (releases.rollbackToPrevious(&restoredId, &rbErr)) {
                rec.rollbackPerformed = true;
                rec.restoredReleaseId = restoredId;
                if (opts.restartServiceHook) {
                    QString restartPrevErr;
                    opts.restartServiceHook(restoredId, &restartPrevErr);
                }
                return finishAndArchive(UpdateState::Rollback,
                                        QStringLiteral("Health check falló (%1); rollback restauró %2").arg(healthErr, restoredId));
            }
        }
        return finishAndArchive(UpdateState::ActivationFailed,
                                QStringLiteral("Health check post-activación falló: %1").arg(healthErr));
    }

    // 9. Sincronizar repositorios locales en fast-forward solo tras verificación exitosa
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
    const QUrl &healthCheckUrl)
{
    UpdateTransactionRecord rec;
    rec.transactionId = QStringLiteral("rb-%1").arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
    rec.startedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    QDir().mkpath(m_config.stateDir);
    QLockFile lock(lockFilePath());
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0)) {
        rec.state = UpdateState::ActivationFailed;
        rec.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        rec.failureReason = QStringLiteral("Otra operación de actualización está en curso");
        return rec;
    }

    ReleaseManager releases(m_config.versionsDir, currentLinkPath, m_logger);
    rec.previousReleaseId = releases.activeReleaseId();

    QString restoredId, err;
    if (!releases.rollbackToPrevious(&restoredId, &err)) {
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

    transitionTo(rec, UpdateState::Rollback, QStringLiteral("Rollback manual completado hacia %1").arg(restoredId));
    appendHistory(rec);
    lock.unlock();
    return rec;
}

} // namespace RepUpdater
