#include "core/ReplacementTransaction.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QDebug>
#include <QProcess>
#include <cstdlib>
#define CHECK(x) do { if(!(x)) { qCritical()<<"Failed:"<<#x<<"line"<<__LINE__; return 1; } }while(false)
namespace {
bool put(const QString& p,const QByteArray& data) {
    QFile f(p); return QDir().mkpath(QFileInfo(p).absolutePath())&&f.open(QIODevice::WriteOnly)&&f.write(data)==data.size();
}
QByteArray get(const QString& p) { QFile f(p); return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray(); }
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()==4&&args[1]=="--isolated-crash-child") {
        const auto scope=QDir::cleanPath(args[2]), phase=args[3];
        const auto root=scope+"/root",dir=scope+"/state/replacement",stage=dir+"/stage";
        // This subprocess is allowed only on the synthetic fixture generated
        // by the parent (never on an application data root).
        CHECK(QFileInfo(scope).fileName().startsWith("justdid-replacement-crash-"));
        CHECK(get(scope+"/fixture.marker")=="replacement-crash-fixture-v1");
        CHECK(get(root+"/data/day")=="old-day"&&get(root+"/db")=="old-db");
        CHECK(get(stage+"/data/day")=="new-day"&&get(stage+"/db")=="new-db");
        ReplacementTransaction tx(dir,scope);
        tx.setCheckpoint([&](const QString& p){if(p==phase) std::_Exit(77);return true;});
        CHECK(tx.prepare({{stage+"/data",root+"/data"},{stage+"/db",root+"/db"}},{{"crash",phase}}));
        CHECK(tx.resume([](QString*){return true;}));
        return 2; // The selected checkpoint must actually terminate the process.
    }
    const QStringList phases={"prepared","before-backup-0","after-backup-0","after-backup-1","backups-complete",
                              "before-replace-0","after-replace-0","after-replace-1","before-validate","after-validate","committed"};
    for (const auto& phase:phases) {
        QTemporaryDir tmp; CHECK(tmp.isValid());
        auto root=tmp.path()+"/root", dir=tmp.path()+"/state/replacement",stage=dir+"/stage";
        CHECK(put(root+"/data/a.txt","old"));
        CHECK(put(root+"/data/old-only.txt","old-only"));
        CHECK(put(root+"/just_do.db","old-db"));
        CHECK(put(stage+"/data/a.txt","new"));
        CHECK(QDir().mkpath(stage+"/data/empty"));
        CHECK(put(stage+"/just_do.db","new-db"));
        QString error;
        {
            ReplacementTransaction tx(dir,tmp.path());
            tx.setCheckpoint([&](const QString& p){return p!=phase;});
            bool prepared=tx.prepare({{stage+"/data",root+"/data"},{stage+"/just_do.db",root+"/just_do.db"}},{{"id","test"}},&error);
            if(phase=="prepared") CHECK(!prepared);
            else { CHECK(prepared); CHECK(!tx.resume([](QString*){return true;},&error)); }
            CHECK(tx.exists());
        }
        ReplacementTransaction recovered(dir,tmp.path());
        CHECK(recovered.context().value("id")=="test");
        CHECK(recovered.resume([](QString*){return true;},&error));
        CHECK(recovered.committed());
        CHECK(get(root+"/data/a.txt")=="new" && get(root+"/just_do.db")=="new-db");
        CHECK(!QFile::exists(root+"/data/old-only.txt") && QDir(root+"/data/empty").exists());
        CHECK(!recovered.rollback(&error));
        CHECK(put(root+"/data/newly-written.txt","live"));
        // A completed recovery never revalidates or replays replacements.
        CHECK(recovered.resume([](QString*){return false;},&error));
        CHECK(recovered.cleanup(&error)&&!recovered.exists());
        CHECK(get(root+"/data/newly-written.txt")=="live");
    }
    for (const auto& phase:phases.mid(0,phases.size()-1)) {
        QTemporaryDir tmp; CHECK(tmp.isValid());
        auto root=tmp.path()+"/root",dir=tmp.path()+"/state/replacement",stage=dir+"/stage";
        CHECK(put(root+"/data/x","old")); CHECK(put(root+"/db","old-db"));
        CHECK(put(stage+"/data/x","new"));
        CHECK(put(stage+"/db","new-db"));
        ReplacementTransaction tx(dir,tmp.path());
        tx.setCheckpoint([&](const QString& p){return p!=phase;});
        bool prepared=tx.prepare({{stage+"/data",root+"/data"},{stage+"/db",root+"/db"}},{},nullptr);
        if(phase!="prepared") { CHECK(prepared); CHECK(!tx.resume([](QString*){return true;})); }
        ReplacementTransaction recovered(dir,tmp.path());
        CHECK(recovered.rollback());
        CHECK(recovered.rolledBack()&&recovered.rollback());
        CHECK(get(root+"/data/x")=="old"&&get(root+"/db")=="old-db");
        CHECK(get(stage+"/data/x")=="new"&&get(stage+"/db")=="new-db");
        CHECK(recovered.cleanup());
    }
    {
        QTemporaryDir tmp; CHECK(tmp.isValid());
        auto root=tmp.path()+"/root",dir=tmp.path()+"/state/replacement",stage=dir+"/stage";
        CHECK(put(root+"/a","original")&&put(stage+"/a","replacement"));
        ReplacementTransaction tx(dir,tmp.path());
        CHECK(!tx.prepare({{stage+"/a",root+"/a"},{stage+"/a",root+"/b"}},{}));
        CHECK(!tx.exists());
        CHECK(!tx.prepare({{stage+"/a",dir+"/journal.json"}},{}));
        CHECK(!tx.prepare({{stage+"/a",tmp.path()+"/../outside"}},{}));
        CHECK(tx.prepare({{stage+"/a",root+"/a"}},{}));
        CHECK(!tx.resume([](QString*){return false;}));
        tx.setCheckpoint([](const QString& p){return p!="rollback-old-0";});
        CHECK(!tx.rollback());
        ReplacementTransaction recovered(dir,tmp.path());
        CHECK(!recovered.resume([](QString*){return true;}));
        CHECK(recovered.rolledBack()&&get(root+"/a")=="original"&&recovered.cleanup());
    }
    {
        QTemporaryDir tmp; CHECK(tmp.isValid());
        ReplacementTransaction tx(tmp.path()+"/decision",tmp.path());
        CHECK(tx.prepare({},{{"keep","configured"}})&&tx.resume([](QString*){return true;}));
        CHECK(tx.committed()&&tx.context().value("keep")=="configured"&&tx.cleanup());
    }
    {
        QTemporaryDir tmp; CHECK(tmp.isValid());
        auto root=tmp.path()+"/root",dir=tmp.path()+"/state/replacement",stage=dir+"/stage";
        CHECK(QDir().mkpath(root)&&put(stage+"/db","new-db"));
        ReplacementTransaction tx(dir,tmp.path());
        CHECK(tx.prepare({{stage+"/db",root+"/db"}},{}));
        CHECK(!tx.resume([](QString*){return false;}));
        CHECK(tx.rollback()&&!QFile::exists(root+"/db")&&get(stage+"/db")=="new-db"&&tx.cleanup());
    }
    // Real child-process termination after durable checkpoints, with a fresh
    // process-independent transaction handle in the parent. _Exit skips all
    // stack unwinding, Qt destructors and normal cleanup.
    for(const QString& phase:QStringList{"after-backup-0","after-replace-0","committed"}) {
        QTemporaryDir tmp(QDir::temp().filePath("justdid-replacement-crash-XXXXXX"));
        CHECK(tmp.isValid());
        const auto root=tmp.path()+"/root",dir=tmp.path()+"/state/replacement",stage=dir+"/stage";
        CHECK(put(tmp.path()+"/fixture.marker","replacement-crash-fixture-v1"));
        CHECK(put(root+"/data/day","old-day")&&put(root+"/db","old-db"));
        CHECK(put(stage+"/data/day","new-day")&&put(stage+"/db","new-db"));
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(),{"--isolated-crash-child",tmp.path(),phase});
        CHECK(child.waitForStarted(10000));
        if(!child.waitForFinished(60000)) { child.kill(); child.waitForFinished(); CHECK(false); }
        if(child.exitCode()!=77) qCritical()<<child.readAllStandardError();
        CHECK(child.exitStatus()==QProcess::NormalExit&&child.exitCode()==77);
        ReplacementTransaction recovered(dir,tmp.path());
        CHECK(recovered.exists()&&recovered.context().value("crash")==phase);
        if(phase=="after-replace-0") {
            CHECK(recovered.rollback()&&recovered.rolledBack());
            CHECK(get(root+"/data/day")=="old-day"&&get(root+"/db")=="old-db");
        } else {
            if(phase=="committed") {
                CHECK(recovered.committed());
                CHECK(put(root+"/data/post-commit","live"));
                CHECK(recovered.resume([](QString*){return false;}));
                CHECK(get(root+"/data/post-commit")=="live");
            } else CHECK(recovered.resume([](QString*){return true;}));
            CHECK(recovered.committed());
            CHECK(get(root+"/data/day")=="new-day"&&get(root+"/db")=="new-db");
        }
        CHECK(recovered.cleanup()&&!recovered.exists());
    }
    return 0;
}
