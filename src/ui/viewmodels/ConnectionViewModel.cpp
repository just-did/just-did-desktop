#include "ConnectionViewModel.h"
#include "service/HttpServer.h"
#include "service/SyncService.h"
#include "ui/QRCodeProvider.h"
#include <QUrl>
#include <QVariantMap>

ConnectionViewModel::ConnectionViewModel(HttpServer *server, SyncService *syncService,
                                         QRCodeProvider *qrProvider, QObject *parent)
    : QObject(parent), mServer(server), mSyncService(syncService), mQRProvider(qrProvider)
{
    mNetworkTimer.setInterval(2000);
    connect(&mNetworkTimer, &QTimer::timeout, this, &ConnectionViewModel::checkBinding);
    // 启动状态：由 HTTP 服务的 started/stopped 信号维护
    connect(mServer, &HttpServer::started, this, [this]() {
        mStarted = true;
        if (!mBoundName.isEmpty()) mNetworkTimer.start();
        emit startedChanged();
        refreshQR();
    });
    connect(mServer, &HttpServer::stopped, this, [this]() {
        mStarted = false;
        mNetworkTimer.stop();
        mBoundName.clear();
        mBoundAddress.clear();
        mBoundLabel.clear();
        emit networkChanged();
        emit startedChanged();
        refreshQR();
    });

    // 同步状态：转发 SyncService 的忙标志，并保证「同步中」至少可见 1 秒
    mSyncHoldTimer.setSingleShot(true);
    mSyncHoldTimer.setInterval(3000);
    connect(&mSyncHoldTimer, &QTimer::timeout, this, [this]() {
        if (!mSyncingDisplay) return;
        mSyncingDisplay = false;
        emit syncingChanged();
    });
    connect(mSyncService, &SyncService::syncingChanged, this, [this]() {
        if (mSyncService->isSyncing()) {
            mSyncHoldTimer.stop();
            if (!mSyncingDisplay) {
                mSyncingDisplay = true;
                emit syncingChanged();
            }
        } else {
            // 处理结束：保持「同步中」至少 3 秒，短促同步也可感知
            mSyncHoldTimer.start();
        }
    });
}

bool ConnectionViewModel::started() const { return mStarted; }
bool ConnectionViewModel::syncing() const { return mSyncingDisplay; }

QString ConnectionViewModel::qrCodeUrl() const
{
    return mServer->qrCodeUrl();
}

int ConnectionViewModel::qrVersion() const
{
    return mQRProvider ? mQRProvider->version() : 0;
}

QString ConnectionViewModel::localIP() const { return QUrl(mServer->qrCodeUrl()).host(); }

int ConnectionViewModel::port() const { return mPort; }

static QString networkLabelFor(const NetworkAddressCandidate &candidate)
{
    const auto name = candidate.displayName.isEmpty() ? candidate.interfaceName : candidate.displayName;
    return name + QStringLiteral(" · ") + candidate.address;
}

QString ConnectionViewModel::networkLabel() const
{
    return mStarted ? mBoundLabel : mSelectedLabel;
}

QVariantList ConnectionViewModel::availableNetworks() const
{
    auto candidates = HttpServer::networkCandidates();
    std::sort(candidates.begin(), candidates.end(), [](const auto &a, const auto &b) {
        if (a.interfaceName != b.interfaceName) return a.interfaceName < b.interfaceName;
        return a.address < b.address;
    });
    QVariantList options;
    for (const auto &candidate : candidates) {
        if (!candidate.physical || !candidate.privateAddress) continue;
        options.append(QVariantMap{{"name", candidate.interfaceName}, {"address", candidate.address},
                                   {"label", networkLabelFor(candidate)}});
    }
    return options;
}

void ConnectionViewModel::setNetworkNotice(const QString &message, bool warning)
{
    mNetworkNotice = message;
    mNetworkWarning = warning;
    emit networkChanged();
}

bool ConnectionViewModel::requestNetworkSelection()
{
    if (!localAccessAllowed()) return false;

    if (mStarted) {
        setNetworkNotice(QStringLiteral("请先停止同步服务，再切换网卡。"), true);
        return false;
    }
    if (availableNetworks().isEmpty()) {
        setNetworkNotice(QStringLiteral("未找到可用网卡，请连接 Wi-Fi 或网线后重试。"), true);
        return false;
    }
    setNetworkNotice({});
    return true;
}

bool ConnectionViewModel::selectNetwork(const QString &name, const QString &address)
{
    if (!localAccessAllowed()) return false;

    if (!requestNetworkSelection()) return false;
    for (const auto &option : availableNetworks()) {
        const auto row = option.toMap();
        if (row.value("name").toString() != name || row.value("address").toString() != address) continue;
        mSelectedName = name;
        mSelectedAddress = address;
        mSelectedLabel = row.value("label").toString();
        setNetworkNotice(QStringLiteral("网卡已选好。点击「启动」生成同步二维码。"));
        return true;
    }
    setNetworkNotice(QStringLiteral("这张网卡的地址已变化，请重新选择。"), true);
    return false;
}

void ConnectionViewModel::startServer()
{
    if (!localAccessAllowed()) return;

    if (mStarted) return;
    const auto candidates = HttpServer::networkCandidates();
    const auto address = mSelectedAddress.isEmpty() ? selectLanAddress(candidates) : mSelectedAddress;
    mBoundAddress = address;
    mBoundLabel = QStringLiteral("仅本机");
    for (const auto &candidate : candidates) {
        if (candidate.address == address && (mSelectedName.isEmpty()
            || (candidate.interfaceName == mSelectedName && candidate.physical && candidate.privateAddress))) {
            mBoundName = candidate.interfaceName;
            mBoundLabel = networkLabelFor(candidate);
            break;
        }
    }
    if ((!mSelectedName.isEmpty() && mBoundName.isEmpty()) || !mServer->startOnAddress(mPort, address)) {
        mBoundName.clear();
        mBoundAddress.clear();
        mBoundLabel.clear();
        setNetworkNotice(QStringLiteral("同步服务未启动。请重新选择可用网卡，或检查端口占用。"), true);
        return;
    }
    setNetworkNotice(address == QStringLiteral("127.0.0.1")
        ? QStringLiteral("当前仅本机可访问。请连接局域网后停止服务并重新选择。") : QString{},
        address == QStringLiteral("127.0.0.1"));
}

void ConnectionViewModel::stopServer()
{
    if (!localAccessAllowed()) return;

    if (!mStarted) return;
    if (mServer->hasActiveSync()) {
        setNetworkNotice(QStringLiteral("正在同步，请等当前操作完成后再停止。"), true);
        return;
    }
    mServer->stop();
    setNetworkNotice(QStringLiteral("同步服务已停止，可以切换网卡。"));
}

void ConnectionViewModel::checkBinding()
{
    if (!mStarted || mBoundName.isEmpty()) return;
    for (const auto &candidate : HttpServer::networkCandidates())
        if (candidate.interfaceName == mBoundName && candidate.address == mBoundAddress) return;
    mServer->stop();
    setNetworkNotice(QStringLiteral("网卡已断开或地址变了。请选择可用网卡，启动后重新扫码。"), true);
}

void ConnectionViewModel::setPort(int port) {
    if (!localAccessAllowed()) return;
 mPort = port; emit portChanged(); }

void ConnectionViewModel::refreshQR()
{
    if (mQRProvider) mQRProvider->setUrl(mStarted ? mServer->qrCodeUrl() : QString{});
    emit qrCodeUrlChanged();
}
