#include "MigrationSession.h"
#include "core/MigrationStore.h"
#include "core/MigrationData.h"
#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkInterface>
#include "NetworkAddressSelector.h"
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStorageInfo>
#include <QThread>
#include <QTimer>
#include <QTemporaryDir>
#include <QDirIterator>
#include <QUrl>
#include <QUuid>
#include <memory>

namespace {
using Http = MigrationHttpServer;
using MP = MigrationPackage;
QString text(const QByteArray &s) { return QString::fromLatin1(s); }
QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QByteArray encode(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
QJsonObject decode(const QByteArray &b) { return QJsonDocument::fromJson(b).object(); }
bool save(const QString &path, const QByteArray &body)
{
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(body) == body.size() && file.commit();
}
QList<NetworkAddressCandidate> lanNetworks()
{
    QList<NetworkAddressCandidate> candidates;
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack)
            || (iface.type() != QNetworkInterface::Ethernet && iface.type() != QNetworkInterface::Wifi))
            continue;
        const bool tunnel = isVirtualLanAdapterName(iface.humanReadableName(), iface.name());
        for (const auto &entry : iface.addressEntries()) {
            const auto ip = entry.ip();
            if (ip.protocol() == QAbstractSocket::IPv4Protocol && ip.isPrivateUse() && !ip.isLoopback())
                candidates.append({ip.toString(), iface.name(), true, true, tunnel, iface.humanReadableName()});
        }
    }
    return migrationLanCandidates(std::move(candidates));
}
struct JobResult {
    bool ok = false;
    QString error;
    MP::Manifest manifest;
    MigrationData::Preview preview{};
    bool needsConfirmation = false;
};
bool archiveMatches(const QString &path, const MP::Manifest &manifest)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.isJunction() || info.size() != manifest.archiveBytes)
        return false;
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && hash.addData(&file)
        && file.size() == manifest.archiveBytes && hash.result().toHex() == manifest.archiveSha256;
}
QJsonObject previewObject(const MigrationData::Preview &p)
{
    const auto &c = p.counts;
    return {{"existing", c.existing}, {"added", c.added}, {"total", c.total},
            {"affectedDays", c.affectedDays}, {"overlappingBatches", c.overlappingBatches},
            {"overlappingDays", p.overlappingDays}};
}
void recordPreview(QJsonObject &task, const MigrationData::Preview &p)
{
    task["preview"] = previewObject(p);
    task["activeDigest"] = p.activeDigest;
    task["snapshotDigest"] = p.snapshotDigest;
    task["state"] = "PREVIEW_READY";
    task["confirmed"] = false;
}
}
MigrationSession::MigrationSession(MigrationStore &store, DataManager &data, DatabaseManager &db,
                                   QrSink sink, QObject *parent, NetworkSource networkSource)
    : QObject(parent), mStore(store), mData(data), mDb(db), mQrSink(std::move(sink)),
      mNetworkSource(std::move(networkSource)), mTask(store.task())
{
    mNetworkCheck.setInterval(2000);
    connect(&mNetworkCheck, &QTimer::timeout, this, &MigrationSession::checkBoundNetwork);
    if (MigrationStore::localTask(mTask)) mTask = {};
    if (mTask.isEmpty()) {
        QString receiptError;
        mReceipt = mStore.lastImportReceipt(&receiptError);
        if (!receiptError.isEmpty())
            mMessage = QStringLiteral("\u8fc1\u79fb\u5386\u53f2\u56de\u6267\u5f02\u5e38\uff0c\u65e0\u6cd5\u663e\u793a\u4e0a\u6b21\u6210\u529f\u56de\u6267\u3002");
    }
    else {
        loadManifest();
        if (state() == "VERIFYING" || state() == "EXPORTING" || state() == "COMMITTING") {
            auto resumed = mTask;
            resumed["state"] = state() == "VERIFYING"
                && !QFileInfo::exists(mStore.candidateRoot(jobId())) ? "RECEIVING" : "FAILED";
            saveTask(resumed);
            mMessage = QStringLiteral("上次迁移未完成，可重新配对或取消。");
        }
    }
}

MigrationSession::~MigrationSession()
{
    mHttp.stop();
    if (mWorker) { mWorker->wait(); delete mWorker; }
}
QString MigrationSession::path() const { return mStore.taskDir(jobId()); }
QString MigrationSession::parts() const { return QDir(path()).filePath("parts"); }
QString MigrationSession::state() const
{
    return mTask.isEmpty() && !mReceipt.isEmpty() ? QStringLiteral("COMPLETED") : mTask.value("state").toString();
}
bool MigrationSession::locked() const { return mData.writeGate().locked(); }
void MigrationSession::setNotice(const QString &s) { mMessage = s; emit changed(); }
void MigrationSession::failure(const QString &s)
{
    auto task = mTask;
    task["state"] = "FAILED";
    if (!mStore.hasPreparedCommit()) saveTask(task);
    setNotice(s);
}
bool MigrationSession::saveTask(const QJsonObject &task)
{
    QString error;
    if (!mStore.saveTask(task, &error)) {
        setNotice(QStringLiteral("无法保存迁移状态：") + error);
        return false;
    }
    mTask = task;
    emit changed();
    return true;
}
bool MigrationSession::loadManifest()
{
    const auto expected = mTask.value("manifestHash").toString().toLatin1();
    if (expected.isEmpty()) return false;
    QFile file(QDir(path()).filePath("manifest.json"));
    if (!file.open(QIODevice::ReadOnly) || file.size() > MP::MaxManifestBytes) return false;
    const auto raw = file.readAll();
    if (MP::manifestHash(raw) != expected || !MP::parseManifest(raw, mManifest)) return false;
    mRaw = raw;
    mVerified.clear();
    if (!exporting()) {
        for (const auto &part : mManifest.parts)
            if (MP::verifyPart(MP::partPath(parts(), part.index), part)) mVerified.insert(part.index);
    }
    return true;
}
void MigrationSession::startExport() {
    if (!localAccessAllowed()) return;
 begin(true); }
void MigrationSession::startImport() {
    if (!localAccessAllowed()) return;
 begin(false); }
void MigrationSession::begin(bool isExport)
{
    if (locked() || mWorker || mStore.hasPreparedCommit() || serviceRunning()) return;
    const auto id = uuid();
    QJsonObject task{{"schema", 2}, {"taskId", id}, {"role", isExport ? "export" : "import"},
                     {"state", isExport ? "EXPORTING" : "RECEIVING"}};
    if (isExport) task["exportId"] = id;
    QString err;
    const auto entry = mData.writeGate().enter([&](bool &pending) { return mDb.hasPendingBatches(pending); },
                                               [&] { return mStore.saveTask(task, &err); });
    using Entry = MigrationWriteGate::Entry;
    if (entry != Entry::Entered) {
        if (entry == Entry::Busy || entry == Entry::SyncInProgress)
            setNotice(QStringLiteral("有操作或同步正在进行，结束后请重新发起迁移。"));
        else if (entry == Entry::PendingSync)
            setNotice(QStringLiteral("电脑上有未完成的同步，请先处理同步，再重新发起迁移。"));
        else if (entry == Entry::UnknownSync)
            setNotice(QStringLiteral("无法确认同步是否完成，未开始迁移。"));
        else setNotice(QStringLiteral("无法保存迁移状态：") + err);
        return;
    }
    closeService();
    mServicePaused = false;
    mRaw.clear();
    mVerified.clear();
    mManifest = {};
    mReceipt = {};
    mTask = task;
    setNotice(QString());
    if (!QDir().mkpath(path())) { failure(QStringLiteral("无法创建迁移目录。")); return; }
    if (isExport) exportPackage();
    else pairing();
}
void MigrationSession::exportPackage()
{
    if (mWorker) return;
    const QString root = mStore.activeRoot();
    const QString folder = path();
    const QString out = parts(), id = jobId();
    const auto result = std::make_shared<JobResult>();
    const auto snapshotAt = QDateTime::currentDateTimeUtc();
    mWorker = QThread::create([root, folder, out, id, result, snapshotAt] {
        QTemporaryDir staging(QDir(folder).filePath("export-XXXXXX"));
        if (!staging.isValid()) { result->error = QStringLiteral("无法创建快照目录"); return; }
        const auto snap = staging.filePath("snapshot");
        result->ok = MigrationData::createSnapshot(root, snap, &result->error)
            && MP::build(snap, out, id, result->manifest, &result->error, snapshotAt);
    });
    connect(mWorker, &QThread::finished, this, [this, result] {
        auto *finished = mWorker;
        mWorker = nullptr;
        finished->deleteLater();
        if (!result->ok) { failure(QStringLiteral("无法导出：") + result->error); return; }
        mManifest = result->manifest;
        mRaw = MP::serializeManifest(mManifest);
        if (!save(QDir(path()).filePath("manifest.json"), mRaw)) {
            failure(QStringLiteral("无法保存迁移清单。")); return;
        }
        auto task = mTask;
        task["manifestHash"] = text(MP::manifestHash(mRaw));
        task["state"] = "WAITING_PHONE";
        if (saveTask(task)) pairing();
    });
    mWorker->start();
}
QVariantList MigrationSession::availableNetworks() const
{
    if (mNetworkSource) return mNetworkSource();
    QVariantList result;
    for (const auto &candidate : lanNetworks()) {
        const auto name = candidate.displayName.isEmpty() ? candidate.interfaceName : candidate.displayName;
        result.append(QVariantMap{{"interfaceName", candidate.interfaceName}, {"address", candidate.address},
                                  {"label", name + QStringLiteral(" · ") + candidate.address}});
    }
    return result;
}

bool MigrationSession::requestNetworkSelection()
{
    if (!localAccessAllowed()) return false;

    if (serviceRunning()) {
        setNotice(QStringLiteral("请先停止迁移服务，再切换网卡。"));
        return false;
    }
    if (mWorker || mStore.hasPreparedCommit()) return false;
    if (availableNetworks().isEmpty()) {
        setNotice(QStringLiteral("未找到可用的局域网网卡，请连接 Wi-Fi 或网线后重试。"));
        return false;
    }
    return true;
}

bool MigrationSession::selectNetwork(const QString &interfaceName, const QString &address)
{
    if (!localAccessAllowed()) return false;

    if (!requestNetworkSelection()) return false;
    for (const auto &value : availableNetworks()) {
        const auto candidate = value.toMap();
        if (candidate.value("interfaceName").toString() != interfaceName
            || candidate.value("address").toString() != address) continue;
        mSelectedInterface = interfaceName;
        mSelectedAddress = address;
        mSelectedLabel = candidate.value("label").toString();
        setNotice(QStringLiteral("已选择网卡，请手动启动迁移服务。"));
        return true;
    }
    setNotice(QStringLiteral("这张网卡的地址已变化，请重新选择。"));
    return false;
}

bool MigrationSession::transferInProgress() const
{
    // Keep the gate closed between valid requests, not just while a socket
    // is open. Completed handoffs need only drain the last response.
    return mHttp.hasActiveRequests() || mWorker
        || ((state() == "WAITING_PHONE" || state() == "RECEIVING") && mHttp.hasRecentTransferActivity());
}

void MigrationSession::closeService()
{
    mNetworkCheck.stop();
    mHttp.stop();
    mQrImage.clear();
    mQrSink(QString());
    mBoundInterface.clear();
    mBoundAddress.clear();
    mBoundLabel.clear();
}

void MigrationSession::stopService()
{
    if (!localAccessAllowed()) return;

    if (!serviceRunning()) return;
    if (transferInProgress()) {
        setNotice(QStringLiteral("迁移传输仍在进行。请等传输结束；若已断开，请稍后再试。"));
        return;
    }
    // Requests and UI actions are serialized on the owner thread.
    mServicePaused = true;
    closeService();
    setNotice(QStringLiteral("迁移服务已停止，旧二维码已失效。可换网卡后手动启动。"));
}

void MigrationSession::checkBoundNetwork()
{
    if (!serviceRunning()) return;
    for (const auto &value : availableNetworks()) {
        const auto candidate = value.toMap();
        if (candidate.value("interfaceName").toString() == mBoundInterface
            && candidate.value("address").toString() == mBoundAddress) return;
    }
    mServicePaused = true;
    closeService();
    setNotice(QStringLiteral("当前网卡已断开或地址已变化，旧二维码已失效。请选择可用网卡，启动后重新扫码。"));
}

void MigrationSession::pairing()
{
    using Role = Http::Role;
    const bool receiptOnly = mTask.isEmpty() && !mReceipt.isEmpty();
    if (!(receiptOnly || !mTask.isEmpty())) return;
    if (exporting() && mRaw.isEmpty()) return;
    if (mServicePaused) return;
    closeService();
    const auto options = availableNetworks();
    QVariantMap endpoint;
    if (mSelectedInterface.isEmpty()) {
        if (!options.isEmpty()) endpoint = options.first().toMap();
    } else {
        for (const auto &value : options) {
            const auto candidate = value.toMap();
            if (candidate.value("interfaceName").toString() == mSelectedInterface
                && candidate.value("address").toString() == mSelectedAddress) {
                endpoint = candidate;
                break;
            }
        }
    }
    const auto host = endpoint.value("address").toString();
    if (host.isEmpty()) {
        setNotice(QStringLiteral("未找到可用的局域网地址。请连接 Wi-Fi 或网线，再选择网卡并启动。"));
        return;
    }
    QSslConfiguration tls;
    QByteArray fingerprint;
    QString error;
    if (!Http::generateIdentity(tls, fingerprint, &error)) { setNotice(QStringLiteral("无法启动加密连接：") + error); return; }
    QByteArray random(32, '\0');
    for (auto &byte : random) byte = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
    const auto token = random.toHex();
    const auto expiry = QDateTime::currentDateTimeUtc().addSecs(15 * 60);
    const auto id = receiptOnly ? mReceipt.value("importId").toString() : jobId();
    const auto role = receiptOnly ? Role::Receipt : (exporting() ? Role::Export : Role::Import);
    if (!mHttp.start(tls, QHostAddress(host), 0, role, id, token, expiry,
                     [this](const Request &r) { return dispatch(r); }, &error)) {
        setNotice(QStringLiteral("无法监听局域网：") + error); return;
    }
    mBoundInterface = endpoint.value("interfaceName").toString();
    mBoundAddress = host;
    mBoundLabel = endpoint.value("label").toString();
    mNetworkCheck.start();
    QUrl uri;
    uri.setScheme("https");
    uri.setHost(host);
    uri.setPort(mHttp.port());
    mQrSink(QString::fromUtf8(encode({
        {"protocolVersion", 1}, {"taskId", id},
        {"role", receiptOnly ? "receipt" : (exporting() ? "export" : "import")},
        {"baseUrl", uri.toString()}, {"tlsFingerprintSha256", text(fingerprint)},
        {"token", text(token)}, {"expiresAt", expiry.toString(Qt::ISODate)}
    })));
    mQrImage = QStringLiteral("image://migrationqr/pairing?") + QString::number(++mQrVersion);
    setNotice(QString());
}
void MigrationSession::renewPairing()
{
    if (!localAccessAllowed()) return;

    if (mWorker || mStore.hasPreparedCommit()) return;
    if (serviceRunning() && transferInProgress()) {
        setNotice(QStringLiteral("迁移传输仍在进行，请等传输结束后再刷新二维码。"));
        return;
    }
    mServicePaused = false;
    if (exporting() && mRaw.isEmpty()) {
        if (loadManifest()) { pairing(); return; }
        if (!QFileInfo::exists(parts())) exportPackage();
        else setNotice(QStringLiteral("导出包未完整登记，请取消后重新导出。"));
        return;
    }
    pairing();
}
void MigrationSession::cancel()
{
    if (!localAccessAllowed()) return;

    if (mTask.isEmpty() || mWorker || mStore.hasPreparedCommit()
        || state() == "COMMITTING" || state() == "EXPORT_DELIVERED" || mActivationFailed) return;
    const auto pending = mStore.task();
    if (pending.value("taskId").toString() != jobId()
        || pending.value("role") != mTask.value("role")) return;
    QString error;
    const auto abandoned = jobId();
    const auto onlyExport = exporting();
    if (!mStore.clearTask(&error)) { setNotice(error); return; }
    closeService();
    mServicePaused = false;
    const bool cleaned = mStore.discardTemporary(abandoned, !onlyExport);
    mTask = {};
    mRaw.clear();
    mVerified.clear();
    mManifest = {};
    mData.writeGate().restore(false);
    setNotice(cleaned ? QStringLiteral("已取消，原有日记未改动。")
                      : QStringLiteral("已取消，原有日记未改动。部分暂存文件保留。"));
}
QJsonObject MigrationSession::status() const
{
    const auto receipt = !mReceipt.isEmpty() ? mReceipt : mTask.value("receipt").toObject();
    QJsonArray missing;
    if (receipt.isEmpty()) {
        for (const auto &part : mManifest.parts)
            if (!mVerified.contains(part.index)) missing.append(part.index);
    }
    const qint64 total = mTask.isEmpty() ? receipt.value("partCount").toInteger() : mManifest.parts.size();
    QJsonObject out{{"importId", mTask.isEmpty() ? receipt.value("importId") : mTask.value("taskId")},
                    {"exportId", mTask.isEmpty() ? receipt.value("exportId") : mTask.value("exportId")},
                    {"manifestHash", mTask.isEmpty() ? receipt.value("manifestHash") : mTask.value("manifestHash")},
                    {"state", !receipt.isEmpty() ? QString("COMPLETED") :
                         (state() == "RECEIVING" && mRaw.isEmpty() ? QString("WAIT_MANIFEST") : state())},
                    {"partCount", total}, {"verifiedPartCount", total - missing.size()}, {"missingParts", missing}};
    if (!receipt.isEmpty()) out["receipt"] = receipt;
    else if (state() == "FAILED") out["error"] = QJsonObject{
        {"code", "IMPORT_FAILED"}, {"message", QStringLiteral("无法生成合并结果，请在电脑上查看。")},
        {"retryable", false}};
    return out;
}
MigrationSession::Response MigrationSession::dispatch(const Request &req)
{
    using Route = Http::Route;
    if (req.route == Route::ImportStatus) return Http::json(200, status());
    if (req.route == Route::ExportReceipt) {
        const auto digest = decode(req.body).value("manifestHash").toString();
        QString receiptError;
        const auto prior = mStore.exportReceipt(req.taskId, &receiptError);
        if (!receiptError.isEmpty()) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        const auto pending = mStore.task();
        const bool ownsExport = exporting() && jobId() == req.taskId
            && pending.value("role").toString() == "export"
            && pending.value("taskId").toString() == req.taskId;
        if (!prior.isEmpty()) {
            if (prior.value("manifestHash").toString() != digest) return Http::error(409, "MANIFEST_CONFLICT");
            // An old export receipt can reach a still-running listener even
            // after an unrelated local backup/migration has acquired the gate.
            // Only finish the exact persisted export task.
            if (ownsExport) {
                if (!mStore.clearTask()) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
                mStore.discardTemporary(req.taskId, false);
                mTask["state"] = "EXPORT_DELIVERED";
                mData.writeGate().restore(false);
                setNotice(QStringLiteral("手机已保存分卷，电脑可以继续记事。"));
            }
            else if (pending.isEmpty() && !mStore.hasPreparedCommit())
                mStore.discardTemporary(req.taskId, false); // Retry deferred cleanup.
            return Http::json(200, prior);
        }
        if (mRaw.isEmpty() || digest.toLatin1() != MP::manifestHash(mRaw)) return Http::error(409, "MANIFEST_CONFLICT");
        // A missing historical receipt cannot be recreated from the stale
        // listener once delivery has already completed.
        if (!ownsExport || state() == "EXPORT_DELIVERED")
            return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        const QJsonObject receipt{{"exportId", req.taskId}, {"manifestHash", digest}, {"state", "EXPORT_DELIVERED"},
                                  {"receivedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
        if (!mStore.saveExportReceipt(req.taskId, receipt)) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        if (!mStore.clearTask()) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        mStore.discardTemporary(req.taskId, false);
        mTask["state"] = "EXPORT_DELIVERED";
        mData.writeGate().restore(false);
        setNotice(QStringLiteral("手机已保存分卷，电脑可以继续记事。"));
        return Http::json(200, receipt);
    }
    if (req.route == Route::ExportManifest || req.route == Route::ExportPart) {
        if (state() == "EXPORT_DELIVERED" || !mStore.exportReceipt(req.taskId).isEmpty())
            return Http::error(409, "EXPORT_ALREADY_DELIVERED");
        if (mRaw.isEmpty()) return Http::error(409, "EXPORT_NOT_READY", true);
        Response reply;
        if (req.route == Route::ExportManifest) {
            reply.body = mRaw;
            reply.manifestHash = MP::manifestHash(mRaw);
            return reply;
        }
        if (req.index < 0 || req.index >= mManifest.parts.size()) return Http::error(404, "PART_NOT_FOUND");
        const auto part = mManifest.parts.at(req.index);
        const auto filename = MP::partPath(parts(), req.index);
        if (!MP::verifyPart(filename, part)) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        QFile f(filename);
        if (!f.open(QIODevice::ReadOnly)) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        reply.contentType = "application/octet-stream";
        reply.partHash = part.sha256;
        reply.body = f.read(part.bytes);
        if (reply.body.size() != part.bytes || MP::manifestHash(reply.body) != part.sha256)
            return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        return reply;
    }
    if (mTask.isEmpty() && !mReceipt.isEmpty()) {
        if (req.route == Route::ImportManifest && req.manifestHash == mReceipt.value("manifestHash").toString().toLatin1()
            && MP::manifestHash(req.body) == req.manifestHash) return Http::json(200, status());
        return Http::error(409, "INVALID_STATE");
    }
    if (req.route == Route::ImportManifest) {
        MP::Manifest manifest;
        const auto digest = MP::manifestHash(req.body);
        if (digest != req.manifestHash || !MP::parseManifest(req.body, manifest))
            return Http::error(400, "INVALID_MANIFEST");
        if (!mRaw.isEmpty() && mRaw != req.body) return Http::error(409, "MANIFEST_CONFLICT");
        if (!mRaw.isEmpty()) return Http::json(200, status());
        QString receiptError;
        const auto prior = mStore.receipt(manifest.exportId, &receiptError);
        if (!receiptError.isEmpty()) return Http::error(500, "INTERNAL_ERROR");
        if (!prior.isEmpty()) {
            if (prior.value("manifestHash").toString() != text(digest)) return Http::error(409, "MANIFEST_CONFLICT");
            const auto pending = mStore.task();
            if (jobId() != req.taskId || pending.value("taskId").toString() != req.taskId
                || pending.value("role").toString() != "import")
                return Http::error(409, "INVALID_STATE");
            if (!mStore.clearTask()) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
            mStore.discardTemporary(req.taskId, false);
            mTask = {};
            mReceipt = prior;
            mData.writeGate().restore(false);
            emit changed();
            return Http::json(200, status());
        }
        const QStorageInfo storage(mStore.stateDir());
        qint64 existingBytes = 0;
        QDirIterator reports(QDir(mStore.activeRoot()).filePath("data"), QDir::Files | QDir::NoSymLinks,
                             QDirIterator::Subdirectories);
        while (reports.hasNext()) { reports.next(); existingBytes += reports.fileInfo().size(); }
        constexpr qint64 reserve = 64LL * 1024 * 1024;
        if (!storage.isValid() || !storage.isReady()
            || storage.bytesAvailable() < manifest.archiveBytes * 2 + manifest.unpackedBytes * 2 + existingBytes + reserve)
            return Http::error(507, "INSUFFICIENT_STORAGE", true);
        if (!QDir().mkpath(parts()) || !save(QDir(path()).filePath("manifest.json"), req.body))
            return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        auto task = mTask;
        task["exportId"] = manifest.exportId;
        task["manifestHash"] = text(digest);
        if (!saveTask(task)) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
        mManifest = manifest;
        mRaw = req.body;
        emit changed();
        return Http::json(201, status());
    }
    if (mRaw.isEmpty()) return Http::error(409, "INVALID_STATE");
    if (req.route == Route::ImportPart) {
        if (state() != "RECEIVING") return Http::error(409, "INVALID_STATE");
        if (req.index < 0 || req.index >= mManifest.parts.size()) return Http::error(404, "PART_NOT_FOUND");
        const auto part = mManifest.parts.at(req.index);
        if (req.body.size() != part.bytes) return Http::error(400, "INVALID_LENGTH");
        if (req.partHash != part.sha256 || MP::manifestHash(req.body) != part.sha256)
            return Http::error(422, "PART_HASH_MISMATCH", true);
        const auto file = MP::partPath(parts(), req.index);
        const bool existed = MP::verifyPart(file, part);
        if (!existed && !save(file, req.body)) return Http::error(507, "INSUFFICIENT_STORAGE", true);
        mVerified.insert(part.index);
        setNotice(QStringLiteral("已接收 %1 / %2 卷").arg(mVerified.size()).arg(mManifest.parts.size()));
        return Http::json(existed ? 200 : 201, {{"index", part.index}, {"bytes", part.bytes}, {"state", "VERIFIED"}});
    }
    if (decode(req.body).value("manifestHash").toString().toLatin1() != MP::manifestHash(mRaw))
        return Http::error(409, "MANIFEST_CONFLICT");
    if (state() == "PREVIEW_READY" || state() == "COMMITTING" || mWorker)
        return Http::json(200, status());
    if (state() != "RECEIVING" && state() != "VERIFYING") return Http::error(409, "INVALID_STATE");
    const auto missing = status().value("missingParts").toArray();
    if (!missing.isEmpty())
        return Http::json(409, {{"code", "MISSING_PARTS"}, {"message", "Missing or invalid parts"},
                                {"retryable", true}, {"missingParts", missing}});
    auto task = mTask;
    task["state"] = "VERIFYING";
    if (!saveTask(task)) return Http::error(503, "TEMPORARILY_UNAVAILABLE", true);
    verifyPackage();
    return Http::json(202, status());
}
void MigrationSession::verifyPackage()
{
    const auto snapshot = "snapshot-" + uuid();
    const auto archiveName = snapshot + ".zip";
    const auto archive = QDir(path()).filePath(archiveName);
    const auto incoming = QDir(path()).filePath(snapshot);
    const auto active = mStore.activeRoot(), partPath = parts();
    const auto manifest = mManifest;
    const auto result = std::make_shared<JobResult>();
    mWorker = QThread::create([incoming, archive, active, partPath, manifest, result] {
        result->ok = MP::extract(manifest, partPath, incoming, &result->error, archive)
            && MigrationData::analyzeImport(active, incoming, &result->preview, &result->error);
    });
    connect(mWorker, &QThread::finished, this, [this, result, snapshot, archiveName] {
        auto *finished = mWorker;
        mWorker = nullptr;
        finished->deleteLater();
        if (!result->ok) {
            mVerified.clear();
            for (const auto &part : mManifest.parts)
                if (MP::verifyPart(MP::partPath(parts(), part.index), part)) mVerified.insert(part.index);
            if (mVerified.size() != mManifest.parts.size()) {
                auto task = mTask;
                task["state"] = "RECEIVING";
                if (saveTask(task)) setNotice(QStringLiteral("部分分卷需要补传。"));
            } else {
                failure(QStringLiteral("无法生成合并预览：") + result->error);
            }
            return;
        }
        auto task = mTask;
        task["snapshot"] = snapshot;
        task["archive"] = archiveName;
        recordPreview(task, result->preview);
        if (saveTask(task)) setNotice(QString());
    });
    mWorker->start();
}
void MigrationSession::activatePreparedImport()
{
    const auto id = jobId();
    const auto exportId = mTask.value("exportId").toString();
    const auto base = mStore.baseRoot();
    const auto expectedHash = mTask.value("manifestHash").toString();
    QJsonObject completed;
    QString error;

    // Stay on the owner thread with migration writes locked. No ordinary SQL
    // query runs concurrently, and the migration worker is already finished.
    // Opening the candidate must succeed before the journal/receipt is committed.
    closeService();
    const bool activated = !base.isEmpty() && mData.activateMigrationRoot(base, [&] {
        if (mStore.hasPreparedCommit() && !mStore.completePreparedCommit(&error))
            return false;
        if (mStore.hasPreparedCommit() || mStore.isLocked() || mStore.activeRoot() != base)
            return false;
        completed = mStore.receipt(exportId, &error);
        return error.isEmpty() && completed.value("importId").toString() == id
            && completed.value("manifestHash").toString() == expectedHash;
    });
    if (!activated) {
        mActivationFailed = true;
        setNotice(QStringLiteral("\u672a\u80fd\u542f\u7528\u5408\u5e76\u540e\u7684\u6570\u636e\uff0c\u5199\u5165\u5df2\u6682\u505c\u3002\u8bf7\u91cd\u8bd5\u6216\u91cd\u65b0\u542f\u52a8\u3002")
                  + (error.isEmpty() ? QString() : QStringLiteral(" ") + error));
        return;
    }

    mStore.finishCleanup();
    mTask = {};
    mReceipt = completed;
    mRaw.clear();
    mVerified.clear();
    mManifest = {};
    mActivationFailed = false;
    emit dataRootChanged();
    mData.writeGate().restore(false);
    pairing();
    if (!mQrImage.isEmpty())
        setNotice(QStringLiteral("已加载合并后的数据。可扫码获取成功回执。"));
}

void MigrationSession::confirmImport()
{
    if (!localAccessAllowed()) return;

    if (state() == "COMMITTING" && mActivationFailed) {
        mActivationFailed = false;
        setNotice(QStringLiteral("正在启用合并后的数据…"));
        QTimer::singleShot(0, this, &MigrationSession::activatePreparedImport);
        return;
    }
    if (state() != "PREVIEW_READY" || mWorker || mStore.hasPreparedCommit()) return;
    const auto snapshot = mTask.value("snapshot").toString();
    if (!snapshot.startsWith("snapshot-") || !MigrationStore::validId(snapshot.mid(9))) {
        failure(QStringLiteral("INVALID_SNAPSHOT_REFERENCE"));
        return;
    }
    const auto archiveName = mTask.value("archive").toString();
    if (archiveName != snapshot + ".zip" || mRaw.isEmpty()) {
        failure(QStringLiteral("INVALID_ARCHIVE_REFERENCE"));
        return;
    }
    const auto archive = QDir(path()).filePath(archiveName);
    const auto manifest = mManifest;
    const auto incoming = QDir(path()).filePath(snapshot);
    const auto active = mStore.baseRoot();
    const auto candidate = mStore.candidateRoot(jobId());
    const auto activeDigest = mTask.value("activeDigest").toString();
    const auto snapshotDigest = mTask.value("snapshotDigest").toString();
    if (activeDigest.isEmpty() || snapshotDigest.isEmpty() || candidate.isEmpty()) {
        failure(QStringLiteral("INVALID_PREVIEW"));
        return;
    }
    auto task = mTask;
    task["state"] = "COMMITTING";
    task["confirmed"] = true;
    if (!saveTask(task)) return;
    closeService();
    setNotice(QStringLiteral("\u6b63\u5728\u5408\u5e76\u6570\u636e\u2026"));

    const auto result = std::make_shared<JobResult>();
    mWorker = QThread::create([active, incoming, archive, manifest, candidate, activeDigest, snapshotDigest, result] {
        if (!archiveMatches(archive, manifest)) {
            result->error = "ARCHIVE_CHANGED"; return;
        }
        if (!MigrationData::analyzeImport(active, incoming, &result->preview, &result->error)) return;
        if (result->preview.snapshotDigest != snapshotDigest) {
            result->error = "SNAPSHOT_CHANGED"; return;
        }
        if (result->preview.activeDigest != activeDigest) {
            result->needsConfirmation = result->ok = true; return;
        }
        result->ok = MigrationData::buildCandidate(active, incoming, candidate, nullptr, &result->error);
        if (result->ok) {
            MigrationData::Preview recheck;
            result->ok = MigrationData::analyzeImport(active, incoming, &recheck, &result->error)
                && recheck.activeDigest == activeDigest && recheck.snapshotDigest == snapshotDigest
                && archiveMatches(archive, manifest);
            if (!result->ok && result->error.isEmpty()) result->error = "DATA_CHANGED_DURING_MERGE";
        }
    });
    connect(mWorker, &QThread::finished, this, [this, result] {
        mWorker->deleteLater();
        mWorker = nullptr;
        if (!result->ok) {
            failure(result->error); return;
        }
        if (result->needsConfirmation) {
            auto refreshed = mTask;
            recordPreview(refreshed, result->preview);
            if (saveTask(refreshed)) {
                pairing();
                setNotice(QStringLiteral("\u6570\u636e\u5df2\u53d8\u5316\uff0c\u8bf7\u91cd\u65b0\u786e\u8ba4\u5408\u5e76\u3002"));
            }
            return;
        }
        const QJsonObject receipt{{"importId", jobId()}, {"exportId", mTask.value("exportId")},
                                  {"manifestHash", mTask.value("manifestHash")}, {"state", "COMPLETED"},
                                  {"completedAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
                                  {"counts", mTask.value("preview")}, {"partCount", mManifest.parts.size()}};
        QString error;
        if (!mStore.prepareCommit(jobId(), mTask.value("exportId").toString(),
                                  mTask.value("manifestHash").toString(), receipt, &error)) {
            failure(error); return;
        }
        activatePreparedImport();
    });
    mWorker->start();
}
