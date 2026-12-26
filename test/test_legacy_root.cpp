#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/MigrationStore.h"
#include "core/RootManagementLock.h"
#include "core/ReplacementTransaction.h"
#include <QDirIterator>
#include "core/TransferData.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QUuid>
#include <cstdio>

#define REQUIRE(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return false; } } while(false)
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while(false)

namespace {
QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QString at(const QString &root, const QString &name) { return QDir(root).filePath(name); }

bool saveJson(const QString &path, const QJsonObject &object)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}

bool createData(const QString &root, const QString &record)
{
    REQUIRE(QDir().mkpath(root));
    DatabaseManager db;
    REQUIRE(db.open(at(root, "just_do.db")));
    FileManager files(root);
    DataManager data(&files, &db);
    if (!record.isEmpty())
        REQUIRE(data.addRecord(2026, 7, 23, "08:00", record) == ErrorCode::Success);
    QString error;
    REQUIRE(db.checkpointAndClose(&error));
    return true;
}

bool expectedData(const QString &root, const QString &record)
{
    TransferData::RootInfo info;
    QString error;
    REQUIRE(TransferData::inspectRoot(root, &info, &error));
    REQUIRE(info.records == (record.isEmpty() ? 0 : 1));
    REQUIRE(info.days == (record.isEmpty() ? 0 : 1));
    if (!record.isEmpty()) {
        FileManager files(root);
        const auto records = files.readDailyFile(2026, 7, 23);
        REQUIRE(records.size() == 1 && records.first().content == record);
    }
    return true;
}

struct Fixture {
    QTemporaryDir dir;
    QString root, state, generation;
    QString importId = uuid(), exportId = uuid(), hash = QString(64, QChar('a'));
    QJsonObject pointer, receipt;
    bool backup = false;
    bool setup(const QString &oldRecord, const QString &newRecord, bool isBackup, bool missingDb = false, bool missingConfigured = false)
    {
        REQUIRE(dir.isValid());
        root = dir.filePath("configured");
        QString error;
        // The prior version placed migration metadata in a hashed sibling.
        // Build that exact layout directly, not a new-layout state directory.
        REQUIRE(QDir().mkpath(root));
        root = QFileInfo(root).canonicalFilePath();
        state = RootManagementLock::legacyStatePath(root);
        REQUIRE(!state.isEmpty() && state != at(root, ".justdid"));
        generation = at(state, "generations/" + importId);
        REQUIRE(createData(generation, oldRecord));
        if (!missingConfigured) REQUIRE(createData(root, newRecord));
        if (missingDb) REQUIRE(QFile::remove(at(generation, "just_do.db")));
        backup = isBackup;
        pointer = {{"schema", 1}, {"importId", importId}};
        if (backup) {
            pointer["backupHash"] = hash;
            receipt = pointer;
            REQUIRE(saveJson(at(state, "backup-receipts/" + hash + ".json"), receipt));
        } else {
            pointer["exportId"] = exportId;
            receipt = {{"importId", importId}, {"exportId", exportId}, {"manifestHash", hash},
                       {"state", "COMPLETED"}, {"completedAt", "2026-07-23T08:00:00Z"}};
            REQUIRE(saveJson(at(state, "receipts/" + exportId + ".json"), receipt));
        }
        REQUIRE(saveJson(at(state, "active-root.json"), pointer));
        return true;
    }
    bool checkCompleted(const MigrationStore &store, bool choseOld, const QString &expected)
    {
        REQUIRE(store.activeRoot() == store.baseRoot());
        REQUIRE(!store.isLocked() && !store.hasPreparedCommit());
        REQUIRE(store.stateDir() == at(root, ".justdid"));
        REQUIRE(QFileInfo::exists(at(store.stateDir(), "layout-state.json")));
        REQUIRE(!QFileInfo::exists(at(state, "layout-state.json")));
        REQUIRE(!QFileInfo::exists(at(state, "active-root.json")));
        REQUIRE(!QFileInfo::exists(at(state, "receipts")));
        REQUIRE(!QFileInfo::exists(at(state, "backup-receipts")));
        REQUIRE(!QFileInfo::exists(generation));
        REQUIRE(expectedData(root, expected));
        QString error;
        if (backup) {
            REQUIRE(store.hasImportedBackup(hash, &error));
            REQUIRE(store.lastImportReceipt(&error).isEmpty() && error.isEmpty());
        } else {
            REQUIRE(store.receipt(exportId, &error) == receipt);
            REQUIRE(store.lastImportReceipt(&error) == (choseOld ? receipt : QJsonObject{}));
        }
        return true;
    }
};

bool fourCase(const QString &oldRecord, const QString &newRecord, int choice, bool backup, bool missingConfigured = false)
{
    Fixture f;
    REQUIRE(f.setup(oldRecord, newRecord, backup, false, missingConfigured));
    const bool both = !oldRecord.isEmpty() && !newRecord.isEmpty();
    const bool useOld = both ? choice > 0 : !oldRecord.isEmpty();
    const auto expected = useOld ? oldRecord : newRecord;
    QString error;
    {
        MigrationStore store;
        const bool opened = store.open(f.root, &error);
        if (both) {
            REQUIRE(!opened && error == "LEGACY_ROOT_CHOICE_REQUIRED");
            REQUIRE(store.legacyChoiceSummary() == "1|1|1|1");
            REQUIRE(QFileInfo::exists(at(f.state, "active-root.json")));
            REQUIRE(expectedData(f.generation, oldRecord));
            REQUIRE(expectedData(f.root, newRecord));
            const bool resolved = store.resolveLegacyRoot(useOld, &error);
            if (!resolved)
                std::fprintf(stderr, "resolve error: %s\n", error.toUtf8().constData());
            REQUIRE(resolved && error.isEmpty());
        } else {
            if (!opened) std::fprintf(stderr, "open error: %s\n", error.toUtf8().constData());
            REQUIRE(opened);
        }
        REQUIRE(QFileInfo::exists(f.generation)); // cleanup waits for a usable live database
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice(&error) && error.isEmpty());
        DatabaseManager db;
        if (QFileInfo::exists(at(f.root, "just_do.db"))) REQUIRE(db.openExisting(at(f.root, "just_do.db")));
        else { REQUIRE(QDir().mkpath(f.root)); REQUIRE(db.open(at(f.root, "just_do.db"))); }
        REQUIRE(expectedData(f.root, expected));
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        REQUIRE(f.checkCompleted(store, useOld, expected));
        REQUIRE(!QFileInfo::exists(at(f.state, "replacement")));
        REQUIRE(!QFileInfo::exists(at(f.state, "tasks")));
        REQUIRE(!QFileInfo::exists(at(f.state, "generations")));
        REQUIRE(store.takeAutomaticLegacyMigrationNotice(&error) == (!both && useOld));
        REQUIRE(error.isEmpty());
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice(&error) && error.isEmpty());
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore restarted;
        REQUIRE(restarted.open(f.root, &error));
        REQUIRE(f.checkCompleted(restarted, useOld, expected));
        REQUIRE(!restarted.takeAutomaticLegacyMigrationNotice(&error));
        DatabaseManager db;
        if (QFileInfo::exists(at(f.root, "just_do.db"))) REQUIRE(db.openExisting(at(f.root, "just_do.db")));
        else { REQUIRE(QDir().mkpath(f.root)); REQUIRE(db.open(at(f.root, "just_do.db"))); }
        FileManager files(f.root);
        DataManager data(&files, &db);
        REQUIRE(data.addRecord(2026, 7, 24, "09:00", "after-upgrade") == ErrorCode::Success);
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore restarted;
        REQUIRE(restarted.open(f.root, &error));
        FileManager files(restarted.activeRoot());
        REQUIRE(files.readDailyFile(2026,7,24).size() == 1);
    }
    return true;
}

bool cancelledChoice()
{
    Fixture f;
    REQUIRE(f.setup("legacy data", "configured data", false));
    QString error;
    const auto digestFile = [](const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256) : QByteArray{};
    };
    const auto oldReport = FileManager(f.generation).buildAbsolutePath(2026,7,23);
    const auto newReport = FileManager(f.root).buildAbsolutePath(2026,7,23);
    const auto oldBytes = digestFile(oldReport), newBytes = digestFile(newReport);
    const auto pointerBytes = digestFile(at(f.state,"active-root.json"));
    const auto receiptBytes = digestFile(at(f.state,"receipts/"+f.exportId+".json"));
    REQUIRE(!oldBytes.isEmpty() && !newBytes.isEmpty() && !pointerBytes.isEmpty() && !receiptBytes.isEmpty());
    for (int attempt = 0; attempt < 2; ++attempt) {
        MigrationStore store;
        REQUIRE(!store.open(f.root, &error) && error == "LEGACY_ROOT_CHOICE_REQUIRED");
        REQUIRE(expectedData(f.generation, "legacy data"));
        REQUIRE(expectedData(f.root, "configured data"));
        REQUIRE(QFileInfo::exists(at(f.state, "active-root.json")));
        REQUIRE(!QFileInfo::exists(at(f.state, "layout-state.json")));
        REQUIRE(digestFile(oldReport) == oldBytes && digestFile(newReport) == newBytes);
        REQUIRE(digestFile(at(f.state,"active-root.json")) == pointerBytes);
        REQUIRE(digestFile(at(f.state,"receipts/"+f.exportId+".json")) == receiptBytes);
    }
    return true;
}

bool blockedCase(const QString &kind)
{
    Fixture f;
    REQUIRE(f.setup("legacy data", "configured data", false, kind == "missing-db"));
    if (kind == "invalid-receipt") {
        auto bad = f.receipt;
        bad["importId"] = uuid();
        REQUIRE(saveJson(at(f.state, "receipts/" + f.exportId + ".json"), bad));
    } else if (kind == "task.json") {
        REQUIRE(saveJson(at(f.state, kind), {{"taskId", uuid()}, {"role", "import"}, {"state", "PREVIEW_READY"}}));
    } else if (kind == "commit.json" || kind == "local-commit.json") {
        REQUIRE(saveJson(at(f.state, kind), {{"schema", 1}, {"importId", f.importId}}));
    }
    QString error;
    {
        MigrationStore store;
        REQUIRE(!store.open(f.root, &error));
        if (kind == "invalid-receipt") REQUIRE(error == "LEGACY_RECEIPT_MISMATCH");
        else if (kind == "missing-db") REQUIRE(error == "MIGRATION_ROOT_POINTER_INVALID");
        else REQUIRE(error == "LEGACY_MIGRATION_UNFINISHED");
    }
    REQUIRE(QFileInfo::exists(at(f.state, "active-root.json")));
    REQUIRE(QFileInfo::exists(f.generation));
    REQUIRE(!QFileInfo::exists(at(f.state, "layout-state.json")));
    REQUIRE(expectedData(f.root, "configured data"));
    if (kind != "missing-db") REQUIRE(expectedData(f.generation, "legacy data"));
    return true;
}
bool missingCommittedDatabase()
{
    Fixture f;
    REQUIRE(f.setup("legacy", {}, false));
    QString error;
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        REQUIRE(store.requiresExistingDatabase());
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice(&error));
        REQUIRE(QFileInfo::exists(f.generation));
        // Simulate a failure before the runtime DB can be opened/cleanup run.
    }
    REQUIRE(QFile::remove(at(f.root, "just_do.db")));
    {
        MigrationStore store;
        REQUIRE(!store.open(f.root, &error) && error == "MIGRATION_COMMITTED_DATABASE_MISSING");
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        REQUIRE(!QFileInfo::exists(at(f.root, "just_do.db")));
        REQUIRE(QFileInfo::exists(f.generation));
        REQUIRE(QFileInfo::exists(at(f.state, "replace-intent.json")));
    }
    return true;
}

bool unmanagedLegacyCannotBeDiscardedAutomatically()
{
    Fixture f;
    REQUIRE(f.setup({}, "configured", false));
    const auto filePath = at(f.generation, "data/other.txt");
    REQUIRE(QDir().mkpath(QFileInfo(filePath).absolutePath()));
    QFile file(filePath);
    REQUIRE(file.open(QIODevice::WriteOnly) && file.write("other") == 5);
    file.close();
    QString error;
    MigrationStore store;
    REQUIRE(!store.open(f.root, &error) && error == "LEGACY_ROOT_UNMANAGED_CONTENT");
    REQUIRE(QFileInfo::exists(filePath));
    REQUIRE(QFileInfo::exists(at(f.state, "active-root.json")));
    REQUIRE(expectedData(f.root, "configured"));
    return true;
}

bool pendingNoticeSurvivesRestart()
{
    Fixture f;
    REQUIRE(f.setup("old only", {}, true));
    QString error;
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        DatabaseManager db;
        REQUIRE(db.openExisting(at(f.root,"just_do.db")));
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        // Simulate a UI which was never opened/unlocked before shutdown.
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        DatabaseManager db;
        REQUIRE(db.openExisting(at(f.root,"just_do.db")));
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        REQUIRE(store.takeAutomaticLegacyMigrationNotice() && !store.takeAutomaticLegacyMigrationNotice());
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        DatabaseManager db;
        REQUIRE(db.openExisting(at(f.root,"just_do.db")));
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        REQUIRE(db.checkpointAndClose(&error));
    }
    return true;
}

// Reconstruct the previous released schema-2 intent and generate its journal
// with the actual replacement engine, including the old absolute sibling paths.
QByteArray legacyCandidateHash(const QString &root)
{
    QStringList paths{"data", "just_do.db"};
    QDirIterator it(at(root, "data"), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) paths.append(QDir(root).relativeFilePath(it.next()));
    paths.sort(Qt::CaseSensitive);
    QCryptographicHash combined(QCryptographicHash::Sha256);
    for (const auto &relative : paths) {
        combined.addData(relative.toUtf8());
        combined.addData(QByteArray(1, '\0'));
        if (QFileInfo(at(root,relative)).isDir()) { combined.addData("D"); continue; }
        QFile file(at(root,relative));
        QCryptographicHash item(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !item.addData(&file)) return {};
        combined.addData("F");
        combined.addData(item.result());
    }
    return combined.result().toHex();
}

bool adoptCompletedOldHistory(bool conflict)
{
    QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const auto root=temp.filePath("configured");
    REQUIRE(createData(root,"already imported"));
    const auto old=RootManagementLock::legacyStatePath(root), internal=at(root,".justdid");
    const auto importId=uuid(), exportId=uuid(), backupId=uuid(), outgoingId=uuid();
    const auto manifest=QString(64,'a'), backupHash=QString(64,'b');
    const QJsonObject receipt{{"importId",importId},{"exportId",exportId},{"manifestHash",manifest},{"state","COMPLETED"}};
    const QJsonObject exported{{"exportId",outgoingId},{"manifestHash",manifest},{"state","EXPORT_DELIVERED"}};
    const QJsonObject backup{{"schema",1},{"importId",backupId},{"backupHash",backupHash}};
    const QJsonObject layout{{"schema",2},{"layout","configured"},{"requiresDatabase",true},
        {"lastApplied",QJsonObject{{"kind","qr"},{"importId",importId},{"exportId",exportId}}}, {"transactionId",importId}};
    REQUIRE(saveJson(at(old,"receipts/"+exportId+".json"),receipt));
    REQUIRE(saveJson(at(old,"export-receipts/"+outgoingId+".json"),exported));
    REQUIRE(saveJson(at(old,"backup-receipts/"+backupHash+".json"),backup));
    REQUIRE(saveJson(at(old,"layout-state.json"),layout));
    if (conflict) {
        auto changed=receipt; changed["manifestHash"]=QString(64,'c');
        REQUIRE(saveJson(at(internal,"receipts/"+exportId+".json"),changed));
        QString error;
        MigrationStore store;
        REQUIRE(!store.open(root,&error) && !error.isEmpty());
        REQUIRE(expectedData(root,"already imported"));
        const auto checkJson=[](const QString &path){QFile f(path);return f.open(QIODevice::ReadOnly)?QJsonDocument::fromJson(f.readAll()).object():QJsonObject{};};
        REQUIRE(checkJson(at(old,"receipts/"+exportId+".json"))==receipt);
        REQUIRE(checkJson(at(internal,"receipts/"+exportId+".json"))==changed);
        return true;
    }
    QString error;
    {
        MigrationStore store;
        REQUIRE(store.open(root,&error));
        REQUIRE(store.stateDir()==internal && store.activeRoot()==root);
        REQUIRE(store.lastImportReceipt(&error)==receipt && error.isEmpty());
        REQUIRE(store.exportReceipt(outgoingId,&error)==exported && error.isEmpty());
        REQUIRE(store.hasImportedBackup(backupHash,&error)&&error.isEmpty());
        REQUIRE(QFileInfo::exists(at(old,"layout-state.json"))); // cleanup only after usable DB
        DatabaseManager db;
        REQUIRE(db.openExisting(at(root,"just_do.db")));
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        REQUIRE(!QFileInfo::exists(at(old,"layout-state.json")));
        REQUIRE(db.checkpointAndClose(&error));
    }
    const auto moved=temp.filePath("moved");
    REQUIRE(QDir().rename(root,moved));
    {
        MigrationStore store;
        REQUIRE(store.open(moved,&error));
        REQUIRE(store.lastImportReceipt(&error)==receipt && error.isEmpty());
        REQUIRE(store.exportReceipt(outgoingId,&error)==exported && error.isEmpty());
        REQUIRE(store.hasImportedBackup(backupHash,&error)&&error.isEmpty());
        REQUIRE(expectedData(moved,"already imported"));
    }
    return true;
}

bool recoverOldAbsoluteJournal(const QString &interrupt)
{
    QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const auto root=temp.filePath("configured"), source=temp.filePath("source"), snapshot=temp.filePath("snapshot");
    REQUIRE(createData(root,"existing") && createData(source,"incoming"));
    QString error;
    REQUIRE(TransferData::createSnapshot(source,snapshot,&error));
    const auto oldState=RootManagementLock::legacyStatePath(root), transaction=at(oldState,"replacement");
    const auto id=uuid(), hash=QString(64,'b'), stage=at(transaction,"stage-"+id);
    TransferData::Preview preview;
    REQUIRE(TransferData::analyzeImport(root,snapshot,&preview,&error));
    REQUIRE(TransferData::buildCandidate(root,snapshot,stage,nullptr,&error));
    const auto candidateSha=QString::fromLatin1(legacyCandidateHash(stage));
    REQUIRE(candidateSha.size()==64);
    REQUIRE(saveJson(at(oldState,"task.json"),{{"schema",2},{"confirmed",true},{"taskId",id},{"role","local-import"},
        {"state","COMMITTING"},{"activeDigest",preview.activeDigest},{"snapshotDigest",preview.snapshotDigest},{"backupHash",hash}}));
    REQUIRE(saveJson(at(oldState,"replace-intent.json"),{{"schema",2},{"id",id},{"kind","backup"},{"backupHash",hash},
        {"configuredDigest",preview.activeDigest},{"candidateSha256",candidateSha}}));
    const QJsonObject context{{"schema",2},{"id",id},{"kind","backup"}};
    {
        // v1.2.5 used the configured root's parent for replacement scope.
        ReplacementTransaction tx(transaction,QFileInfo(root).absolutePath());
        REQUIRE(DatabaseManager::checkpointExisting(at(root,"just_do.db"),&error));
        REQUIRE(tx.prepare({{at(stage,"data"),at(root,"data")},{at(stage,"just_do.db"),at(root,"just_do.db")}},context,&error));
        if (!interrupt.isEmpty()) {
            tx.setCheckpoint([&](const QString &point){return point!=interrupt;});
            REQUIRE(!tx.resume([](QString*){return true;},&error));
            REQUIRE(!tx.committed());
        } else {
            REQUIRE(tx.resume([&](QString*){return legacyCandidateHash(root)==candidateSha.toLatin1();},&error));
            REQUIRE(tx.committed());
        }
    }
    const auto journal=at(transaction,"journal.json");
    QFile evidence(journal);
    REQUIRE(evidence.open(QIODevice::ReadOnly));
    const auto oldJournal=evidence.readAll(); evidence.close();
    REQUIRE(oldJournal.contains(stage.toUtf8()) && oldJournal.contains(root.toUtf8()));
    {
        MigrationStore store;
        REQUIRE(store.open(root,&error));
        REQUIRE(store.activeRoot()==root && !store.isLocked());
        // Existing old journal must stay in the original path until the live DB
        // opens and terminal cleanup can run; no journal is renamed early.
        REQUIRE(QFileInfo::exists(journal));
        REQUIRE(!QFileInfo::exists(at(root,".justdid/replacement/journal.json")));
        DatabaseManager db;
        REQUIRE(db.openExisting(at(root,"just_do.db")));
        FileManager files(root); DataManager data(&files,&db);
        REQUIRE(data.getDailyRecords(2026,7,23).size()==2);
        REQUIRE(store.markDatabaseInitialized(&error));
        REQUIRE(store.finalizeStateLayout(&error));
        REQUIRE(store.stateDir()==at(root,".justdid"));
        REQUIRE(!QFileInfo::exists(journal));
        REQUIRE(!QFileInfo::exists(at(oldState,"replace-intent.json")));
        REQUIRE(!QFileInfo::exists(at(oldState,"task.json")));
        REQUIRE(store.hasImportedBackup(hash,&error) && error.isEmpty());
        REQUIRE(db.checkpointAndClose(&error));
    }
    const auto moved=temp.filePath("moved-configured");
    REQUIRE(QDir().rename(root,moved));
    {
        MigrationStore store;
        REQUIRE(store.open(moved,&error));
        REQUIRE(store.hasImportedBackup(hash,&error) && error.isEmpty());
        REQUIRE(FileManager(moved).readDailyFile(2026,7,23).size()==2);
        REQUIRE(store.stateDir()==at(moved,".justdid"));
    }
    return true;
}

bool recoverDeliveredExportCleanup()
{
    QTemporaryDir temp;
    REQUIRE(temp.isValid());
    const auto root=temp.filePath("configured");
    QString error, state;
    const auto exportId=uuid(), otherId=uuid(), mismatchId=uuid();
    {
        MigrationStore store;
        REQUIRE(store.open(root,&error));
        state=store.stateDir();
        for (const auto &id : {exportId,mismatchId}) {
            const auto folder=store.taskDir(id);
            REQUIRE(QDir().mkpath(folder));
            QFile manifest(at(folder,"manifest.json"));
            const auto raw=QJsonDocument(QJsonObject{{"exportId",id}}).toJson(QJsonDocument::Compact);
            REQUIRE(manifest.open(QIODevice::WriteOnly) && manifest.write(raw)==raw.size());
            manifest.close();
            const auto hash=QString::fromLatin1(QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toHex());
            REQUIRE(store.saveTask({{"schema",2},{"role","export"},{"state","WAITING_PHONE"},{"taskId",id},
                                    {"exportId",id},{"manifestHash",hash}},&error));
            REQUIRE(store.saveExportReceipt(id,{{"exportId",id},{"manifestHash",hash},
                                                 {"state","EXPORT_DELIVERED"}},&error));
            REQUIRE(store.clearTask(&error));
            if (id==mismatchId) {
                REQUIRE(manifest.open(QIODevice::Append) && manifest.write("x")==1);
                manifest.close();
            }
        }
        REQUIRE(QDir().mkpath(store.taskDir(otherId)));
    }
    {
        MigrationStore store;
        REQUIRE(store.open(root,&error));
        DatabaseManager db;
        REQUIRE(db.open(at(root,"just_do.db")));
        store.finishCleanup();
        REQUIRE(!QFileInfo::exists(store.taskDir(exportId)));
        REQUIRE(QFileInfo::exists(at(state,"export-receipts/"+exportId+".json")));
        REQUIRE(QFileInfo::exists(store.taskDir(mismatchId)));
        REQUIRE(QFileInfo::exists(store.taskDir(otherId)));
        REQUIRE(db.checkpointAndClose(&error));
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    {
        QTemporaryDir dir;
        CHECK(dir.isValid());
        QString error;
        MigrationStore store;
        CHECK(store.open(dir.filePath("configured"), &error));
        CHECK(store.activeRoot() == store.baseRoot() && !store.isLocked());
        CHECK(store.stateDir() == at(store.baseRoot(), ".justdid"));
        CHECK(QFileInfo::exists(at(store.baseRoot(), ".justdid.lock")));
        CHECK(!QFileInfo::exists(RootManagementLock::legacyStatePath(store.baseRoot())));
    }
    CHECK(fourCase("old", "new", 1, false));
    CHECK(fourCase("old", "new", 0, false));
    CHECK(fourCase("old", "new", 1, true));
    CHECK(fourCase("old", {}, 1, true));
    CHECK(fourCase({}, "new", 0, false));
    CHECK(fourCase({}, {}, 0, true));
    CHECK(fourCase({}, {}, 0, true, true));
    CHECK(fourCase("old", {}, 1, false, true));
    CHECK(cancelledChoice());
    CHECK(blockedCase("invalid-receipt"));
    CHECK(blockedCase("missing-db"));
    CHECK(blockedCase("task.json"));
    CHECK(blockedCase("commit.json"));
    CHECK(blockedCase("local-commit.json"));
    CHECK(missingCommittedDatabase());
    CHECK(unmanagedLegacyCannotBeDiscardedAutomatically());
    CHECK(pendingNoticeSurvivesRestart());
    CHECK(adoptCompletedOldHistory(false));
    CHECK(adoptCompletedOldHistory(true));
    CHECK(recoverOldAbsoluteJournal("after-backup-0"));
    CHECK(recoverOldAbsoluteJournal("after-replace-0"));
    CHECK(recoverOldAbsoluteJournal({}));
    CHECK(recoverDeliveredExportCleanup());
    return 0;
}
