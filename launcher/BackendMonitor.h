#ifndef REP_LAUNCHER_BACKENDMONITOR_H
#define REP_LAUNCHER_BACKENDMONITOR_H

#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <functional>

namespace RepLauncher {

enum class ProbeStatus
{
    RepHealthy,     // /actuator/health == UP y /api/public/servidor == rep:servidor
    RepUnhealthy,   // Es REP, pero health no está UP (p. ej. 503 DOWN)
    ForeignService, // Respondió HTTP en el puerto, pero NO es un servidor REP
    Unreachable     // Conexión rechazada o timeout de red
};

struct ProbeResult
{
    ProbeStatus status = ProbeStatus::Unreachable;
    QString serverId;
    QString serverName;
    QString version;
    QString detail;
};

/**
 * Supervisa la disponibilidad e identidad real del backend REP por HTTP.
 *
 * Verifica SIEMPRE ambos endpoints:
 *   1. GET /actuator/health      -> HTTP 200 y {"status":"UP"}
 *   2. GET /api/public/servidor  -> HTTP 200 y {"rep":"servidor","id":"..."}
 *
 * De este modo evita confundir cualquier otro servicio HTTP en el puerto con rep-server.
 */
class BackendMonitor : public QObject
{
    Q_OBJECT
public:
    explicit BackendMonitor(QObject *parent = nullptr);

    /** Ejecuta una comprobación única y dispara el callback al terminar. */
    void probeOnce(const QUrl &baseUrl, int requestTimeoutMs,
                   std::function<void(const ProbeResult &)> callback);

    /**
     * Sondea periódicamente hasta que el backend reporte RepHealthy, falle por servicio
     * ajeno (ForeignService), el proceso hijo muera anticipadamente o venza totalTimeoutMs.
     */
    void waitUntilReady(const QUrl &baseUrl,
                        int intervalMs,
                        int totalTimeoutMs,
                        std::function<bool()> isBackendAlive,
                        std::function<void(const ProbeResult &, bool timedOut, bool backendDied)> callback);

    void cancelWait();

private:
    void probeServerIdentity(const QUrl &baseUrl,
                             int requestTimeoutMs,
                             bool healthUp,
                             const QString &healthDetail,
                             std::function<void(const ProbeResult &)> callback);

    void scheduleNextPoll();
    void finishWait(const ProbeResult &result, bool timedOut, bool backendDied);

    QNetworkAccessManager m_nam;
    QTimer m_pollTimer;
    QTimer m_timeoutTimer;

    bool m_waiting = false;
    bool m_probeInFlight = false;
    QUrl m_waitBaseUrl;
    int m_waitIntervalMs = 250;
    std::function<bool()> m_isBackendAlive;
    std::function<void(const ProbeResult &, bool, bool)> m_waitCallback;
};

} // namespace RepLauncher

#endif // REP_LAUNCHER_BACKENDMONITOR_H
