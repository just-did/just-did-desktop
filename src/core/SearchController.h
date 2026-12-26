#pragma once
#include <QObject>
#include <QMap>
#include <QVariantList>
#include <QList>
#include "SearchIndex.h"

class DataManager;
class QThread;

class SearchController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool initialized READ initialized NOTIFY changed)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed)
    Q_PROPERTY(bool updating READ updating NOTIFY changed)
    Q_PROPERTY(bool searching READ searching NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList results READ results NOTIFY changed)
    Q_PROPERTY(QString query READ query NOTIFY changed)
    Q_PROPERTY(bool partial READ partial NOTIFY changed)
public:
    explicit SearchController(DataManager &data, const QString &root, QObject *parent=nullptr);
    ~SearchController() override;
    bool available() const { return mAvailable && !mLocked && !mDataUnavailable; }
    bool initialized() const { return mInitialized; }
    int pendingCount() const { return mPendingCount; }
    bool updating() const { return mUpdating; }
    bool searching() const { return mSearching; }
    QString error() const { return mError; }
    QVariantList results() const { return mResults; }
    QString query() const { return mQuery; }
    bool partial() const { return mPartial; }
    void start();
    void setLocked(bool locked);
    void shutdown();
    void resumeIfNeeded();
    Q_INVOKABLE void requestSearch(const QString &query);
    Q_INVOKABLE void clearSearch();
    Q_INVOKABLE void updatePending();
    Q_INVOKABLE void reconcileNow();
    Q_INVOKABLE void rebuildIndex();
signals:
    void changed();
private:
    bool safeCache(bool create);
    bool openCache();
    void fail(const QString &code);
    void refreshCount();
    void prepare(int date,const QString &reason);
    void ready(int date);
    void rootChanging();
    void rootChanged(const QString &root);
    void stopWorkers();
    void launchSearch();
    void updateNext();
    DataManager &mData;
    QString mRoot,mCacheDir,mIndexPath,mError,mQuery;
    SearchIndex mIndex;
    QMap<int,QString> mTokens,mReasons;
    QVariantList mResults;
    QList<SearchIndex::Pending> mUpdateQueue;
    QThread *mSearchWorker=nullptr,*mInventoryWorker=nullptr;
    quint64 mEpoch=0,mRequest=0;
    bool mAvailable=false,mInitialized=false,mLocked=false,mDataUnavailable=false;
    bool mUpdating=false,mSearching=false,mPartial=false;
    bool mNeedReconcile=true,mStopping=false,mStarted=false;
    int mPendingCount=0;
};
