#include "HttpServer.h"
#include "HttpConnection.h"
#include "SyncService.h"
#include "core/LogManager.h"
#include "NetworkAddressSelector.h"

#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QTimer>
#include <QThread>

namespace {
HttpResponse jsonResponse(int status, const QJsonObject &value) {
    return {status, "application/json", QJsonDocument(value).toJson(QJsonDocument::Compact)};
}
bool validOptions(const HttpServer::Options &o) {
    return o.maxConnections > 0 && o.maxConnections <= 128 &&
        o.maxHeaderBytes > 0 && o.maxHeaderBytes <= 1024 * 1024 &&
        o.maxTargetBytes > 0 && o.maxTargetBytes <= o.maxHeaderBytes &&
        o.maxHeaderCount > 0 && o.maxHeaderCount <= 1024 &&
        o.maxJsonBodyBytes > 0 && o.maxJsonBodyBytes <= 128 * 1024 * 1024 &&
        o.maxSubmitBodyBytes > 0 && o.maxSubmitBodyBytes <= 128 * 1024 * 1024 &&
        o.maxAggregateBodyBytes > 0 && o.maxAggregateBodyBytes <= 256 * 1024 * 1024 &&
        o.headerTimeoutMs > 0 && o.bodyIdleTimeoutMs > 0 && o.requestTimeoutMs > 0 &&
        o.writeIdleTimeoutMs > 0 && o.keepAliveTimeoutMs > 0;
}
}

HttpServer::HttpServer(SyncService *syncService, QObject *parent)
    : HttpServer(syncService, Options{}, parent)
{
}
HttpServer::HttpServer(SyncService *syncService, const Options &options, QObject *parent)
    : QObject(parent), mSyncService(syncService), mOptions(options)
{
}
HttpServer::~HttpServer() { stop(); }

bool HttpServer::start(int port)
{
    return startOnAddress(port, selectLanAddress(networkCandidates()));
}
bool HttpServer::startOnAddress(int port, const QString &address)
{
    if (mTcpServer || port < 0 || port > 65535 || !mSyncService ||
        !validOptions(mOptions) || QThread::currentThread() != thread() ||
        mSyncService->thread() != thread()) return false;
    const QHostAddress host(address);
    if (host.protocol() != QAbstractSocket::IPv4Protocol || host.toIPv4Address() == 0) return false;
    auto *tcp = new QTcpServer(this);
    tcp->setMaxPendingConnections(mOptions.maxConnections);
    tcp->setListenBacklogSize(mOptions.maxConnections);
    if (!tcp->listen(host, static_cast<quint16>(port))) {
        delete tcp;
        return false;
    }
    mTcpServer = tcp;
    mAddress = host.toString();
    mPort = tcp->serverPort();
    mActivity.invalidate();
    const auto generation = ++mGeneration;
    connect(tcp, &QTcpServer::newConnection, this, [this, tcp, generation] {
        acceptPending(tcp, generation);
    });
    emit started(mPort);
    return true;
}
bool HttpServer::isCurrent(quint64 generation) const
{
    return mTcpServer && generation == mGeneration;
}
void HttpServer::acceptPending(QTcpServer *listener, quint64 generation)
{
    if (!isCurrent(generation) || listener != mTcpServer) return;
    while (listener->hasPendingConnections()) {
        auto *socket = listener->nextPendingConnection();
        if (!socket) break;
        if (mConnections.size() >= mOptions.maxConnections) {
            rejectConnection(socket, generation);
            continue;
        }
        auto *connection = new HttpConnection(*this, socket, generation);
        mConnections.insert(connection);
        connection->begin();
    }
}
void HttpServer::rejectConnection(QTcpSocket *socket, quint64 generation)
{
    // Refuse overload explicitly where possible, but bound even rejection
    // sockets so repeated connection floods cannot grow unbounded objects.
    if (mRejected >= mOptions.maxConnections) {
        socket->abort(); socket->deleteLater(); return;
    }
    ++mRejected;
    connect(socket, &QObject::destroyed, this, [this, generation] {
        if (isCurrent(generation) && mRejected > 0) --mRejected;
    });
    connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    const auto r = transportError(503);
    socket->setReadBufferSize(1024);
    socket->write(HttpConnection::responseHeader(r, false, false) + r.body);
    QTimer::singleShot(500, socket, [socket] { socket->abort(); socket->deleteLater(); });
    socket->disconnectFromHost();
}
bool HttpServer::reserveBody(qsizetype increase)
{
    if (increase < 0 || mReservedBody > mOptions.maxAggregateBodyBytes ||
        increase > mOptions.maxAggregateBodyBytes - mReservedBody) return false;
    mReservedBody += increase;
    return true;
}
void HttpServer::releaseBody(qsizetype bytes)
{
    Q_ASSERT(bytes >= 0 && bytes <= mReservedBody);
    mReservedBody -= bytes;
}
void HttpServer::releaseFetch(HttpConnection *connection)
{
    if (mFetchOwner == connection) mFetchOwner = nullptr;
}
void HttpServer::forget(HttpConnection *connection)
{
    releaseFetch(connection);
    mConnections.remove(connection);
}
bool HttpServer::hasActiveSync() const
{
    if (mSyncService && mSyncService->isSyncing()) return true;
    if (mActivity.isValid() && mActivity.elapsed() < 3000) return true;
    for (auto *connection : mConnections)
        if (connection->active()) return true;
    return false;
}
void HttpServer::stop()
{
    if (!mTcpServer) return;
    auto *tcp = mTcpServer;
    mTcpServer = nullptr;
    ++mGeneration; // queued callbacks cannot enter a later listener generation
    mAddress.clear();
    mPort = 0;
    mActivity.invalidate();
    tcp->close();
    const auto connections = mConnections.values();
    for (auto *connection : connections) connection->abort();
    // Pending/rejected sockets still parented to the old listener.
    for (auto *socket : tcp->findChildren<QTcpSocket *>(QString{}, Qt::FindDirectChildrenOnly))
        socket->abort();
    mFetchOwner = nullptr;
    mRejected = 0;
    Q_ASSERT(mReservedBody == 0);
    tcp->deleteLater();
    emit stopped();
}

HttpResponse HttpServer::transportError(int status)
{
    // These are transport rejections, not completed business operations.
    // In particular never emit either "同步成功" or legacy discardable ZIP
    // error messages on framing/overload errors (older Android uses message).
    QString message;
    int code = -3;
    switch (status) {
    case 413: code = -2; message = QStringLiteral("HTTP 请求体超出传输限制，请重试"); break;
    case 431: message = QStringLiteral("HTTP 请求头超出限制，请重试"); break;
    case 414: message = QStringLiteral("HTTP 请求地址超出限制，请重试"); break;
    case 408: message = QStringLiteral("HTTP 请求超时，请重试"); break;
    case 417: message = QStringLiteral("HTTP 请求期望不受支持，请重试"); break;
    case 503: code = -5; message = QStringLiteral("HTTP 服务繁忙或已停止，请稍后重试"); break;
    default: message = QStringLiteral("HTTP 请求格式无效，请重试"); break;
    }
    return jsonResponse(status, QJsonObject{{"code", code}, {"message", message}});
}

HttpResponse HttpServer::dispatch(const HttpRequest &request, HttpConnection *connection,
                                  quint64 generation)
{
    if (!isCurrent(generation)) return transportError(503);
    Q_ASSERT(QThread::currentThread() == mSyncService->thread());
    if (request.path == "/health")
        return jsonResponse(200, mSyncService->healthCheck());

    if (request.path != "/sync/submit" && request.path != "/sync/fetch" &&
        request.path != "/sync/fetch-index") return {404, "application/x-empty", {}};
    if (request.method != "POST") return {405, "application/x-empty", {}};

    if (request.path == "/sync/submit") {
        const QString batchId = QString::fromUtf8(request.headers.value("x-batch-id"));
        if (batchId.isEmpty())
            return jsonResponse(400, QJsonObject{{"code", -3},
                                {"message", QStringLiteral("缺少 X-Batch-ID Header")}});
        mActivity.start();
        const auto resp = mSyncService->submit(request.body, batchId);
        if (isCurrent(generation)) mActivity.start();
        const int code = resp["code"].toInt();
        int status = 200;
        if (code == -6) status = 409;
        else if (code == -5) status = 429;
        else if (code == -2 || code == -3) status = 400;
        else if (code != 0) status = 500;
        return jsonResponse(status, resp);
    }

    const auto doc = QJsonDocument::fromJson(request.body);
    if (!doc.isObject())
        return jsonResponse(400, QJsonObject{{"code", -3},
                            {"message", QStringLiteral("请求体不是有效 JSON")}});

    // fetch() builds a ZIP in memory. Allow only one outbound ZIP at once;
    // avoid accumulating several large bodies behind a stalled reader. A
    // client may retry this safe, non-mutating operation.
    if (request.path == "/sync/fetch" && mFetchOwner && mFetchOwner != connection)
        return transportError(503);
    if (request.path == "/sync/fetch") mFetchOwner = connection;
    mActivity.start();
    auto resp = request.path == "/sync/fetch"
        ? mSyncService->fetch(doc.object()) : mSyncService->fetchIndex(doc.object());
    if (isCurrent(generation)) mActivity.start();
    if (resp.httpStatus != 200) {
        releaseFetch(connection);
        const int status = resp.httpStatus == 400 || resp.httpStatus == 404 ? resp.httpStatus : 500;
        return jsonResponse(status, resp.errorJson);
    }
    return {200, resp.contentType.toUtf8(), std::move(resp.body)};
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
