#include "core/SearchIndex.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QDir>
#include <QFileInfo>
#include <QDate>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cstdio>

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    bool ok=false; const int days=argc>1?QString::fromLocal8Bit(argv[1]).toInt(&ok):730;
    if(argc>1&&(!ok||days<1||days>3650))return 2;
    const int repeats=argc>2?QString::fromLocal8Bit(argv[2]).toInt(&ok):5;
    if(argc>2&&(!ok||repeats<1||repeats>20))return 2;
    const bool representative=argc>3&&QString::fromLocal8Bit(argv[3])=="representative";
    QTemporaryDir root;
    if(!root.isValid())return 1;
    const auto dbPath=QDir(root.path()).filePath("search.sqlite");
    SearchIndex index;QString error;
    auto failed=[&](const char *phase) {
        std::fprintf(stderr,"benchmark error: %s / %s\n",phase,qPrintable(error));return 1;
    };
    QElapsedTimer timer;timer.start();
    if(!index.open(dbPath,&error))return failed("open");
    const auto openMs=timer.elapsed();
    const int recordsPerDay=16;
    qint64 sourceBytes=0; QCryptographicHash corpusHash(QCryptographicHash::Sha256);
    timer.restart();
    for(int i=0;i<days;++i) {
        const QDate date=QDate(2024,1,1).addDays(i);
        const int rowid=date.year()*10000+date.month()*100+date.day();
        QStringList records;
        for(int j=0;j<recordsPerDay;++j) {
            const auto time=QStringLiteral("%1:%2").arg(7+j/2,2,10,QChar('0')).arg(j%2*30,2,10,QChar('0'));
            QString description;
            switch(j%4) {
            case 0: description=QStringLiteral("\u5b8c\u6210\u9879\u76ee\u5f00\u53d1\uff0c\u68c0\u67e5\u65e5\u62a5\u641c\u7d22\u7d22\u5f15\u548c\u6570\u636e\u540c\u6b65\u72b6\u6001\u3002");break;
            case 1: description=QStringLiteral("Review backend service, update documentation, inspect HTTP/2 request and SQLite transaction.");break;
            case 2: description=QStringLiteral("\u5355\u5143\u6d4b\u8bd5 C++ Qt6.8 foo_bar std::vector SQL database migration backup; verify idempotent replay.");break;
            default: description=QStringLiteral("\u4e0b\u5348\u8bfe\u5802\u51c6\u5907\uff0c\u6574\u7406\u6570\u5b66\u8bb0\u5f55\u3001\u8ba1\u5212\u548c\u5de5\u4f5c\u6587\u6863\uff0c\u5b8c\u6210\u6bcf\u65e5\u603b\u7ed3\u3002");break;
            }
            if(j==1&&i%73==0)description+=QStringLiteral(" raremarker benchmark unique result.");
            if(j==7&&i%17==0)description+=QStringLiteral(" delta epsilon sample.");
            description+=QStringLiteral(" Synthetic day %1 record %2.").arg(i+1).arg(j+1);
            records.append(time+"\n"+description);
        }
        const auto body=records.join("\n\n")+"\n";
        const auto raw=body.toUtf8();
        sourceBytes+=raw.size(); corpusHash.addData(QByteArray::number(rowid)+':'); corpusHash.addData(raw);
        const auto sha=QString::fromLatin1(QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toHex());
        const auto token=index.prepare(rowid,"benchmark",&error);
        if(token.isEmpty()||!index.ready(rowid,token,&error)||!index.updateDay(rowid,token,body,sha,&error))
            return failed("index");
    }
    const auto indexMs=timer.elapsed();
    if(index.pendingCount(&error)!=0)return failed("pending");
    index.close();
    QJsonObject files;
    qint64 cacheBytes=0;
    for(const auto *suffix:{"","-wal","-shm","-journal"}) {
        const QFileInfo f(dbPath+QString::fromLatin1(suffix));
        const qint64 size=f.exists()?f.size():0;
        files[QStringLiteral("search.sqlite")+QString::fromLatin1(suffix)]=double(size);
        cacheBytes+=size;
    }
    struct Case{QString name,query;};
    const QList<Case> cases{
        {"rare","raremarker"}, {"common_english","service"},
        {"common_chinese",QStringLiteral("\u65e5\u62a5\u641c\u7d22")},
        {"technical","C++ Qt6.8"}, {"technical_symbol","HTTP/2"},
        {"phrase","Review backend service, update documentation"},
        {"chinese_phrase",QStringLiteral("\u68c0\u67e5\u65e5\u62a5\u641c\u7d22\u7d22\u5f15\u548c\u6570\u636e\u540c\u6b65\u72b6\u6001")},
        {"partial","delta epsilon missing"},
        {"no_match","nonexistentbenchmarkword"}
    };
    const auto query=[&](const QString &text,SearchIndex::QueryResult *result) {
#ifdef SEARCH_BENCHMARK_OLD
        return SearchIndex::search(dbPath,text,0,30,result,&error);
#else
        return SearchIndex::search(dbPath,text,result,&error);
#endif
    };
    const auto signature=[](const SearchIndex::QueryResult &result) {
        QJsonArray hitKeys;
        for(const auto &hit:result.hits)
            hitKeys.append(QJsonObject{{"date",hit.date},{"tier",hit.tier},{"score",hit.score}});
        return hitKeys;
    };
    QJsonArray queries;
    for(const auto &test:cases) {
        if(representative&&(test.name=="technical_symbol"||test.name=="phrase"))continue;
        SearchIndex::QueryResult result;
        timer.restart();
        if(!query(test.query,&result))return failed("query");
        const auto firstUs=timer.nsecsElapsed()/1000;
        const bool partial=result.partial;
        const auto returned=result.hits.size();
        const auto expected=signature(result);
        if(returned>30)return failed("unexpected_top30");
        QList<qint64> warm;
        for(int i=0;i<repeats;++i) {
            timer.restart();
            if(!query(test.query,&result))return failed("repeat");
            warm.append(timer.nsecsElapsed()/1000);
            if(result.partial!=partial||signature(result)!=expected)return failed("unstable");
        }
        std::sort(warm.begin(),warm.end());
        const double median=warm.size()%2?double(warm.at(warm.size()/2)):
            (double(warm.at(warm.size()/2-1))+double(warm.at(warm.size()/2)))/2;
        QJsonObject entry{{"case",test.name},{"query",test.query},{"requested_top_k",30},
            {"returned",int(returned)},{"partial",partial},{"ordered_hits",expected},
            {"first_us",double(firstUs)},{"repeat_median_us",median}};
#ifdef SEARCH_BENCHMARK_OLD
        entry["old_total_hits"]=result.total;
#endif
        queries.append(entry);
    }
#ifdef SEARCH_BENCHMARK_OLD
    const QString implementation="old_acceptance";
#else
    const QString implementation="new_top30";
#endif

    const QJsonObject output{{"implementation",implementation},{"synthetic_fixture",true},{"days",days},{"records",days*recordsPerDay},{"repeat_count",repeats},{"representative_subset",representative},{"corpus_sha256",QString::fromLatin1(corpusHash.result().toHex())},
        {"equivalent_txt_utf8_bytes",double(sourceBytes)},{"initial_open_ms",double(openMs)},
        {"prepare_ready_index_all_ms",double(indexMs)},{"cache_bytes_after_close",double(cacheBytes)},
        {"cache_files",files},{"query_first_run_scope","first invocation per query, OS page cache not cleared"},
        {"queries",queries}};
    const auto json=QJsonDocument(output).toJson(QJsonDocument::Indented);
    std::fwrite(json.constData(),1,json.size(),stdout);
    return 0;
}
