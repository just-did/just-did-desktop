#include "DataManager.h"
#include "FileManager.h"
#include "DatabaseManager.h"
#include "TransferData.h"
#include "common/Constants.h"

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QThread>
#include <QDir>
#include <QSqlQuery>
#include <QSqlDatabase>
#include <algorithm>

namespace {
// A whole-day snapshot belongs to its own ledger entry. Applying a different
// pending snapshot for the same date would overwrite an unknown merge base.
bool pendingCoverageCompatible(DatabaseManager &db, const QString &batchId,
                               const QList<QDate> &dates, bool resume)
{
    QSet<QDate> requested;
    for (const auto &date : dates) requested.insert(date);
    QList<QPair<QString, QString>> pending;
    if (!db.getCoveringBatches(pending)) return false;
    for (const auto &entry : pending) {
        if (entry.first == batchId) {
            if (!resume) return false;
            continue;
        }
        if (entry.first.isEmpty() || entry.second.isEmpty()) return false;
        QSet<QDate> otherDates;
        for (const auto &value : entry.second.split(',', Qt::KeepEmptyParts)) {
            const auto date = QDate::fromString(value, "yyyyMMdd");
            if (!date.isValid() || date.toString("yyyyMMdd") != value
                || otherDates.contains(date) || requested.contains(date))
                return false;
            otherDates.insert(date);
        }
    }
    return true;
}
}

DataManager::DataManager(FileManager *fileMgr, DatabaseManager *dbMgr, QObject *parent)
    : QObject(parent), mFileMgr(fileMgr), mDbMgr(dbMgr)
{
}

ErrorCode DataManager::addRecord(int year, int month, int day,
                                  const QString &time, const QString &content)
{
    if (!mRootUsable) return ErrorCode::MigrationInProgress;
    MigrationWriteGate::Write write(mWriteGate);
    if (!write) return ErrorCode::MigrationInProgress;

    // Read existing records
    QList<DailyRecord> records = mFileMgr->readDailyFile(year, month, day);

    // Get current version for optimistic lock
    int expectedVersion = 1;
    auto existing = mDbMgr->getIndexEntry(year, month, day);
    if (existing.has_value()) {
        expectedVersion = existing->version;
    }

    // Append new record and sort
    DailyRecord newRec{time, FileManager::normalizeRecordContent(content).trimmed()};
    records.append(newRec);
    std::sort(records.begin(), records.end(), [](const DailyRecord &a, const DailyRecord &b) {
        return a.time < b.time;
    });

    // Build paths（路径唯一入口：经 FileManager 构建）
    QString targetPath = mFileMgr->buildAbsolutePath(year, month, day);
    QString tmpPath = mFileMgr->buildTmpPath(year, month, day);

    emit searchPreparing(year*10000+month*100+day, QStringLiteral("local"));

    // Write to tmp file only (don't rename yet)
    QDir().mkpath(QFileInfo(tmpPath).absolutePath());
    QFile tmpFile(tmpPath);
    if (!tmpFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return ErrorCode::StorageError;
    }

    QString fileContent = FileManager::serializeRecords(records);
    const auto bytes = fileContent.toUtf8();
    if (tmpFile.write(bytes) != bytes.size() || !tmpFile.flush()) return ErrorCode::StorageError;
    tmpFile.close();

    qint64 fileSize = tmpFile.size();

    // Optimistic lock update
    if (existing.has_value()) {
        if (!mDbMgr->updateWithVersion(year, month, day, mFileMgr->buildRelativePath(year, month, day),
                                       fileSize, expectedVersion)) {
            // Version conflict - discard tmp, original file untouched
            QFile::remove(tmpPath);
            return ErrorCode::VersionConflict;
        }
    } else {
        mDbMgr->upsertIndexEntry(year, month, day, mFileMgr->buildRelativePath(year, month, day), fileSize);
    }

    // Now safe to atomically replace the target file
    if ((QFile::exists(targetPath) && !QFile::remove(targetPath))
        || !QFile::rename(tmpPath, targetPath)) return ErrorCode::StorageError;
    const auto verified = mDbMgr->getIndexEntry(year, month, day);
    if (!verified || verified->path != mFileMgr->buildRelativePath(year,month,day)
        || verified->fileSize != QFileInfo(targetPath).size()) return ErrorCode::InternalError;
    emit searchReady(year*10000+month*100+day);
    emit dataChanged(year, month, day);
    return ErrorCode::Success;
}

ErrorCode DataManager::mergeRecords(const QMap<QDate, QList<DailyRecord>> &recordsByDate,
                                     const QString &batchId)
{
    if (!mRootUsable) return ErrorCode::MigrationInProgress;
    MigrationWriteGate::Write write(mWriteGate);
    if (!write) return ErrorCode::MigrationInProgress;

    // 已完成 → 幂等，不重复处理
    QString status = mDbMgr->getBatchStatus(batchId);
    if (status == Constants::BATCH_STATUS_DONE) {
        return ErrorCode::Success;
    }

    // 确定受影响日期：覆盖中续跑以记录为准，新批次以请求数据为准
    QList<QDate> dates;
    if (status == Constants::BATCH_STATUS_COVERING) {
        const QStringList dateStrs = mDbMgr->getBatchDates(batchId);
        for (const auto &ds : dateStrs) {
            QDate d = QDate::fromString(ds, "yyyyMMdd");
            if (d.isValid()) dates.append(d);
        }
    } else {
        dates = recordsByDate.keys();
    }

    // ---- 暂存：仅状态记录不存在时执行 ----
    if (status.isEmpty()) {
        if (!pendingCoverageCompatible(*mDbMgr, batchId, dates, false))
            return ErrorCode::StorageError;
        for (const auto &date : dates) {
            // 清理该批旧快照（脏数据）
            mFileMgr->removeSnapshot(batchId, date.year(), date.month(), date.day());

            // 合并已有数据 + 批数据，按时间排序
            QList<DailyRecord> merged = mFileMgr->readDailyFile(date.year(), date.month(), date.day());
            merged.append(recordsByDate.value(date));
            std::sort(merged.begin(), merged.end(), [](const DailyRecord &a, const DailyRecord &b) {
                return a.time < b.time;
            });

            // 序列化并写快照
            QString content = FileManager::serializeRecords(merged);

            QString snapshotPath = mFileMgr->buildSnapshotPath(batchId, date.year(), date.month(), date.day());
            QDir().mkpath(QFileInfo(snapshotPath).absolutePath());
            QFile snapshotFile(snapshotPath);
            if (!snapshotFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
                return ErrorCode::StorageError;
            }
            snapshotFile.write(content.toUtf8());
            snapshotFile.flush();
            snapshotFile.close();
        }

        // 插入批次记录，状态=覆盖中
        QStringList dateStrs;
        for (const auto &date : dates)
            dateStrs.append(date.toString("yyyyMMdd"));
        mDbMgr->insertBatchRecord(batchId, dateStrs.join(","), Constants::BATCH_STATUS_COVERING);
    }

    // ---- 覆盖：rename 快照 → 正式文件 ----
    return coverBatch(batchId, dates);
}

ErrorCode DataManager::coverBatch(const QString &batchId, const QList<QDate> &dates)
{
    if (!mRootUsable) return ErrorCode::MigrationInProgress;
    MigrationWriteGate::Write write(mWriteGate);
    if (!write) return ErrorCode::MigrationInProgress;

    // Only a confirmed COVERING ledger permits repairing an interrupted rename.
    // A DONE batch stays idempotent even if its dates were later cleaned.
    const auto status = mDbMgr->getBatchStatus(batchId);
    if (status == Constants::BATCH_STATUS_DONE) return ErrorCode::Success;
    if (status != Constants::BATCH_STATUS_COVERING) return ErrorCode::InternalError;
    QSet<QDate> registered, requested;
    for (const auto &value : mDbMgr->getBatchDates(batchId)) {
        const auto date = QDate::fromString(value, "yyyyMMdd");
        if (!date.isValid() || date.toString("yyyyMMdd") != value || registered.contains(date))
            return ErrorCode::InternalError;
        registered.insert(date);
    }
    for (const auto &date : dates) {
        if (!date.isValid() || requested.contains(date)) return ErrorCode::InvalidParameter;
        requested.insert(date);
    }
    if (registered != requested) return ErrorCode::InternalError;
    if (!pendingCoverageCompatible(*mDbMgr, batchId, dates, true))
        return ErrorCode::StorageError;

    for (const auto &date : dates)
        emit searchPreparing(date.year()*10000+date.month()*100+date.day(), QStringLiteral("sync"));
    for (const auto &date : dates) {
        const int y = date.year(), m = date.month(), d = date.day();
        const QString snapshotPath = mFileMgr->buildSnapshotPath(batchId, y, m, d);
        const QString targetPath = mFileMgr->buildAbsolutePath(y, m, d);
        const QFileInfo snapshot(snapshotPath), target(targetPath);
        const QString relativePath = mFileMgr->buildRelativePath(y, m, d);
        qint64 fileSize = 0;

        if (snapshot.exists() || snapshot.isSymLink() || snapshot.isJunction()) {
            if (!TransferData::validateRecoveryDayFile(snapshotPath, &fileSize))
                return ErrorCode::StorageError;
            if (target.isSymLink() || target.isJunction()
                || (target.exists() && (!target.isFile() || !QFile::remove(targetPath))))
                return ErrorCode::StorageError;
            if (!QFile::rename(snapshotPath, targetPath)) return ErrorCode::StorageError;
        } else {
            // Crash after rename but before the index upsert leaves the final
            // file present with a missing/stale index. Reconcile metadata only;
            // do not re-merge contents or invent a missing diary.
            if (!TransferData::validateRecoveryDayFile(targetPath, &fileSize))
                return ErrorCode::StorageError;
        }

        const auto previous = mDbMgr->getIndexEntry(y, m, d);
        if (previous && previous->version < 1) return ErrorCode::InternalError;
        const int expectedVersion = previous ? previous->version : 1;
        if (!previous || previous->path != relativePath || previous->fileSize != fileSize)
            mDbMgr->upsertIndexEntry(y, m, d, relativePath, fileSize);
        const auto verified = mDbMgr->getIndexEntry(y, m, d);
        if (!verified || verified->path != relativePath || verified->fileSize != fileSize
            || verified->version != expectedVersion)
            return ErrorCode::InternalError;
        emit dataChanged(y, m, d);
    }

    mDbMgr->updateBatchStatus(batchId, Constants::BATCH_STATUS_DONE);
    if (mDbMgr->getBatchStatus(batchId) != Constants::BATCH_STATUS_DONE) return ErrorCode::InternalError;
    for (const auto &date : dates)
        emit searchReady(date.year()*10000+date.month()*100+date.day());
    return ErrorCode::Success;
}

QList<IndexEntry> DataManager::getUpdatedIndexForBatch(const QString &batchId)
{
    if (!mRootUsable) return {};
    QStringList dates = mDbMgr->getBatchDates(batchId);
    QList<IndexEntry> result;
    for (const auto &ds : dates) {
        QDate d = QDate::fromString(ds, "yyyyMMdd");
        if (!d.isValid()) continue;
        auto entry = mDbMgr->getIndexEntry(d.year(), d.month(), d.day());
        if (entry.has_value()) {
            result.append(entry.value());
        }
    }
    return result;
}

QList<IndexEntry> DataManager::getMonthIndex(int year, int month)
{
    if (!mRootUsable) return {};
    return mDbMgr->getIndexByMonth(year, month);
}

ErrorCode DataManager::getIndexForDates(const QList<QDate> &dates, QList<IndexEntry> &out)
{
    if (!mRootUsable) return ErrorCode::InternalError;
    return mDbMgr->getIndexByDates(dates, out) ? ErrorCode::Success : ErrorCode::InternalError;
}

ErrorCode DataManager::getIndexOlderThan(const QDate &threshold, QList<IndexEntry> &out)
{
    if (!mRootUsable) return ErrorCode::InternalError;
    return mDbMgr->getIndexOlderThan(threshold, out) ? ErrorCode::Success : ErrorCode::InternalError;
}

bool DataManager::activateMigrationRoot(const QString &baseRoot,
                                        const std::function<bool()> &commit)
{
    if (QThread::currentThread() != thread() || !mWriteGate.locked() || !commit) return false;
    // Before publishing, the active owner must release every SQLite handle.
    // A failed publication leaves data unavailable until verified recovery/retry.
    emit searchRootChanging();
    mRootUsable = false;
    if (!mCheckpointComplete) {
        // A checkpoint might previously have closed the handle but failed
        // because a sidecar remained. Retry the checkpoint, not publication.
        if (!mDbMgr->isOpen()
            && !mDbMgr->openExisting(QDir(baseRoot).filePath("just_do.db"), false))
            return false;
        if (!mDbMgr->checkpointAndClose()) {
            mRootUsable = mDbMgr->isOpen();
            if (mRootUsable) emit searchRootChanged(baseRoot);
            return false;
        }
        mCheckpointComplete = true;
    }
    if (!commit()) return false;
    if (!mDbMgr->openExisting(QDir(baseRoot).filePath("just_do.db"))) return false;
    mFileMgr->rebindRoot(baseRoot);
    mRootUsable = true;
    mCheckpointComplete = false;
    emit searchRootChanged(baseRoot);
    return true;
}

bool DataManager::searchInventory(QMap<int,QString> &paths,QSet<int> &covering)
{
    paths.clear(); covering.clear();
    if (!mRootUsable || mWriteGate.locked()) return false;
    QList<QPair<QString,QString>> batches;
    if (!mDbMgr->getCoveringBatches(batches)) return false;
    for (const auto &batch : batches) {
        for (const auto &value : batch.second.split(',')) {
            const auto d=QDate::fromString(value,"yyyyMMdd");
            if (!d.isValid()) return false;
            covering.insert(d.year()*10000+d.month()*100+d.day());
        }
    }
    QList<IndexEntry> entries;
    if (!mDbMgr->getIndexOlderThan(QDate(10000,1,1),entries)) return false;
    for (const auto &e:entries) {
        const auto d=QDate(e.year,e.month,e.day);
        if (!d.isValid() || e.year>9999 || e.year<1000
            || QDir::fromNativeSeparators(e.path)!=mFileMgr->buildRelativePath(e.year,e.month,e.day))
            return false;
        const int key=e.year*10000+e.month*100+e.day;
        const auto path=mFileMgr->buildAbsolutePath(e.year,e.month,e.day);
        const QFileInfo actual(path);
        if(!covering.contains(key) && (!actual.isFile()||actual.isSymLink()||actual.isJunction()
            ||actual.size()!=e.fileSize))return false;
        paths.insert(key,path);
    }
    return true;
}

bool DataManager::searchDayPath(int day,QString &path,bool &covering)
{
    path.clear();covering=false;
    if (!mRootUsable || mWriteGate.locked()) return false;
    const QDate d(day/10000,day/100%100,day%100);
    if(!d.isValid()) return false;
    QList<QPair<QString,QString>> batches;
    if(!mDbMgr->getCoveringBatches(batches)) return false;
    for(const auto &batch:batches)
        if(batch.second.split(',').contains(d.toString("yyyyMMdd"))) covering=true;
    QList<IndexEntry> entries;
    if(!mDbMgr->getIndexByDates({d},entries)||entries.size()>1)return false;
    if(entries.isEmpty()){
        const QFileInfo actual(mFileMgr->buildAbsolutePath(d.year(),d.month(),d.day()));
        if(!covering && (actual.exists()||actual.isSymLink()||actual.isJunction()))return false;
        return true;
    }
    const auto &e=entries.first();
    if(QDir::fromNativeSeparators(e.path)!=mFileMgr->buildRelativePath(d.year(),d.month(),d.day()))return false;
    path=mFileMgr->buildAbsolutePath(d.year(),d.month(),d.day());
    const QFileInfo actual(path);
    if(!covering&&(!actual.isFile()||actual.isSymLink()||actual.isJunction()||actual.size()!=e.fileSize))return false;
    return true;
}

bool DataManager::hasPendingBatches()
{
    if (!mRootUsable) return true;
    bool has = false;
    return mDbMgr->hasPendingBatches(has) && has;
}

QList<DailyRecord> DataManager::getDailyRecords(int year, int month, int day)
{
    if (!mRootUsable) return {};
    return mFileMgr->readDailyFile(year, month, day);
}

bool DataManager::clearDate(int year, int month, int day)
{
    if (!mRootUsable) return false;
    MigrationWriteGate::Write write(mWriteGate);
    if (!write) return false;

    QList<IndexEntry> before;
    if (!mDbMgr->getIndexByDates({QDate(year,month,day)},before)) return false;
    if (before.isEmpty() && !mFileMgr->existsDailyFile(year,month,day)) return true;
    emit searchPreparing(year*10000+month*100+day, QStringLiteral("cleanup"));
    if (!mFileMgr->deleteDailyFile(year, month, day)) return false;
    mDbMgr->removeIndexEntry(year, month, day);
    QList<IndexEntry> remaining;
    if (!mDbMgr->getIndexByDates({QDate(year,month,day)},remaining) || !remaining.isEmpty()) return false;
    emit searchReady(year*10000+month*100+day);
    emit dataChanged(year, month, day);
    return true;
}

bool DataManager::clearDateRange(const QDate &start, const QDate &end)
{
    if (!mRootUsable) return false;
    MigrationWriteGate::Write write(mWriteGate);
    if (!write) return false;

    QDate d = start;
    while (d <= end) {
        if (!clearDate(d.year(), d.month(), d.day())) return false;
        d = d.addDays(1);
    }
    return true;
}

QJsonObject DataManager::getStorageStats()
{
    if (!mRootUsable) return {};
    return mFileMgr->getStats();
}

QString DataManager::buildRelativePath(int year, int month, int day)
{
    return mFileMgr->buildRelativePath(year, month, day);
}

DataManager::FetchResult DataManager::fetchFiles(const QList<QDate> &dates)
{
    if (!mRootUsable) return {};
    FetchResult result;
    for (const auto &date : dates) {
        // 按文件存在性收录：文件存在即收入（空文件也收），不存在跳过
        if (!mFileMgr->existsDailyFile(date.year(), date.month(), date.day()))
            continue;

        result.files[date] = mFileMgr->readDailyFile(date.year(), date.month(), date.day());
        result.notFound = false;
    }
    return result;
}
