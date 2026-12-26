#include "core/DatabaseManager.h"
#include "core/DataManager.h"
#include "core/FileManager.h"
#include "core/TransferData.h"
#include "core/MigrationStore.h"
#include "core/RootManagementLock.h"
#include "common/Constants.h"
#include "ui/StartupErrorInfo.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QTemporaryDir>
#include <QProcess>
#include <QThread>
#ifdef Q_OS_WIN
#  include <qt_windows.h>
#endif
#include <QUuid>
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while(false)

namespace {
bool put(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly)
        && file.write(bytes) == bytes.size();
}
bool makeRoot(const QString &root, bool withDiary) {
    if (!QDir().mkpath(root)) return false;
    DatabaseManager db;
    if (!db.open(QDir(root).filePath("just_do.db"))) return false;
    FileManager files(root);
    DataManager data(&files,&db);
    if (withDiary && data.addRecord(2026,12,1,"08:10","synthetic history test")!=ErrorCode::Success)
        return false;
    return db.checkpointAndClose();
}
QString id() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QString siblingLock(const QString &state) {
    const auto suffix = QFileInfo(state).fileName().mid(QStringLiteral(".justdid-migration-").size());
    return QDir(QFileInfo(state).absolutePath()).filePath(".justdid-root-"+suffix+".lock");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    if (app.arguments().size() == 3 && app.arguments().at(1) == "--hold-root-lock") {
        RootManagementLock lock;
        QString error;
        if (!lock.acquire(app.arguments().at(2), &error)) return 2;
        std::puts("READY"); std::fflush(stdout);
        QThread::msleep(60000);
        return 0;
    }

    // Every known startup diagnostic carries an allowlisted technical code,
    // useful user-facing guidance, and no fallback to raw paths or errors.
    const QStringList startupCodes{
        "STARTUP_UI_INSTANCE_RUNNING", "STARTUP_SESSION_IN_USE", "STARTUP_UI_LOCK_UNAVAILABLE", "STARTUP_SESSION_LOCK_FAILED",
        "STARTUP_POLICY_DIRECTORY_UNAVAILABLE", "STARTUP_UI_LOAD_FAILED", "STARTUP_LOG_INITIALIZATION_FAILED", "MIGRATION_ROOT_IN_USE",
        "MIGRATION_ROOT_LOCK_UNAVAILABLE", "MIGRATION_ROOT_LOCK_GUARD_FAILED", "MIGRATION_ROOT_INVALID", "INVALID_ROOT",
        "STARTUP_ROOT_INVALID", "MIGRATION_DIRECTORY_UNAVAILABLE", "MIGRATION_ROOT_UNSAFE", "MIGRATION_PATH_LINK",
        "STARTUP_UNSAFE_DATA_PATH", "UNSAFE_DATA_PATH", "INVALID_DATA_PATH", "REPLACE_SCOPE_UNSAFE",
        "REPLACE_ITEM_UNSAFE", "REPLACE_ITEM_OVERLAP", "REPLACE_SOURCE_RESERVED", "REPLACE_MOVE_UNSAFE",
        "REPLACE_PREPARE_UNSAFE", "STARTUP_DATABASE_MISSING", "COMMITTED_DATABASE_MISSING", "MIGRATION_COMMITTED_DATABASE_MISSING",
        "STARTUP_SCHEMA_INVALID", "STARTUP_DATABASE_CORRUPT", "STARTUP_DATABASE_INVALID", "SOURCE_DB_INTEGRITY_FAILED",
        "STARTUP_INDEX_FILE_MISMATCH", "INDEX_FILE_MISMATCH", "STARTUP_INDEX_INVALID", "INDEX_READ_FAILED",
        "STARTUP_INDEX_READ_FAILED", "STARTUP_DATABASE_OPEN_FAILED", "DATABASE_OPEN_EXISTING_FAILED", "DATABASE_NOT_OPEN",
        "SOURCE_DB_UNAVAILABLE", "STARTUP_DATABASE_REOPEN_FAILED", "DATABASE_CHECKPOINT_FAILED", "DATABASE_SIDECAR_REMAINS",
        "SOURCE_DB_NOT_CLOSED", "STARTUP_DATABASE_CREATE_FAILED", "STARTUP_DATABASE_CHANGED", "STARTUP_DATABASE_MARK_FAILED",
        "MIGRATION_DATABASE_NOT_READY", "STARTUP_BATCH_OVERLAP", "STARTUP_COVERING_DATA_MISSING", "STARTUP_BATCH_INVALID", "STARTUP_BATCH_READ_FAILED",
        "INVALID_BATCH_METADATA", "SYNC_STATE_UNKNOWN", "SYNC_BATCH_PENDING", "SYNC_BATCH_PENDING_OR_UNREADABLE",
        "UNSAFE_OR_PENDING_DATA_ENTRY", "STARTUP_INVALID_STAGING", "STARTUP_INVALID_RECOVERY_DAY", "INVALID_DAY_FILE",
        "DAY_TOO_LARGE", "INDEX_VERSION_EXHAUSTED", "LEGACY_MIGRATION_UNFINISHED", "LEGACY_ROOT_POINTER_MISSING",
        "MIGRATION_ROOT_POINTER_INVALID", "LEGACY_RECEIPT_MISMATCH", "LEGACY_ROOT_STATE_CONFLICT", "LEGACY_ROOT_UNMANAGED_CONTENT",
        "UNMANAGED_FILE_CONFLICT", "LEGACY_ROOT_CHANGED", "MIGRATION_ROOT_CHANGED", "REPLACE_SOURCE_CHANGED",
        "REPLACE_BACKUP_CHANGED", "LEGACY_ROOT_CHOICE_INVALID", "LEGACY_ROOT_CHOICE_REQUIRED", "LEGACY_ROOT_CHOICE_CANCELLED",
        "MIGRATION_JOURNAL_ORPHANED", "MIGRATION_JOURNAL_INVALID", "MIGRATION_JOURNAL_CONFLICT", "MIGRATION_FINALIZE_CONFLICT",
        "MIGRATION_ROLLBACK_CONFLICT", "MIGRATION_LAYOUT_INVALID", "REPLACE_JOURNAL_INVALID", "REPLACE_PLAN_CONFLICT",
        "REPLACE_PREPARE_CONFLICT", "REPLACE_BACKUP_CONFLICT", "REPLACE_INSTALL_CONFLICT", "REPLACE_ROLLBACK_CONFLICT",
        "REPLACE_ROLLBACK_VERIFY_FAILED", "REPLACE_ROLLBACK_BACKUP_REMAINS", "MIGRATION_METADATA_UNSAFE", "MIGRATION_METADATA_INVALID",
        "MIGRATION_TASK_INVALID", "MIGRATION_TASK_CONFLICT", "MIGRATION_RECEIPT_CONFLICT", "MIGRATION_RECEIPT_INVALID",
        "MIGRATION_RECEIPT_REQUEST_INVALID", "BACKUP_RECEIPT_INVALID", "BACKUP_RECEIPT_REQUEST_INVALID", "REPLACE_JOURNAL_UNSAFE",
        "MIGRATION_METADATA_READ_FAILED", "MIGRATION_METADATA_WRITE_FAILED", "MIGRATION_METADATA_REMOVE_FAILED", "REPLACE_JOURNAL_READ_FAILED",
        "REPLACE_JOURNAL_WRITE_FAILED", "REPLACE_RENAME_FAILED", "MIGRATION_CANDIDATE_HASH_FAILED", "CANDIDATE_DB_WRITE_FAILED",
        "CANDIDATE_VERIFICATION_FAILED", "STAGING_DB_JOURNAL_FAILED", "STAGING_DB_NOT_CLOSED", "STAGING_DB_OPEN_FAILED",
        "STAGING_WRITE_FAILED", "INVALID_SNAPSHOT_INDEX", "INVALID_SNAPSHOT_METADATA", "METADATA_TOO_LARGE",
        "MIGRATION_REPLACEMENT_ROLLED_BACK", "LEGACY_REPLACEMENT_ROLLED_BACK", "REPLACE_ROLLED_BACK", "MIGRATION_COMMIT_NOT_PREPARED",
        "MIGRATION_COMMIT_PREPARED", "MIGRATION_COMMIT_REQUEST_INVALID", "BACKUP_COMMIT_REQUEST_INVALID", "REPLACE_ALREADY_COMMITTED",
        "MIGRATION_CLEANUP_PENDING", "REPLACE_CLEANUP_FAILED", "REPLACE_CLEANUP_NOT_TERMINAL", "BACKUP_ALREADY_IMPORTED",
        "STARTUP_MIGRATION_CHECK_FAILED", "LEGACY_ROOT_RESOLUTION_FAILED", "STARTUP_ROOT_VALIDATION_FAILED",
        "REPLACE_RENAME_FAILED_32", "REPLACE_RENAME_FAILED_0",
        "REPLACE_RENAME_FAILED_4294967295",
        "REPLACE_INTERRUPTED_prepared", "REPLACE_INTERRUPTED_after-replace-1"
    };
    for (const auto &code : startupCodes) {
        const auto diagnostic = startupErrorInfo(code);
        CHECK(diagnostic.code == code && !diagnostic.title.isEmpty()
            && !diagnostic.reason.isEmpty() && !diagnostic.impact.isEmpty()
            && !diagnostic.action.isEmpty());
        CHECK(startupErrorText(diagnostic).contains(code));
    }
    const auto missing = startupErrorInfo("STARTUP_DATABASE_MISSING");
    CHECK(missing.reason.contains("just_do.db") && missing.reason.contains("data/")
        && missing.action.contains(QStringLiteral("\u5b8c\u6574\u5907\u4efd"))
        && missing.action.contains(QStringLiteral("\u540c\u4e00")) && missing.action.contains("just_do.db")
        && missing.action.contains(QStringLiteral("\u8bf7\u52ff\u5220\u9664"))
        && missing.action.contains(QStringLiteral("\u6280\u672f\u652f\u6301")));
    CHECK(missing.reason.contains(QStringLiteral("TXT")) && missing.reason.contains(QStringLiteral("\u7248\u672c"))
        && missing.reason.contains(QStringLiteral("\u540c\u6b65\u6279\u6b21")));
    CHECK(missing.title != startupErrorInfo("MIGRATION_COMMITTED_DATABASE_MISSING").title);
    CHECK(startupErrorInfo("STARTUP_SCHEMA_INVALID").title != startupErrorInfo("STARTUP_DATABASE_CORRUPT").title);
    CHECK(startupErrorInfo("STARTUP_SCHEMA_INVALID").title != startupErrorInfo("STARTUP_DATABASE_INVALID").title);
    CHECK(startupErrorInfo("STARTUP_INDEX_FILE_MISMATCH").title != startupErrorInfo("STARTUP_INDEX_INVALID").title);
    CHECK(startupErrorInfo("STARTUP_INDEX_INVALID").title != startupErrorInfo("STARTUP_INDEX_READ_FAILED").title);
    CHECK(startupErrorInfo("MIGRATION_JOURNAL_ORPHANED").title != startupErrorInfo("MIGRATION_JOURNAL_CONFLICT").title);
    CHECK(startupErrorInfo("LEGACY_ROOT_POINTER_MISSING").title != startupErrorInfo("LEGACY_RECEIPT_MISMATCH").title);
    CHECK(startupErrorInfo("MIGRATION_ROOT_IN_USE").title != startupErrorInfo("MIGRATION_ROOT_LOCK_UNAVAILABLE").title);
    const auto mismatch = startupErrorInfo("STARTUP_INDEX_FILE_MISMATCH");
    CHECK(mismatch.action.contains("data") && mismatch.action.contains("just_do.db"));
    const QStringList privateErrors{
        "D:/Users/secret-diary/just_do.db",
        "REPLACE_RENAME_FAILED_D:/private/path",
        "REPLACE_RENAME_FAILED_32/private/path",
        "REPLACE_RENAME_FAILED_4294967296",
        "REPLACE_RENAME_FAILED_32\nsecret",
        "REPLACE_INTERRUPTED_D:/private/path",
        "STARTUP_DATABASE_MISSING D:/private/path",
        "UNRECOGNIZED_INTERNAL_ERROR", ""
    };
    for (const auto &input : privateErrors) {
        const auto diagnostic = startupErrorInfo(input);
        const auto text = startupErrorText(diagnostic);
        CHECK(diagnostic.code == "STARTUP_UNKNOWN"
            && !diagnostic.title.isEmpty() && !diagnostic.reason.isEmpty()
            && !diagnostic.impact.isEmpty() && !diagnostic.action.isEmpty()
            && !text.contains("D:/") && !text.contains("secret"));
        CHECK(input.isEmpty() || !text.contains(input));
    }

    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QString error;
    auto root = tmp.filePath("root"), source = tmp.filePath("source"), snapshot = tmp.filePath("snapshot");
    CHECK(makeRoot(root,false)&&makeRoot(source,true));
    CHECK(TransferData::createSnapshot(source,snapshot,&error));
    QString state;
    const auto importId=id(), exportId=id();
    const QString manifest(64,'a');
    {
        MigrationStore store;
        CHECK(store.open(root,&error));
        state=store.stateDir();
        const auto legacyState=RootManagementLock::legacyStatePath(store.baseRoot());
        const auto sibling=siblingLock(legacyState), legacy=QDir(legacyState).filePath("root.lock");
        const auto lock=QDir(store.baseRoot()).filePath(".justdid.lock");
        CHECK(state==QDir(store.baseRoot()).filePath(".justdid"));
        CHECK(QFileInfo::exists(lock));
        CHECK(!QFileInfo::exists(legacyState)&&!QFileInfo::exists(sibling)&&!QFileInfo::exists(legacy));
        MigrationStore contender;
        CHECK(!contender.open(root,&error)&&error=="MIGRATION_ROOT_IN_USE");
#ifdef Q_OS_WIN
        CHECK(!QFile::remove(lock));
        CHECK(QFileInfo::exists(lock));
#endif
        TransferData::Preview preview;
        CHECK(TransferData::analyzeImport(root,snapshot,&preview,&error));
        CHECK(store.saveTask({{"schema",2},{"confirmed",true},{"taskId",importId},
                              {"role","import"},{"state","COMMITTING"},{"exportId",exportId},
                              {"manifestHash",manifest},{"activeDigest",preview.activeDigest},
                              {"snapshotDigest",preview.snapshotDigest}},&error));
        CHECK(TransferData::buildCandidate(root,snapshot,store.candidateRoot(importId),nullptr,&error));
        CHECK(store.prepareCommit(importId,exportId,manifest,{{"importId",importId},{"exportId",exportId},
                              {"manifestHash",manifest},{"state","COMPLETED"}},&error));
        CHECK(store.completePreparedCommit(&error));
        store.finishCleanup();
        CHECK(store.lastImportReceipt(&error).value("exportId")==exportId&&error.isEmpty());
    }
    const auto legacyState=RootManagementLock::legacyStatePath(root);
    const auto sibling=siblingLock(legacyState), legacy=QDir(legacyState).filePath("root.lock");
    const auto fixedLock=QDir(root).filePath(".justdid.lock");
    CHECK(!QFileInfo::exists(fixedLock)&&!QFileInfo::exists(sibling)&&!QFileInfo::exists(legacy));
    CHECK(FileManager(root).readDailyFile(2026,12,1).size()==1);
    const auto relocated=tmp.filePath("root-relocated");
    CHECK(QDir().rename(root,relocated));
    root=relocated;
    {
        MigrationStore store;
        CHECK(store.open(root,&error));
        state=store.stateDir();
        CHECK(state==QDir(root).filePath(".justdid"));
        CHECK(store.lastImportReceipt(&error).value("exportId")==exportId&&error.isEmpty());
        CHECK(store.receipt(exportId,&error).value("manifestHash")==manifest&&error.isEmpty());
        CHECK(FileManager(root).readDailyFile(2026,12,1).size()==1);
    }
    const auto movedLegacyState=RootManagementLock::legacyStatePath(root);
    const auto receipt=QDir(state).filePath("receipts/"+exportId+".json");
    const auto layout=QDir(state).filePath("layout-state.json");
    // A deleted historical receipt must not manufacture success or block startup.
    CHECK(QFile::remove(receipt));
    {
        MigrationStore store;
        CHECK(store.open(root,&error));
        CHECK(store.lastImportReceipt(&error).isEmpty()&&error.isEmpty());
        CHECK(store.activeRoot()==root);
    }
    // Receipt history alone, without a physical legacy generation, is not a lost pointer.
    CHECK(put(receipt,QJsonDocument(QJsonObject{{"importId",importId},{"exportId",exportId},
         {"manifestHash",manifest},{"state","COMPLETED"}}).toJson(QJsonDocument::Compact)));
    CHECK(QFile::remove(layout));
    {
        MigrationStore store;
        CHECK(store.open(root,&error));
        CHECK(store.activeRoot()==root);
        CHECK(store.lastImportReceipt(&error).isEmpty()&&error.isEmpty());
    }
    { MigrationStore store; CHECK(store.open(root,&error)); CHECK(store.receipt(exportId,&error).value("manifestHash")==manifest&&error.isEmpty()); }
    // Backups existing without any durable replacement intent/journal never
    // authorize an inferred recovery. Even without a pointer, block safely.
    const auto loneBackup=QDir(state).filePath("replacement/backup-0/evidence");
    CHECK(put(loneBackup,"uncommitted prior data"));
    {
        MigrationStore store;
        CHECK(!store.open(root,&error)&&!error.isEmpty());
        CHECK(QFileInfo::exists(loneBackup));
    }
    CHECK(QFile::remove(loneBackup));
    CHECK(QDir().rmdir(QFileInfo(loneBackup).absolutePath()));
    // A physical generation without a valid pointer/layout is ambiguous.
    // Preserve files, don't recover by guessing.
    const auto orphan=QDir(state).filePath("generations/"+id()+"/evidence");
    CHECK(put(orphan,"legacy"));
    if(QFileInfo::exists(layout)) CHECK(QFile::remove(layout));
    {
        MigrationStore store;
        CHECK(!store.open(root,&error)&&!error.isEmpty());
        CHECK(QFileInfo::exists(orphan));
    }
    // Each old lock alone must block a modern store, even before metadata
    // inspection. Keep this separate from the deliberately blocked orphan.
    {
        const auto lockRoot=tmp.filePath("legacy-lock-check");
        CHECK(makeRoot(lockRoot,false));
        const auto oldState=RootManagementLock::legacyStatePath(lockRoot);
        CHECK(QDir().mkpath(oldState));
        for (const auto &oldPath : {siblingLock(oldState),QDir(oldState).filePath("root.lock")}) {
            QLockFile old(oldPath); old.setStaleLockTime(0);
            CHECK(old.tryLock(0));
            MigrationStore store;
            CHECK(!store.open(lockRoot,&error)&&error=="MIGRATION_ROOT_IN_USE");
            CHECK(QFileInfo::exists(oldPath));
            old.unlock();
        }
    }
    // Explicitly delete only the synthetic history directory while stopped.
    const auto canonical=QFileInfo(state).canonicalFilePath();
    CHECK(canonical.startsWith(QFileInfo(tmp.path()).canonicalFilePath()+"/"));
    CHECK(QDir(canonical).removeRecursively());
    {
        MigrationStore store;
        CHECK(store.open(root,&error));
        CHECK(store.activeRoot()==root&&FileManager(root).readDailyFile(2026,12,1).size()==1);
        CHECK(store.lastImportReceipt(&error).isEmpty()&&error.isEmpty());
        state=store.stateDir();
    }
    // Unfinished old migration must never be recovered by guesswork.
    auto pendingTask=QDir(movedLegacyState).filePath("task.json");
    CHECK(put(pendingTask,QJsonDocument(QJsonObject{{"taskId",id()},{"role","import"},
         {"state","PREVIEW_READY"}}).toJson(QJsonDocument::Compact)));
    {
        MigrationStore store;
        CHECK(!store.open(root,&error)&&!error.isEmpty());
        CHECK(QFileInfo::exists(pendingTask));
    }
    CHECK(QFile::remove(pendingTask));
    // Confirmed-state metadata with contradictory legacy pointer must block.
    CHECK(put(QDir(state).filePath("layout-state.json"),"{\"schema\":2,\"layout\":\"configured\"}"));
    CHECK(put(QDir(movedLegacyState).filePath("active-root.json"),QJsonDocument(QJsonObject{
          {"schema",1},{"importId",id()},{"exportId",id()}}).toJson(QJsonDocument::Compact)));
    {
        MigrationStore store;
        CHECK(!store.open(root,&error)&&!error.isEmpty());
    }
    // The ordinary startup validator is independent of optional migration
    // history: allow a truly blank root, but not missing/corrupt DB or index.
    {
        bool exists=true;
        const auto empty=tmp.filePath("empty-normal"), absent=tmp.filePath("not-created");
        CHECK(TransferData::validateStartupRoot(absent,&exists,&error)&&!exists&&error.isEmpty());
        CHECK(QDir().mkpath(empty));
        CHECK(TransferData::validateStartupRoot(empty,&exists,&error)&&!exists&&error.isEmpty());
        CHECK(makeRoot(empty,false));
        CHECK(TransferData::validateStartupRoot(empty,&exists,&error)&&exists&&error.isEmpty());
        CHECK(TransferData::validateStartupRoot(root,&exists,&error)&&exists&&error.isEmpty());
        const auto missing=tmp.filePath("missing-db"), corrupt=tmp.filePath("corrupt-db"), badIndex=tmp.filePath("bad-index");
        CHECK(makeRoot(missing,true));
        CHECK(QFile::remove(QDir(missing).filePath("just_do.db")));
        CHECK(!TransferData::validateStartupRoot(missing,&exists,&error)&&!error.isEmpty());
        CHECK(put(QDir(corrupt).filePath("just_do.db"),"not-a-database"));
        CHECK(!TransferData::validateStartupRoot(corrupt,&exists,&error)&&!error.isEmpty());
        CHECK(makeRoot(badIndex,true));
        CHECK(QFile::remove(FileManager(badIndex).buildAbsolutePath(2026,12,1)));
        CHECK(!TransferData::validateStartupRoot(badIndex,&exists,&error)&&!error.isEmpty());
    }
    // Ordinary sync COVERING recovery is independent of migration history.
    // Simulate three physical crash windows with actual diary/snapshot files.
    for(int window=0;window<4;++window) {
        const auto pendingRoot=tmp.filePath(QStringLiteral("pending-window-%1").arg(window));
        const bool priorDiary=(window==1||window==3);
        CHECK(makeRoot(pendingRoot,priorDiary));
        FileManager files(pendingRoot);
        const auto batch=id();
        const QDate date(2026,12,1);
        const QString snapshotPath=files.buildSnapshotPath(batch,2026,12,1);
        const QString formalPath=files.buildAbsolutePath(2026,12,1);
        const QList<DailyRecord> records{{"08:00","new pending report with different size"}};
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            db.insertBatchRecord(batch,"20261201",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            CHECK(put(snapshotPath,FileManager::serializeRecords(records).toUtf8()));
            // windows 0/1: snapshot survives, with absent or old formal file.
            // windows 2/3: rename completed; index is missing or still old.
            if(window>=2) {
                if(QFile::exists(formalPath)) CHECK(QFile::remove(formalPath));
                CHECK(QFile::rename(snapshotPath,formalPath));
            }
            db.close(); // Deliberately leave the COVERING ledger intact.
        }
        bool exists=false;
        CHECK(TransferData::validateStartupRoot(pendingRoot,&exists,&error)&&exists&&error.isEmpty());
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            DataManager data(&files,&db);
            CHECK(data.coverBatch(batch,{date})==ErrorCode::Success);
            CHECK(db.getBatchStatus(batch)==QString::fromUtf8(Constants::BATCH_STATUS_DONE));
            const auto index=db.getIndexEntry(2026,12,1);
            CHECK(index.has_value()&&index->fileSize==QFileInfo(formalPath).size());
            CHECK(!QFile::exists(snapshotPath)&&files.readDailyFile(2026,12,1).size()==1);
            CHECK(files.readDailyFile(2026,12,1).first().content==records.first().content);
            CHECK(db.checkpointAndClose());
        }
        CHECK(TransferData::validateStartupRoot(pendingRoot,&exists,&error)&&exists&&error.isEmpty());
        // Explicitly clearing a finished date doesn't invalidate the DONE ledger.
        // Replaying either entry point must not resurrect its old content.
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            DataManager data(&files,&db);
            CHECK(data.clearDate(2026,12,1));
            CHECK(data.coverBatch(batch,{date})==ErrorCode::Success);
            CHECK(data.mergeRecords({{date,records}},batch)==ErrorCode::Success);
            CHECK(!QFile::exists(formalPath)&&!db.getIndexEntry(2026,12,1).has_value());
            CHECK(db.getBatchStatus(batch)==QString::fromUtf8(Constants::BATCH_STATUS_DONE));
            CHECK(db.checkpointAndClose());
        }
        CHECK(TransferData::validateStartupRoot(pendingRoot,&exists,&error)&&exists&&error.isEmpty());
    }
    {
        const auto pendingRoot=tmp.filePath("pending-both-missing");
        CHECK(makeRoot(pendingRoot,false));
        FileManager files(pendingRoot);
        const auto batch=id();
        bool exists=false;
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            db.insertBatchRecord(batch,"20261201",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            db.close(); // Deliberately leave the COVERING ledger intact.
        }
        CHECK(!TransferData::validateStartupRoot(pendingRoot,&exists,&error)&&!error.isEmpty());
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            DataManager data(&files,&db);
            CHECK(data.coverBatch(batch,{QDate(2026,12,1)})!=ErrorCode::Success);
            CHECK(db.getBatchStatus(batch)==QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            CHECK(!db.getIndexEntry(2026,12,1).has_value());
            db.close(); // Deliberately leave the COVERING ledger intact.
        }
    }
    {
        const auto pendingRoot=tmp.filePath("pending-unrelated-index-failure");
        CHECK(makeRoot(pendingRoot,true)); // index on Dec 1 is NOT pending.
        FileManager files(pendingRoot);
        const auto batch=id();
        CHECK(QFile::remove(files.buildAbsolutePath(2026,12,1)));
        CHECK(put(files.buildSnapshotPath(batch,2026,12,2),
                  FileManager::serializeRecords({{"08:00","legitimate pending on Dec 2"}}).toUtf8()));
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            db.insertBatchRecord(batch,"20261202",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            db.close(); // Deliberately leave the COVERING ledger intact.
        }
        bool exists=false;
        CHECK(!TransferData::validateStartupRoot(pendingRoot,&exists,&error)&&!error.isEmpty());
    }

    // Distinct covering ledgers may not replace the same whole-day snapshot.
    {
        const auto pendingRoot = tmp.filePath("pending-overlap");
        CHECK(makeRoot(pendingRoot, true));
        FileManager files(pendingRoot);
        const auto first = id(), second = id();
        const QDate date(2026,12,1);
        const auto formal = files.buildAbsolutePath(2026,12,1);
        const auto snapshotA = files.buildSnapshotPath(first,2026,12,1);
        const auto snapshotB = files.buildSnapshotPath(second,2026,12,1);
        const auto recordsA = FileManager::serializeRecords({{"08:10","first pending snapshot"}}).toUtf8();
        const auto recordsB = FileManager::serializeRecords({{"08:20","second pending snapshot"}}).toUtf8();
        CHECK(put(snapshotA, recordsA) && put(snapshotB, recordsB));
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            db.insertBatchRecord(first,"20261201",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            db.insertBatchRecord(second,"20261201",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            db.close();
        }
        bool exists = false;
        CHECK(!TransferData::validateStartupRoot(pendingRoot,&exists,&error));
        CHECK(error == "STARTUP_BATCH_OVERLAP");
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            DataManager data(&files,&db);
            CHECK(data.coverBatch(first,{date}) != ErrorCode::Success);
            CHECK(data.coverBatch(second,{date}) != ErrorCode::Success);
            CHECK(db.getBatchStatus(first)==QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            CHECK(db.getBatchStatus(second)==QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            CHECK(QFileInfo::exists(formal) && files.readDailyFile(2026,12,1).size()==1
                && files.readDailyFile(2026,12,1).first().content=="synthetic history test");
            QFile a(snapshotA), b(snapshotB);
            CHECK(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
            CHECK(a.readAll()==recordsA && b.readAll()==recordsB);
            db.close();
        }
    }
    // A new batch must not create any snapshot or ledger before an overlapping
    // older pending batch is recovered. Distinct dates remain usable.
    {
        const auto pendingRoot = tmp.filePath("pending-overlap-new");
        CHECK(makeRoot(pendingRoot, true));
        FileManager files(pendingRoot);
        const auto pending = id(), newBatch = id(), distinct = id(), distinctPending = id();
        const QDate dateA(2026,12,1), dateB(2026,12,2), dateC(2026,12,3);
        const auto snapshotA = files.buildSnapshotPath(pending,2026,12,1);
        const auto snapshotC = files.buildSnapshotPath(distinctPending,2026,12,3);
        const auto pendingRecords=FileManager::serializeRecords({{"08:10","first pending snapshot"}}).toUtf8();
        CHECK(put(snapshotA,pendingRecords));
        CHECK(put(snapshotC,FileManager::serializeRecords({{"08:30","third pending snapshot"}}).toUtf8()));
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            db.insertBatchRecord(pending,"20261201",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            db.insertBatchRecord(distinctPending,"20261203",QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            DataManager data(&files,&db);
            QList<DailyRecord> incoming{{"09:10","new independent record"}};
            CHECK(data.mergeRecords({{dateA,incoming}},newBatch)!=ErrorCode::Success);
            CHECK(db.getBatchStatus(newBatch).isEmpty());
            CHECK(!QFileInfo::exists(files.buildSnapshotPath(newBatch,2026,12,1)));
            CHECK(db.getBatchStatus(pending)==QString::fromUtf8(Constants::BATCH_STATUS_COVERING));
            CHECK(data.mergeRecords({{dateB,incoming}},distinct)==ErrorCode::Success);
            CHECK(db.getBatchStatus(distinct)==QString::fromUtf8(Constants::BATCH_STATUS_DONE));
            CHECK(QFileInfo::exists(snapshotA) && QFileInfo::exists(snapshotC));
            db.close();
        }
        bool exists = false;
        CHECK(TransferData::validateStartupRoot(pendingRoot,&exists,&error) && exists);
        {
            DatabaseManager db;
            CHECK(db.openExisting(QDir(pendingRoot).filePath("just_do.db")));
            DataManager data(&files,&db);
            CHECK(data.coverBatch(pending,{dateA})==ErrorCode::Success);
            CHECK(data.coverBatch(distinctPending,{dateC})==ErrorCode::Success);
            CHECK(data.mergeRecords({{dateA,{{"09:10","new independent record"}}}},newBatch)==ErrorCode::Success);
            CHECK(files.readDailyFile(2026,12,1).size()==2);
            CHECK(files.readDailyFile(2026,12,2).size()==1);
            CHECK(files.readDailyFile(2026,12,3).size()==1);
            CHECK(db.checkpointAndClose());
        }
        CHECK(TransferData::validateStartupRoot(pendingRoot,&exists,&error) && exists);
    }
    // The actual new lock also survives contention in a separate process.
    // Force only our synthetic child to exit and verify stale-lock recovery.
    {
        const auto lockRoot=tmp.filePath("crash-lock-root");
        CHECK(QDir().mkpath(lockRoot));
        const auto fixed=QDir(lockRoot).filePath(".justdid.lock");
        QProcess child;
        child.start(app.applicationFilePath(), {"--hold-root-lock", lockRoot});
        CHECK(child.waitForStarted(10000) && child.waitForReadyRead(10000));
        CHECK(child.readAllStandardOutput().contains("READY"));
        CHECK(QFileInfo::exists(fixed));
#ifdef Q_OS_WIN
        CHECK(!QFile::remove(fixed));
#endif
        {
            MigrationStore contender;
            CHECK(!contender.open(lockRoot,&error)&&error=="MIGRATION_ROOT_IN_USE");
        }
        child.kill();
        CHECK(child.waitForFinished(10000));
        {
            MigrationStore recovered;
            CHECK(recovered.open(lockRoot,&error));
        }
        CHECK(!QFileInfo::exists(fixed));
    }
#ifdef Q_OS_WIN
    // A managed file must not be an alias for some unrelated hard link.
    {
        const auto hardRoot=tmp.filePath("hardlink-root");
        const auto external=tmp.filePath("outside-metadata.json");
        const auto metadata=QDir(hardRoot).filePath(".justdid/layout-state.json");
        CHECK(put(external, "{}"));
        CHECK(QDir().mkpath(QFileInfo(metadata).absolutePath()));
        const auto source=QDir::toNativeSeparators(external), target=QDir::toNativeSeparators(metadata);
        CHECK(CreateHardLinkW(reinterpret_cast<LPCWSTR>(target.utf16()),
                              reinterpret_cast<LPCWSTR>(source.utf16()), nullptr));
        CHECK(RootManagementLock::probe(metadata)==RootManagementLock::Entry::Unsafe);
        MigrationStore blocked;
        CHECK(!blocked.open(hardRoot,&error));
        CHECK(QFileInfo::exists(external)&&QFileInfo::exists(metadata));
    }
#endif
    return 0;
}
