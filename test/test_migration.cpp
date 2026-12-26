#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/MigrationData.h"
#include "core/MigrationStore.h"
#include "core/RootManagementLock.h"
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
    for (const auto &store : stores) {
        CHECK(store.stateDir()==QDir(store.baseRoot()).filePath(".justdid"));
        CHECK(QFileInfo::exists(QDir(store.baseRoot()).filePath(".justdid.lock")));
        CHECK(!QFileInfo::exists(RootManagementLock::legacyStatePath(store.baseRoot())));
    }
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
    const auto sourceTemporary = stores[0].taskDir(manifest.exportId);
    CHECK(QFileInfo::exists(sourceTemporary));
    const auto delivered = callMigration(qrA, "POST", "exports", "receipt", finishBody);
    CHECK(delivered.code == 200);
    CHECK(source.state() == "EXPORT_DELIVERED" && !source.locked());
    CHECK(!QFileInfo::exists(sourceTemporary));
    CHECK(!stores[0].exportReceipt(manifest.exportId).isEmpty());
    const auto replayed = callMigration(qrA, "POST", "exports", "receipt", finishBody);
    CHECK(replayed.code == 200 && replayed.body == delivered.body);
    CHECK(callMigration(qrA, "GET", "exports", "manifest").code == 409);
    CHECK(callMigration(qrA, "GET", "exports", "parts/0").code == 409);
    // The delivered source session still has a stale in-memory task. Another
    // operation now owns the gate; cancel must not clear that newer task.
    {
        LocalBackup local(stores[0], dataA, dbA);
        const auto zip = QDir(root).filePath("stale-export-local-backup.zip");
        local.exportTo(QUrl::fromLocalFile(zip));
        CHECK(local.locked() && dataA.writeGate().locked());
        const auto activeTask = stores[0].task();
        CHECK(activeTask.value("role").toString() == "local-export");
        source.cancel();
        CHECK(stores[0].task() == activeTask && local.locked() && dataA.writeGate().locked());
        CHECK(dataA.addRecord(2026, 12, 1, "08:11", "must remain blocked") == ErrorCode::MigrationInProgress);
        CHECK(waitLocal(local) && local.phase() == "exported" && QFileInfo::exists(zip));
        CHECK(!dataA.writeGate().locked() && source.state() == "EXPORT_DELIVERED");
    }
    CHECK(callMigration(qrB, "POST", "imports", "finish", finishBody).code == 202);
    CHECK(waitFor([&] { return target.state() == "PREVIEW_READY"; }) && target.locked());
    const auto qrTask = stores[1].task().value("taskId").toString();
    const auto qrCandidate = stores[1].candidateRoot(qrTask);
    const auto qrTemporary = stores[1].taskDir(qrTask);
    CHECK(qrCandidate.startsWith(QDir(stores[1].stateDir()).filePath("replacement/") ));
    CHECK(qrTemporary.startsWith(QDir(stores[1].stateDir()).filePath("tasks/")));
    CHECK(!QFileInfo::exists(qrCandidate));
    const auto qrArchive = QDir(qrTemporary).filePath(stores[1].task().value("archive").toString());
    CHECK(QFileInfo(qrArchive).isFile());
    CHECK(QFileInfo(qrArchive).size() == manifest.archiveBytes);
    CHECK(dataB.getDailyRecords(2026, 12, 1).size() == 1);
    CHECK(waitFor([&] {
        if (target.serviceRunning()) target.stopService();
        return !target.serviceRunning();
    }) && qrB.isEmpty() && target.locked());
    target.confirmImport();
    CHECK(waitFor([&] { return target.state() == "COMPLETED"; }) && !target.locked());
    CHECK(stores[1].activeRoot() == b);
    CHECK(dataB.getDailyRecords(2026, 12, 1).size() == 2);
    CHECK(!QFileInfo::exists(qrCandidate) && !QFileInfo::exists(qrTemporary) && !QFileInfo::exists(qrArchive));
    for (const auto &store : stores) {
        for (const auto &name : {"tasks", "replacement"}) {
            const QDir transient(QDir(store.stateDir()).filePath(name));
            CHECK(transient.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty());
        }
    }
    target.confirmImport();
    CHECK(dataB.getDailyRecords(2026, 12, 1).size() == 2);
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
static int testReceiptHistoryRemoval() {
    QTemporaryDir fixture;
    CHECK(fixture.isValid());
    const auto a=fixture.filePath("source");
    auto b=fixture.filePath("target");
    CHECK(QDir().mkpath(a) && QDir().mkpath(b));
    const QVariantMap primary{{"interfaceName","wifi"},{"address","127.0.0.1"},{"label","Wi-Fi"}};
    auto networks=[&]{ return QVariantList{primary}; };
    QByteArray raw,digest,finish;
    QList<QByteArray> packets;
    MigrationPackage::Manifest manifest;
    QString sourceDir;
    {
        MigrationStore store;
        CHECK(store.open(a));
        sourceDir=store.stateDir();
        DatabaseManager db; CHECK(db.open(QDir(a).filePath("just_do.db")));
        FileManager files(a); DataManager data(&files,&db);
        CHECK(data.addRecord(2026,12,1,"08:10","synthetic source")==ErrorCode::Success);
        QJsonObject qr;
        MigrationSession exporter(store,data,db,[&](const QString&s){qr=QJsonDocument::fromJson(s.toUtf8()).object();},nullptr,networks);
        exporter.startExport();
        CHECK(waitFor([&]{return exporter.serviceRunning();}));
        const auto r=callMigration(qr,"GET","exports","manifest");
        CHECK(r.code==200 && r.pinned);
        raw=r.body; digest=MigrationPackage::manifestHash(raw);
        CHECK(MigrationPackage::parseManifest(raw,manifest));
        for (const auto &part : manifest.parts) {
            const auto dl=callMigration(qr,"GET","exports",QString("parts/%1").arg(part.index));
            CHECK(dl.code==200 && dl.pinned && dl.partHash==part.sha256);
            packets.append(dl.body);
        }
        finish=QJsonDocument(QJsonObject{{"manifestHash",QString::fromLatin1(digest)}}).toJson(QJsonDocument::Compact);
        const auto one=callMigration(qr,"POST","exports","receipt",finish);
        CHECK(one.code==200 && one.pinned);
        CHECK(!store.exportReceipt(manifest.exportId).isEmpty());
        const auto again=callMigration(qr,"POST","exports","receipt",finish);
        CHECK(again.code==200 && again.body==one.body);
        CHECK(QFile::remove(QDir(sourceDir).filePath("export-receipts/"+manifest.exportId+".json")));
        const auto lost=callMigration(qr,"POST","exports","receipt",finish);
        std::printf("SOURCE_RECEIPT_REMOVED repeat_http=%d state=%s records=%lld\n",lost.code,exporter.state().toUtf8().constData(),(long long)data.getDailyRecords(2026,12,1).size());
        CHECK(lost.code!=200 && data.getDailyRecords(2026,12,1).size()==1);
    }
    QString targetDir;
    QByteArray originalReceipt;
    auto import=[&](const char *label,int expectedBefore,int expectedManifest,int expectedAfter,bool expectLastReceipt)->int {
        MigrationStore store;
        QString error;
        CHECK(store.open(b,&error));
        targetDir=store.stateDir();
        DatabaseManager db; CHECK(db.open(QDir(b).filePath("just_do.db")));
        FileManager files(b); DataManager data(&files,&db);
        if(expectedBefore==0) CHECK(data.addRecord(2026,12,1,"08:10","synthetic target")==ErrorCode::Success);
        int before=data.getDailyRecords(2026,12,1).size();
        CHECK(before==(expectedBefore==0?1:expectedBefore));
        auto prev=store.lastImportReceipt(&error);
        std::printf("%s started records=%d lastReceipt=%d error=%s base=%d\n",label,before,!prev.isEmpty(),error.toUtf8().constData(),store.activeRoot()==b);
        CHECK((!prev.isEmpty())==expectLastReceipt && error.isEmpty() && store.activeRoot()==b);
        QJsonObject qr;
        MigrationSession session(store,data,db,[&](const QString&s){qr=QJsonDocument::fromJson(s.toUtf8()).object();},nullptr,networks);
        if (!expectLastReceipt) {
            CHECK(session.state().isEmpty() && session.qrImage().isEmpty() && !session.serviceRunning());
        }
        session.startImport(); CHECK(waitFor([&]{return session.serviceRunning();}));
        const auto replayTask = store.taskDir(store.task().value("taskId").toString());
        CHECK(QFileInfo::exists(replayTask));
        const auto mr=callMigration(qr,"PUT","imports","manifest",raw,digest);
        std::printf("%s manifest_http=%d pinned=%d\n",label,mr.code,mr.pinned);
        CHECK(mr.code==expectedManifest && mr.pinned);
        if (expectedManifest==200) CHECK(!QFileInfo::exists(replayTask));
        if(expectedManifest==201) {
            for(const auto &part:manifest.parts) {
                const auto put=callMigration(qr,"PUT","imports",QString("parts/%1").arg(part.index),packets[part.index],{},part.sha256);
                CHECK(put.code==201 && put.pinned);
            }
            CHECK(callMigration(qr,"POST","imports","finish",finish).code==202);
            CHECK(waitFor([&]{return session.state()=="PREVIEW_READY";}));
            session.confirmImport();
            CHECK(waitFor([&]{return session.state()=="COMPLETED";}));
        }
        const auto receipt=QJsonDocument(store.receipt(manifest.exportId,&error)).toJson(QJsonDocument::Compact);
        int after=data.getDailyRecords(2026,12,1).size();
        std::printf("%s final=%s records=%d receipt=%d error=%s\n",label,session.state().toUtf8().constData(),after,receipt!="{}",error.toUtf8().constData());
        CHECK(after==expectedAfter && receipt!="{}" && !session.locked());
        if(expectedBefore==0) originalReceipt=receipt;
        else if(expectedManifest==200) CHECK(receipt==originalReceipt);
        return 0;
    };
    CHECK(import("FIRST",0,201,2,false)==0);
    const auto relocated=fixture.filePath("target-relocated");
    CHECK(QDir().rename(b,relocated));
    b=relocated;
    CHECK(import("CONTROL_AFTER_ROOT_RENAME",2,200,2,true)==0);
    CHECK(targetDir==QDir(b).filePath(".justdid"));
    CHECK(QFile::remove(QDir(targetDir).filePath("receipts/"+manifest.exportId+".json")));
    CHECK(import("RECEIPT_REMOVED",2,201,3,false)==0);
    CHECK(QFileInfo(targetDir).canonicalFilePath().startsWith(
        QFileInfo(fixture.path()).canonicalFilePath() + '/'));
    CHECK(QDir(targetDir).removeRecursively()); // ONLY our QTemporaryDir fixture
    CHECK(import("STATE_REMOVED",3,201,4,false)==0);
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
    CHECK(testReceiptHistoryRemoval() == 0);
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
        // Managed backups may never be written into root-local management state.
        const auto unsafeOutput = QDir(sourceStore.stateDir()).filePath("must-not-export.zip");
        exporter.exportTo(QUrl::fromLocalFile(unsafeOutput));
        CHECK(exporter.phase()=="error" && !exporter.locked() && !QFileInfo::exists(unsafeOutput));
        exporter.exportTo(QUrl::fromLocalFile(backup));
        CHECK(exporter.locked());
        CHECK(sourceData.addRecord(date.year(), date.month(), date.day(), "08:11", "blocked") == ErrorCode::MigrationInProgress);
        CHECK(waitLocal(exporter) && exporter.phase() == "exported" && !exporter.locked());
        CHECK(QFileInfo::exists(backup) && exporter.summary().value("days").toInt() == 1);

        const auto target = fixture.filePath("local-target");
        CHECK(QDir().mkpath(target));
        MigrationStore store;
        CHECK(store.open(target, &error));
        CHECK(store.stateDir()==QDir(store.baseRoot()).filePath(".justdid"));
        CHECK(!QFileInfo::exists(RootManagementLock::legacyStatePath(store.baseRoot())));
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
        const auto canceledId = store.task().value("taskId").toString();
        CHECK(!QFileInfo::exists(store.candidateRoot(canceledId)));
        CHECK(QFileInfo::exists(QDir(store.taskDir(canceledId)).filePath("input.zip")));
        importer.cancel();
        CHECK(!QFileInfo::exists(store.taskDir(canceledId)));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 1);
        CHECK(QFileInfo::exists(backup));
        CHECK(!importer.locked() && store.activeRoot() == target);
        importer.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(importer) && importer.phase() == "preview");
        const auto importedId = store.task().value("taskId").toString();
        const auto importedCandidate = store.candidateRoot(importedId);
        const auto importedTemporary = store.taskDir(importedId);
        CHECK(importedCandidate.startsWith(QDir(store.stateDir()).filePath("replacement/")));
        CHECK(importedTemporary.startsWith(QDir(store.stateDir()).filePath("tasks/")));
        CHECK(!QFileInfo::exists(importedCandidate));
        CHECK(QFileInfo::exists(QDir(importedTemporary).filePath("input.zip")));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 1);
        importer.confirmImport();
        CHECK(waitLocal(importer) && importer.phase() == "imported" && !importer.locked());
        CHECK(store.activeRoot() == target && store.lastImportReceipt(&error).isEmpty() && error.isEmpty());
        CHECK(!QFileInfo::exists(importedCandidate) && !QFileInfo::exists(importedTemporary));
        CHECK(QFileInfo::exists(backup));
        CHECK(FileManager(target).readDailyFile(date.year(), date.month(), date.day()).size() == 2);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        importer.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(importer) && importer.phase() == "error" && !importer.locked());
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
    }
    {
        const auto oldTarget = fixture.filePath("local-target");
        const auto target = fixture.filePath("local-target-relocated");
        CHECK(QDir().rename(oldTarget, target)); // whole root, closed application
        MigrationStore store;
        CHECK(store.open(target, &error));
        CHECK(store.activeRoot() == target && !store.isLocked());
        CHECK(store.stateDir()==QDir(target).filePath(".justdid"));
        CHECK(!QFileInfo::exists(RootManagementLock::legacyStatePath(target)));
        DatabaseManager reopenedDb;
        CHECK(reopenedDb.openExisting(QDir(target).filePath("just_do.db")));
        FileManager relocatedFiles(target);
        DataManager relocatedData(&relocatedFiles,&reopenedDb);
        CHECK(relocatedData.getDailyRecords(date.year(),date.month(),date.day()).size()==2);
        LocalBackup reopenedImporter(store,relocatedData,reopenedDb);
        const auto backup=fixture.filePath("justdid-backup.zip");
        reopenedImporter.previewImport(QUrl::fromLocalFile(backup));
        CHECK(waitLocal(reopenedImporter) && reopenedImporter.phase()=="error" && !reopenedImporter.locked());
        CHECK(relocatedData.getDailyRecords(date.year(),date.month(),date.day()).size()==2);
        CHECK(QFileInfo::exists(backup));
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
            TransferData::Preview analyzed;
        CHECK(TransferData::analyzeImport(root, snapshot, &analyzed, &error));
        CHECK(store.saveTask({{"schema", 2}, {"confirmed", true}, {"activeDigest", analyzed.activeDigest},
                              {"snapshotDigest", analyzed.snapshotDigest}, {"taskId", id}, {"role", "local-import"}, {"state", "COMMITTING"}}, &error));
            CHECK(TransferData::buildCandidate(root, snapshot, store.candidateRoot(id), nullptr, &error));
            CHECK(store.prepareLocalCommit(id, identity, &error));
            CHECK(store.activeRoot() == root && store.isLocked());
        }
        MigrationStore restarted;
        CHECK(restarted.open(root, &error));
        restarted.finishCleanup();
        CHECK(restarted.activeRoot() == root && !restarted.isLocked());
        CHECK(!QFileInfo::exists(restarted.candidateRoot(id)));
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
        TransferData::Preview analyzed;
        CHECK(TransferData::analyzeImport(b, received, &analyzed, &error));
        CHECK(store.saveTask({{"schema", 2}, {"confirmed", true}, {"activeDigest", analyzed.activeDigest},
                              {"snapshotDigest", analyzed.snapshotDigest}, {"taskId", importId}, {"role", "import"}, {"state", "COMMITTING"},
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
        store.finishCleanup();
        CHECK(!store.hasPreparedCommit() && !store.isLocked());
        CHECK(store.activeRoot() == b);
        CHECK(!QFileInfo::exists(store.candidateRoot(importId)));
        CHECK(store.receipt(exportId, &error).value("manifestHash").toString() == hash);
        FileManager oldFiles(b), newFiles(store.activeRoot());
        CHECK(oldFiles.readDailyFile(date.year(), date.month(), date.day()).size() == 2);
        CHECK(newFiles.readDailyFile(date.year(), date.month(), date.day()).size() == 2);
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
        CHECK(!data.activateMigrationRoot(oldRoot, [] { return true; })); // not locked
        data.writeGate().restore(true);
        CHECK(!QFileInfo::exists(QDir(candidate).filePath("just_do.db")));
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 2);
        TransferData::Preview analyzed;
        CHECK(TransferData::analyzeImport(oldRoot, received, &analyzed, &error));
        CHECK(store.saveTask({{"schema", 2}, {"confirmed", true}, {"activeDigest", analyzed.activeDigest},
                              {"snapshotDigest", analyzed.snapshotDigest}, {"taskId", liveImport}, {"role", "import"}, {"state", "COMMITTING"},
                              {"exportId", liveExport}, {"manifestHash", hash}}, &error));
        CHECK(MigrationData::buildCandidate(oldRoot, received, candidate, nullptr, &error));
        CHECK(store.prepareCommit(liveImport, liveExport, hash,
            {{"importId", liveImport}, {"exportId", liveExport}, {"manifestHash", hash}, {"state", "COMPLETED"}},
            &error));
        CHECK(!data.activateMigrationRoot(oldRoot, [] { return false; }));
        CHECK(FileManager(oldRoot).readDailyFile(date.year(), date.month(), date.day()).size() == 2);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).isEmpty());
        CHECK(store.activeRoot() == oldRoot && store.hasPreparedCommit() && data.writeGate().locked());
        CHECK(data.activateMigrationRoot(oldRoot, [&] {
            return store.completePreparedCommit(&error) && store.activeRoot() == oldRoot
                && !store.isLocked() && store.receipt(liveExport).value("manifestHash").toString() == hash;
        }));
        store.finishCleanup();
        CHECK(data.writeGate().locked());
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 3);
        CHECK(db.getIndexEntry(date.year(), date.month(), date.day())->version > 1);
        data.writeGate().restore(false);
        CHECK(data.addRecord(date.year(), date.month(), date.day(), "08:15", "after live migration")
              == ErrorCode::Success);
        CHECK(data.getDailyRecords(date.year(), date.month(), date.day()).size() == 4);
        FileManager prior(oldRoot);
        CHECK(prior.readDailyFile(date.year(), date.month(), date.day()).size() == 4);
        CHECK(!QFileInfo::exists(candidate));
        CHECK(data.addRecord(2026, 12, 2, "09:10", "after publish") == ErrorCode::Success);
        CHECK(data.clearDate(2026, 12, 2));
        CHECK(prior.readDailyFile(2026, 12, 2).isEmpty());
    }

    {
        MigrationStore reopened;
        CHECK(reopened.open(b, &error) && reopened.activeRoot() == b);
        CHECK(FileManager(b).readDailyFile(date.year(), date.month(), date.day()).size() == 4);
        CHECK(FileManager(b).readDailyFile(2026, 12, 2).isEmpty());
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
        TransferData::Preview analyzed;
        CHECK(TransferData::analyzeImport(priorRoot, received, &analyzed, &error));
        CHECK(store.saveTask({{"schema", 2}, {"confirmed", true}, {"activeDigest", analyzed.activeDigest},
                              {"snapshotDigest", analyzed.snapshotDigest}, {"taskId", secondImport}, {"role", "import"}, {"state", "COMMITTING"},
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
        const bool recovered = store.open(b, &error);
        // Corrupt prepared candidate must never be published or receive a success receipt.
        CHECK(FileManager(b).readDailyFile(date.year(), date.month(), date.day()).size() == 4);
        CHECK(store.receipt(secondExport, &error).isEmpty());
        CHECK(recovered && store.activeRoot() == priorRoot);
        CHECK(store.task().value("state").toString() == "FAILED");
        CHECK(!store.hasPreparedCommit());
        CHECK(store.clearTask(&error));
        CHECK(store.discardTemporary(secondImport, true));
    }

    return 0;
}
