#include "LauncherGuiController.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

namespace RepLauncherGui {

LauncherGuiController::LauncherGuiController(QObject *parent)
    : QObject(parent)
    , m_config(RepLauncher::ConfigManager::load(RepLauncher::LauncherMode::Server))
{
    m_pollTimer.setInterval(5000);
    connect(&m_pollTimer, &QTimer::timeout, this, &LauncherGuiController::refreshStatus);
    m_pollTimer.start();

    appendLog(QStringLiteral("REP Launcher GUI iniciado (%1)").arg(hardwareInfo()));
    refreshStatus();
}

QString LauncherGuiController::hardwareInfo() const
{
    return QStringLiteral("tier=%1 · %2 hilos · %3 MB RAM")
        .arg(m_config.hardware.tier)
        .arg(m_config.hardware.logicalCores)
        .arg(m_config.hardware.totalRamMb);
}

void LauncherGuiController::appendLog(const QString &entry)
{
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    m_activityLog.prepend(QStringLiteral("[%1] %2").arg(ts, entry));
    while (m_activityLog.size() > 80)
        m_activityLog.removeLast();
    emit activityLogChanged();
}

void LauncherGuiController::setBusy(bool b)
{
    if (m_busy == b)
        return;
    m_busy = b;
    emit busyChanged();
}

QString LauncherGuiController::findBinary(const QStringList &candidates) const
{
    for (const QString &c : candidates) {
        if (!c.isEmpty() && QFileInfo(c).isExecutable())
            return QFileInfo(c).absoluteFilePath();
    }
    return {};
}

void LauncherGuiController::runAsyncTool(
    const QString &label,
    const QString &program,
    const QStringList &args,
    const std::function<void(int, const QString &, const QString &)> &onDone)
{
    if (program.isEmpty()) {
        const QString msg = QStringLiteral("Binario no encontrado para %1").arg(label);
        appendLog(msg);
        emit notification(msg, QStringLiteral("error"));
        return;
    }

    setBusy(true);
    auto *proc = new QProcess(this);
    connect(proc, &QProcess::finished, this, [this, proc, label, onDone](int code, QProcess::ExitStatus) {
        const QString out = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
        const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        setBusy(false);
        if (onDone)
            onDone(code, out, err);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc, label](QProcess::ProcessError) {
        const QString msg = QStringLiteral("Error ejecutando %1: %2").arg(label, proc->errorString());
        appendLog(msg);
        emit notification(msg, QStringLiteral("error"));
        proc->deleteLater();
        setBusy(false);
    });
    proc->start(program, args);
}

void LauncherGuiController::refreshStatus()
{
    if (m_probeInFlight)
        return;
    m_probeInFlight = true;
    m_monitor.probeOnce(
        m_config.localProbeBaseUrl(),
        1200,
        [this](const RepLauncher::ProbeResult &probe) {
            m_probeInFlight = false;
            m_backendHealthy = (probe.status == RepLauncher::ProbeStatus::RepHealthy);
            m_backendSummary = probe.detail.isEmpty()
                                   ? (m_backendHealthy ? QStringLiteral("Backend REP saludable")
                                                       : QStringLiteral("Backend sin respuesta"))
                                   : probe.detail;
            emit statusChanged();
        });
}

void LauncherGuiController::startServerDetached()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString launcherBin = findBinary({
        QStringLiteral("/opt/rep/current/bin/rep-launcher"),
        QDir(appDir).filePath(QStringLiteral("rep-launcher")),
        QStringLiteral("/usr/local/bin/rep-launcher"),
    });
    if (launcherBin.isEmpty()) {
        emit notification(QStringLiteral("No se encontró el binario rep-launcher"), QStringLiteral("error"));
        return;
    }
    if (QProcess::startDetached(launcherBin, {QStringLiteral("--mode"), QStringLiteral("server"), QStringLiteral("start")})) {
        appendLog(QStringLiteral("Inicio del servidor solicitado vía %1").arg(launcherBin));
        emit notification(QStringLiteral("Iniciando servidor REP…"), QStringLiteral("info"));
        QTimer::singleShot(1500, this, &LauncherGuiController::refreshStatus);
    } else {
        emit notification(QStringLiteral("No se pudo iniciar rep-launcher"), QStringLiteral("error"));
    }
}

void LauncherGuiController::stopServer()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString launcherBin = findBinary({
        QStringLiteral("/opt/rep/current/bin/rep-launcher"),
        QDir(appDir).filePath(QStringLiteral("rep-launcher")),
        QStringLiteral("/usr/local/bin/rep-launcher"),
    });
    runAsyncTool(QStringLiteral("stop"), launcherBin,
                 {QStringLiteral("--mode"), QStringLiteral("server"), QStringLiteral("stop")},
                 [this](int code, const QString &out, const QString &err) {
                     const QString msg = !out.isEmpty() ? out : (!err.isEmpty() ? err : QStringLiteral("Servidor detenido"));
                     appendLog(msg);
                     emit notification(msg, code == 0 ? QStringLiteral("exito") : QStringLiteral("error"));
                     refreshStatus();
                 });
}

void LauncherGuiController::launchDesktopClient()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString clientBin = findBinary({
        m_config.clientBinaryPath,
        QStringLiteral("/opt/rep/current/bin/appRep"),
        QDir(appDir).filePath(QStringLiteral("appRep")),
    });
    if (clientBin.isEmpty()) {
        emit notification(QStringLiteral("No se encontró el cliente appRep"), QStringLiteral("error"));
        return;
    }
    if (QProcess::startDetached(clientBin, {}, QFileInfo(clientBin).absolutePath())) {
        appendLog(QStringLiteral("Cliente appRep iniciado (%1)").arg(clientBin));
    } else {
        emit notification(QStringLiteral("No se pudo abrir appRep"), QStringLiteral("error"));
    }
}

void LauncherGuiController::createBackup()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString launcherBin = findBinary({
        QStringLiteral("/opt/rep/current/bin/rep-launcher"),
        QDir(appDir).filePath(QStringLiteral("rep-launcher")),
        QStringLiteral("/usr/local/bin/rep-launcher"),
    });
    runAsyncTool(QStringLiteral("backup"), launcherBin,
                 {QStringLiteral("--mode"), QStringLiteral("server"), QStringLiteral("backup")},
                 [this](int code, const QString &out, const QString &err) {
                     const QString msg = code == 0 ? out : (err.isEmpty() ? out : err);
                     appendLog(msg);
                     emit notification(msg, code == 0 ? QStringLiteral("exito") : QStringLiteral("error"));
                 });
}

void LauncherGuiController::checkUpdates()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString updaterBin = findBinary({
        QStringLiteral("/opt/rep/updater/rep-updater"),
        QDir(appDir).filePath(QStringLiteral("rep-updater")),
        QStringLiteral("/usr/local/bin/rep-updater"),
    });
    runAsyncTool(QStringLiteral("rep-updater check"), updaterBin,
                 {QStringLiteral("check"), QStringLiteral("--json")},
                 [this](int code, const QString &out, const QString &err) {
                     if (code == 0) {
                         m_updateSummary = QStringLiteral("REP está actualizado");
                     } else if (code == 10) {
                         const QJsonObject obj = QJsonDocument::fromJson(out.toUtf8()).object();
                         const QString imp = obj.value(QStringLiteral("impact")).toObject().value(QStringLiteral("summary")).toString();
                         m_updateSummary = QStringLiteral("Actualización disponible (%1)").arg(imp);
                     } else {
                         m_updateSummary = QStringLiteral("Sin conexión o verificación omitida (código %1)").arg(code);
                     }
                     emit updateSummaryChanged();
                     appendLog(m_updateSummary + (err.isEmpty() ? QString() : QStringLiteral(" — ") + err.left(120)));
                     emit notification(m_updateSummary, code == 10 ? QStringLiteral("info") : (code == 0 ? QStringLiteral("exito") : QStringLiteral("error")));
                 });
}

void LauncherGuiController::loadUpdateHistory()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString updaterBin = findBinary({
        QStringLiteral("/opt/rep/updater/rep-updater"),
        QDir(appDir).filePath(QStringLiteral("rep-updater")),
        QStringLiteral("/usr/local/bin/rep-updater"),
    });
    runAsyncTool(QStringLiteral("rep-updater history"), updaterBin,
                 {QStringLiteral("history")},
                 [this](int code, const QString &out, const QString &err) {
                     if (code == 0 && !out.isEmpty()) {
                         for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
                             appendLog(QStringLiteral("Historial: ") + line);
                     } else {
                         appendLog(err.isEmpty() ? QStringLiteral("Sin historial de actualizaciones") : err);
                     }
                 });
}

} // namespace RepLauncherGui
