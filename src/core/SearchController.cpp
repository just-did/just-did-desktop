#include "SearchController.h"
#include "DataManager.h"
#include "RootManagementLock.h"
#include "TransferData.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QStringDecoder>
#include <QThread>
#include <QTimer>
#include <QVariantMap>
#include <QSet>
#include <memory>

namespace {
using Entry=RootManagementLock::Entry;
bool readDay(const QString &path,QString &sha,QString *body)
{
    if(RootManagementLock::probe(path)!=Entry::RegularFile) return false;
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly) || file.size()<0 || file.size()>64LL*1024*1024) return false;
    const auto size=file.size();
    const auto bytes=file.readAll();
    if(file.error()!=QFileDevice::NoError || bytes.size()!=size || file.size()!=size) return false;
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString text=decoder.decode(bytes);
    if(decoder.hasError() || text.contains(QChar(u'\0'))) return false;
    sha=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    if(body)*body=text;
    return true;
}
bool knownCacheFile(const QString &path)
{
    if(RootManagementLock::probe(path)!=Entry::RegularFile)return false;
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly))return false;
    const auto header=file.read(100);
    // SQLite header application_id (big-endian) identifies JustDid search,
    // independently of the schema/version that may need repair.
    return file.error()==QFileDevice::NoError && header.size()==100
        && header.left(16)==QByteArray("SQLite format 3\0",16)
        && header.mid(68,4)==QByteArray::fromHex("4a445346");
}
struct InventoryResult {QMap<int,QString> hashes; bool ok=true;};
struct QueryWork {SearchIndex::QueryResult result;QString error;bool ok=false;};
}

SearchController::SearchController(DataManager &data,const QString &root,QObject *parent)
    :QObject(parent),mData(data),mRoot(root)
{
    connect(&mData,&DataManager::searchPreparing,this,&SearchController::prepare);
    connect(&mData,&DataManager::searchReady,this,&SearchController::ready);
    connect(&mData,&DataManager::searchRootChanging,this,&SearchController::rootChanging);
    connect(&mData,&DataManager::searchRootChanged,this,&SearchController::rootChanged);
}
SearchController::~SearchController(){shutdown();}
void SearchController::shutdown(){
    mStopping=true; ++mEpoch;++mRequest;stopWorkers();mIndex.close();
}
void SearchController::stopWorkers(){
    for(QThread **slot:{&mSearchWorker,&mInventoryWorker})if(*slot){
        auto *worker=*slot;*slot=nullptr;worker->requestInterruption();worker->wait();delete worker;
    }
}
bool SearchController::safeCache(bool create)
{
    mCacheDir=QDir(mRoot).filePath(".justdid/search");
    mIndexPath=QDir(mCacheDir).filePath("index.sqlite");
    auto state=RootManagementLock::probe(mCacheDir);
    if(state==Entry::Missing && create){
        if(!QDir().mkpath(mCacheDir))return false;
        state=RootManagementLock::probe(mCacheDir);
    }
    if(state!=Entry::Directory)return false;
    const QSet<QString> allowed{"index.sqlite","index.sqlite-wal","index.sqlite-shm","index.sqlite-journal"};
    for(const auto &name:QDir(mCacheDir).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot))
        if(!allowed.contains(name) || RootManagementLock::probe(QDir(mCacheDir).filePath(name))!=Entry::RegularFile)
            return false;
    return true;
}
bool SearchController::openCache(){
    if(!safeCache(true)){fail("SEARCH_CACHE_PATH_UNSAFE");return false;}
    QString e;
    if(!mIndex.isOpen()){
        // Never open an arbitrary SQLite database with a read/write connection:
        // merely opening it can recover a foreign journal or WAL.
        const auto type=RootManagementLock::probe(mIndexPath);
        if(type==Entry::Missing){
            for(const auto *suffix:{"-wal","-shm","-journal"})
                if(RootManagementLock::probe(mIndexPath+QString::fromLatin1(suffix))!=Entry::Missing){
                    fail("SEARCH_CACHE_OWNERSHIP_UNKNOWN");return false;
                }
        } else if(!knownCacheFile(mIndexPath)){
            fail("SEARCH_CACHE_OWNERSHIP_UNKNOWN");return false;
        }
        if(!mIndex.open(mIndexPath,&e)){fail(e);return false;}
    }
    refreshCount();return mIndex.isOpen();
}
void SearchController::fail(const QString &code){
    ++mEpoch;++mRequest;
    if(mSearchWorker)mSearchWorker->requestInterruption();
    mAvailable=false;mInitialized=true;mNeedReconcile=true;mSearching=false;mUpdating=false;
    mQuery.clear();mResults.clear();mPartial=false;mUpdateQueue.clear();mTokens.clear();mReasons.clear();
    if(code=="SEARCH_CACHE_OWNERSHIP_UNKNOWN")
        mError=QStringLiteral("\u65e0\u6cd5\u786e\u8ba4\u641c\u7d22\u7d22\u5f15\u6587\u4ef6\u7684\u5f52\u5c5e\uff0c\u5df2\u4fdd\u7559\u539f\u6587\u4ef6\u3002\u8bf7\u5148\u5907\u4efd\u5e76\u79fb\u51fa\u5f02\u5e38\u6587\u4ef6\u540e\u91cd\u5efa\uff0c\u65e5\u62a5\u6570\u636e\u4e0d\u53d7\u5f71\u54cd\u3002");
    else mError=QStringLiteral("\u641c\u7d22\u7d22\u5f15\u6682\u4e0d\u53ef\u7528\uff0c\u65e5\u62a5\u6570\u636e\u4e0d\u53d7\u5f71\u54cd\u3002")+QStringLiteral(" (")+code+QStringLiteral(")");
    emit changed();
}
void SearchController::refreshCount(){
    if(!mIndex.isOpen())return;
    QString e;const auto count=mIndex.pendingCount(&e);
    if(count<0){fail(e);return;}mPendingCount=count;emit changed();
}
void SearchController::start(){
    if(mStopping||mStarted)return;
    mStarted=true;reconcileNow();
}
void SearchController::resumeIfNeeded(){
    if(mData.writeGate().locked()){
        if(mSearching||!mQuery.isEmpty()||!mResults.isEmpty())clearSearch();
        mUpdating=false;mUpdateQueue.clear();return;
    }
    if(!mStarted||mStopping||!mNeedReconcile||mInventoryWorker||!mData.searchRootUsable())return;
    // Do not repeatedly retry a broken cache from ordinary UI signals.
    if(!mError.isEmpty())return;
    reconcileNow();
}
void SearchController::setLocked(bool locked){
    if(mLocked==locked)return;
    mLocked=locked;
    if(locked){clearSearch();mUpdating=false;mUpdateQueue.clear();}
    emit changed();
    if(!locked)resumeIfNeeded();
}
void SearchController::clearSearch(){
    ++mRequest;if(mSearchWorker)mSearchWorker->requestInterruption();
    mSearching=false;mResults.clear();mQuery.clear();mPartial=false;
    emit changed();
}
void SearchController::prepare(int date,const QString &reason){
    ++mEpoch;clearSearch();
    if(!mIndex.isOpen())return;
    if(!safeCache(false)){fail("SEARCH_CACHE_PATH_UNSAFE");mIndex.close();return;}
    QString e;
    const auto token=mIndex.prepare(date,reason,&e);
    if(token.isEmpty()){fail(e);mIndex.close();return;}
    mTokens[date]=token;mReasons[date]=reason;refreshCount();
}
void SearchController::ready(int date){
    ++mEpoch;
    if(!mIndex.isOpen()){mNeedReconcile=true;resumeIfNeeded();return;}
    QString e;
    const auto token=mTokens.take(date);
    const auto reason=mReasons.take(date);
    if(token.isEmpty()){mNeedReconcile=true;resumeIfNeeded();return;}
    QString path;bool covering=false;
    if(!mData.searchDayPath(date,path,covering)){fail("SEARCH_SOURCE_INVENTORY_FAILED");return;}
    // A local operation on an unfinished mobile batch cannot release PREPARED.
    if(covering){mNeedReconcile=true;refreshCount();return;}
    if(!mIndex.ready(date,token,&e)){fail(e);mIndex.close();return;}
    // Local record/cleanup is synchronous after official data and its index
    // have both committed. Phone and migration work stays queued for the
    // explicit manual update action.
    if(reason=="local"||reason=="cleanup"){
        bool ok=false;
        if(path.isEmpty())ok=mIndex.removeDay(date,token,&e);
        else {
            QString sha,body;
            if(!readDay(path,sha,&body)){fail("SEARCH_SOURCE_READ_FAILED");return;}
            ok=mIndex.updateDay(date,token,body,sha,&e);
        }
        if(!ok){fail(e);return;}
    }
    refreshCount();
    if(mNeedReconcile)resumeIfNeeded();
}
void SearchController::rootChanging(){
    ++mEpoch;clearSearch();mUpdating=false;mUpdateQueue.clear();mDataUnavailable=true;
    mAvailable=false;mNeedReconcile=true;mTokens.clear();mReasons.clear();stopWorkers();mIndex.close();
    emit changed();
}
void SearchController::rootChanged(const QString &root){
    ++mEpoch;mRoot=root;mDataUnavailable=false;mError.clear();mNeedReconcile=true;
    QTimer::singleShot(0,this,&SearchController::resumeIfNeeded);
}
void SearchController::reconcileNow(){
    if(mStopping||mInventoryWorker||mUpdating||mDataUnavailable)return;
    mInitialized=true;mStarted=true;mNeedReconcile=true;
    if(mData.writeGate().locked()||!mData.searchRootUsable()){mAvailable=false;emit changed();return;}
    mError.clear();
    if(!openCache())return;
    QMap<int,QString> paths;QSet<int> covering;
    if(!mData.searchInventory(paths,covering)){fail("SEARCH_SOURCE_INVENTORY_FAILED");return;}
    // PREPARED rows from an interrupted COVERING batch must never be promoted.
    if(!covering.isEmpty()){mAvailable=false;emit changed();return;}
    mAvailable=false;clearSearch();
    const auto epoch=mEpoch;
    auto work=std::make_shared<InventoryResult>();
    const auto root=mRoot;
    auto *worker=QThread::create([paths,work,root]{
        bool exists=false;QString error;
        if(!TransferData::validateStartupRoot(root,&exists,&error)||!exists){work->ok=false;return;}
        for(auto i=paths.cbegin();i!=paths.cend();++i){
            if(QThread::currentThread()->isInterruptionRequested()){work->ok=false;return;}
            QString sha;
            if(!readDay(i.value(),sha,nullptr)){work->ok=false;return;}
            work->hashes.insert(i.key(),sha);
        }
    });
    mInventoryWorker=worker;
    connect(worker,&QThread::finished,this,[this,worker,work,epoch]{
        if(mInventoryWorker!=worker)return;
        mInventoryWorker=nullptr;worker->deleteLater();
        if(mStopping)return;
        if(epoch!=mEpoch||mData.writeGate().locked()||mDataUnavailable){resumeIfNeeded();return;}
        QString e;
        if(!work->ok||!mIndex.reconcile(work->hashes,&e)){fail(e.isEmpty()?"SEARCH_SOURCE_READ_FAILED":e);return;}
        mTokens.clear();mReasons.clear();mNeedReconcile=false;mAvailable=true;mError.clear();refreshCount();emit changed();
    });
    worker->start();emit changed();
}
void SearchController::requestSearch(const QString &text){
    clearSearch();
    if(!available()||text.trimmed().isEmpty()||mUpdating||mData.writeGate().locked())return;
    mQuery=text.trimmed();mSearching=true;emit changed();launchSearch();
}
void SearchController::launchSearch(){
    if(mSearchWorker||!mSearching||!available()||mData.writeGate().locked())return;
    if(!safeCache(false)){fail("SEARCH_CACHE_PATH_UNSAFE");return;}
    const auto epoch=mEpoch,request=mRequest;
    const auto query=mQuery,path=mIndexPath;
    auto work=std::make_shared<QueryWork>();
    auto *worker=QThread::create([work,path,query]{
        work->ok=SearchIndex::search(path,query,&work->result,&work->error);
    });
    mSearchWorker=worker;
    connect(worker,&QThread::finished,this,[this,worker,work,epoch,request]{
        if(mSearchWorker!=worker)return;
        mSearchWorker=nullptr;worker->deleteLater();
        if(mStopping)return;
        if(epoch!=mEpoch||request!=mRequest||!available()||mData.writeGate().locked()){
            if(mSearching&&available()&&!mData.writeGate().locked())launchSearch();
            else {mSearching=false;emit changed();}
            return;
        }
        mSearching=false;
        if(!work->ok){
            if(work->error=="SEARCH_INVALID_QUERY"){
                mError=QStringLiteral("\u641c\u7d22\u5185\u5bb9\u592a\u957f\uff0c\u8bf7\u7f29\u77ed\u540e\u91cd\u8bd5\u3002");
                mResults.clear();mPartial=false;emit changed();return;
            }
            if(work->error=="SEARCH_CANCELLED"){emit changed();return;}
            fail(work->error);return;
        }
        mError.clear();
        mResults.clear();
        for(const auto &hit:work->result.hits){
            QVariantList ranges;
            for(const auto &r:hit.highlights)ranges.append(QVariantMap{{"start",r.first},{"length",r.second}});
            mResults.append(QVariantMap{{"date",hit.date},{"year",hit.date/10000},{"month",hit.date/100%100},
                {"day",hit.date%100},{"sentence",hit.sentence},{"tier",hit.tier},
                {"omittedBefore",hit.omittedBefore},{"omittedAfter",hit.omittedAfter},
                {"score",hit.score},{"highlights",ranges}});
        }
        mPartial=work->result.partial;emit changed();
    });
    worker->start();
}
void SearchController::updatePending(){
    if(!available()||mUpdating||mInventoryWorker||mData.writeGate().locked())return;
    QString e;auto pending=mIndex.pending(&e);
    if(!e.isEmpty()){fail(e);return;}
    mUpdateQueue.clear();
    for(const auto &p:pending)if(p.state=="READY")mUpdateQueue.append(p);
    if(mUpdateQueue.isEmpty()){if(!pending.isEmpty())reconcileNow();return;}
    ++mEpoch;clearSearch();mUpdating=true;emit changed();QTimer::singleShot(0,this,&SearchController::updateNext);
}
void SearchController::updateNext(){
    if(!mUpdating||mStopping)return;
    if(!available()||mData.writeGate().locked()||mUpdateQueue.isEmpty()){
        mUpdating=false;mUpdateQueue.clear();refreshCount();emit changed();return;
    }
    if(!safeCache(false)){fail("SEARCH_CACHE_PATH_UNSAFE");return;}
    const auto p=mUpdateQueue.takeFirst();
    QString path,e;bool covering=false;
    if(!mData.searchDayPath(p.date,path,covering)){fail("SEARCH_SOURCE_INVENTORY_FAILED");return;}
    if(!covering){
        bool ok=false;
        if(path.isEmpty())ok=mIndex.removeDay(p.date,p.token,&e);
        else {
            QString sha,body;
            if(!readDay(path,sha,&body)){fail("SEARCH_SOURCE_READ_FAILED");return;}
            ok=mIndex.updateDay(p.date,p.token,body,sha,&e);
        }
        if(!ok&&e!="SEARCH_STALE_TOKEN"){fail(e);return;}
    }
    refreshCount();if(mUpdating)QTimer::singleShot(0,this,&SearchController::updateNext);
}
void SearchController::rebuildIndex(){
    if(mLocked||mDataUnavailable||mStopping||mData.writeGate().locked())return;
    ++mEpoch;clearSearch();mUpdating=false;mUpdateQueue.clear();stopWorkers();mAvailable=false;
    if(!safeCache(true)){fail("SEARCH_CACHE_PATH_UNSAFE");return;}
    const auto dbType=RootManagementLock::probe(mIndexPath);
    if(dbType==Entry::Missing) {
        for(const auto *suffix:{"-wal","-shm","-journal"})
            if(RootManagementLock::probe(mIndexPath+QString::fromLatin1(suffix))!=Entry::Missing){
                mIndex.close();fail("SEARCH_CACHE_OWNERSHIP_UNKNOWN");return;
            }
    } else if(!knownCacheFile(mIndexPath)) {
        // A reserved filename alone cannot prove ownership of arbitrary data.
        mIndex.close();fail("SEARCH_CACHE_OWNERSHIP_UNKNOWN");return;
    }
    QString e;
    if(mIndex.isOpen()&&mIndex.clear(&e)){
        mPendingCount=0;mError.clear();mNeedReconcile=true;reconcileNow();return;
    }
    // Explicit rebuild of a proven cache; never recurse or touch other files.
    mIndex.close();
    for(const auto *name:{"index.sqlite-wal","index.sqlite-shm","index.sqlite-journal","index.sqlite"}){
        const auto path=QDir(mCacheDir).filePath(QString::fromLatin1(name));
        const auto type=RootManagementLock::probe(path);
        if(type==Entry::Missing)continue;
        if(type!=Entry::RegularFile||!QFile::remove(path)){fail("SEARCH_CACHE_REBUILD_FAILED");return;}
    }
    mPendingCount=0;mError.clear();mNeedReconcile=true;reconcileNow();
}
