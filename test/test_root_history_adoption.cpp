#include "core/RootHistoryAdoption.h"
#include "ui/StartupErrorInfo.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#expr); return 1; } } while(false)

namespace {
using namespace RootHistoryAdoption;
const QString Receipt = QStringLiteral("receipts/11111111-1111-4111-8111-111111111111.json");
const QString Export = QStringLiteral("export-receipts/22222222-2222-4222-8222-222222222222.json");
const QString Backup = QStringLiteral("backup-receipts/") + QString(64,'a') + ".json";
const QString Layout = QStringLiteral("layout-state.json");
const QString MarkerFile = QStringLiteral("legacy-adoption.json");

QString path(const QString &root, const QString &relative) {
    return QDir(root).filePath(relative);
}

QString oldName(char ch) { return QStringLiteral(".justdid-migration-") + QString(64, ch); }
QString legacy(const QString &parent, char ch) { return path(parent, oldName(ch)); }

bool put(const QString &target, const QByteArray &bytes) {
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) return false;
    QFile file(target);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray read(const QString &target) {
    QFile file(target);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject readObject(const QString &target) {
    return QJsonDocument::fromJson(read(target)).object();
}

QJsonObject makeEntry(const QString &name, const QByteArray &data) {
    return QJsonObject{{"path", name},
        {"sha256", QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex())},
        {"size", qint64(data.size())}};
}

bool makeMarker(const QString &state, const QString &phase, const QString &source,
                const QJsonArray &entries) {
    return put(path(state, MarkerFile), QJsonDocument(QJsonObject{
        {"schema",1},{"phase",phase},{"source",source},{"files",entries}}).toJson(QJsonDocument::Compact));
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QString error;
    LegacyKind kind = LegacyKind::RequiresOriginalRecovery;
    const QStringList codes{
        "MIGRATION_ROOT_UNAVAILABLE", "MIGRATION_ROOT_CREATE_FAILED", "MIGRATION_LEGACY_PATH_UNSAFE", "MIGRATION_HISTORY_PATH_UNSAFE",
        "MIGRATION_HISTORY_LEGACY_NAME_INVALID", "MIGRATION_LEGACY_PATH_UNAVAILABLE", "MIGRATION_HISTORY_UNAVAILABLE", "MIGRATION_HISTORY_READ_FAILED",
        "MIGRATION_LEGACY_IDENTITY_CONFLICT", "MIGRATION_HISTORY_SOURCE_CONFLICT", "MIGRATION_LEGACY_LOCK_UNAVAILABLE", "MIGRATION_LEGACY_LOCK_GUARD_FAILED",
        "MIGRATION_LEGACY_UNFINISHED_V2", "MIGRATION_LEGACY_RECOVERY_REQUIRED", "MIGRATION_HISTORY_LEGACY_RECOVERY_REQUIRED", "MIGRATION_LEGACY_STATE_NOT_WRITABLE",
        "MIGRATION_STATE_LAYOUT_CONFLICT", "MIGRATION_HISTORY_INTERNAL_NOT_EMPTY", "MIGRATION_HISTORY_TARGET_CONFLICT", "MIGRATION_HISTORY_UNKNOWN_ENTRY",
        "MIGRATION_HISTORY_MARKER_INVALID", "MIGRATION_HISTORY_SOURCE_MISSING", "MIGRATION_HISTORY_SOURCE_CHANGED", "MIGRATION_HISTORY_MARKER_WRITE_FAILED",
        "MIGRATION_HISTORY_COPY_FAILED", "MIGRATION_HISTORY_DESTINATION_UNAVAILABLE", "MIGRATION_HISTORY_MANIFEST_TOO_LARGE", "MIGRATION_STATE_ADOPTION_FAILED"
    };
    for (const auto &code : codes) {
        const auto info = startupErrorInfo(code);
        CHECK(info.code == code && !info.title.isEmpty() && !info.reason.isEmpty()
            && !info.impact.isEmpty() && !info.action.isEmpty());
    }
    const QByteArray broken("bad receipt \0 raw bytes", 21);
    const QByteArray layout("{\"schema\":2,\"layout\":\"configured\"}");

    // Fresh state, empty old state and known empty parents need no marker.
    {
        const auto old = legacy(tmp.filePath("empty"), 'a');
        const auto state = tmp.filePath("empty/root/.justdid");
        CHECK(inspectLegacy({}, &kind, &error) && kind == LegacyKind::Empty);
        CHECK(inspectLegacy(old, &kind, &error) && kind == LegacyKind::Empty);
        CHECK(emptyOrAbsentInternal(state, &error));
        CHECK(adoptCompleted({},state,&error));
        CHECK(!QFileInfo::exists(state));
        CHECK(put(path(old,"root.lock"),"legacy lock"));
        CHECK(QDir().mkpath(path(old,"tasks")) && QDir().mkpath(path(old,"generations"))
              && QDir().mkpath(path(old,"receipts")) && QDir().mkpath(path(old,"replacement")));
        CHECK(inspectLegacy(old,&kind,&error) && kind==LegacyKind::Empty);
        CHECK(adoptCompleted(old,state,&error) && !QFileInfo::exists(state));
        CHECK(QDir().mkpath(state));
        CHECK(put(path(state,"root.lock"),"not an internal file"));
        CHECK(!emptyOrAbsentInternal(state,&error) && error=="MIGRATION_HISTORY_UNKNOWN_ENTRY");
    }

    // Unknown, malformed names and wrong file types are never treated as empty.
    {
        const auto old = legacy(tmp.filePath("unknown"), 'a');
        CHECK(put(path(old,"unrelated.txt"),"preserve me"));
        CHECK(!inspectLegacy(old,&kind,&error) && error=="MIGRATION_HISTORY_UNKNOWN_ENTRY");
        CHECK(read(path(old,"unrelated.txt"))=="preserve me");
        CHECK(QFile::remove(path(old,"unrelated.txt")));
        CHECK(put(path(old,"receipts/wrong-id.json"),"do not move"));
        CHECK(!inspectLegacy(old,&kind,&error) && error=="MIGRATION_HISTORY_UNKNOWN_ENTRY");
        CHECK(QFile::remove(path(old,"receipts/wrong-id.json")));
        CHECK(QDir().mkpath(path(old,Receipt)));
        CHECK(!inspectLegacy(old,&kind,&error) && error=="MIGRATION_HISTORY_PATH_UNSAFE");
    }

    // Unfinished work (including orphan working directories) stays on original paths.
    {
        const auto old = legacy(tmp.filePath("working"), 'a');
        const auto state = tmp.filePath("working/root/.justdid");
        CHECK(put(path(old,"active-root.json"),"legacy pointer"));
        CHECK(inspectLegacy(old,&kind,&error) && kind==LegacyKind::RequiresOriginalRecovery);
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_LEGACY_RECOVERY_REQUIRED");
        CHECK(!QFileInfo::exists(state) && read(path(old,"active-root.json"))=="legacy pointer");
        CHECK(QFile::remove(path(old,"active-root.json")));
        CHECK(put(path(old,"tasks/unchecked/work.bin"),"pending"));
        CHECK(inspectLegacy(old,&kind,&error) && kind==LegacyKind::RequiresOriginalRecovery);
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_LEGACY_RECOVERY_REQUIRED");
    }

    // Completed history: even malformed receipts are adopted byte-for-byte.
    // Repeated adoption works; new history is independent from copied history.
    {
        const auto old = legacy(tmp.filePath("adopt"), 'a');
        const auto state = tmp.filePath("adopt/root/.justdid");
        CHECK(put(path(old,Layout),layout));
        CHECK(put(path(old,Receipt),broken) && put(path(old,Export),"not json")
              && put(path(old,Backup),"backup bytes") && put(path(old,"root.lock"),"old lock"));
        CHECK(inspectLegacy(old,&kind,&error) && kind==LegacyKind::CompletedHistory);
        CHECK(adoptCompleted(old,state,&error));
        const auto marker = readObject(path(state,MarkerFile));
        CHECK(marker.value("schema").toInt()==1 && marker.value("phase").toString()=="COMPLETE");
        CHECK(marker.value("source").toString()==oldName('a') && marker.value("files").toArray().size()==4);
        CHECK(read(path(state,Layout))==layout && read(path(state,Receipt))==broken
              && read(path(state,Export))=="not json" && read(path(state,Backup))=="backup bytes");
        CHECK(!QFileInfo::exists(path(state,"root.lock")));
        CHECK(read(path(old,Receipt))==broken); // adoption itself never deletes the source
        CHECK(adoptCompleted(old,state,&error));
        CHECK(put(path(state,Receipt),"new receipt contents"));
        CHECK(put(path(state,"receipts/33333333-3333-4333-8333-333333333333.json"),"new receipt"));
        CHECK(adoptCompleted(old,state,&error)); // no comparison against old after COMPLETE
        CHECK(QFile::remove(path(old,Backup))); // simulated partial cleanup
        CHECK(cleanupAdopted(old,state,&error));
        CHECK(!QFileInfo::exists(path(old,Layout)) && !QFileInfo::exists(path(old,Receipt))
              && !QFileInfo::exists(path(old,Export)) && !QFileInfo::exists(path(old,Backup)));
        CHECK(read(path(old,"root.lock"))=="old lock");
        CHECK(read(path(state,Receipt))=="new receipt contents");
        CHECK(cleanupAdopted(old,state,&error));
        CHECK(adoptCompleted({},state,&error));
        const auto relocatedLegacy = legacy(tmp.filePath("different-parent"), 'b');
        CHECK(adoptCompleted(relocatedLegacy,state,&error)); // new path hash; no old history there
        CHECK(put(path(relocatedLegacy,Layout),layout));
        CHECK(!adoptCompleted(relocatedLegacy,state,&error) && error=="MIGRATION_HISTORY_SOURCE_CONFLICT");
        CHECK(read(path(relocatedLegacy,Layout))==layout);
    }

    // Simulate process exit after writing marker and one destination file.
    {
        const auto old = legacy(tmp.filePath("resume"), 'a');
        const auto state = tmp.filePath("resume/root/.justdid");
        CHECK(put(path(old,Receipt),broken) && put(path(old,Layout),layout));
        CHECK(makeMarker(state,"COPYING",oldName('a'),{makeEntry(Receipt,broken),makeEntry(Layout,layout)}));
        CHECK(put(path(state,Receipt),broken));
        CHECK(adoptCompleted(old,state,&error));
        CHECK(readObject(path(state,MarkerFile)).value("phase").toString()=="COMPLETE");
        CHECK(read(path(state,Layout))==layout && read(path(state,Receipt))==broken);
    }

    // An existing unrelated state is a conflict, never a merge.
    {
        const auto old = legacy(tmp.filePath("two-states"), 'a');
        const auto state = tmp.filePath("two-states/root/.justdid");
        CHECK(put(path(old,Receipt),broken) && put(path(state,Layout),layout));
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_INTERNAL_NOT_EMPTY");
        CHECK(!QFileInfo::exists(path(state,MarkerFile)) && read(path(state,Layout))==layout
            && read(path(old,Receipt))==broken);
    }

    // Changed source/target during COPYING is a conflict, not a recovery guess.
    {
        const auto old = legacy(tmp.filePath("changed"), 'a');
        const auto state = tmp.filePath("changed/root/.justdid");
        CHECK(put(path(old,Receipt),broken) && put(path(old,Layout),layout));
        CHECK(makeMarker(state,"COPYING",oldName('a'),{makeEntry(Receipt,broken),makeEntry(Layout,layout)}));
        CHECK(put(path(state,Receipt),"different bytes"));
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_TARGET_CONFLICT");
        CHECK(read(path(state,Receipt))=="different bytes" && read(path(old,Receipt))==broken);
        CHECK(put(path(state,Receipt),broken));
        CHECK(put(path(old,Layout),"source changed"));
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_SOURCE_CHANGED");
        CHECK(readObject(path(state,MarkerFile)).value("phase").toString()=="COPYING");
        CHECK(read(path(old,Layout))=="source changed" && !QFileInfo::exists(path(state,Layout)));
    }

    // COPYING missing source is not treated like a safely completed relocation.
    {
        const auto state = tmp.filePath("source-missing/root/.justdid");
        const auto old = legacy(tmp.filePath("source-missing"), 'a');
        CHECK(makeMarker(state,"COPYING",oldName('a'),{makeEntry(Receipt,broken)}));
        CHECK(put(path(state,Receipt),broken));
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_SOURCE_MISSING");
        CHECK(!adoptCompleted({},state,&error) && error=="MIGRATION_HISTORY_SOURCE_MISSING");
        CHECK(!cleanupAdopted(old,state,&error) && error=="MIGRATION_HISTORY_MARKER_INVALID");
        CHECK(read(path(state,Receipt))==broken);
    }

    // A changed/added old file after COMPLETE must stop cleanup before deleting
    // anything; matching old leftovers are the only acceptable cleanup targets.
    {
        const auto old = legacy(tmp.filePath("cleanup-conflict"), 'a');
        const auto state = tmp.filePath("cleanup-conflict/root/.justdid");
        CHECK(put(path(old,Receipt),broken) && put(path(old,Layout),layout));
        CHECK(adoptCompleted(old,state,&error));
        CHECK(put(path(old,Layout),"different old layout"));
        CHECK(!cleanupAdopted(old,state,&error) && error=="MIGRATION_HISTORY_SOURCE_CHANGED");
        CHECK(read(path(old,Receipt))==broken && read(path(old,Layout))=="different old layout");
        CHECK(put(path(old,Layout),layout) && put(path(old,Export),"added old receipt"));
        CHECK(!adoptCompleted(old,state,&error) && error=="MIGRATION_HISTORY_SOURCE_CHANGED");
        CHECK(!cleanupAdopted(old,state,&error) && error=="MIGRATION_HISTORY_SOURCE_CHANGED");
        CHECK(read(path(old,Receipt))==broken && read(path(old,Export))=="added old receipt");
    }

    // Malformed marker and arbitrary paths cannot authorize file movement.
    {
        const auto state = tmp.filePath("bad-marker/root/.justdid");
        CHECK(put(path(state,MarkerFile),"{broken"));
        CHECK(!adoptCompleted({},state,&error) && error=="MIGRATION_HISTORY_MARKER_INVALID");
        CHECK(makeMarker(state,"COMPLETE",oldName('a'),{makeEntry("../unrelated",broken)}));
        CHECK(!adoptCompleted({},state,&error) && error=="MIGRATION_HISTORY_MARKER_INVALID");
        CHECK(makeMarker(state,"COMPLETE",oldName('a'),{makeEntry(Receipt,broken),makeEntry(Receipt,broken)}));
        CHECK(!adoptCompleted({},state,&error) && error=="MIGRATION_HISTORY_MARKER_INVALID");
        CHECK(makeMarker(state,"COMPLETE","D:/private/path",{makeEntry(Receipt,broken)}));
        CHECK(!adoptCompleted({},state,&error) && error=="MIGRATION_HISTORY_MARKER_INVALID");
    }

    return 0;
}
