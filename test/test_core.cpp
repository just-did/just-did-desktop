#include "core/FileManager.h"
#include "core/TransferData.h"
#include "core/DatabaseManager.h"
#include "core/DataManager.h"
#include "service/NetworkAddressSelector.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QProcess>
#ifndef Q_OS_WIN
#include <filesystem>
#endif
#include <QTemporaryDir>
#include <iostream>

namespace {

bool expect(bool condition, const char *message)
{
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}

bool testNormalization()
{
    bool ok = true;
    ok &= expect(FileManager::normalizeRecordContent("a\nb") == "a\nb",
                 "single newline must be preserved");
    ok &= expect(FileManager::normalizeRecordContent("a\n\n\n b") == "a\n b",
                 "consecutive LF must collapse");
    ok &= expect(FileManager::normalizeRecordContent("a\r\n\r\nb\rc") == "a\nb\nc",
                 "mixed line endings must normalize");
    ok &= expect(FileManager::normalizeRecordContent("").isEmpty(),
                 "empty content must remain empty");
    return ok;
}

bool testParsing()
{
    const QString text =
        "09:00\r\nfirst\r\n\r\nstill first\r\n\r\n"
        "10:15\nsecond\nline\n\n25:99\nnot a record";
    const auto records = FileManager::parseContent(text);
    bool ok = true;
    ok &= expect(records.size() == 2, "parser must preserve two valid records");
    if (records.size() == 2) {
        ok &= expect(records[0].time == "09:00", "first time must parse");
        ok &= expect(records[0].content == "first\nstill first",
                     "content after an empty line must not be lost");
        ok &= expect(records[1].time == "10:15", "second time must parse");
        ok &= expect(records[1].content == "second\nline\n25:99\nnot a record",
                     "invalid time header must remain content");
    }
    return ok;
}

bool testRoundTripAndWrite()
{
    const QList<DailyRecord> input = {
        {"11:30", "alpha\n\n beta"},
        {"08:05", "early\r\nline"}
    };
    const QString serialized = FileManager::serializeRecords(input);
    const auto records = FileManager::parseContent(serialized);
    bool ok = true;
    ok &= expect(records.size() == 2, "round trip must keep record count");
    if (records.size() == 2) {
        ok &= expect(records[0].time == "08:05" && records[0].content == "early\nline",
                     "records must sort and normalize");
        ok &= expect(records[1].content == "alpha\n beta",
                     "serialization must remove consecutive newlines");
    }

    QTemporaryDir temp;
    FileManager files(temp.path());
    ok &= expect(files.writeDailyFile(2026, 9, 4, input), "daily file must write");
    QFile file(files.buildAbsolutePath(2026, 9, 4));
    ok &= expect(file.open(QIODevice::ReadOnly), "written daily file must open");
    if (file.isOpen()) {
        QString diskContent = QString::fromUtf8(file.readAll());
        diskContent.replace("\r\n", "\n");
        ok &= expect(diskContent == serialized,
                     "disk content must use canonical serialization");
    }
    return ok;
}

bool testNetworkAddressSelection()
{
    const NetworkAddressCandidate lan{"192.168.1.20", "wifi", true, true, false};
    const NetworkAddressCandidate tun{"198.18.0.1", "wintun", false, false, true};
    const NetworkAddressCandidate fallback{"100.64.0.8", "adapter", false, false, false};
    bool ok = true;
    ok &= expect(selectLanAddress({tun, fallback, lan}) == lan.address,
                 "physical private LAN address must win");
    ok &= expect(selectLanAddress({lan, tun, fallback}) == lan.address,
                 "selection must not depend on enumeration order");
    ok &= expect(selectLanAddress({tun, fallback}) == fallback.address,
                 "non-tunnel address must be used as fallback");
    ok &= expect(selectLanAddress({tun}) == "127.0.0.1",
                 "tunnel-only candidates must fall back to loopback");
    const NetworkAddressCandidate wsl{"172.26.144.1", "01-vEthernet", true, true,
                                      isVirtualLanAdapterName("vEthernet (WSL)", "adapter-01")};
    const NetworkAddressCandidate ethernet{"10.0.0.50", "ethernet", true, true,
                                           isVirtualLanAdapterName("Ethernet", "adapter-02")};
    ok &= expect(isVirtualLanAdapterName("adapter", "Hyper-V Virtual Ethernet Adapter")
                     && !isVirtualLanAdapterName("WLAN", "wlan"),
                 "both adapter names must detect virtual interfaces without excluding WLAN");
    ok &= expect(selectMigrationLanAddress({wsl, lan}) == lan.address
                     && selectMigrationLanAddress({lan, wsl}) == lan.address,
                 "migration must ignore WSL even when it looks like physical Ethernet");
    ok &= expect(selectMigrationLanAddress({wsl, ethernet}) == ethernet.address,
                 "migration must still work on physical Ethernet");
    ok &= expect(selectMigrationLanAddress({wsl, tun, fallback}).isEmpty(),
                 "migration must not advertise a QR when there is no physical private LAN");
    ok &= expect(selectLanAddress({}) == "127.0.0.1",
                 "empty candidates must fall back to loopback");
    return ok;
}

bool testInternalTransferPaths()
{
    QTemporaryDir temp;
    if (!expect(temp.isValid(), "transfer temp root")) return false;
    const QString root = temp.filePath("root");
    const QString id = QStringLiteral("61234567-1234-4321-9876-123456789012");
    const QString id2 = QStringLiteral("71234567-1234-4321-9876-123456789012");
    const QString task = root + "/.justdid/tasks/" + id;
    const QString snapshot = task + "/snapshot";
    const QString qrSnapshot = task + "/snapshot-" + id2;
    const QString qrExport = task + "/export-a1b2c3/snapshot";
    const QString candidate = root + "/.justdid/replacement/stage-" + id;
    const auto write = [](const QString &path, const QByteArray &bytes) {
        QFile file(path);
        return QDir().mkpath(QFileInfo(path).absolutePath())
            && file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    QString error;
    if (!expect(QDir().mkpath(root), "create transfer root")) return false;
    {
        DatabaseManager db;
        if (!expect(db.open(root + "/just_do.db"), "initialize transfer database")) return false;
        FileManager files(root);
        DataManager data(&files, &db);
        if (!expect(data.addRecord(2026, 7, 23, "10:00", "synthetic") == ErrorCode::Success,
                    "create isolated diary")) return false;
        if (!expect(db.checkpointAndClose(&error), "checkpoint transfer database")) return false;
    }
    TransferData::RootInfo original, after;
    bool ok = expect(TransferData::inspectRoot(root, &original, &error), "inspect transfer root");
    ok &= expect(write(root + "/.justdid/private-state", "not diary"), "write synthetic state");
    ok &= expect(write(root + "/.justdid.lock", "not diary"), "write synthetic lock");
    ok &= expect(TransferData::createSnapshot(root, snapshot, &error), "local internal snapshot");
    ok &= expect(TransferData::createSnapshot(root, qrSnapshot, &error), "QR internal snapshot");
    ok &= expect(TransferData::createSnapshot(root, qrExport, &error), "QR temporary export snapshot");
    TransferData::Preview preview;
    ok &= expect(TransferData::analyzeImport(root, qrSnapshot, &preview, &error)
        && preview.counts.existing == 1 && preview.counts.added == 1, "internal preview");
    ok &= expect(TransferData::buildCandidate(root, snapshot, candidate, nullptr, &error),
                 "fixed internal replacement staging");
    ok &= expect(TransferData::inspectRoot(root, &after, &error) && original.digest == after.digest,
                 "state and lock excluded from business digest");
    for (const auto &path : {snapshot, qrSnapshot, qrExport, candidate}) {
        ok &= expect(!QFileInfo::exists(path + "/.justdid") && !QFileInfo::exists(path + "/.justdid.lock"),
                     "state and lock excluded from output");
    }
    ok &= expect(!TransferData::createSnapshot(root, root + "/data/rogue", &error)
                 && !QFileInfo::exists(root + "/data/rogue"), "deny business data nested output");
    ok &= expect(!TransferData::createSnapshot(root, root + "/.justdid/tasks/rogue/snapshot", &error),
                 "deny non-UUID task path");
    ok &= expect(!TransferData::createSnapshot(root, task + "/snapshot-rogue", &error),
                 "deny arbitrary snapshot suffix");
    ok &= expect(!TransferData::createSnapshot(root, task + "/not-created/../snapshot-" + id, &error),
                 "deny lexical traversal into valid managed path");
    ok &= expect(!TransferData::buildCandidate(root, snapshot, task + "/snapshot-" + id, nullptr, &error),
                 "deny using a snapshot location as replacement stage");
    ok &= expect(!TransferData::buildCandidate(root, snapshot, snapshot + "/child", nullptr, &error),
                 "deny overlapping snapshot and candidate");
    const QString external = temp.filePath("external");
    ok &= expect(TransferData::createSnapshot(root, external, &error)
                 && TransferData::analyzeImport(root, external, &preview, &error), "preserve disjoint path support");
    // A junction/symlink at a managed ancestor must never redirect an internal snapshot externally.
    const QString link = root + "/.justdid/tasks/" + QStringLiteral("81234567-1234-4321-9876-123456789012");
    const QString target = temp.filePath("link-target");
    QDir().mkpath(target);
#ifdef Q_OS_WIN
    const bool linked = QProcess::execute("cmd.exe", {"/d", "/c", "mklink", "/J",
        QDir::toNativeSeparators(link), QDir::toNativeSeparators(target)}) == 0;
#else
    std::error_code ec;
    std::filesystem::create_directory_symlink(target.toStdString(), link.toStdString(), ec);
    const bool linked = !ec;
#endif
    if (linked) {
        ok &= expect(!TransferData::createSnapshot(root, link + "/snapshot", &error),
                     "deny reparse/symlink ancestor");
        ok &= expect(!QFileInfo::exists(target + "/snapshot"), "linked target must not be modified");
        QDir().rmdir(link);
    } else {
        std::cerr << "SKIP: filesystem did not permit isolated link creation\n";
    }
    return ok;
}


}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    const bool ok = testNormalization() && testParsing() && testRoundTripAndWrite()
        && testNetworkAddressSelection() && testInternalTransferPaths();
    return ok ? 0 : 1;
}
