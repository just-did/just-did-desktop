#pragma once

#include <QObject>
#include <QString>
#include <QElapsedTimer>
#include "NetworkAddressSelector.h"

class SyncService;
class QHttpServer;
class QTcpServer;

class HttpServer : public QObject
{
    Q_OBJECT
public:
    explicit HttpServer(SyncService *syncService, QObject *parent = nullptr);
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
    void setupRoutes();

    SyncService *mSyncService;
    QHttpServer *mServer;
    QTcpServer *mTcpServer;
    int mPort = 0;
    QString mAddress;
    QElapsedTimer mActivity;
};
