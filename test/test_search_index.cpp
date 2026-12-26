#include "core/SearchIndex.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QDir>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <cstdio>
#include <QThread>
#include <QSemaphore>

#define CHECK(expr) do { if(!(expr)){std::fprintf(stderr,"line %d: %s (%s)\n",__LINE__,#expr,qPrintable(error));return 1;} }while(false)
int main(int argc,char**argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir folder;QString error;CHECK(folder.isValid());
    const auto path=QDir(folder.path()).filePath("search.sqlite");
    SearchIndex db;
    CHECK(db.open(path,&error));
    const QString shaA(64,'a'),shaB(64,'b');
    auto add=[&](int date,const QString&body,const QString&sha) {
        auto token=db.prepare(date,"test",&error);
        return !token.isEmpty()&&db.ready(date,token,&error)&&db.updateDay(date,token,body,sha,&error);
    };
    SearchIndex::QueryResult result;
    auto query=[&](const QString&s) {
        return SearchIndex::search(path,s,&result,&error);
    };
    CHECK(add(20261201,"08:10\nalpha beta gamma\n",shaA));
    CHECK(add(20261202,"08:10\nalpha beta\n\n09:10\ngamma\n",shaA));
    CHECK(add(20261203,"08:10\nalpha beta notes\n",shaA));
    CHECK(query("alpha beta gamma"));
    CHECK(result.hits.size()==2&&!result.partial);
    CHECK(result.hits[0].date==20261201&&result.hits[0].tier==4);
    CHECK(result.hits[1].date==20261202&&result.hits[1].tier==2);
    CHECK(!result.hits[0].highlights.isEmpty());
    CHECK(query("alpha beta gamma delta"));
    CHECK(result.hits.size()==2&&result.partial);
    CHECK(query("alpha beta gamma")&&result.hits.size()==2&&result.hits[1].date==20261202);
    CHECK(query("alph")&&result.hits.size()==3);
    CHECK(query("08:10")&&result.hits.size()==0);
    CHECK(add(20261204,"08:10\nC++ Qt6.8 foo_bar HTTP/2\n",shaA));
    CHECK(query("C++")&&result.hits.size()==1&&result.hits[0].date==20261204);
    CHECK(query("Qt6.8")&&result.hits.size()==1);
    CHECK(query("foo_bar")&&result.hits.size()==1);
    const auto a=db.prepare(20261201,"test",&error);CHECK(!a.isEmpty());
    CHECK(query("alpha beta gamma")&&result.hits.size()==1&&result.hits[0].date==20261202);
    CHECK(!db.updateDay(20261201,a,"08:10\nstale\n",shaB,&error)&&error=="SEARCH_STALE_TOKEN");
    CHECK(db.ready(20261201,a,&error));
    const auto b=db.prepare(20261201,"test",&error);CHECK(!b.isEmpty()&&b!=a);
    CHECK(!db.ready(20261201,a,&error)&&error=="SEARCH_STALE_TOKEN");
    CHECK(db.ready(20261201,b,&error));
    CHECK(!db.updateDay(20261201,a,"08:10\nstale\n",shaB,&error));
    CHECK(db.updateDay(20261201,b,"08:10\nnewcontent\n",shaB,&error));
    CHECK(query("newcontent")&&result.hits.size()==1);
    CHECK(db.pendingCount(&error)==0);
    // A background read snapshot must not hold up PREPARED writes in WAL.
    {
        auto reader=QSqlDatabase::addDatabase("QSQLITE","reader");
        reader.setDatabaseName(path);CHECK(reader.open());
        {
            QSqlQuery read(reader);
            CHECK(read.exec("BEGIN"));
            CHECK(read.exec("SELECT body FROM search_fts WHERE rowid=20261201")&&read.next());
            const auto concurrent=db.prepare(20261201,"test",&error);
            CHECK(!concurrent.isEmpty());
            CHECK(query("newcontent")&&result.hits.size()==0);
            read.finish();CHECK(read.exec("ROLLBACK"));
            CHECK(db.ready(20261201,concurrent,&error));
            CHECK(db.updateDay(20261201,concurrent,"08:10\nnewcontent\n",shaB,&error));
        }
        reader.close();
    }
    QSqlDatabase::removeDatabase("reader");
    // An interrupted worker returns a code, not an incomplete result.
    {
        QSemaphore started,proceed;QString threadError;bool ok=true;
        auto *worker=QThread::create([&]{
            started.release();proceed.acquire();
            SearchIndex::QueryResult ignored;
            ok=SearchIndex::search(path,"alpha",&ignored,&threadError);
        });
        worker->start();started.acquire();worker->requestInterruption();proceed.release();
        worker->wait();delete worker;
        CHECK(!ok&&threadError=="SEARCH_CANCELLED");
    }
    CHECK(add(20261206,QStringLiteral("08:10\n\u5357\u4eac\u5e02\u957f\u6c5f\u5927\u6865\n"),shaA));
    CHECK(add(20261207,QStringLiteral("08:10\n\u5e02\u957f\n"),shaA));
    CHECK(query(QStringLiteral("\u5e02\u957f"))&&result.hits.size()==2);
    CHECK(result.hits[0].tier==4&&result.hits[1].tier==4);
    // An aborted final queue deletion rolls back both FTS changes and the queue.
    const auto c=db.prepare(20261201,"test",&error);CHECK(db.ready(20261201,c,&error));
    {
        auto inspect=QSqlDatabase::addDatabase("QSQLITE","fault");
        inspect.setDatabaseName(path);CHECK(inspect.open());
        {
            QSqlQuery sql(inspect);
            CHECK(sql.exec("CREATE TRIGGER test_abort BEFORE DELETE ON pending_index_update BEGIN SELECT RAISE(ABORT,'test_fault'); END"));
            CHECK(!db.updateDay(20261201,c,"08:10\nfailedwrite\n",shaA,&error));
            CHECK(db.pendingCount(&error)==1);
            CHECK(sql.exec("SELECT last_error FROM pending_index_update WHERE date=20261201")&&sql.next()&&sql.value(0).toString()=="SEARCH_QUEUE_FAILED");sql.finish();
            CHECK(sql.exec("SELECT body FROM search_fts WHERE rowid=20261201")&&sql.next()&&sql.value(0).toString().contains("newcontent"));
            sql.finish();
            CHECK(sql.exec("DROP TRIGGER test_abort"));
        }
        inspect.close();
    }
    QSqlDatabase::removeDatabase("fault");
    CHECK(db.updateDay(20261201,c,"08:10\nnewcontent\n",shaB,&error));
    // Stable authoritative map recovers PREPARED and excludes deleted days.
    const auto abandoned=db.prepare(20261202,"test",&error);CHECK(!abandoned.isEmpty());
    CHECK(db.reconcile({{20261201,shaB},{20261202,shaB},{20261205,shaA}},&error));
    CHECK(db.pendingCount(&error)==2);
    CHECK(query("alpha")&&result.hits.size()==0);
    const auto queued=db.pending(&error);CHECK(queued.size()==2&&queued[0].state=="READY"&&queued[0].token!=abandoned);
    CHECK(db.updateDay(20261202,queued[0].token,"08:10\nalpha gamma\n",shaB,&error));
    CHECK(db.updateDay(20261205,queued[1].token,"08:10\nalpha\n",shaA,&error));
    CHECK(db.pendingCount(&error)==0);
    CHECK(query("alpha")&&result.hits.size()==2);
    db.close();CHECK(db.open(path,&error));CHECK(query("alpha")&&result.hits.size()==2);
    CHECK(db.clear(&error));CHECK(query("alpha")&&result.hits.size()==0);
    // Global top30: same tier/score chooses newest dates, including a strong
    // old match before all weaker prefix-only matches.
    for(int i=0;i<40;++i) {
        const auto d=20260101+i;
        // Use two valid calendar months.
        const auto date=i<28?d:20260201+i-28;
        CHECK(add(date,"08:10\nbenchmarkprefix\n",shaA));
    }
    CHECK(add(20250101,"08:10\nbenchmark\n",shaA));
    CHECK(query("benchmark")&&result.hits.size()==30&&!result.partial);
    CHECK(result.hits.front().date==20250101&&result.hits.front().tier==4);
    CHECK(result.hits[1].date==20260212&&result.hits[1].tier==3);
    for(int i=2;i<result.hits.size();++i)CHECK(result.hits[i-1].date>result.hits[i].date);
    CHECK(db.clear(&error));
    // Sentence only, original UTF16 ranges and omitted context per record.
    CHECK(add(20261101,QStringLiteral("08:10\nFirst. \U0001f642 Qt6.8 HTTP/2. Last.\n"),shaA));
    CHECK(query("Qt6.8")&&result.hits.size()==1);
    const auto technical=result.hits.front();
    CHECK(technical.sentence==QStringLiteral("\U0001f642 Qt6.8 HTTP/2."));
    CHECK(technical.omittedBefore&&technical.omittedAfter);
    CHECK(technical.highlights.size()==1&&technical.highlights[0].first==3&&technical.highlights[0].second==5);
    CHECK(add(20261102,QStringLiteral("09:10\n\u524d\u53e5\u3002\u4e2d\u6587\u65e5\u62a5\uff01\u540e\u53e5\u3002\n"),shaA));
    CHECK(query(QStringLiteral("\u65e5\u62a5"))&&result.hits.size()==1);
    CHECK(result.hits[0].sentence==QStringLiteral("\u4e2d\u6587\u65e5\u62a5\uff01")&&result.hits[0].omittedBefore&&result.hits[0].omittedAfter);
    CHECK(add(20261103,"08:10\nalpha. beta.\n",shaA));
    CHECK(add(20261104,"08:10\nalpha\n\n09:10\nbeta\n",shaA));
    CHECK(query("alpha beta")&&result.hits.size()==2);
    CHECK(result.hits[0].date==20261103&&result.hits[0].tier==3);
    CHECK(result.hits[1].date==20261104&&result.hits[1].tier==2);
    CHECK(!result.hits[0].sentence.contains("alpha. beta."));
    CHECK(db.clear(&error));
    CHECK(add(20261110,"08:10\nFirst. .NET framework. End.\n",shaA));
    CHECK(add(20261111,QStringLiteral("08:10\n\u524d\u53e5\u3002\u4eca\u5929\u6d4b\u8bd5 .NET \u6846\u67b6\u3002\u540e\u53e5\u3002\n"),shaA));
    CHECK(query(".NET")&&result.hits.size()==2);
    for(const auto& hit:result.hits) {
        CHECK(hit.sentence.contains(".NET")&&hit.omittedBefore&&hit.omittedAfter);
        CHECK(hit.highlights.size()==1&&hit.sentence.mid(hit.highlights[0].first,hit.highlights[0].second)==".NET");
    }
    CHECK(add(20261112,"08:10\nFirst. v1.2.6 https://example.com/docs. End.\n",shaA));
    CHECK(query("v1.2.6")&&result.hits.size()==1);
    CHECK(result.hits[0].sentence=="v1.2.6 https://example.com/docs."&&result.hits[0].omittedBefore&&result.hits[0].omittedAfter);
    CHECK(query("https://example.com/docs")&&result.hits.size()==1);
    CHECK(result.hits[0].sentence=="v1.2.6 https://example.com/docs.");
    CHECK(add(20261113,"08:10\nbar foo. foo. bar. End.\n",shaA));
    CHECK(query("foo. bar")&&result.hits.size()==1);
    CHECK(result.hits[0].tier==4&&result.hits[0].sentence!="bar foo."&&!result.hits[0].highlights.isEmpty());
    CHECK(add(20261114,"08:10\nalpha. beta.\n\n09:10\nbeta and alpha.\n",shaA));
    CHECK(query("alpha beta")&&result.hits.size()==1);
    CHECK(result.hits[0].tier==3&&result.hits[0].sentence=="beta and alpha."&&result.hits[0].highlights.size()==2);
    CHECK(db.clear(&error));
    // Unknown databases are not deleted or initialized as search caches.
    db.close();
    const auto foreignPath=QDir(folder.path()).filePath("foreign.sqlite");
    {
        auto foreign=QSqlDatabase::addDatabase("QSQLITE","foreign");
        foreign.setDatabaseName(foreignPath);CHECK(foreign.open());
        {QSqlQuery sql(foreign);CHECK(sql.exec("CREATE TABLE user_data(x TEXT)"));CHECK(sql.exec("INSERT INTO user_data VALUES('keep')"));}
        foreign.close();
    }
    QSqlDatabase::removeDatabase("foreign");
    CHECK(!db.open(foreignPath,&error)&&error=="SEARCH_SCHEMA_INVALID");
    {
        auto foreign=QSqlDatabase::addDatabase("QSQLITE","foreign2");
        foreign.setDatabaseName(foreignPath);CHECK(foreign.open());
        {QSqlQuery sql(foreign);CHECK(sql.exec("SELECT x FROM user_data")&&sql.next()&&sql.value(0).toString()=="keep");}
        foreign.close();
    }
    QSqlDatabase::removeDatabase("foreign2");
    std::puts("search index OK");return 0;
}
