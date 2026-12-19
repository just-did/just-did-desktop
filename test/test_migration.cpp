#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/MigrationData.h"
#include "core/MigrationStore.h"
#include "core/MigrationWriteGate.h"
#include "service/MigrationPackage.h"
#include "service/MigrationSession.h"
#include "service/HttpServer.h"
#include "service/SyncService.h"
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
#ifdef Q_OS_WIN
#include <QCryptographicHash>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QNetworkProxy>
#include <QTimer>
#endif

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

#ifdef Q_OS_WIN
struct HttpResult {
    int code = 0;
    QByteArray body;
    QByteArray partHash;
    bool pinned = false;
};

static HttpResult callMigration(const QJsonObject &pair, const QByteArray &method,
                                const QString &group, const QString &suffix, const QByteArray &body = {},
                                const QByteArray &manifestHash = {}, const QByteArray &partHash = {})
{
    QUrl url(pair.value("baseUrl").toString());
    url.setPath("/migration/v1/" + group + "/" + pair.value("taskId").toString() + "/" + suffix);
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + pair.value("token").toString().toLatin1());
    if (!body.isEmpty())
        req.setHeader(QNetworkRequest::ContentTypeHeader,
                      partHash.isEmpty() ? "application/json" : "application/octet-stream");
    if (!manifestHash.isEmpty()) req.setRawHeader("X-Manifest-Sha256", manifestHash);
    if (!partHash.isEmpty()) req.setRawHeader("X-Part-Sha256", partHash);
    QNetworkAccessManager client;
    client.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    QNetworkReply *reply = client.sendCustomRequest(req, method, body);
    QEventLoop wait;
    HttpResult result;
    auto verify = [&] {
        const auto der = reply->sslConfiguration().peerCertificate().toDer();
        return !der.isEmpty() && QCryptographicHash::hash(der, QCryptographicHash::Sha256).toHex()
            == pair.value("tlsFingerprintSha256").toString().toLatin1();
    };
    QObject::connect(reply, &QNetworkReply::sslErrors, &wait, [&](const QList<QSslError> &) {
        if (verify()) {
            result.pinned = true;
            reply->ignoreSslErrors();
        }
    });
    QObject::connect(reply, &QNetworkReply::encrypted, &wait, [&] {
        result.pinned = verify();
        if (!result.pinned) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &wait, &QEventLoop::quit);
    QTimer::singleShot(4500, reply, [reply] { reply->abort(); });
    if (!reply->isFinished()) wait.exec();
    result.code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.partHash = reply->rawHeader("X-Part-Sha256");
    if (reply->isOpen()) result.body = reply->readAll();
    return result;
}

static bool waitFor(const std::function<bool()> &done)
{
    QElapsedTimer t; t.start();
    while (!done() && t.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return done();
}

static int syncHttp(const QUrl &base, const QString &path, const QByteArray &body = {})
{
    QUrl endpoint = base;
    endpoint.setPath(path);
    QNetworkAccessManager client;
    client.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    auto *reply = body.isEmpty() ? client.get(request) : client.post(request, body);
    QEventLoop wait;
    QObject::connect(reply, &QNetworkReply::finished, &wait, &QEventLoop::quit);
    QTimer::singleShot(4000, reply, [reply] { reply->abort(); });
    if (!reply->isFinished()) wait.exec();
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

static int testSyncNetworkLifecycle(const QString &root)
{
    const auto path = QDir(root).filePath("sync-network");
    CHECK(QDir().mkpath(path));
    DatabaseManager db;
    CHECK(db.open(QDir(path).filePath("just_do.db")));
    FileManager files(path);
    DataManager data(&files, &db);
    CHECK(data.addRecord(2026, 12, 1, "08:10", "sync test") == ErrorCode::Success);
    SyncService sync(&data, &db);
    HttpServer server(&sync);

    CHECK(!server.startOnAddress(0, "0.0.0.0") && server.qrCodeUrl().isEmpty());
    CHECK(server.startOnAddress(0, "127.0.0.1"));
    const QUrl first(server.qrCodeUrl());
    CHECK(first.host() == "127.0.0.1" && first.port() > 0);
    CHECK(!server.startOnAddress(first.port(), "127.0.0.2"));
    CHECK(server.qrCodeUrl() == first.toString());
    CHECK(syncHttp(first, "/health") == 200);
    CHECK(!server.hasActiveSync());
    CHECK(syncHttp(first, "/sync/fetch-index", R"({"dates":["20261201"]})") == 200);
    CHECK(server.hasActiveSync());
    server.stop();
    CHECK(server.qrCodeUrl().isEmpty());
    CHECK(syncHttp(first, "/health") == 0);
    CHECK(server.startOnAddress(first.port(), "127.0.0.2"));
    const QUrl second(server.qrCodeUrl());
    CHECK(second.host() == "127.0.0.2" && second.port() == first.port());
    CHECK(syncHttp(second, "/health") == 200);
    CHECK(syncHttp(second, "/sync/fetch", R"({"dates":["20261201"]})") == 200);
    CHECK(syncHttp(first, "/health") == 0); // Simulate rescanning the former interface.
    server.stop();
    return 0;
}

static int testNetworkLifecycle(const QString &root)
{
    const auto a = QDir(root).filePath("net-a"), b = QDir(root).filePath("net-b");
    CHECK(QDir().mkpath(a) && QDir().mkpath(b));
    MigrationStore stores[2];
    CHECK(stores[0].open(a) && stores[1].open(b));
    DatabaseManager dbA, dbB;
    CHECK(dbA.open(QDir(a).filePath("just_do.db")) && dbB.open(QDir(b).filePath("just_do.db")));
    FileManager filesA(a), filesB(b);
    DataManager dataA(&filesA, &dbA), dataB(&filesB, &dbB);
    CHECK(dataA.addRecord(2026, 12, 1, "08:10", "from A") == ErrorCode::Success);
    CHECK(dataB.addRecord(2026, 12, 1, "08:10", "from B") == ErrorCode::Success);
    // Simulated NIC enumeration; the listener and TLS requests are real and
    // bound to loopback, so CI needs no physical NIC configuration or firewall changes.
    const QVariantMap primary{{"interfaceName", "wifi"}, {"address", "127.0.0.1"}, {"label", "Wi-Fi"}};
    const QVariantMap alternate{{"interfaceName", "ethernet"}, {"address", "127.0.0.2"}, {"label", "Ethernet"}};
    const QVariantMap unavailable{{"interfaceName", "gone"}, {"address", "192.0.2.44"}, {"label", "Gone"}};
    QVariantList networks{primary, alternate, unavailable};
    auto networkSource = [&] { return networks; };
    QJsonObject qrA, qrB;
    MigrationSession source(stores[0], dataA, dbA, [&](const QString &s) {
        qrA = QJsonDocument::fromJson(s.toUtf8()).object();
    }, nullptr, networkSource);
    MigrationSession target(stores[1], dataB, dbB, [&](const QString &s) {
        qrB = QJsonDocument::fromJson(s.toUtf8()).object();
    }, nullptr, networkSource);
    const auto address = [](const QJsonObject &qr) { return QUrl(qr.value("baseUrl").toString()).host(); };
    source.startExport();
    CHECK(waitFor([&] { return source.serviceRunning(); }) && source.locked());
    CHECK(address(qrA) == "127.0.0.1");
    auto firstA = qrA;
    CHECK(!source.requestNetworkSelection());
    CHECK(!source.selectNetwork("ethernet", "127.0.0.2"));
    CHECK(qrA == firstA && source.serviceRunning());
    source.stopService();
    CHECK(!source.serviceRunning() && source.qrImage().isEmpty() && qrA.isEmpty() && source.locked());
    CHECK(callMigration(firstA, "GET", "exports", "manifest").code == 0);
    CHECK(source.selectNetwork("gone", "192.0.2.44"));
    source.renewPairing();
    CHECK(!source.serviceRunning() && qrA.isEmpty() && source.locked());
    CHECK(source.selectNetwork("ethernet", "127.0.0.2"));
    CHECK(!source.serviceRunning());
    source.renewPairing();
    CHECK(source.serviceRunning() && address(qrA) == "127.0.0.2");
    CHECK(qrA.value("taskId") == firstA.value("taskId") && qrA.value("token") != firstA.value("token"));
    auto manifestReply = callMigration(qrA, "GET", "exports", "manifest");
    CHECK(manifestReply.code == 200 && manifestReply.pinned);
    auto currentA = qrA;
    source.stopService(); // Between requests, not just during an open socket.
    CHECK(source.serviceRunning() && qrA == currentA && source.locked());
    source.renewPairing();
    CHECK(qrA == currentA);
    MigrationPackage::Manifest manifest;
    CHECK(MigrationPackage::parseManifest(manifestReply.body, manifest));
    const auto digest = MigrationPackage::manifestHash(manifestReply.body);
    const auto finishBody = QJsonDocument(QJsonObject{{"manifestHash", QString::fromLatin1(digest)}}).toJson(QJsonDocument::Compact);

    target.startImport();
    CHECK(target.serviceRunning() && target.locked());
    const auto firstB = qrB;
    CHECK(callMigration(firstB, "GET", "imports", "status").code == 200);
    target.stopService(); // Read-only status request must not keep an idle session alive.
    CHECK(waitFor([&] {
        if (target.serviceRunning()) target.stopService();
        return !target.serviceRunning();
    }) && qrB.isEmpty() && target.locked());
    CHECK(callMigration(firstB, "GET", "imports", "status").code == 0);
    CHECK(target.selectNetwork("ethernet", "127.0.0.2"));
    target.renewPairing();
    CHECK(target.serviceRunning() && address(qrB) == "127.0.0.2");
    CHECK(qrB.value("taskId") == firstB.value("taskId") && qrB.value("token") != firstB.value("token"));
    CHECK(callMigration(qrB, "PUT", "imports", "manifest", manifestReply.body, digest).code == 201);
    const auto currentB = qrB;
    target.stopService();
    CHECK(target.serviceRunning() && qrB == currentB && target.locked());
    for (const auto &part : manifest.parts) {
        const auto route = QString("parts/%1").arg(part.index);
        const auto downloaded = callMigration(qrA, "GET", "exports", route);
        CHECK(downloaded.code == 200 && downloaded.pinned && downloaded.partHash == part.sha256);
        CHECK(callMigration(qrB, "PUT", "imports", route, downloaded.body, {}, downloaded.partHash).code == 201);
    }
    CHECK(callMigration(qrA, "POST", "exports", "receipt", finishBody).code == 200);
    CHECK(source.state() == "EXPORT_DELIVERED" && !source.locked());
    CHECK(callMigration(qrB, "POST", "imports", "finish", finishBody).code == 202);
    CHECK(waitFor([&] { return target.state() == "PREVIEW_READY"; }) && target.locked());
    CHECK(waitFor([&] {
        if (target.serviceRunning()) target.stopService();
        return !target.serviceRunning();
    }) && qrB.isEmpty() && target.locked());
    target.confirmImport();
    CHECK(waitFor([&] { return target.state() == "COMPLETED"; }) && !target.locked());
    CHECK(!target.serviceRunning() && qrB.isEmpty());
    target.renewPairing();
    CHECK(target.serviceRunning() && qrB.value("role").toString() == "receipt");
    const auto receipt = callMigration(qrB, "GET", "imports", "status");
    CHECK(receipt.code == 200 && receipt.pinned);
    CHECK(!QJsonDocument::fromJson(receipt.body).object().value("receipt").toObject().isEmpty());
    networks = QVariantList{primary}; // Simulate removing the selected NIC/address.
    CHECK(waitFor([&] { return !target.serviceRunning(); }) && qrB.isEmpty());
    CHECK(target.selectNetwork("wifi", "127.0.0.1"));
    target.renewPairing();
    CHECK(target.serviceRunning() && address(qrB) == "127.0.0.1");
    return 0;
}
#endif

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
#ifdef Q_OS_WIN
    CHECK(testSyncNetworkLifecycle(fixture.path()) == 0);
    CHECK(testNetworkLifecycle(fixture.path()) == 0);
#endif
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
