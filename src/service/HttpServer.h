#pragma once

#include <QObject>
#include <QString>
#include <QElapsedTimer>
#include <QSet>
#include <QByteArray>
#include "NetworkAddressSelector.h"

class SyncService;
class QTcpServer;
class QTcpSocket;
class HttpConnection;
struct HttpRequest;

struct HttpResponse {
    int status = 200;
    QByteArray contentType = "application/x-empty";
    QByteArray body;
};

class HttpServer : public QObject
{
    Q_OBJECT
public:
    // Independent transport limits. They do not replace SyncService's original
    // 5 MiB uncompressed ZIP limit or the original date/business constraints.
    struct Options {
        int maxConnections = 8;
        qsizetype maxHeaderBytes = 16 * 1024;
        qsizetype maxTargetBytes = 2048;
        qsizetype maxHeaderCount = 64;
        qsizetype maxJsonBodyBytes = 64 * 1024;
        qsizetype maxSubmitBodyBytes = 10 * 1024 * 1024;
        qsizetype maxAggregateBodyBytes = 32 * 1024 * 1024;
        int headerTimeoutMs = 5000;
        int bodyIdleTimeoutMs = 15000;
        int requestTimeoutMs = 60000;
        int writeIdleTimeoutMs = 15000;
        int keepAliveTimeoutMs = 10000;
    };
    explicit HttpServer(SyncService *syncService, QObject *parent = nullptr);
    HttpServer(SyncService *syncService, const Options &options, QObject *parent = nullptr);
    ~HttpServer();

    bool start(int port);
    bool startOnAddress(int port, const QString &address);
    bool hasActiveSync() const;
    void stop();
    QString qrCodeUrl() const;
    static QList<NetworkAddressCandidate> networkCandidates();

signals:
    void started(int port);
    void stopped();

private:
    friend class HttpConnection;
    void acceptPending(QTcpServer *listener, quint64 generation);
    void rejectConnection(QTcpSocket *socket, quint64 generation);
    bool isCurrent(quint64 generation) const;
    bool reserveBody(qsizetype increase);
    void releaseBody(qsizetype bytes);
    void forget(HttpConnection *connection);
    void releaseFetch(HttpConnection *connection);
    HttpResponse dispatch(const HttpRequest &request, HttpConnection *connection, quint64 generation);
    static HttpResponse transportError(int status);

    SyncService *mSyncService;
    Options mOptions;
    QTcpServer *mTcpServer = nullptr;
    QSet<HttpConnection *> mConnections;
    HttpConnection *mFetchOwner = nullptr;
    quint64 mGeneration = 0;
    qsizetype mReservedBody = 0;
    int mRejected = 0;
    int mPort = 0;
    QString mAddress;
    QElapsedTimer mActivity;
};
