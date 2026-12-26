#include <QCoreApplication>
#include <QDir>
#include <QDate>
#include <QFileInfo>
#include <QTextStream>
#include <QUrl>
#include <QTimer>
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "core/DataManager.h"
#include "core/LogManager.h"
#include "service/SyncService.h"
#include "service/HttpServer.h"

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    if(app.arguments().size()<2) return 1;
    // This helper is never shipped. Restrict to fresh fixture descendants of
    // the explicit #15 test container and reject aliases/reparse paths.
    const QString base=QFileInfo("D:/JustDid-15-Test").canonicalFilePath();
    const QString supplied=app.arguments().at(1);
    if(base.isEmpty()||!QDir::isAbsolutePath(supplied)) return 2;
    const QString path=QDir::cleanPath(QDir::fromNativeSeparators(supplied));
    if(!path.startsWith(base+"/",Qt::CaseInsensitive)) return 2;
    const bool seedPreview=app.arguments().contains("--seed-preview-only");
    // Local acceptance convenience; never overwrite, never start a listener.
    if(seedPreview && (app.arguments().size()!=3
        || path.compare(base+"/Acceptance-Preview/acceptance-data",Qt::CaseInsensitive)!=0))
        return 2;
    QString ancestor=path;
    while(ancestor.compare(base,Qt::CaseInsensitive)!=0) {
        const QFileInfo f(ancestor);
        if(f.isSymLink()||f.isJunction()) return 2;
        const auto parent=QDir::cleanPath(f.absolutePath());
        if(parent==ancestor||!parent.startsWith(base,Qt::CaseInsensitive)) return 2;
        ancestor=parent;
    }
    if(QFileInfo::exists(path)) {
        if(!QFileInfo(path).isDir()||!QDir(path).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot).isEmpty())
            return 2;
    }
    if(!QDir().mkpath(path)||QFileInfo(path).canonicalFilePath().compare(path,Qt::CaseInsensitive)!=0)
        return 2;
    const QString logPath=seedPreview ? base+"/preview-seed-logs" : path+"/logs";
    if(!QDir::setCurrent(path)||!LogManager::instance()->init(logPath)) return 3;
    DatabaseManager db;
    if(!db.open(path+"/just_do.db")) return 4;
    FileManager files(path);DataManager data(&files,&db);
    if(seedPreview) {
        const QDate today=QDate::currentDate();
        const QDate yesterday=today.addDays(-1);
        if(data.addRecord(yesterday.year(),yesterday.month(),yesterday.day(),"09:10",
                QStringLiteral("【PC合成样本】昨日同步拉取测试"))!=ErrorCode::Success
            || data.addRecord(today.year(),today.month(),today.day(),"10:20",
                QStringLiteral("【PC合成样本】今日同步拉取测试"))!=ErrorCode::Success)
            return 5;
        QTextStream(stdout)<<"Seeded "<<yesterday.toString(Qt::ISODate)<<" and "
                           <<today.toString(Qt::ISODate)<<Qt::endl;
        return 0;
    }
    if(!app.arguments().contains("--empty")
        && data.addRecord(2026,11,17,"10:00",QStringLiteral("synthetic baseline"))!=ErrorCode::Success)
        return 5;
    if(app.arguments().contains("--migration-lock")) data.writeGate().restore(true);
    SyncService sync(&data,&db);HttpServer server(&sync);
    if(!server.startOnAddress(0,"127.0.0.1")) return 6;
    QTextStream(stdout)<<server.qrCodeUrl()<<Qt::endl;
    QTimer::singleShot(180000,&app,&QCoreApplication::quit);
    return app.exec();
}
