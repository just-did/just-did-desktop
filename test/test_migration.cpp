#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/MigrationData.h"
#include "core/MigrationStore.h"
#include "core/MigrationWriteGate.h"
#include "service/MigrationPackage.h"
#include "core/TransferData.h"
#include "service/SnapshotArchive.h"
#include "service/LocalBackup.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDate>
#include <QTemporaryDir>
#include <QUuid>
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while(false)

static bool waitLocal(LocalBackup &backup)
{
    QElapsedTimer time; time.start();
    while (backup.busy() && time.elapsed() < 15000) {
        QCoreApplication::processEvents(); QThread::msleep(5);
    }
    if (backup.phase() == "error" || backup.phase() == "blocked")
        std::fprintf(stderr, "backup status: %s\n", backup.message().toUtf8().constData());
    return !backup.busy();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using Entry = MigrationWriteGate::Entry;
    MigrationWriteGate gate;
    bool persisted = false;
    auto save = [&] { persisted = true; return true; };
    auto clear = [](bool &pending) { pending = false; return true; };
    {
        MigrationWriteGate::Write inProgress(gate, true);
        CHECK(inProgress);
        CHECK(gate.enter(clear, save) == Entry::SyncInProgress);
    }
    CHECK(gate.enter([](bool &pending) { pending = true; return true; }, save) == Entry::PendingSync);
    CHECK(gate.enter([](bool &) { return false; }, save) == Entry::UnknownSync);
    CHECK(!persisted && !gate.locked());
    CHECK(gate.enter(clear, save) == Entry::Entered && persisted);
    CHECK(!MigrationWriteGate::Write(gate));
    gate.restore(false);
    CHECK(MigrationWriteGate::Write(gate));

    QTemporaryDir fixture;
    CHECK(fixture.isValid());
    const auto a = fixture.filePath("a"), b = fixture.filePath("b");
    const auto date = QDate(2026, 12, 1);
    for (const auto &path : {a, b}) {
        CHECK(QDir().mkpath(path));
        DatabaseManager db;
        CHECK(db.open(QDir(path).filePath("just_do.db")));
        FileManager files(path);
        DataManager data(&files, &db);
        CHECK(data.addRecord(date.year(), date.month(), date.day(), "08:10", "same minute") == ErrorCode::Success);
        data.writeGate().restore(true);
        CHECK(data.addRecord(date.year(), date.month(), date.day(), "08:11", "blocked") == ErrorCode::MigrationInProgress);
        CHECK(!data.clearDate(date.year(), date.month(), date.day()));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 1);
    }
    const auto exportId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto importId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto snapshot = fixture.filePath("snapshot");
    const auto received = fixture.filePath("received");
    const auto parts = fixture.filePath("parts");
    QString error;
    CHECK(MigrationData::createSnapshot(a, snapshot, &error));
    MigrationPackage::Manifest manifest, read;
    CHECK(MigrationPackage::build(snapshot, parts, exportId, manifest, &error));
    const auto raw = MigrationPackage::serializeManifest(manifest);
    CHECK(MigrationPackage::parseManifest(raw, read, &error));
    const auto hash = QString::fromLatin1(MigrationPackage::manifestHash(raw));
    CHECK(MigrationPackage::extract(read, parts, received, &error));

    // The shared ZIP layer can round-trip directly, without transport parts.
    const auto localZip = fixture.filePath("single.zip");
    const auto localStaging = fixture.filePath("single-unpacked");
    SnapshotArchive::Inventory inventory;
    CHECK(SnapshotArchive::write(snapshot, localZip, inventory, &error));
    CHECK(inventory.fileCount == manifest.fileCount && inventory.unpackedBytes == manifest.unpackedBytes);
    CHECK(!SnapshotArchive::write(snapshot, localZip, inventory, &error));
    CHECK(QDir().mkpath(localStaging));
    CHECK(SnapshotArchive::extract(localZip, localStaging, inventory, &error));
    CHECK(!SnapshotArchive::extract(localZip, localStaging, inventory, &error));
    CHECK(!QFileInfo::exists(QDir(localStaging).filePath("just_do.db")));
    for (const auto &name : {"data/2026/12/01.txt", "metadata/index.json", "metadata/completed-batches.json"}) {
        QFile localFile(QDir(localStaging).filePath(name)), qrFile(QDir(received).filePath(name));
        CHECK(localFile.open(QIODevice::ReadOnly) && qrFile.open(QIODevice::ReadOnly));
        CHECK(localFile.readAll() == qrFile.readAll());
    }
    // Exercise the local service through the same entry points as the UI.
    {
        MigrationStore sourceStore;
        CHECK(sourceStore.open(a, &error));
        DatabaseManager sourceDb;
        CHECK(sourceDb.open(QDir(a).filePath("just_do.db")));
        FileManager sourceFiles(a);
        DataManager sourceData(&sourceFiles, &sourceDb);
        LocalBackup exporter(sourceStore, sourceData, sourceDb);
        const auto proposed = exporter.suggestedExportFile(QUrl::fromLocalFile(fixture.path()));
        CHECK(proposed.isLocalFile() && QFileInfo(proposed.toLocalFile()).fileName().startsWith("JustDid-Backup-"));
        CHECK(QFileInfo(proposed.toLocalFile()).suffix() == "zip");
        CHECK(QFileInfo(proposed.toLocalFile()).absolutePath() == fixture.path());
        QFile occupying(proposed.toLocalFile());
        CHECK(occupying.open(QIODevice::WriteOnly));
        occupying.close();
        CHECK(exporter.suggestedExportFile(QUrl::fromLocalFile(fixture.path())) != proposed);
        const auto backup = fixture.filePath("justdid-backup.zip");
        exporter.exportTo(QUrl::fromLocalFile(backup));
        CHECK(exporter.locked());
        CHECK(sourceData.addRecord(date.year(), date.month(), date.day(), "08:11", "blocked") == ErrorCode::MigrationInProgress);
        CHECK(waitLocal(exporter) && exporter.phase() == "exported" && !exporter.locked());
        CHECK(QFileInfo::exists(backup) && exporter.summary().value("days").toInt() == 1);

        const auto target = fixture.filePath("local-target");
        CHECK(QDir().mkpath(target));
        MigrationStore store;
        CHECK(store.open(target, &error));
        DatabaseManager db;
        CHECK(db.open(QDir(target).filePath("just_do.db")));
        FileManager files(target);
        DataManager data(&files, &db);
        CHECK(data.addRecord(date.year(), date.month(), date.day(), "08:10", "existing") == ErrorCode::Success);
        LocalBackup importer(store, data, db);
        importer.previewImport(QUrl::fromLocalFile(localZip)); // QR ZIP has no local marker.
        CHECK(waitLocal(importer) && importer.phase() == "error" && !importer.locked());
        importer.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(importer) && importer.phase() == "preview" && importer.locked());
        CHECK(importer.summary().value("existing").toInt() == 1);
        CHECK(importer.summary().value("added").toInt() == 1);
        CHECK(!data.clearDate(date.year(), date.month(), date.day()));
        importer.cancel();
        CHECK(!importer.locked() && store.activeRoot() == target);
        importer.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(importer) && importer.phase() == "preview");
        importer.confirmImport();
        CHECK(waitLocal(importer) && importer.phase() == "imported" && !importer.locked());
        CHECK(store.activeRoot() != target && store.lastImportReceipt(&error).isEmpty() && error.isEmpty());
        CHECK(FileManager(target).readDailyFile(date.year(), date.month(), date.day()).size() == 1);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        importer.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(importer) && importer.phase() == "error" && !importer.locked());
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
    }
    {
        const auto target = fixture.filePath("local-target");
        MigrationStore store;
        CHECK(store.open(target, &error));
        CHECK(store.activeRoot() != target && !store.isLocked());
        CHECK(FileManager(store.activeRoot()).readDailyFile(date.year(), date.month(), date.day()).size() == 2);
    }

    {
        const auto root = fixture.filePath("recovery-local-target");
        CHECK(QDir().mkpath(root));
        DatabaseManager db;
        CHECK(db.open(QDir(root).filePath("just_do.db")));
        db.close();
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString identity(64, 'a');
        {
            MigrationStore store;
            CHECK(store.open(root, &error));
            CHECK(store.saveTask({{"taskId", id}, {"role", "local-import"}, {"state", "VERIFYING"}}, &error));
            CHECK(TransferData::buildCandidate(root, snapshot, store.candidateRoot(id), nullptr, &error));
            CHECK(store.prepareLocalCommit(id, identity, &error));
            CHECK(store.activeRoot() == root && store.isLocked());
        }
        MigrationStore restarted;
        CHECK(restarted.open(root, &error));
        CHECK(restarted.activeRoot() == restarted.candidateRoot(id) && !restarted.isLocked());
        CHECK(restarted.hasImportedBackup(identity, &error) && error.isEmpty());
        CHECK(!restarted.hasImportedBackup(QString(64, 'b'), &error) && error.isEmpty());
        CHECK(restarted.lastImportReceipt(&error).isEmpty() && error.isEmpty());
    }

    TransferData::Counts localCounts;
    const auto localCandidate = fixture.filePath("local-candidate");
    CHECK(TransferData::buildCandidate(b, localStaging, localCandidate, &localCounts, &error));
    CHECK(localCounts.existing == 1 && localCounts.added == 1 && localCounts.total == 2);
    CHECK(TransferData::validateCandidate(localCandidate, &error));
    CHECK(FileManager(b).readDailyFile(date.year(), date.month(), date.day()).size() == 1);

    {
        MigrationStore store;
        CHECK(store.open(b, &error));
        CHECK(store.activeRoot() == b);
        MigrationStore competing;
        CHECK(!competing.open(b));
        const auto candidate = store.candidateRoot(importId);
        CHECK(QDir().mkpath(QFileInfo(candidate).absolutePath()));
        CHECK(store.saveTask({{"taskId", importId}, {"role", "import"}, {"state", "PREVIEW_READY"},
                              {"exportId", exportId}, {"manifestHash", hash}}, &error));
        MigrationData::Counts counts;
        CHECK(MigrationData::buildCandidate(b, received, candidate, &counts, &error));
        CHECK(counts.existing == 1 && counts.added == 1 && counts.total == 2);
        CHECK(MigrationData::validateCandidate(candidate, &error));
        CHECK(store.prepareCommit(importId, exportId, hash,
            {{"importId", importId}, {"exportId", exportId}, {"manifestHash", hash}, {"state","COMPLETED"}}, &error));
        CHECK(store.activeRoot() == b && store.hasPreparedCommit() && store.isLocked());
    }
    {
        MigrationStore store;
        CHECK(store.open(b, &error));
        CHECK(!store.hasPreparedCommit() && !store.isLocked());
        CHECK(store.activeRoot() == store.candidateRoot(importId));
        CHECK(store.receipt(exportId, &error).value("manifestHash").toString() == hash);
        FileManager oldFiles(b), newFiles(store.activeRoot());
        CHECK(oldFiles.readDailyFile(date.year(), date.month(), date.day()).size() == 1);
        CHECK(newFiles.readDailyFile(date.year(), date.month(), date.day()).size() == 2);
    }
    const auto secondExport = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto secondImport = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto priorRoot = [&] {
        MigrationStore store;
        return store.open(b) ? store.activeRoot() : QString();
    }();
    CHECK(!priorRoot.isEmpty());
    {
        MigrationStore store;
        CHECK(store.open(b, &error));
        CHECK(store.saveTask({{"taskId", secondImport}, {"role", "import"}, {"state", "PREVIEW_READY"},
                              {"exportId", secondExport}, {"manifestHash", hash}}, &error));
        const auto candidate = store.candidateRoot(secondImport);
        CHECK(MigrationData::buildCandidate(priorRoot, received, candidate, nullptr, &error));
        CHECK(store.prepareCommit(secondImport, secondExport, hash,
            {{"importId", secondImport}, {"exportId", secondExport}, {"manifestHash", hash}, {"state","COMPLETED"}}, &error));
        QFile tampered(QDir(candidate).filePath("data/2026/12/01.txt"));
        CHECK(tampered.open(QIODevice::ReadWrite));
        const QByteArray original = tampered.readAll();
        QByteArray tamperedNote = original;
        tamperedNote.replace("same minute", "fake minute");
        CHECK(tamperedNote != original && tamperedNote.size() == original.size());
        CHECK(tampered.seek(0) && tampered.write(tamperedNote) == tamperedNote.size());
        tampered.close();
    }
    {
        MigrationStore store;
        CHECK(store.open(b, &error));
        CHECK(store.activeRoot() == priorRoot);
        CHECK(!store.hasPreparedCommit() && store.isLocked());
        CHECK(store.task().value("state").toString() == "FAILED");
        CHECK(store.receipt(secondExport, &error).isEmpty() && error.isEmpty());
        CHECK(store.clearTask(&error));
        CHECK(store.discardTemporary(secondImport, true));
        CHECK(!QFileInfo::exists(store.candidateRoot(secondImport)));
        CHECK(QFileInfo::exists(QDir(priorRoot).filePath("just_do.db")));
        CHECK(QFileInfo::exists(QDir(b).filePath("just_do.db")));
    }

    // Live activation rebinds existing manager objects without creating an
    // absent DB and never changes the live manager if the commit is refused.
    {
        MigrationStore store;
        CHECK(store.open(b, &error));
        const auto oldRoot = store.activeRoot();
        const auto liveExport = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto liveImport = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto candidate = store.candidateRoot(liveImport);
        DatabaseManager db;
        CHECK(db.open(QDir(oldRoot).filePath("just_do.db")));
        FileManager files(oldRoot);
        DataManager data(&files, &db);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        CHECK(!data.activateMigrationRoot(candidate, [] { return true; })); // not locked
        data.writeGate().restore(true);
        bool commitCalled = false;
        CHECK(!data.activateMigrationRoot(candidate, [&] { commitCalled = true; return true; }));
        CHECK(!commitCalled && !QFileInfo::exists(QDir(candidate).filePath("just_do.db")));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        CHECK(store.saveTask({{"taskId", liveImport}, {"role", "import"}, {"state", "PREVIEW_READY"},
                              {"exportId", liveExport}, {"manifestHash", hash}}, &error));
        CHECK(MigrationData::buildCandidate(oldRoot, received, candidate, nullptr, &error));
        CHECK(store.prepareCommit(liveImport, liveExport, hash,
            {{"importId", liveImport}, {"exportId", liveExport}, {"manifestHash", hash}, {"state", "COMPLETED"}},
            &error));
        CHECK(!data.activateMigrationRoot(candidate, [] { return false; }));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        CHECK(store.activeRoot() == oldRoot && store.hasPreparedCommit() && data.writeGate().locked());
        CHECK(data.activateMigrationRoot(candidate, [&] {
            return store.completePreparedCommit(&error) && store.activeRoot() == candidate
                && !store.isLocked() && store.receipt(liveExport).value("manifestHash").toString() == hash;
        }));
        CHECK(data.writeGate().locked());
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 3);
        CHECK(db.getIndexEntry(date.year(), date.month(), date.day())->version > 1);
        data.writeGate().restore(false);
        CHECK(data.addRecord(date.year(), date.month(), date.day(), "08:15", "after live migration")
              == ErrorCode::Success);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 4);
        FileManager prior(oldRoot);
        CHECK(prior.readDailyFile(date.year(), date.month(), date.day()).size() == 2);
    }

    return 0;
}
