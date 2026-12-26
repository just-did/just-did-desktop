#include "core/SearchController.h"
#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/TransferData.h"
#include "core/MigrationStore.h"
#include "service/LocalBackup.h"
#include "service/SnapshotArchive.h"
#include <QTimer>
#include <QUrl>
#include "common/Constants.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QCryptographicHash>
#include <QThread>
#include <QElapsedTimer>
#include <functional>
#include <cstdio>

#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(false)
static bool waitFor(const std::function<bool()> &done){
    QElapsedTimer elapsed;elapsed.start();
    while(!done()&&elapsed.elapsed()<15000){QCoreApplication::processEvents();QThread::msleep(3);}
    return done();
}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const auto root=temp.filePath("root");
    CHECK(QDir().mkpath(QDir(root).filePath(".justdid")));
    DatabaseManager db;
    CHECK(db.open(QDir(root).filePath("just_do.db")));
    FileManager files(root);DataManager data(&files,&db);
    CHECK(data.addRecord(2026,1,2,"08:10","orchard apple")==ErrorCode::Success);
    SearchController search(data,root);search.start();
    CHECK(waitFor([&]{return search.available();}));
    CHECK(search.pendingCount()==1);
    search.requestSearch("orchard");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().isEmpty());
    search.updatePending();
    CHECK(waitFor([&]{return !search.updating();})&&search.pendingCount()==0);
    search.requestSearch("orchard");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().size()==1);
    CHECK(search.results().first().toMap().value("date").toInt()==20260102);
    const auto firstHit=search.results().first().toMap();
    CHECK(firstHit.value("sentence").toString().contains("orchard"));
    CHECK(firstHit.contains("omittedBefore")&&firstHit.contains("omittedAfter"));
    CHECK(!firstHit.contains("body")&&!firstHit.contains("snippet"));
    CHECK(!firstHit.value("highlights").toList().isEmpty());
    CHECK(search.metaObject()->indexOfProperty("hasMore")<0);
    CHECK(search.metaObject()->indexOfMethod("loadMore()")<0);
    // A new query invalidates the last result and the in-flight request.
    search.requestSearch("orchard");
    search.requestSearch("neverfoundtermxyz");
    CHECK(search.results().isEmpty()&&search.query()=="neverfoundtermxyz");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().isEmpty());
    search.requestSearch("orchard");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().size()==1);
    CHECK(data.addRecord(2026,1,2,"09:00","orchard pear")==ErrorCode::Success);
    CHECK(search.results().isEmpty()&&search.pendingCount()==0);
    search.requestSearch("pear");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().size()==1);
    search.requestSearch("orchard");
    search.setLocked(true);
    CHECK(search.results().isEmpty()&&!search.available());
    search.requestSearch("orchard");
    CHECK(search.query().isEmpty());
    search.setLocked(false);
    CHECK(data.clearDate(2026,1,2)&&search.pendingCount()==0);
    search.requestSearch("orchard");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().isEmpty());
    const QDate syncDate(2026,1,3);
    CHECK(data.mergeRecords({{syncDate,{{"10:00","banana orchard"}}}},"synthetic-batch")==ErrorCode::Success);
    CHECK(db.getBatchStatus("synthetic-batch")==QString::fromUtf8(Constants::BATCH_STATUS_DONE));
    CHECK(search.pendingCount()==1);
    search.updatePending();
    CHECK(waitFor([&]{return !search.updating();})&&search.pendingCount()==0);
    search.requestSearch("banana");
    CHECK(waitFor([&]{return !search.searching();})&&search.results().size()==1);
    data.writeGate().restore(true);
    CHECK(data.activateMigrationRoot(root,[]{return true;}));
    data.writeGate().restore(false);
    CHECK(waitFor([&]{return search.available();})&&search.results().isEmpty());
    search.shutdown();
    // The index is derived. An unexpected file must not be removed or block
    // the normal official-root validator/diary writes.
    QFile unknown(QDir(root).filePath(".justdid/search/unknown"));
    CHECK(unknown.open(QIODevice::WriteOnly)&&unknown.write("keep")==4);unknown.close();
    SearchController blocked(data,root);blocked.start();
    CHECK(!blocked.available()&&blocked.initialized());
    blocked.rebuildIndex();
    CHECK(QFile::exists(unknown.fileName())&&!blocked.available());
    CHECK(data.addRecord(2026,1,4,"09:00","normal after cache failure")==ErrorCode::Success);
    bool exists=false;QString error;
    CHECK(TransferData::validateStartupRoot(root,&exists,&error)&&exists);
    blocked.shutdown();

    // Exercise the actual ZIP service: preview/cancel do not touch the cache,
    // confirmed activation reconciles only changed dates, and duplicate
    // receipts must not queue another import.
    {
        QString e;
        const auto sourceRoot=temp.filePath("zip-source");
        MigrationStore sourceStore;CHECK(sourceStore.open(sourceRoot,&e));
        DatabaseManager sourceDb;CHECK(sourceDb.open(QDir(sourceRoot).filePath("just_do.db")));
        FileManager sourceFiles(sourceRoot);DataManager sourceData(&sourceFiles,&sourceDb);
        CHECK(sourceData.addRecord(2026,2,1,"08:30","importparcel orchard")==ErrorCode::Success);
        CHECK(sourceData.addRecord(2026,2,2,"09:30","newparcel banana")==ErrorCode::Success);
        // Prove a populated derived cache is never included in a real export.
        SearchController sourceSearch(sourceData,sourceRoot);sourceSearch.start();
        CHECK(waitFor([&]{return sourceSearch.available();})&&sourceSearch.pendingCount()==2);
        sourceSearch.updatePending();
        CHECK(waitFor([&]{return !sourceSearch.updating();})&&sourceSearch.pendingCount()==0);
        CHECK(QFile::exists(QDir(sourceRoot).filePath(".justdid/search/index.sqlite")));
        LocalBackup exporter(sourceStore,sourceData,sourceDb);
        const auto zip=temp.filePath("isolated-search-backup.zip");
        exporter.exportTo(QUrl::fromLocalFile(zip));
        CHECK(waitFor([&]{return !exporter.busy();})&&exporter.phase()=="exported"&&QFile::exists(zip));
        const auto extracted=temp.filePath("backup-extracted");
        CHECK(QDir().mkpath(extracted));
        SnapshotArchive::Inventory inventory;
        CHECK(SnapshotArchive::extractBackup(zip,extracted,inventory,&e));
        CHECK(!QFile::exists(QDir(extracted).filePath(".justdid"))
              && QFile::exists(QDir(extracted).filePath("data/2026/02/01.txt")));
        sourceSearch.shutdown();


        const auto targetRoot=temp.filePath("zip-target");
        MigrationStore targetStore;CHECK(targetStore.open(targetRoot,&e));
        DatabaseManager targetDb;CHECK(targetDb.open(QDir(targetRoot).filePath("just_do.db")));
        FileManager targetFiles(targetRoot);DataManager targetData(&targetFiles,&targetDb);
        CHECK(targetData.addRecord(2026,2,1,"08:00","originalentry")==ErrorCode::Success);
        CHECK(targetData.addRecord(2026,2,3,"10:00","retainedunique")==ErrorCode::Success);
        SearchController targetSearch(targetData,targetRoot);targetSearch.start();
        CHECK(waitFor([&]{return targetSearch.available();})&&targetSearch.pendingCount()==2);
        targetSearch.updatePending();
        CHECK(waitFor([&]{return !targetSearch.updating();})&&targetSearch.pendingCount()==0);
        LocalBackup importer(targetStore,targetData,targetDb);
        QObject::connect(&importer,&LocalBackup::changed,&targetSearch,[&]{
            QTimer::singleShot(0,&targetSearch,&SearchController::resumeIfNeeded);
        });
        const auto badZip=temp.filePath("bad-search-backup.zip");
        QFile malformed(badZip);
        CHECK(malformed.open(QIODevice::WriteOnly)&&malformed.write("not a zip")==9);malformed.close();
        importer.previewImport(QUrl::fromLocalFile(badZip));
        CHECK(waitFor([&]{return !importer.busy();})&&importer.phase()=="error");
        CHECK(!importer.locked()&&targetSearch.pendingCount()==0);
        importer.previewImport(QUrl::fromLocalFile(zip));
        CHECK(waitFor([&]{return !importer.busy();})&&importer.phase()=="preview");
        CHECK(targetSearch.pendingCount()==0&&targetData.getDailyRecords(2026,2,1).size()==1);
        importer.cancel();
        CHECK(!importer.locked()&&targetSearch.pendingCount()==0);
        targetSearch.requestSearch("retainedunique");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().size()==1);
        importer.previewImport(QUrl::fromLocalFile(zip));
        CHECK(waitFor([&]{return !importer.busy();})&&importer.phase()=="preview"&&targetSearch.pendingCount()==0);
        importer.confirmImport();
        CHECK(waitFor([&]{return !importer.busy();})&&importer.phase()=="imported");
        CHECK(waitFor([&]{return targetSearch.available();})&&targetSearch.pendingCount()==2);
        CHECK(targetData.getDailyRecords(2026,2,1).size()==2);
        targetSearch.requestSearch("retainedunique");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().size()==1);
        targetSearch.requestSearch("originalentry");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().isEmpty());
        targetSearch.requestSearch("importparcel");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().isEmpty());
        targetSearch.updatePending();
        CHECK(waitFor([&]{return !targetSearch.updating();})&&targetSearch.pendingCount()==0);
        targetSearch.requestSearch("importparcel");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().size()==1);
        importer.previewImport(QUrl::fromLocalFile(zip));
        CHECK(waitFor([&]{return !importer.busy();})&&importer.phase()=="error");
        CHECK(targetData.getDailyRecords(2026,2,1).size()==2&&targetSearch.pendingCount()==0);
        targetSearch.rebuildIndex();
        CHECK(waitFor([&]{return targetSearch.available();})&&targetSearch.pendingCount()==3);
        targetSearch.updatePending();
        CHECK(waitFor([&]{return !targetSearch.updating();})&&targetSearch.pendingCount()==0);
        targetSearch.requestSearch("importparcel");
        CHECK(waitFor([&]{return !targetSearch.searching();})&&targetSearch.results().size()==1);
        targetSearch.shutdown();
    }

    // A user can explicitly rebuild an owned cache, not an arbitrary file
    // which happens to use the reserved path.
    {
        const auto other=temp.filePath("unknown-header");
        CHECK(QDir().mkpath(QDir(other).filePath(".justdid/search")));
        DatabaseManager otherDb;CHECK(otherDb.open(QDir(other).filePath("just_do.db")));
        FileManager otherFiles(other);DataManager otherData(&otherFiles,&otherDb);
        const auto path=QDir(other).filePath(".justdid/search/index.sqlite");
        QFile foreign(path);CHECK(foreign.open(QIODevice::WriteOnly)&&foreign.write("not-owned")==9);foreign.close();
        const auto expectedHash=QCryptographicHash::hash("not-owned",QCryptographicHash::Sha256);
        auto intact=[&]{
            if(!foreign.open(QIODevice::ReadOnly))return false;
            const auto actual=QCryptographicHash::hash(foreign.readAll(),QCryptographicHash::Sha256);
            foreign.close();return actual==expectedHash;
        };
        SearchController otherSearch(otherData,other);otherSearch.start();
        CHECK(!otherSearch.available()&&otherSearch.initialized()&&intact());
        otherSearch.rebuildIndex();CHECK(!otherSearch.available()&&intact());
        CHECK(otherData.addRecord(2026,6,5,"08:00","official still writable")==ErrorCode::Success);
        otherSearch.shutdown();
        // With no database, orphan sidecars cannot be attributed to JustDid.
        CHECK(foreign.remove());
        QFile orphan(path+"-wal");
        CHECK(orphan.open(QIODevice::WriteOnly)&&orphan.write("orphan-content")==14);orphan.close();
        SearchController orphanSearch(otherData,other);orphanSearch.start();
        CHECK(!orphanSearch.available()&&orphanSearch.initialized()&&!QFile::exists(path));
        orphanSearch.rebuildIndex();
        CHECK(!orphanSearch.available()&&!QFile::exists(path));
        CHECK(orphan.open(QIODevice::ReadOnly)&&orphan.readAll()=="orphan-content");orphan.close();
        orphanSearch.shutdown();
    }
    return 0;
}
