#include "LocalBackup.h"
#include "SnapshotArchive.h"
#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/MigrationStore.h"
#include "core/TransferData.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
const QString marker = QStringLiteral("metadata/justdid-backup.json");
struct Work {
    QString error, digest;
    QVariantMap info;
    TransferData::Preview preview;
    bool needsConfirmation = false;
};
void describePreview(QVariantMap &info, const TransferData::Preview &preview)
{
    const auto &count = preview.counts;
    info["existing"] = count.existing;
    info["added"] = count.added;
    info["total"] = count.total;
    info["affected"] = count.affectedDays;
    info["overlappingDays"] = preview.overlappingDays;
    info["overlappingBatches"] = count.overlappingBatches;
}
QString pathAt(const QString &base, const QString &relative)
{
    return QDir(base).filePath(relative);
}
bool inside(const QString &path, const QString &root)
{
    if (root.isEmpty()) return false;
#ifdef Q_OS_WIN
    constexpr auto comparison = Qt::CaseInsensitive;
#else
    constexpr auto comparison = Qt::CaseSensitive;
#endif
    return path.compare(root, comparison) == 0 || path.startsWith(root + '/', comparison);
}
bool copyBounded(const QString &from, const QString &to)
{
    QFile input(from);
    const QFileInfo info(from);
    if (!info.isFile() || info.isSymLink() || info.isJunction() ||
        info.size() <= 0 || info.size() > SnapshotArchive::MaxArchiveBytes ||
        !input.open(QIODevice::ReadOnly)) return false;
    QSaveFile out(to);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly)) return false;
    qint64 total = 0;
    while (!input.atEnd()) {
        const auto bytes = input.read(64 * 1024);
        if (bytes.isEmpty() || bytes.size() > SnapshotArchive::MaxArchiveBytes - total
            || out.write(bytes) != bytes.size()) return false;
        total += bytes.size();
    }
    return total == info.size() && input.error() == QFileDevice::NoError && out.commit();
}
QString payloadDigest(const QString &root)
{
    QStringList names;
    QDirIterator it(root, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto rel = QDir(root).relativeFilePath(it.next());
        if (rel != marker) names.append(rel);
    }
    names.sort(Qt::CaseSensitive);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    for (const auto &rel : names) {
        QFile file(pathAt(root, rel));
        QCryptographicHash item(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !item.addData(&file)) return {};
        digest.addData(rel.toUtf8());
        digest.addData(QByteArray(1, '\0'));
        digest.addData(item.result());
    }
    return QString::fromLatin1(digest.result().toHex());
}
QJsonObject readObject(const QString &path, qint64 limit)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return {};
    const auto bytes = file.read(limit + 1);
    if (bytes.size() > limit || !file.atEnd() || file.error() != QFileDevice::NoError) return {};
    return QJsonDocument::fromJson(bytes).object();
}
void setDates(Work &w, const QString &root)
{
    const auto rows = readObject(pathAt(root, "metadata/index.json"), 16 * 1024 * 1024)
        .value("entries").toArray();
    QStringList dates;
    for (const auto &row : rows) dates.append(row.toObject().value("date").toString());
    dates.sort();
    w.info["days"] = dates.size();
    if (!dates.isEmpty()) { w.info["first"] = dates.first(); w.info["last"] = dates.last(); }
}
bool publishArchive(const QString &archive, const QString &output)
{
#ifdef Q_OS_WIN
    const auto source = QDir::toNativeSeparators(archive);
    const auto target = QDir::toNativeSeparators(output);
    return MoveFileExW(reinterpret_cast<LPCWSTR>(source.utf16()),
                       reinterpret_cast<LPCWSTR>(target.utf16()), MOVEFILE_WRITE_THROUGH) != 0;
#else
    return QFile::rename(archive, output);
#endif
}
bool exportArchive(Work &w, const QString &active, const QString &root, const QString &output)
{
    if (!TransferData::createSnapshot(active, root, &w.error)) return false;
    w.digest = payloadDigest(root);
    const auto timestamp = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    QSaveFile meta(pathAt(root, marker));
    meta.setDirectWriteFallback(false);
    const auto bytes = QJsonDocument(QJsonObject{{"format", "justdid-local-backup"}, {"schema", 1},
        {"createdAt", timestamp}, {"payloadSha256", w.digest}}).toJson(QJsonDocument::Compact);
    if (w.digest.isEmpty() || !meta.open(QIODevice::WriteOnly) || meta.write(bytes) != bytes.size()
        || !meta.commit()) { w.error = "BACKUP_METADATA_WRITE_FAILED"; return false; }
    QTemporaryDir publishing(pathAt(QFileInfo(output).absolutePath(), ".justdid-backup-XXXXXX"));
    if (!publishing.isValid()) { w.error = "BACKUP_DESTINATION_UNAVAILABLE"; return false; }
    const auto archive = pathAt(publishing.path(), "backup.zip");
    SnapshotArchive::Inventory inventory;
    if (!SnapshotArchive::writeBackup(root, archive, inventory, &w.error)) return false;
    if (QFileInfo(archive).size() > SnapshotArchive::MaxArchiveBytes || !publishArchive(archive, output)) {
        w.error = "BACKUP_PUBLISH_FAILED"; return false;
    }
    setDates(w, root);
    w.info["createdAt"] = QDateTime::fromString(timestamp, Qt::ISODate).toLocalTime().toString("yyyy-MM-dd HH:mm");
    w.info["path"] = QDir::toNativeSeparators(output);
    return true;
}
bool buildImport(Work &w, const QString &active, const QString &task, const QString &input)
{
    const auto archive = pathAt(task, "input.zip");
    const auto root = pathAt(task, "snapshot");
    if (!copyBounded(input, archive) || !QDir().mkpath(root)) {
        w.error = "BACKUP_READ_FAILED"; return false;
    }
    SnapshotArchive::Inventory inventory;
    if (!SnapshotArchive::extractBackup(archive, root, inventory, &w.error)) return false;
    const auto meta = readObject(pathAt(root, marker), 4096);
    const auto time = QDateTime::fromString(meta.value("createdAt").toString(), Qt::ISODate);
    w.digest = payloadDigest(root);
    if (meta.value("format").toString() != "justdid-local-backup" || meta.value("schema").toInt() != 1
        || !time.isValid() || w.digest.isEmpty() || w.digest != meta.value("payloadSha256").toString()) {
        w.error = "BACKUP_VERIFICATION_FAILED"; return false;
    }
    if (!TransferData::analyzeImport(active, root, &w.preview, &w.error)) return false;
    setDates(w, root);
    w.info["createdAt"] = time.toLocalTime().toString("yyyy-MM-dd HH:mm");
    describePreview(w.info, w.preview);
    return true;
}
}

LocalBackup::LocalBackup(MigrationStore &store, DataManager &data, DatabaseManager &db, QObject *parent)
    : QObject(parent), mStore(store), mData(data), mDb(db)
{
    const auto task = mStore.task();
    if (!MigrationStore::localTask(task)) return;
    mId = task.value("taskId").toString();
    if (!mStore.hasPreparedCommit() && release(true))
        setState("error", tr(u8"上次备份或导入未完成，已保留当前数据。请重新操作。"));
    else
        setState("blocked", tr(u8"上次操作尚未恢复，写入仍暂停。重新打开软件后再试。"));
}
LocalBackup::~LocalBackup()
{
    if (mWorker) { mWorker->wait(); delete mWorker; }
}
void LocalBackup::setState(const QString &phase, const QString &message)
{
    mPhase = phase; mMessage = message; emit changed();
}
bool LocalBackup::release(bool discardCandidate)
{
    if (!mStore.clearTask()) return false;
    mStore.discardTemporary(mId, discardCandidate);
    mId.clear(); mHash.clear();
    mData.writeGate().restore(false);
    return true;
}
QUrl LocalBackup::suggestedExportFile(const QUrl &folder) const
{
    if (!localAccessAllowed()) return {};

    const QFileInfo requested(folder.toLocalFile());
    QString directory = folder.isLocalFile() && requested.isDir()
        ? requested.absoluteFilePath() : QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (!QFileInfo(directory).isDir()) directory = QDir::homePath();
    const auto base = QStringLiteral("JustDid-Backup-")
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm"));
    for (int i = 1; i <= 100; ++i) {
        const auto suffix = i == 1 ? QString() : QStringLiteral("-%1").arg(i);
        const QFileInfo candidate(pathAt(directory, base + suffix + QStringLiteral(".zip")));
        if (!candidate.exists() && !candidate.isSymLink())
            return QUrl::fromLocalFile(candidate.absoluteFilePath());
    }
    return QUrl::fromLocalFile(pathAt(directory, base + '-'
        + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".zip"));
}
void LocalBackup::exportTo(const QUrl &file) {
    if (!localAccessAllowed()) return;
 start(file, false); }
void LocalBackup::previewImport(const QUrl &file) {
    if (!localAccessAllowed()) return;
 start(file, true); }
void LocalBackup::start(const QUrl &url, bool importing)
{
    if (locked() || busy()) return;
    mSummary.clear(); mOutput.clear();
    auto path = QDir::cleanPath(url.toLocalFile());
    if (!importing && !path.endsWith(".zip", Qt::CaseInsensitive)) path += ".zip";
    const QFileInfo file(path);
    const auto parent = QFileInfo(file.absolutePath()).canonicalFilePath();
    if (!url.isLocalFile() || !file.isAbsolute() || parent.isEmpty() ||
        (!importing && (file.exists() || file.isSymLink() ||
          inside(parent, mStore.activeRoot()) || inside(parent, mStore.baseRoot()) ||
          inside(parent, mStore.stateDir())))) {
        setState("error", tr(u8"请选择有效的 ZIP 路径。导出不能覆盖已有文件，也不能写到数据目录。"));
        return;
    }
    path = pathAt(parent, file.fileName());
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    using Entry = MigrationWriteGate::Entry;
    const auto entry = mData.writeGate().enter(
        [&](bool &pending) { return mDb.hasPendingBatches(pending); }, [&] {
            return mStore.saveTask(QJsonObject{{"schema", 2}, {"taskId", id},
                {"role", importing ? "local-import" : "local-export"},
                {"state", importing ? "VERIFYING" : "EXPORTING"}});
        });
    if (entry != Entry::Entered) {
        setState("error", entry == Entry::PendingSync || entry == Entry::SyncInProgress
            ? tr(u8"有同步尚未完成，请完成同步后重试。")
            : tr(u8"暂不能开始：请确认其他数据操作已结束，且本机数据可用。"));
        return;
    }
    mId = id;
    const auto task = mStore.taskDir(id);
    const auto active = mStore.activeRoot();
    const auto candidate = mStore.candidateRoot(id);
    if (task.isEmpty() || candidate.isEmpty() || !QDir().mkpath(task)) {
        const auto released = release(true);
        setState(released ? "error" : "blocked", tr(u8"无法建立备份暂存目录。")); return;
    }
    auto work = std::make_shared<Work>();
    mWorker = QThread::create([work, active, task, path, importing] {
        const bool ok = importing ? buildImport(*work, active, task, path)
                                  : exportArchive(*work, active, pathAt(task, "snapshot"), path);
        if (!ok && work->error.isEmpty()) work->error = "BACKUP_OPERATION_FAILED";
    });
    connect(mWorker, &QThread::finished, this, [this, work, path, importing] {
        mWorker->deleteLater();
        mWorker = nullptr;
        QString receiptError;
        const bool duplicate = importing && work->error.isEmpty()
            && mStore.hasImportedBackup(work->digest, &receiptError);
        if (!work->error.isEmpty() || duplicate || !receiptError.isEmpty()) {
            const auto released = release(true);
            setState(released ? "error" : "blocked", duplicate ? tr(u8"这份备份已导入过，没有重复合并。") :
                tr(u8"操作未完成，原数据未改动。") + " " + (receiptError.isEmpty() ? work->error : receiptError));
            return;
        }
        mSummary = work->info;
        if (importing) {
            mHash = work->digest;
            auto state = mStore.task();
            state["state"] = "PREVIEW_READY";
            state["confirmed"] = false;
            state["backupHash"] = mHash;
            state["activeDigest"] = work->preview.activeDigest;
            state["snapshotDigest"] = work->preview.snapshotDigest;
            state["preview"] = QJsonObject::fromVariantMap(mSummary);
            if (!mStore.saveTask(state)) {
                setState("blocked", QStringLiteral("PREVIEW_SAVE_FAILED")); return;
            }
            setState("preview", tr(u8"请核对备份内容。合并会保留当前日报，并添加备份中的记录。"));
        } else {
            mOutput = path;
            const auto released = release(false);
            setState(released ? "exported" : "blocked", released ? tr(u8"备份已导出。") :
                tr(u8"备份已导出，但写入锁暂未解除。"));
        }
    });
    setState(importing ? "verifying" : "exporting", importing ? tr(u8"正在校验备份并准备合并预览…") :
        tr(u8"正在整理日报并生成 ZIP…"));
    mWorker->start();
}
void LocalBackup::confirmImport()
{
    if (!localAccessAllowed()) return;

    if (busy() || (mPhase != "preview" && mPhase != "retry")) return;
    if (mPhase == "retry") {
        setState("applying", tr(u8"\u6b63\u5728\u6062\u590d\u5408\u5e76\u6570\u636e\u3002"));
        QTimer::singleShot(0, this, &LocalBackup::activate);
        return;
    }
    auto state = mStore.task();
    const auto activeDigest = state.value("activeDigest").toString();
    const auto snapshotDigest = state.value("snapshotDigest").toString();
    const auto active = mStore.baseRoot();
    const auto candidate = mStore.candidateRoot(mId);
    const auto incoming = pathAt(mStore.taskDir(mId), "snapshot");
    const auto hash = mHash;
    if (activeDigest.isEmpty() || snapshotDigest.isEmpty() || hash.isEmpty() || candidate.isEmpty()) {
        setState("blocked", QStringLiteral("INVALID_PREVIEW")); return;
    }
    state["state"] = "COMMITTING";
    state["confirmed"] = true;
    if (!mStore.saveTask(state)) {
        setState("blocked", QStringLiteral("CONFIRMATION_SAVE_FAILED")); return;
    }
    const auto work = std::make_shared<Work>();
    mWorker = QThread::create([work, active, incoming, candidate, activeDigest, snapshotDigest, hash] {
        if (payloadDigest(incoming) != hash) {
            work->error = "BACKUP_CHANGED"; return;
        }
        if (!TransferData::analyzeImport(active, incoming, &work->preview, &work->error)) return;
        if (work->preview.snapshotDigest != snapshotDigest) {
            work->error = "SNAPSHOT_CHANGED"; return;
        }
        if (work->preview.activeDigest != activeDigest) {
            work->needsConfirmation = true; return;
        }
        if (!TransferData::buildCandidate(active, incoming, candidate, nullptr, &work->error)) {
            if (work->error.isEmpty()) work->error = "MERGE_FAILED";
            return;
        }
        TransferData::Preview recheck;
        if (!TransferData::analyzeImport(active, incoming, &recheck, &work->error)
            || recheck.activeDigest != activeDigest || recheck.snapshotDigest != snapshotDigest
            || payloadDigest(incoming) != hash) {
            if (work->error.isEmpty()) work->error = "DATA_CHANGED_DURING_MERGE";
        }
    });
    connect(mWorker, &QThread::finished, this, [this, work] {
        mWorker->deleteLater();
        mWorker = nullptr;
        if (!work->error.isEmpty()) {
            setState("blocked", work->error); return;
        }
        if (work->needsConfirmation) {
            describePreview(mSummary, work->preview);
            auto refreshed = mStore.task();
            refreshed["state"] = "PREVIEW_READY";
            refreshed["confirmed"] = false;
            refreshed["activeDigest"] = work->preview.activeDigest;
            refreshed["snapshotDigest"] = work->preview.snapshotDigest;
            refreshed["preview"] = QJsonObject::fromVariantMap(mSummary);
            if (!mStore.saveTask(refreshed)) {
                setState("blocked", QStringLiteral("PREVIEW_SAVE_FAILED")); return;
            }
            setState("preview", tr(u8"\u6570\u636e\u5df2\u53d8\u5316\uff0c\u8bf7\u91cd\u65b0\u786e\u8ba4\u5408\u5e76\u3002"));
            return;
        }
        activate();
    });
    setState("applying", tr(u8"\u6b63\u5728\u5408\u5e76\u6570\u636e\u2026"));
    mWorker->start();
}
void LocalBackup::activate()
{
    const auto base = mStore.baseRoot();
    QString error;
    const bool retry = mActivationAttempted;
    const bool hasReceipt = mStore.hasImportedBackup(mHash, &error);
    if (!error.isEmpty()) {
        setState(retry ? "retry" : "blocked", error); return;
    }
    if (!retry && !hasReceipt && !mStore.hasPreparedCommit()
        && !mStore.prepareLocalCommit(mId, mHash, &error)) {
        setState("blocked", error); return;
    }
    mActivationAttempted = true;
    const bool activated = mData.activateMigrationRoot(base, [&] {
        if (mStore.hasPreparedCommit() && !mStore.completePreparedCommit(&error)) return false;
        return !mStore.isLocked() && mStore.activeRoot() == base && mStore.hasImportedBackup(mHash, &error);
    });
    if (!activated) {
        setState("retry",
                 tr(u8"合并未能启用，写入仍暂停。") + " " + error);
        return;
    }
    mStore.finishCleanup();
    mId.clear(); mHash.clear();
    mActivationAttempted = false;
    emit dataRootChanged();
    mData.writeGate().restore(false);
    setState("imported", tr(u8"合并成功，日报已刷新。"));
}
bool LocalBackup::canCancel() const
{
    return !busy() && locked() && !mStore.hasPreparedCommit() && !mActivationAttempted;
}
void LocalBackup::cancel()
{
    if (!localAccessAllowed()) return;

    if (!canCancel()) return;
    const bool released = release(true);
    mSummary.clear();
    setState(released ? QString() : "blocked", released ? tr(u8"已取消，原数据未改动。") :
        tr(u8"未能解除写入锁，请重新打开软件。"));
}
void LocalBackup::openFolder() const
{
    if (!localAccessAllowed()) return;

    if (!mOutput.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(mOutput).absolutePath()));
}
