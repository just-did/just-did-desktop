#include "HttpServer.h"
#include "SyncService.h"
#include "core/LogManager.h"
#include "NetworkAddressSelector.h"

#include <QHttpServer>
#include <QTcpServer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>

HttpServer::HttpServer(SyncService *syncService, QObject *parent)
    : QObject(parent), mSyncService(syncService),
      mServer(nullptr), mTcpServer(nullptr)
{
}

HttpServer::~HttpServer()
{
    stop();
}

bool HttpServer::start(int port)
{
    return startOnAddress(port, selectLanAddress(networkCandidates()));
}

bool HttpServer::startOnAddress(int port, const QString &address)
{
    if (mTcpServer || port < 0 || port > 65535) return false;
    const QHostAddress host(address);
    if (host.protocol() != QAbstractSocket::IPv4Protocol || host.toIPv4Address() == 0) return false;

    auto *tcp = new QTcpServer(this);
    auto *http = new QHttpServer(this);
    if (!tcp->listen(host, static_cast<quint16>(port)) || !http->bind(tcp)) {
        delete http;
        delete tcp;
        return false;
    }
    mTcpServer = tcp;
    mServer = http;
    mAddress = host.toString();
    mPort = tcp->serverPort();
    mActivity.invalidate();
    setupRoutes();
    emit started(mPort);
    return true;
}

bool HttpServer::hasActiveSync() const
{
    return mSyncService->isSyncing() || (mActivity.isValid() && mActivity.elapsed() < 3000);
}

void HttpServer::stop()
{
    if (!mTcpServer) return;
    auto *tcp = mTcpServer;
    auto *http = mServer;
    mTcpServer = nullptr;
    mServer = nullptr;
    mAddress.clear();
    mPort = 0;
    mActivity.invalidate();
    tcp->close();
    // Both were parented here; discard the HTTP generation after closing the listener.
    http->deleteLater();
    tcp->deleteLater();
    emit stopped();
}

void HttpServer::setupRoutes()
{
    const auto *generation = mServer;
    // GET /health
    mServer->route("/health", [this, generation](const QHttpServerRequest &request) {
        if (generation != mServer) return QHttpServerResponse(QHttpServerResponse::StatusCode::ServiceUnavailable);
        Q_UNUSED(request)
        QJsonObject resp = mSyncService->healthCheck();
        QByteArray body = QJsonDocument(resp).toJson(QJsonDocument::Compact);
        return QHttpServerResponse("application/json", body);
    });

    // POST /sync/submit
    mServer->route("/sync/submit", [this, generation](const QHttpServerRequest &request) {
        if (generation != mServer) return QHttpServerResponse(QHttpServerResponse::StatusCode::ServiceUnavailable);
        if (request.method() != QHttpServerRequest::Method::Post) {
            return QHttpServerResponse(QHttpServerResponse::StatusCode::MethodNotAllowed);
        }

        QString batchId = request.value("X-Batch-ID");
        if (batchId.isEmpty()) {
            QJsonObject err;
            err["code"] = -3;
            err["message"] = "缺少 X-Batch-ID Header";
            return QHttpServerResponse("application/json",
                                       QJsonDocument(err).toJson(QJsonDocument::Compact),
                                       QHttpServerResponse::StatusCode::BadRequest);
        }

        mActivity.start();
        QJsonObject resp = mSyncService->submit(request.body(), batchId);
        mActivity.start();

        using SC = QHttpServerResponse::StatusCode;
        SC httpCode = SC::Ok;
        int code = resp["code"].toInt();
        if (code == -6) httpCode = SC::Conflict;
        else if (code == -5) httpCode = SC::TooManyRequests;
        else if (code == -2 || code == -3) httpCode = SC::BadRequest;
        else if (code != 0) httpCode = SC::InternalServerError;

        return QHttpServerResponse("application/json",
                                   QJsonDocument(resp).toJson(QJsonDocument::Compact),
                                   httpCode);
    });

    // POST /sync/fetch
    mServer->route("/sync/fetch", [this, generation](const QHttpServerRequest &request) {
        if (generation != mServer) return QHttpServerResponse(QHttpServerResponse::StatusCode::ServiceUnavailable);
        if (request.method() != QHttpServerRequest::Method::Post) {
            return QHttpServerResponse(QHttpServerResponse::StatusCode::MethodNotAllowed);
        }

        QJsonDocument doc = QJsonDocument::fromJson(request.body());
        if (!doc.isObject()) {
            QJsonObject err;
            err["code"] = -3;
            err["message"] = "请求体不是有效 JSON";
            return QHttpServerResponse("application/json",
                                       QJsonDocument(err).toJson(QJsonDocument::Compact),
                                       QHttpServerResponse::StatusCode::BadRequest);
        }

        mActivity.start();
        auto fetchResp = mSyncService->fetch(doc.object());
        mActivity.start();

        if (fetchResp.httpStatus != 200) {
            // 按实际语义映射：400 → BadRequest，404 → NotFound，500 → InternalServerError
            QHttpServerResponse::StatusCode sc = QHttpServerResponse::StatusCode::InternalServerError;
            if (fetchResp.httpStatus == 400)
                sc = QHttpServerResponse::StatusCode::BadRequest;
            else if (fetchResp.httpStatus == 404)
                sc = QHttpServerResponse::StatusCode::NotFound;
            return QHttpServerResponse("application/json",
                                       QJsonDocument(fetchResp.errorJson).toJson(QJsonDocument::Compact), sc);
        }

        return QHttpServerResponse(fetchResp.contentType.toUtf8(), fetchResp.body);
    });

    // POST /sync/fetch-index
    mServer->route("/sync/fetch-index", [this, generation](const QHttpServerRequest &request) {
        if (generation != mServer) return QHttpServerResponse(QHttpServerResponse::StatusCode::ServiceUnavailable);
        if (request.method() != QHttpServerRequest::Method::Post) {
            return QHttpServerResponse(QHttpServerResponse::StatusCode::MethodNotAllowed);
        }

        QJsonDocument doc = QJsonDocument::fromJson(request.body());
        if (!doc.isObject()) {
            QJsonObject err;
            err["code"] = -3;
            err["message"] = "请求体不是有效 JSON";
            return QHttpServerResponse("application/json",
                                       QJsonDocument(err).toJson(QJsonDocument::Compact),
                                       QHttpServerResponse::StatusCode::BadRequest);
        }

        mActivity.start();
        auto indexResp = mSyncService->fetchIndex(doc.object());
        mActivity.start();

        if (indexResp.httpStatus != 200) {
            // 按实际语义映射：400 → BadRequest，404 → NotFound，500 → InternalServerError
            QHttpServerResponse::StatusCode sc = QHttpServerResponse::StatusCode::InternalServerError;
            if (indexResp.httpStatus == 400)
                sc = QHttpServerResponse::StatusCode::BadRequest;
            else if (indexResp.httpStatus == 404)
                sc = QHttpServerResponse::StatusCode::NotFound;
            return QHttpServerResponse("application/json",
                                       QJsonDocument(indexResp.errorJson).toJson(QJsonDocument::Compact), sc);
        }

        return QHttpServerResponse(indexResp.contentType.toUtf8(), indexResp.body);
    });
}

static bool isTunnelAdapter(const QNetworkInterface &iface)
{
    if (isVirtualLanAdapterName(iface.humanReadableName(), iface.name())) return true;
    return iface.type() == QNetworkInterface::Virtual
        || iface.type() == QNetworkInterface::Loopback;
}

static bool isPrivateIPv4(const QHostAddress &address)
{
    const quint32 ip = address.toIPv4Address();
    return (ip & 0xff000000U) == 0x0a000000U
        || (ip & 0xfff00000U) == 0xac100000U
        || (ip & 0xffff0000U) == 0xc0a80000U;
}

QList<NetworkAddressCandidate> HttpServer::networkCandidates()
{
    QList<NetworkAddressCandidate> candidates;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const auto &iface : interfaces) {
        if (iface.flags().testFlag(QNetworkInterface::IsLoopBack))
            continue;
        if (!iface.flags().testFlag(QNetworkInterface::IsUp) ||
            !iface.flags().testFlag(QNetworkInterface::IsRunning))
            continue;
        if (isTunnelAdapter(iface)) {
            LogManager::instance()->debug(QString("[HttpServer] 排除隧道/虚拟接口: %1 (%2)")
                                              .arg(iface.humanReadableName(), iface.name()));
            continue;
        }

        const auto entries = iface.addressEntries();
        for (const auto &entry : entries) {
            const QHostAddress addr = entry.ip();
            if (addr.protocol() == QAbstractSocket::IPv4Protocol &&
                !addr.isLoopback()) {
                const bool physical = iface.type() == QNetworkInterface::Ethernet
                    || iface.type() == QNetworkInterface::Wifi;
                const bool privateAddress = isPrivateIPv4(addr);
                const int score = (privateAddress ? 100 : 0) + (physical ? 50 : 0);
                candidates.append({addr.toString(), iface.name(), physical, privateAddress, false, iface.humanReadableName()});
                LogManager::instance()->debug(
                    QString("[HttpServer] IPv4 候选: %1, 接口=%2, score=%3")
                        .arg(addr.toString(), iface.humanReadableName()).arg(score));
            }
        }
    }

    return candidates;
}

QString HttpServer::qrCodeUrl() const
{
    return mAddress.isEmpty() ? QString{} : QStringLiteral("http://%1:%2").arg(mAddress).arg(mPort);
}
