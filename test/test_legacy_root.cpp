#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/MigrationStore.h"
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
        {
            MigrationStore store;
            REQUIRE(store.open(root, &error));
            state = store.stateDir();
        }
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
        REQUIRE(QFileInfo::exists(at(state, "layout-state.json")));
        REQUIRE(!QFileInfo::exists(at(state, "active-root.json")));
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
        store.finishCleanup();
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
    for (int attempt = 0; attempt < 2; ++attempt) {
        MigrationStore store;
        REQUIRE(!store.open(f.root, &error) && error == "LEGACY_ROOT_CHOICE_REQUIRED");
        REQUIRE(expectedData(f.generation, "legacy data"));
        REQUIRE(expectedData(f.root, "configured data"));
        REQUIRE(QFileInfo::exists(at(f.state, "active-root.json")));
        REQUIRE(!QFileInfo::exists(at(f.state, "layout-state.json")));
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
        store.finishCleanup();
        // Simulate a UI which was never opened/unlocked before shutdown.
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        DatabaseManager db;
        REQUIRE(db.openExisting(at(f.root,"just_do.db")));
        store.finishCleanup();
        REQUIRE(store.takeAutomaticLegacyMigrationNotice() && !store.takeAutomaticLegacyMigrationNotice());
        REQUIRE(db.checkpointAndClose(&error));
    }
    {
        MigrationStore store;
        REQUIRE(store.open(f.root, &error));
        DatabaseManager db;
        REQUIRE(db.openExisting(at(f.root,"just_do.db")));
        store.finishCleanup();
        REQUIRE(!store.takeAutomaticLegacyMigrationNotice());
        REQUIRE(db.checkpointAndClose(&error));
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
    CHECK(recoverDeliveredExportCleanup());
    return 0;
}
