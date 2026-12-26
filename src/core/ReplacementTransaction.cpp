#include "ReplacementTransaction.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStorageInfo>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <cstdio>
#endif

namespace {
#ifdef Q_OS_WIN
QString nativeLongPath(const QString &path)
{
    const auto native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const QString slash(QLatin1Char(92));
    const auto prefix = slash + slash + "?" + slash;
    if (native.startsWith(prefix)) return native;
    if (native.startsWith(slash + slash))
        return prefix + "UNC" + slash + native.mid(2);
    return prefix + native;
}
#endif

bool fail(QString* error, const QString& code) { if (error) *error = code; return false; }
QString absPath(const QString& path) { return QDir::cleanPath(QFileInfo(path).absoluteFilePath()); }
bool equal(const QString& a, const QString& b) {
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}
bool inside(const QString& a, const QString& b) {
#ifdef Q_OS_WIN
    return a.startsWith(b.endsWith("/") ? b : b + "/", Qt::CaseInsensitive) && !equal(a,b);
#else
    return a.startsWith(b.endsWith("/") ? b : b + "/") && !equal(a,b);
#endif
}
bool overlap(const QString& a, const QString& b) { return equal(a,b) || inside(a,b) || inside(b,a); }
bool link(const QString& path) {
    if (QFileInfo(path).isSymLink()) return true;
#ifdef Q_OS_WIN
    const auto native = nativeLongPath(path);
    auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}
bool present(const QString& path) { return QFileInfo::exists(path) || link(path); }
bool safePath(const QString& path) {
    QString p = absPath(path);
    // Reject reparse points in every existing component, including the root.
    while (!p.isEmpty()) {
        if (link(p)) return false;
        auto parent = QDir::cleanPath(QFileInfo(p).absolutePath());
        if (equal(parent,p)) break;
        p = parent;
    }
    return true;
}
bool digestNode(const QString& path,const QString& relative,QCryptographicHash& hash) {
    QFileInfo info(path);
    if (link(path) || (!info.isFile() && !info.isDir())) return false;
    const auto add = [&](const QByteArray& bytes) {
        hash.addData(QByteArray::number(bytes.size()) + ":");
        hash.addData(bytes);
    };
    add(relative.toUtf8()); add(info.isDir() ? "D" : "F");
    if (info.isDir()) {
        auto children = QDir(path).entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,QDir::Name);
        if (!QDir(path).isReadable()) return false;
        for (const auto& child : children)
            if (!digestNode(child.absoluteFilePath(), relative + "/" + child.fileName(), hash)) return false;
    } else {
        QFile file(path); QCryptographicHash bytes(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !bytes.addData(&file) || file.error()!=QFileDevice::NoError) return false;
        add(QByteArray::number(file.size())); add(bytes.result());
    }
    return true;
}
QString digest(const QString& path) {
    if (!safePath(path)) return {};
    if (!present(path)) return QStringLiteral("-");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return digestNode(path,QString(),hash) ? QString::fromLatin1(hash.result().toHex()) : QString();
}
bool validHash(const QString& s, bool mayAbsent) {
    if (mayAbsent && s=="-") return true;
    if (s.size()!=64) return false;
    for (auto c:s) if (!(c>=u'0' && c<=u'9') && !(c>=u'a' && c<=u'f')) return false;
    return true;
}
bool sameVolume(const QString& a,const QString& b) {
    auto existing = [](QString p) {
        while (!present(p)) {
            auto parent = QFileInfo(p).absolutePath();
            if (equal(parent,p)) break;
            p=parent;
        }
        return p;
    };
    auto left = QStorageInfo(existing(a)), right = QStorageInfo(existing(b));
    return left.isValid() && right.isValid() && left.isReady() && right.isReady()
        && !left.device().isEmpty() && left.device()==right.device();
}
bool move(const QString& from,const QString& to,QString* error) {
    if (!safePath(from)||!safePath(to)||!present(from)||present(to)
        ||!QFileInfo(QFileInfo(to).absolutePath()).isDir()||!sameVolume(from,to))
        return fail(error,"REPLACE_MOVE_UNSAFE");
#ifdef Q_OS_WIN
    const auto f=nativeLongPath(from), t=nativeLongPath(to);
    if (!MoveFileExW(reinterpret_cast<LPCWSTR>(f.utf16()),reinterpret_cast<LPCWSTR>(t.utf16()), MOVEFILE_WRITE_THROUGH))
        return fail(error,QStringLiteral("REPLACE_RENAME_FAILED_%1").arg(GetLastError()));
#else
    if (std::rename(QFile::encodeName(from).constData(),QFile::encodeName(to).constData())!=0)
        return fail(error,"REPLACE_RENAME_FAILED");
#endif
    return true;
}
QString backup(const QString& dir,int i) { return QDir(dir).filePath(QStringLiteral("backup-%1").arg(i)); }
bool validPaths(const QJsonArray& items,const QString& dir,const QString& scope,QString* error) {
    if (!inside(dir,scope)||!safePath(dir)||!safePath(scope)) return fail(error,"REPLACE_SCOPE_UNSAFE");
    QList<QString> paths;
    for (const auto& value:items) {
        const auto item=value.toObject();
        auto s=item.value("source").toString(),t=item.value("target").toString();
        if (s.isEmpty()||t.isEmpty()||s!=absPath(s)||t!=absPath(t)
            ||!inside(s,scope)||!inside(t,scope)||overlap(t,dir)
            ||equal(s,dir)||inside(dir,s)||!safePath(s)||!safePath(t)
            ||!validHash(item.value("old").toString(),true)||!validHash(item.value("new").toString(),false))
            return fail(error,"REPLACE_ITEM_UNSAFE");
        if (inside(s,dir)) {
            auto first=QDir(dir).relativeFilePath(s).section('/',0,0);
            if (first.startsWith("backup-",Qt::CaseInsensitive)||first.compare("journal.json",Qt::CaseInsensitive)==0)
                return fail(error,"REPLACE_SOURCE_RESERVED");
        }
        for (const auto& x:paths) if (overlap(x,s)||overlap(x,t)) return fail(error,"REPLACE_ITEM_OVERLAP");
        if (overlap(s,t)) return fail(error,"REPLACE_ITEM_OVERLAP");
        paths.append(s); paths.append(t);
    }
    return true;
}
bool removeTree(const QString& path) {
    if (!present(path)) return true;
    if (!safePath(path)) return false;
    QFileInfo info(path);
    if (info.isDir()) {
        for (const auto& child:QDir(path).entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot))
            if (!removeTree(child.absoluteFilePath())) return false;
        return QDir().rmdir(path);
    }
    return info.isFile() && QFile::remove(path);
}
}
ReplacementTransaction::ReplacementTransaction(QString journalDirectory,QString scopeRoot)
    :mDir(absPath(journalDirectory)),mScope(scopeRoot.isEmpty()?QFileInfo(mDir).absolutePath():absPath(scopeRoot)) {}
bool ReplacementTransaction::exists() const { return present(QDir(mDir).filePath("journal.json")); }
bool ReplacementTransaction::read(QJsonObject& journal,QString* error) const {
    const auto path=QDir(mDir).filePath("journal.json");
    QFile file(path);
    if (!safePath(path)||!file.open(QIODevice::ReadOnly)||file.size()>4*1024*1024)
        return fail(error,"REPLACE_JOURNAL_READ_FAILED");
    QJsonParseError parse{};
    auto doc=QJsonDocument::fromJson(file.readAll(),&parse);
    journal=doc.object();
    const auto phase=journal.value("phase").toString();
    if (parse.error!=QJsonParseError::NoError||journal.value("schema").toInt()!=2
        ||!journal.value("items").isArray()||!journal.value("context").isObject()
        || !equal(journal.value("scope").toString(),mScope)
        || (phase!="PREPARED"&&phase!="BACKING_UP"&&phase!="INSTALLING"&&phase!="ROLLING_BACK"
            &&phase!="ROLLED_BACK"&&phase!="COMMITTED"))
        return fail(error,"REPLACE_JOURNAL_INVALID");
    return validPaths(journal.value("items").toArray(),mDir,mScope,error);
}
bool ReplacementTransaction::write(const QJsonObject& journal,QString* error) const {
    const auto path=QDir(mDir).filePath("journal.json");
    if (!safePath(path)) return fail(error,"REPLACE_JOURNAL_UNSAFE");
    QSaveFile file(path); file.setDirectWriteFallback(false);
    auto bytes=QJsonDocument(journal).toJson(QJsonDocument::Compact);
    if (bytes.size()>4*1024*1024||!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
        return fail(error,"REPLACE_JOURNAL_WRITE_FAILED");
    return true;
}
bool ReplacementTransaction::committed() const { QJsonObject j; return read(j,nullptr)&&j.value("phase")=="COMMITTED"; }
bool ReplacementTransaction::rolledBack() const { QJsonObject j; return read(j,nullptr)&&j.value("phase")=="ROLLED_BACK"; }
QJsonObject ReplacementTransaction::context() const { QJsonObject j; return read(j,nullptr)?j.value("context").toObject():QJsonObject{}; }
bool ReplacementTransaction::checkpoint(const QString& point,QString* error) const {
    return !mCheckpoint||mCheckpoint(point)||fail(error,"REPLACE_INTERRUPTED_"+point);
}
bool ReplacementTransaction::prepare(const QList<Item>& items,const QJsonObject& context,QString* error) {
    if(error) error->clear();
    if(exists()||!inside(mDir,mScope)||!safePath(mDir)||!QDir().mkpath(mDir))
        return fail(error,"REPLACE_PREPARE_CONFLICT");
    QJsonArray rows;
    for(int i=0;i<items.size();++i) {
        auto s=absPath(items[i].source),t=absPath(items[i].target);
        if (items[i].source.isEmpty()||items[i].target.isEmpty()||!inside(s,mScope)||!inside(t,mScope)
            ||!safePath(s)||!safePath(t)||!sameVolume(s,t)||!sameVolume(mDir,t)||!present(s)
            ||present(backup(mDir,i))||!QFileInfo(QFileInfo(t).absolutePath()).isDir()
            ||(present(t)&&QFileInfo(s).isDir()!=QFileInfo(t).isDir()))
            return fail(error,"REPLACE_PREPARE_UNSAFE");
        rows.append(QJsonObject{{"source",s},{"target",t},{"old",digest(t)},{"new",digest(s)}});
    }
    if(!validPaths(rows,mDir,mScope,error)) return false;
    return write({{"schema",2},{"phase","PREPARED"},{"scope",mScope},{"items",rows},{"context",context}},error)
        &&checkpoint("prepared",error);
}
bool ReplacementTransaction::resume(const std::function<bool(QString*)>& validate,QString* error) {
    if(error) error->clear();
    QJsonObject j; if(!read(j,error)) return false;
    auto phase=j.value("phase").toString();
    if(phase=="COMMITTED") return true;
    if(phase=="ROLLING_BACK") { if(!rollback(error)) return false; return fail(error,"REPLACE_ROLLED_BACK"); }
    if(phase=="ROLLED_BACK") return fail(error,"REPLACE_ROLLED_BACK");
    auto rows=j.value("items").toArray();
    if(phase=="PREPARED"||phase=="BACKING_UP") {
        j["phase"]="BACKING_UP"; if(!write(j,error)) return false;
        for(int i=0;i<rows.size();++i) {
            auto row=rows[i].toObject();
            auto s=row.value("source").toString(),t=row.value("target").toString(),b=backup(mDir,i);
            auto old=row.value("old").toString(),fresh=row.value("new").toString();
            if(digest(s)!=fresh) return fail(error,"REPLACE_SOURCE_CHANGED");
            if(digest(t)==old && digest(b)=="-" && old!="-") {
                if(!checkpoint(QStringLiteral("before-backup-%1").arg(i),error)||!move(t,b,error)
                    ||!checkpoint(QStringLiteral("after-backup-%1").arg(i),error)) return false;
            }
            if(digest(t)!="-" || digest(b)!=old) return fail(error,"REPLACE_BACKUP_CONFLICT");
        }
        j["phase"]="INSTALLING"; if(!write(j,error)||!checkpoint("backups-complete",error)) return false;
    }
    for(int i=0;i<rows.size();++i) {
        auto row=rows[i].toObject();
        auto s=row.value("source").toString(),t=row.value("target").toString(),b=backup(mDir,i);
        auto old=row.value("old").toString(),fresh=row.value("new").toString();
        if(digest(b)!=old) return fail(error,"REPLACE_BACKUP_CHANGED");
        if(digest(s)==fresh && digest(t)=="-") {
            if(!checkpoint(QStringLiteral("before-replace-%1").arg(i),error)||!move(s,t,error)
                ||!checkpoint(QStringLiteral("after-replace-%1").arg(i),error)) return false;
        }
        if(digest(s)!="-"||digest(t)!=fresh) return fail(error,"REPLACE_INSTALL_CONFLICT");
    }
    if(!checkpoint("before-validate",error)||!validate||!validate(error)||!checkpoint("after-validate",error)) return false;
    j["phase"]="COMMITTED";
    return write(j,error)&&checkpoint("committed",error);
}
bool ReplacementTransaction::rollback(QString* error) {
    if(error) error->clear();
    QJsonObject j; if(!read(j,error)) return false;
    auto phase=j.value("phase").toString();
    if(phase=="COMMITTED") return fail(error,"REPLACE_ALREADY_COMMITTED");
    if(phase=="ROLLED_BACK") return true;
    j["phase"]="ROLLING_BACK"; if(!write(j,error)) return false;
    auto rows=j.value("items").toArray();
    for(int i=rows.size()-1;i>=0;--i) {
        auto row=rows[i].toObject();
        auto s=row.value("source").toString(),t=row.value("target").toString(),b=backup(mDir,i);
        auto old=row.value("old").toString(),fresh=row.value("new").toString();
        // A source still present and an intact original target mean untouched or restored.
        if(digest(t)==old&&digest(b)=="-"&&(present(s)||old=="-")) continue;
        if(digest(s)=="-"&&digest(t)==fresh&&digest(b)==old) {
            if(!move(t,s,error)||!checkpoint(QStringLiteral("rollback-new-%1").arg(i),error)) return false;
        }
        if(digest(t)!="-"||digest(b)!=old) return fail(error,"REPLACE_ROLLBACK_CONFLICT");
        if(old!="-"&&(!move(b,t,error)||!checkpoint(QStringLiteral("rollback-old-%1").arg(i),error))) return false;
        if(digest(t)!=old||digest(b)!="-") return fail(error,"REPLACE_ROLLBACK_VERIFY_FAILED");
    }
    j["phase"]="ROLLED_BACK"; return write(j,error)&&checkpoint("rolled-back",error);
}
bool ReplacementTransaction::cleanup(QString* error) {
    if(error) error->clear();
    if(!exists()) return true;
    QJsonObject j; if(!read(j,error)) return false;
    auto phase=j.value("phase").toString();
    if(phase!="COMMITTED"&&phase!="ROLLED_BACK") return fail(error,"REPLACE_CLEANUP_NOT_TERMINAL");
    auto rows=j.value("items").toArray();
    // Backup paths are journal-owned and never include a live target. Cleanup may
    // resume even if a previous interrupted recursive deletion removed part of one.
    for(int i=0;i<rows.size();++i) {
        auto b=backup(mDir,i);
        if(phase=="ROLLED_BACK"&&present(b)) return fail(error,"REPLACE_ROLLBACK_BACKUP_REMAINS");
        if(!removeTree(b)||!checkpoint(QStringLiteral("cleanup-%1").arg(i),error)) return fail(error,"REPLACE_CLEANUP_FAILED");
    }
    auto path=QDir(mDir).filePath("journal.json");
    return QFile::remove(path)||fail(error,"REPLACE_CLEANUP_FAILED");
}
bool ReplacementTransaction::matches(const QList<Item>& items,const QJsonObject& context,QString* error) const {
    if(error) error->clear();
    QJsonObject j; if(!read(j,error)) return false;
    auto rows=j.value("items").toArray();
    if(rows.size()!=items.size()||j.value("context").toObject()!=context) return fail(error,"REPLACE_PLAN_CONFLICT");
    for(int i=0;i<rows.size();++i) {
        auto row=rows[i].toObject();
        if(items[i].source.isEmpty()||items[i].target.isEmpty()
            ||!equal(row.value("source").toString(),absPath(items[i].source))
            ||!equal(row.value("target").toString(),absPath(items[i].target)))
            return fail(error,"REPLACE_PLAN_CONFLICT");
    }
    return true;
}
