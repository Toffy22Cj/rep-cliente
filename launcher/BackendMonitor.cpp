#include "BackendMonitor.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace RepLauncher {

namespace {

QUrl joinEndpoint(const QUrl &baseUrl, const QString &path)
{
    QString s = baseUrl.toString();
    while (s.endsWith(QLatin1Char('/')))
        s.chop(1);
    return QUrl(s + path);
}

bool isNetworkUnreachableError(QNetworkReply::NetworkError err)
{
    switch (err) {
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::RemoteHostClosedError:
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::TimeoutError:
    case QNetworkReply::OperationCanceledError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::UnknownNetworkError:
        return true;
    default:
        return false;
    }
}

} // namespace

BackendMonitor::BackendMonitor(QObject *parent)
    : QObject(parent)
{
    m_pollTimer.setSingleShot(true);
    m_timeoutTimer.setSingleShot(true);

    connect(&m_pollTimer, &QTimer::timeout, this, [this]() {
        if (!m_waiting)
            return;
        if (m_isBackendAlive && !m_isBackendAlive()) {
            ProbeResult r;
            r.status = ProbeStatus::Unreachable;
            r.detail = QStringLiteral("El proceso rep-server terminó antes de estar listo");
            finishWait(r, false, true);
            return;
        }
        if (m_probeInFlight)
            return;
        m_probeInFlight = true;
        probeOnce(m_waitBaseUrl, qMin(2000, qMax(500, m_waitIntervalMs * 4)),
                  [this](const ProbeResult &res) {
                      m_probeInFlight = false;
                      if (!m_waiting)
                          return;
                      if (res.status == ProbeStatus::RepHealthy) {
                          finishWait(res, false, false);
                          return;
                      }
                      if (res.status == ProbeStatus::ForeignService) {
                          finishWait(res, false, false);
                          return;
                      }
                      if (m_isBackendAlive && !m_isBackendAlive()) {
                          ProbeResult died = res;
                          died.detail = QStringLiteral("El proceso rep-server terminó inesperadamente durante el arranque");
                          finishWait(died, false, true);
                          return;
                      }
                      scheduleNextPoll();
                  });
    });

    connect(&m_timeoutTimer, &QTimer::timeout, this, [this]() {
        if (!m_waiting)
            return;
        ProbeResult r;
        r.status = ProbeStatus::Unreachable;
        r.detail = QStringLiteral("Tiempo de espera agotado verificando /actuator/health y /api/public/servidor");
        finishWait(r, true, false);
    });
}

void BackendMonitor::probeOnce(const QUrl &baseUrl,
                               int requestTimeoutMs,
                               std::function<void(const ProbeResult &)> callback)
{
    QNetworkRequest req(joinEndpoint(baseUrl, QStringLiteral("/actuator/health")));
    req.setTransferTimeout(qMax(300, requestTimeoutMs));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("rep-launcher/1.0"));

    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, baseUrl, requestTimeoutMs, callback = std::move(callback)]() mutable {
        const int httpCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (httpCode == 0 && isNetworkUnreachableError(netErr)) {
            ProbeResult r;
            r.status = ProbeStatus::Unreachable;
            r.detail = errStr;
            callback(r);
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(body);
        const QJsonObject obj = doc.object();
        const QString statusStr = obj.value(QStringLiteral("status")).toString().trimmed().toUpper();
        const bool healthUp = (httpCode == 200 && statusStr == QLatin1String("UP"));
        const bool healthDown = (httpCode == 503 && statusStr == QLatin1String("DOWN"));

        const QString healthDetail = healthUp
                                         ? QStringLiteral("health=UP")
                                         : (healthDown ? QStringLiteral("health=DOWN (HTTP 503)")
                                                       : QStringLiteral("health inesperado (HTTP %1)").arg(httpCode));

        // Segundo paso obligatorio: validar identidad real en /api/public/servidor
        probeServerIdentity(baseUrl, requestTimeoutMs, healthUp, healthDetail, std::move(callback));
    });
}

void BackendMonitor::probeServerIdentity(const QUrl &baseUrl,
                                         int requestTimeoutMs,
                                         bool healthUp,
                                         const QString &healthDetail,
                                         std::function<void(const ProbeResult &)> callback)
{
    QNetworkRequest req(joinEndpoint(baseUrl, QStringLiteral("/api/public/servidor")));
    req.setTransferTimeout(qMax(300, requestTimeoutMs));
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("rep-launcher/1.0"));

    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [reply, healthUp, healthDetail, callback = std::move(callback)]() {
        const int httpCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (httpCode == 0 && isNetworkUnreachableError(netErr)) {
            ProbeResult r;
            r.status = ProbeStatus::Unreachable;
            r.detail = errStr;
            callback(r);
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(body);
        const QJsonObject obj = doc.object();
        const QString repTag = obj.value(QStringLiteral("rep")).toString();
        const QString serverId = obj.value(QStringLiteral("id")).toString().trimmed();

        const bool isRepIdentity = (httpCode == 200 && repTag == QLatin1String("servidor") && !serverId.isEmpty());
        if (!isRepIdentity) {
            ProbeResult r;
            r.status = ProbeStatus::ForeignService;
            r.detail = QStringLiteral("El servicio en el puerto no se identificó como REP (%1, /api/public/servidor HTTP %2)")
                           .arg(healthDetail)
                           .arg(httpCode);
            callback(r);
            return;
        }

        ProbeResult r;
        r.serverId = serverId;
        r.serverName = obj.value(QStringLiteral("nombre")).toString();
        r.version = obj.value(QStringLiteral("version")).toString();
        if (healthUp) {
            r.status = ProbeStatus::RepHealthy;
            r.detail = QStringLiteral("REP operativo (%1 v%2)").arg(r.serverName, r.version);
        } else {
            r.status = ProbeStatus::RepUnhealthy;
            r.detail = QStringLiteral("Servidor REP detectado pero no saludable (%1)").arg(healthDetail);
        }
        callback(r);
    });
}

void BackendMonitor::waitUntilReady(const QUrl &baseUrl,
                                    int intervalMs,
                                    int totalTimeoutMs,
                                    std::function<bool()> isBackendAlive,
                                    std::function<void(const ProbeResult &, bool, bool)> callback)
{
    cancelWait();

    m_waiting = true;
    m_probeInFlight = false;
    m_waitBaseUrl = baseUrl;
    m_waitIntervalMs = qMax(50, intervalMs);
    m_isBackendAlive = std::move(isBackendAlive);
    m_waitCallback = std::move(callback);

    m_timeoutTimer.start(qMax(500, totalTimeoutMs));
    // Primer sondeo inmediato
    m_pollTimer.start(0);
}

void BackendMonitor::cancelWait()
{
    m_waiting = false;
    m_probeInFlight = false;
    m_pollTimer.stop();
    m_timeoutTimer.stop();
    m_isBackendAlive = nullptr;
    m_waitCallback = nullptr;
}

void BackendMonitor::scheduleNextPoll()
{
    if (m_waiting)
        m_pollTimer.start(m_waitIntervalMs);
}

void BackendMonitor::finishWait(const ProbeResult &result, bool timedOut, bool backendDied)
{
    auto cb = std::move(m_waitCallback);
    cancelWait();
    if (cb)
        cb(result, timedOut, backendDied);
}

} // namespace RepLauncher
