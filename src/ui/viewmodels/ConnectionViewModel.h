#pragma once
#include "common/LocalUiGate.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>

class HttpServer;
class SyncService;
class QRCodeProvider;

class ConnectionViewModel : public QObject, public LocalUiGate
{
    Q_OBJECT
    Q_PROPERTY(bool started READ started NOTIFY startedChanged)
    Q_PROPERTY(bool syncing READ syncing NOTIFY syncingChanged)
    Q_PROPERTY(QString qrCodeUrl READ qrCodeUrl NOTIFY qrCodeUrlChanged)
    Q_PROPERTY(int qrVersion READ qrVersion NOTIFY qrCodeUrlChanged)
    Q_PROPERTY(QString localIP READ localIP NOTIFY qrCodeUrlChanged)
    Q_PROPERTY(int port READ port NOTIFY portChanged)
    Q_PROPERTY(QString networkLabel READ networkLabel NOTIFY networkChanged)
    Q_PROPERTY(QString networkNotice READ networkNotice NOTIFY networkChanged)
    Q_PROPERTY(bool networkWarning READ networkWarning NOTIFY networkChanged)

public:
    explicit ConnectionViewModel(HttpServer *server, SyncService *syncService,
                                 QRCodeProvider *qrProvider = nullptr,
                                 QObject *parent = nullptr);

    bool started() const;
    bool syncing() const;
    QString qrCodeUrl() const;
    int qrVersion() const;
    QString localIP() const;
    int port() const;

    QString networkLabel() const;
    QString networkNotice() const { return mNetworkNotice; }
    bool networkWarning() const { return mNetworkWarning; }
    Q_INVOKABLE QVariantList availableNetworks() const;
    Q_INVOKABLE bool requestNetworkSelection();
    Q_INVOKABLE bool selectNetwork(const QString &name, const QString &address);
    Q_INVOKABLE void startServer();
    Q_INVOKABLE void stopServer();
    Q_INVOKABLE void setPort(int port);

signals:
    void startedChanged();
    void syncingChanged();
    void qrCodeUrlChanged();
    void localIPChanged();
    void portChanged();
    void networkChanged();

private:
    void refreshQR();
    void setNetworkNotice(const QString &message, bool warning = false);
    void checkBinding();

    HttpServer *mServer;
    SyncService *mSyncService;
    QRCodeProvider *mQRProvider = nullptr;
    bool mStarted = false;
    bool mSyncingDisplay = false;               // 展示用同步状态（含最小可见时长）
    QTimer mSyncHoldTimer;                      // 「同步中」最短展示时长
    int mPort = 18080;
    QString mSelectedName, mSelectedAddress, mSelectedLabel;
    QString mBoundName, mBoundAddress, mBoundLabel;
    QString mNetworkNotice;
    bool mNetworkWarning = false;
    QTimer mNetworkTimer;
};
