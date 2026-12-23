#ifndef REP_LAUNCHER_GUI_CONTROLLER_H
#define REP_LAUNCHER_GUI_CONTROLLER_H

#include "ConfigManager.h"
#include "LauncherController.h"

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace RepLauncherGui {

/**
 * Controlador de interfaz gráfica para `rep-launcher-gui`.
 * Reutiliza directamente `replaunchercore` (ConfigManager, LauncherController,
 * SqliteBackupManager, BackendMonitor) y delega operaciones pesadas (arranque,
 * actualización, backup) fuera del hilo de interfaz para no bloquear la GUI.
 */
class LauncherGuiController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool backendHealthy READ backendHealthy NOTIFY statusChanged)
    Q_PROPERTY(QString backendSummary READ backendSummary NOTIFY statusChanged)
    Q_PROPERTY(qint64 backendPid READ backendPid NOTIFY statusChanged)
    Q_PROPERTY(QString serverUrl READ serverUrl NOTIFY statusChanged)
    Q_PROPERTY(QString hardwareInfo READ hardwareInfo CONSTANT)
    Q_PROPERTY(QString dataDir READ dataDir CONSTANT)
    Q_PROPERTY(QString backupDir READ backupDir CONSTANT)
    Q_PROPERTY(QString updateSummary READ updateSummary NOTIFY updateSummaryChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QStringList activityLog READ activityLog NOTIFY activityLogChanged)

public:
    explicit LauncherGuiController(QObject *parent = nullptr);

    bool backendHealthy() const { return m_backendHealthy; }
    QString backendSummary() const { return m_backendSummary; }
    qint64 backendPid() const { return m_backendPid; }
    QString serverUrl() const { return m_config.localProbeBaseUrl().toString(); }
    QString hardwareInfo() const;
    QString dataDir() const { return m_config.dataDirPath; }
    QString backupDir() const { return m_config.backupDirPath; }
    QString updateSummary() const { return m_updateSummary; }
    bool busy() const { return m_busy; }
    QStringList activityLog() const { return m_activityLog; }

    Q_INVOKABLE void refreshStatus();
    Q_INVOKABLE void startServerDetached();
    Q_INVOKABLE void stopServer();
    Q_INVOKABLE void launchDesktopClient();
    Q_INVOKABLE void createBackup();
    Q_INVOKABLE void checkUpdates();
    Q_INVOKABLE void loadUpdateHistory();

signals:
    void statusChanged();
    void updateSummaryChanged();
    void busyChanged();
    void activityLogChanged();
    void notification(const QString &message, const QString &level);

private:
    void appendLog(const QString &entry);
    void setBusy(bool b);
    QString findBinary(const QStringList &candidates) const;
    void runAsyncTool(const QString &label, const QString &program, const QStringList &args,
                      const std::function<void(int exitCode, const QString &stdOut, const QString &stdErr)> &onDone);

    RepLauncher::LauncherConfig m_config;
    RepLauncher::BackendMonitor m_monitor;
    bool m_probeInFlight = false;
    bool m_backendHealthy = false;
    QString m_backendSummary = QStringLiteral("Consultando estado…");
    qint64 m_backendPid = 0;
    QString m_updateSummary = QStringLiteral("Sin verificar");
    bool m_busy = false;
    QStringList m_activityLog;
    QTimer m_pollTimer;
};

} // namespace RepLauncherGui

#endif // REP_LAUNCHER_GUI_CONTROLLER_H
