#pragma once
#include "common/LocalUiGate.h"
#include "MigrationHttpServer.h"
#include "MigrationPackage.h"
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QVariantMap>
#include <QTimer>
#include <functional>

class DataManager;
class DatabaseManager;
class MigrationStore;
class QThread;

class MigrationSession : public QObject, public LocalUiGate {
    Q_OBJECT
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString qrImage READ qrImage NOTIFY changed)
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(bool activationFailed READ activationFailed NOTIFY changed)
    Q_PROPERTY(QVariantMap preview READ preview NOTIFY changed)
    Q_PROPERTY(bool serviceRunning READ serviceRunning NOTIFY changed)
    Q_PROPERTY(QString networkLabel READ networkLabel NOTIFY changed)
public:
    using QrSink = std::function<void(const QString &)>;
    using NetworkSource = std::function<QVariantList()>;
    MigrationSession(MigrationStore &, DataManager &, DatabaseManager &, QrSink,
                     QObject *parent = nullptr, NetworkSource networkSource = {});
    ~MigrationSession() override;
    QString state() const;
    QString message() const { return mMessage; }
    QString qrImage() const { return mQrImage; }
    bool locked() const;
    bool activationFailed() const { return mActivationFailed; }
    QVariantMap preview() const {
        return (mTask.isEmpty() ? mReceipt.value("counts") : mTask.value("preview"))
            .toObject().toVariantMap();
    }
    Q_INVOKABLE void startExport();
    Q_INVOKABLE void startImport();
    bool serviceRunning() const { return mHttp.port() != 0; }
    QString networkLabel() const { return mBoundLabel.isEmpty() ? mSelectedLabel : mBoundLabel; }
    Q_INVOKABLE QVariantList availableNetworks() const;
    Q_INVOKABLE bool requestNetworkSelection();
    Q_INVOKABLE bool selectNetwork(const QString &interfaceName, const QString &address);
    Q_INVOKABLE void stopService();
    Q_INVOKABLE void renewPairing();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void confirmImport();
signals:
    void changed();
    void dataRootChanged();
private:
    using Request = MigrationHttpServer::Request;
    using Response = MigrationHttpServer::Response;
    void begin(bool exporting);
    void exportPackage();
    void verifyPackage();
    void activatePreparedImport();
    bool saveTask(const QJsonObject &);
    bool loadManifest();
    void pairing();
    void closeService();
    bool transferInProgress() const;
    void checkBoundNetwork();
    void failure(const QString &description);
    void setNotice(const QString &description);
    QJsonObject status() const;
    Response dispatch(const Request &);
    QString jobId() const { return mTask.value("taskId").toString(); }
    QString path() const;
    QString parts() const;
    bool exporting() const { return mTask.value("role").toString() == "export"; }
    MigrationStore &mStore;
    DataManager &mData;
    DatabaseManager &mDb;
    QrSink mQrSink;
    NetworkSource mNetworkSource;
    MigrationHttpServer mHttp;
    QJsonObject mTask;
    MigrationPackage::Manifest mManifest;
    QByteArray mRaw;
    QSet<int> mVerified;
    QJsonObject mReceipt;
    QString mQrImage;
    QString mMessage;
    QThread *mWorker = nullptr;
    quint64 mQrVersion = 0;
    bool mActivationFailed = false;
    bool mServicePaused = false;
    QString mSelectedInterface, mSelectedAddress, mSelectedLabel;
    QString mBoundInterface, mBoundAddress, mBoundLabel;
    QTimer mNetworkCheck;
};
