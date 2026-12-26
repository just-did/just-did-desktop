#include "SearchIndex.h"
#include "SearchTokenizer.h"
#include "FileManager.h"
#include "RootManagementLock.h"
#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSqlQuery>
#include <QSqlError>
#include <QUuid>
#include <algorithm>
#include <queue>
#include <QThread>
#include <cmath>

namespace {
constexpr int AppId = 0x4a445346;
constexpr int Version = 1;
const QString FtsSql = QStringLiteral("CREATE VIRTUAL TABLE search_fts USING fts5(body UNINDEXED,terms_main,terms_expanded,source_sha256 UNINDEXED,indexed_at UNINDEXED,tokenize='unicode61 remove_diacritics 0',detail=full)");
const QString PendingSql = QStringLiteral("CREATE TABLE pending_index_update(date INTEGER PRIMARY KEY,change_token TEXT NOT NULL,state TEXT NOT NULL CHECK(state IN ('PREPARED','READY')),reason TEXT NOT NULL,updated_at TEXT NOT NULL,last_error TEXT)");
bool fail(QString *error, const char *code) { if(error) *error=QString::fromLatin1(code); return false; }
void reset(QString *error) { if(error) error->clear(); }
QString uuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
bool dateOk(int d) { return d>=10000101 && d<=99991231 && QDate(d/10000,d/100%100,d%100).isValid(); }
bool hashOk(const QString &s) {
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
    return s.size()==64&&pattern.match(s).hasMatch();
}
bool exec(QSqlDatabase db,const QString &sql) { QSqlQuery q(db); return q.exec(sql); }
bool scalar(QSqlDatabase db,const QString &sql,int expected) {
    QSqlQuery q(db); return q.exec(sql)&&q.next()&&q.value(0).toInt()==expected&&!q.next();
}
bool pathOk(const QString& path,bool readonly) {
    using E=RootManagementLock::Entry;
    const auto kind=RootManagementLock::probe(path);
    if(kind!=E::RegularFile && (readonly||kind!=E::Missing)) return false;
    if(RootManagementLock::probe(QFileInfo(path).absolutePath())!=E::Directory) return false;
    for(const auto *s:{"-wal","-shm","-journal"}) {
        auto k=RootManagementLock::probe(path+QString::fromLatin1(s));
        if(k!=E::Missing && (k!=E::RegularFile||kind==E::Missing)) return false;
    }
    return true;
}
bool schema(QSqlDatabase db,bool thorough) {
    if(!scalar(db,"PRAGMA application_id",AppId)||!scalar(db,"PRAGMA user_version",Version)) return false;
    QSqlQuery q(db);
    if(!q.exec("SELECT type,name,sql FROM sqlite_master ORDER BY name")) return false;
    QSet<QString> expected{"pending_index_update","search_fts","search_fts_config","search_fts_content","search_fts_data","search_fts_docsize","search_fts_idx"};
    while(q.next()) {
        const auto n=q.value(1).toString(),sql=q.value(2).toString();
        if(q.value(0).toString()!="table" || !expected.remove(n)) return false;
        if(n=="search_fts" && sql.simplified()!=FtsSql.simplified()) return false;
        if(n=="pending_index_update" && sql.simplified()!=PendingSql.simplified()) return false;
    }
    if(q.lastError().isValid()||!expected.isEmpty()) return false;
    q.finish();
    if(!thorough)return true;
    return q.exec("PRAGMA quick_check")&&q.next()&&q.value(0).toString()=="ok"&&!q.next();
}
class Tx {
public:
    explicit Tx(QSqlDatabase db):db(db),active(exec(db,"BEGIN IMMEDIATE")) {}
    ~Tx(){if(active) exec(db,"ROLLBACK");}
    bool commit(){if(!active||!exec(db,"COMMIT")) return false; active=false;return true;}
    QSqlDatabase db; bool active=false;
};
bool enqueue(QSqlDatabase db,int date,const QString& token,const QString& state,const QString& reason) {
    QSqlQuery q(db);
    q.prepare("INSERT INTO pending_index_update(date,change_token,state,reason,updated_at,last_error) VALUES(?,?,?,?,?,NULL) ON CONFLICT(date) DO UPDATE SET change_token=excluded.change_token,state=excluded.state,reason=excluded.reason,updated_at=excluded.updated_at,last_error=NULL");
    q.addBindValue(date);q.addBindValue(token);q.addBindValue(state);q.addBindValue(reason);q.addBindValue(now());
    return q.exec();
}
bool deleteFts(QSqlDatabase db,int date) {
    QSqlQuery q(db);q.prepare("DELETE FROM search_fts WHERE rowid=?");q.addBindValue(date);return q.exec();
}
SearchTokenizer& threadTokenizer() {
    thread_local std::unique_ptr<SearchTokenizer> tokenizer;
    if(!tokenizer||!tokenizer->ready())tokenizer=std::make_unique<SearchTokenizer>();
    return *tokenizer;
}
bool cancelled(){return QThread::currentThread()->isInterruptionRequested();}
bool latinPart(QChar c){
    const auto u=c.unicode();
    return (u>='a'&&u<='z')||(u>='A'&&u<='Z')||(u>='0'&&u<='9')||c=='_'||c=='+'||c=='#';
}
bool connector(QChar c){return c=='.'||c==':'||c=='/'||c=='\\'||c=='-'||c=='@';}
bool literalBoundary(const QString& line,const QString& phrase,qsizetype pos) {
    if(phrase.isEmpty())return false;
    const auto end=pos+phrase.size();
    if(latinPart(phrase.front())&&pos>0) {
        const auto prev=line.at(pos-1);
        if(latinPart(prev)||(connector(prev)&&pos>1&&latinPart(line.at(pos-2))))return false;
    }
    if(latinPart(phrase.back())&&end<line.size()) {
        const auto next=line.at(end);
        if(latinPart(next)||(connector(next)&&end+1<line.size()&&latinPart(line.at(end+1))))return false;
    }
    return true;
}
struct Term {QString encoded;bool prefix=false;};
bool matches(const SearchToken& t,const Term& term) {
    return term.prefix?t.encoded.startsWith(term.encoded):t.encoded==term.encoded;
}
struct Evidence {
    QVector<double> weights;
    QList<QPair<int,int>> spans;
    int count=0;
    double score=0;
};
Evidence evidence(const SearchTokenization& tokens,const QList<Term>& query) {
    Evidence e;
    for(const auto& term:query) {
        double best=0;
        for(const auto& t:tokens.expanded) if(matches(t,term)) {
            best=qMax(best,.4);
            e.spans.append({t.start,t.length});
        }
        for(const auto& t:tokens.main) if(matches(t,term)) {
            best=1;
            e.spans.append({t.start,t.length});
        }
        e.weights.append(best); e.score+=best; if(best>0) ++e.count;
    }
    return e;
}
Evidence storedEvidence(const QString& main,const QString& expanded,const QList<Term>& terms) {
    Evidence out;out.weights.fill(0,terms.size());
    auto apply=[&](const QString& stream,double weight) {
        // Stored terms are ASCII encoded words separated by spaces. The
        // same comparison used by evidence() is applied without Jieba work.
        for(const auto word:QStringView(stream).split(u' ',Qt::SkipEmptyParts)) {
            for(qsizetype i=0;i<terms.size();++i) {
                const auto& t=terms.at(i);
                if(out.weights[i]>=weight)continue;
                if(t.prefix?word.startsWith(t.encoded):word==t.encoded)out.weights[i]=weight;
            }
        }
    };
    apply(main,1.0);apply(expanded,.4);
    for(double w:out.weights){out.score+=w;if(w>0)++out.count;}
    return out;
}
qsizetype literalAt(const QString& text,const QString& phrase) {
    for(qsizetype p=text.indexOf(phrase,0,Qt::CaseInsensitive);p>=0;p=text.indexOf(phrase,p+1,Qt::CaseInsensitive)) {
        if(literalBoundary(text,phrase,p))return p;
    }
    return -1;
}
bool sentenceStop(const QString& text,int i,const QSet<int>& protectedStops) {
    if(protectedStops.contains(i))return false;
    const auto c=text.at(i);
    if(c==u'\n'||c==u'\r'||c==u'\u3002'||c==u'\uff01'||c==u'\uff1f'||c==u'\uff1b'||c==u'!'||c==u'?'||c==u';') {
        // Query-string punctuation inside a technical URL is not a break.
        if((c==u'?'||c==u'!'||c==u';')&&i>0&&i+1<text.size()
            &&latinPart(text.at(i-1))&&latinPart(text.at(i+1)))return false;
        return true;
    }
    return c==u'.'&&!(i>0&&i+1<text.size()&&latinPart(text.at(i-1))&&latinPart(text.at(i+1)));
}
QList<QPair<int,int>> sentenceRanges(const QString& text,const SearchTokenization& tokens) {
    // The primary tokenizer already distinguishes leading .NET, interior
    // version/URL punctuation and sentence-ending punctuation outside tokens.
    QSet<int> protectedStops;
    for(const auto& token:tokens.main) {
        for(int i=token.start;i<token.start+token.length&&i<text.size();++i) {
            if(i>=0&&QStringLiteral(".!?;").contains(text.at(i)))protectedStops.insert(i);
        }
    }
    QList<QPair<int,int>> ranges;
    int begin=0;
    auto append=[&](int end) {
        int a=begin,b=end;
        while(a<b&&text.at(a).isSpace())++a;
        while(b>a&&text.at(b-1).isSpace())--b;
        if(b>a)ranges.append({a,b-a});
        begin=end;
    };
    for(int i=0;i<text.size();++i)if(sentenceStop(text,i,protectedStops)) {
        int end=i+1;
        // Keep adjacent sentence punctuation and closing quote/bracket on
        // the preceding sentence, not as an isolated search result.
        while(end<text.size()&&!text.at(end).isSpace()&&
              (sentenceStop(text,end,protectedStops)||QStringLiteral("\u201d\u2019\u300d\u300f\u3011\uff09\")]}").contains(text.at(end))))++end;
        append(end);i=end-1;
    }
    append(int(text.size()));return ranges;
}
SearchTokenization sliceTokens(const SearchTokenization& original,int start,int end) {
    SearchTokenization part;
    auto copy=[&](const auto& from,auto& to) {
        for(auto t:from)if(t.start>=start&&t.start+t.length<=end){t.start-=start;to.append(t);}
    };
    copy(original.main,part.main);copy(original.expanded,part.expanded);
    return part;
}
void summarize(SearchIndex::Hit& hit,const QString& body,const QString& phrase,const QList<Term>& terms,SearchTokenizer& tokenizer) {
    int bestTier=-1,bestOverlap=-1,bestCount=-1;double bestScore=-1;
    QList<QPair<int,int>> bestSpans;
    // Rank every real sentence across all records of the selected date.
    // Day ranking is unchanged; equal sentence evidence retains source order.
    for(const auto& record:FileManager::parseContent(body)) {
        if(cancelled())return;
        const auto& text=record.content;
        const auto tokens=tokenizer.tokenize(text);
        const auto whole=literalAt(text,phrase);
        for(const auto& range:sentenceRanges(text,tokens)) {
            if(cancelled())return;
            const auto line=text.mid(range.first,range.second);
            auto ev=evidence(sliceTokens(tokens,range.first,range.first+range.second),terms);
            const auto literal=literalAt(line,phrase);
            int overlap=0;
            if(literal>=0) {
                overlap=int(phrase.size());
                ev.spans.append({int(literal),overlap});
            } else if(whole>=0) {
                const auto a=qMax<qsizetype>(whole,range.first),b=qMin<qsizetype>(whole+phrase.size(),range.first+range.second);
                if(b>a){overlap=int(b-a);ev.spans.append({int(a-range.first),overlap});}
            }
            // A true exact phrase spanning sentence boundaries still gets
            // an intersecting sentence, never an unrelated exact-term line.
            const int tier=literal>=0?5:overlap>0?4:ev.count==terms.size()?3:0;
            if(ev.spans.isEmpty())continue;
            if(tier>bestTier||(tier==bestTier&&
                (ev.count>bestCount||(ev.count==bestCount&&
                 (ev.score>bestScore||(ev.score==bestScore&&overlap>bestOverlap)))))) {
                bestTier=tier;bestCount=ev.count;bestScore=ev.score;bestOverlap=overlap;
                hit.sentence=line;bestSpans=std::move(ev.spans);
                hit.omittedBefore=!text.left(range.first).trimmed().isEmpty();
                hit.omittedAfter=!text.mid(range.first+range.second).trimmed().isEmpty();
            }
        }
    }
    std::sort(bestSpans.begin(),bestSpans.end(),[](auto a,auto b){return a.first<b.first;});
    for(auto p:bestSpans) {
        if(p.first<0||p.second<=0||p.first+p.second>hit.sentence.size())continue;
        if(!hit.highlights.isEmpty()&&p.first<=hit.highlights.last().first+hit.highlights.last().second) {
            auto& m=hit.highlights.last();m.second=qMax(m.first+m.second,p.first+p.second)-m.first;
        } else hit.highlights.append(p);
    }
}
} // namespace

bool SearchIndex::connect(const QString &path,bool readOnly,QString *error) {
    reset(error);close();
    if(!pathOk(path,readOnly)) return fail(error,"SEARCH_PATH_UNSAFE");
    const bool wasMissing=!QFileInfo::exists(path);
    mDb=QSqlDatabase::addDatabase("QSQLITE","search-"+uuid());
    mDb.setDatabaseName(path);
    mDb.setConnectOptions(readOnly?"QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=1000":"QSQLITE_BUSY_TIMEOUT=1000");
    if(!mDb.open()) {close();return fail(error,"SEARCH_OPEN_FAILED");}
    if(wasMissing&&!readOnly) {
        bool ok=false;
        {
            Tx tx(mDb);
            ok=tx.active&&exec(mDb,FtsSql)&&exec(mDb,PendingSql)
                &&exec(mDb,QString("PRAGMA application_id=%1").arg(AppId))
                &&exec(mDb,QString("PRAGMA user_version=%1").arg(Version))&&tx.commit();
        }
        if(!ok){close();return fail(error,"SEARCH_CREATE_FAILED");}
    }
    if(!schema(mDb,!readOnly)){close();return fail(error,"SEARCH_SCHEMA_INVALID");}
    if(!readOnly) {
        bool wal=false;
        {
            QSqlQuery pragma(mDb);
            wal=pragma.exec("PRAGMA journal_mode=WAL")&&pragma.next()
                &&pragma.value(0).toString().compare("wal",Qt::CaseInsensitive)==0;
        }
        if(!wal){close();return fail(error,"SEARCH_WAL_FAILED");}
        if(!exec(mDb,"INSERT INTO search_fts(search_fts) VALUES('integrity-check')")) {
            close();return fail(error,"SEARCH_FTS_INTEGRITY_FAILED");
        }
    }
    if(!readOnly && (!exec(mDb,"PRAGMA secure_delete=ON")||!exec(mDb,"PRAGMA synchronous=FULL"))) {
        close();return fail(error,"SEARCH_PRAGMA_FAILED");
    }
    return true;
}
bool SearchIndex::open(const QString &path,QString *error){return connect(path,false,error);}
void SearchIndex::close(){
    if(!mDb.isValid())return;
    const auto name=mDb.connectionName();mDb.close();mDb={};QSqlDatabase::removeDatabase(name);
}
QString SearchIndex::prepare(int date,const QString& reason,QString *error) {
    reset(error); if(!isOpen()||!dateOk(date)){fail(error,"SEARCH_INVALID_DATE");return {};}
    const auto token=uuid();
    if(!enqueue(mDb,date,token,"PREPARED",reason.left(64))) {fail(error,"SEARCH_QUEUE_FAILED");return {};}
    return token;
}
bool SearchIndex::ready(int date,const QString& token,QString *error) {
    reset(error);if(!isOpen()||!dateOk(date)||token.isEmpty())return fail(error,"SEARCH_INVALID_ARGUMENT");
    QSqlQuery q(mDb);q.prepare("UPDATE pending_index_update SET state='READY',updated_at=?,last_error=NULL WHERE date=? AND change_token=?");
    q.addBindValue(now());q.addBindValue(date);q.addBindValue(token);
    if(!q.exec())return fail(error,"SEARCH_QUEUE_FAILED");
    return q.numRowsAffected()==1||fail(error,"SEARCH_STALE_TOKEN");
}
QList<SearchIndex::Pending> SearchIndex::pending(QString *error) const {
    reset(error);QList<Pending> out;
    if(!isOpen()){fail(error,"SEARCH_NOT_OPEN");return {};}
    QSqlQuery q(mDb);
    if(!q.exec("SELECT date,change_token,state FROM pending_index_update ORDER BY date")){fail(error,"SEARCH_QUEUE_FAILED");return {};}
    while(q.next())out.append({q.value(0).toInt(),q.value(1).toString(),q.value(2).toString()});
    if(q.lastError().isValid()){fail(error,"SEARCH_QUEUE_FAILED");return {};}return out;
}
int SearchIndex::pendingCount(QString *error) const {
    reset(error);QSqlQuery q(mDb);
    if(!isOpen()||!q.exec("SELECT count(*) FROM pending_index_update")||!q.next()){fail(error,"SEARCH_QUEUE_FAILED");return -1;}
    return q.value(0).toInt();
}
bool SearchIndex::reconcile(const QMap<int,QString>& sha,QString *error) {
    reset(error);if(!isOpen())return fail(error,"SEARCH_NOT_OPEN");
    for(auto i=sha.cbegin();i!=sha.cend();++i)if(!dateOk(i.key())||!hashOk(i.value()))return fail(error,"SEARCH_INVALID_SOURCE_HASH");
    Tx tx(mDb);if(!tx.active)return fail(error,"SEARCH_TRANSACTION_FAILED");
    QMap<int,QString> previous;QSet<int> dates;
    {
        QSqlQuery q(mDb);if(!q.exec("SELECT rowid,source_sha256 FROM search_fts"))return fail(error,"SEARCH_RECONCILE_FAILED");
        while(q.next()) {
            const auto d=q.value(0).toLongLong();if(d>99991231||d<10000101||!dateOk(int(d)))return fail(error,"SEARCH_SCHEMA_INVALID");
            previous[int(d)]=q.value(1).toString();dates.insert(int(d));
        }
        if(q.lastError().isValid())return fail(error,"SEARCH_RECONCILE_FAILED");
    }
    QMap<int,Pending> queued;
    {
        QString err;
        for(const auto& p:pending(&err)){if(!dateOk(p.date))return fail(error,"SEARCH_SCHEMA_INVALID");queued.insert(p.date,p);dates.insert(p.date);}
        if(!err.isEmpty())return fail(error,"SEARCH_RECONCILE_FAILED");
    }
    for(auto i=sha.cbegin();i!=sha.cend();++i)dates.insert(i.key());
    for(int d:dates) {
        if(!sha.contains(d)) {
            if(!deleteFts(mDb,d))return fail(error,"SEARCH_RECONCILE_FAILED");
            QSqlQuery q(mDb);q.prepare("DELETE FROM pending_index_update WHERE date=?");q.addBindValue(d);
            if(!q.exec())return fail(error,"SEARCH_QUEUE_FAILED");
        } else if(sha.value(d)==previous.value(d)) {
            // Stable official bytes already agree with cache: the interrupted
            // write was a no-op or was rolled back. No stale row is exposed.
            QSqlQuery q(mDb);q.prepare("DELETE FROM pending_index_update WHERE date=?");q.addBindValue(d);
            if(!q.exec())return fail(error,"SEARCH_QUEUE_FAILED");
        } else if(!queued.contains(d)||queued.value(d).state=="PREPARED") {
            if(!enqueue(mDb,d,uuid(),"READY","reconcile"))return fail(error,"SEARCH_QUEUE_FAILED");
        }
        // A READY retry for differing bytes is already correctly queued.
        // Preserve its token/error; the owner performs reconcile only with
        // indexing workers drained and reads fresh official bytes for retry.
    }
    return tx.commit()||fail(error,"SEARCH_TRANSACTION_FAILED");
}
bool SearchIndex::finishDay(int date,const QString& token,const QString* body,const QString* sha,QString* error) {
    QString local;
    const bool ok=finishDayTransaction(date,token,body,sha,&local);
    if(error)*error=local;
    if(!ok&&isOpen()&&dateOk(date)&&!token.isEmpty()) {
        // The transaction has rolled back before recording diagnostics.
        // Never record source content, paths, SQL, or another writer's token.
        QSqlQuery q(mDb);
        q.prepare("UPDATE pending_index_update SET last_error=?,updated_at=? WHERE date=? AND change_token=? AND state='READY'");
        q.addBindValue(local);q.addBindValue(now());q.addBindValue(date);q.addBindValue(token);q.exec();
    }
    return ok;
}
bool SearchIndex::finishDayTransaction(int date,const QString& token,const QString* body,const QString* sha,QString* error) {
    reset(error);if(!isOpen()||!dateOk(date)||token.isEmpty()||(body&&(!sha||!hashOk(*sha))))return fail(error,"SEARCH_INVALID_ARGUMENT");
    QString termsMain,termsExpanded;
    if(body) {
        auto &tokenizer=threadTokenizer();
        if(!tokenizer.ready())return fail(error,"SEARCH_TOKENIZER_FAILED");
        QStringList mainParts,expandedParts;
        for(const auto& record:FileManager::parseContent(*body)) {
            const auto terms=tokenizer.tokenize(record.content);
            mainParts.append(terms.mainTerms());expandedParts.append(terms.expandedTerms());
        }
        termsMain=mainParts.join(' ');termsExpanded=expandedParts.join(' ');
    }
    Tx tx(mDb);if(!tx.active)return fail(error,"SEARCH_TRANSACTION_FAILED");
    {
        QSqlQuery q(mDb);q.prepare("SELECT 1 FROM pending_index_update WHERE date=? AND change_token=? AND state='READY'");
        q.addBindValue(date);q.addBindValue(token);
        if(!q.exec())return fail(error,"SEARCH_QUEUE_FAILED");
        if(!q.next())return fail(error,"SEARCH_STALE_TOKEN");
    }
    if(!deleteFts(mDb,date))return fail(error,"SEARCH_WRITE_FAILED");
    if(body) {
        QSqlQuery q(mDb);q.prepare("INSERT INTO search_fts(rowid,body,terms_main,terms_expanded,source_sha256,indexed_at) VALUES(?,?,?,?,?,?)");
        q.addBindValue(date);q.addBindValue(*body);q.addBindValue(termsMain);q.addBindValue(termsExpanded);q.addBindValue(*sha);q.addBindValue(now());
        if(!q.exec())return fail(error,"SEARCH_WRITE_FAILED");
    }
    {
        QSqlQuery q(mDb);q.prepare("DELETE FROM pending_index_update WHERE date=? AND change_token=? AND state='READY'");
        q.addBindValue(date);q.addBindValue(token);
        if(!q.exec()||q.numRowsAffected()!=1)return fail(error,"SEARCH_QUEUE_FAILED");
    }
    return tx.commit()||fail(error,"SEARCH_TRANSACTION_FAILED");
}
bool SearchIndex::updateDay(int d,const QString&t,const QString&b,const QString&s,QString*e){return finishDay(d,t,&b,&s,e);}
bool SearchIndex::removeDay(int d,const QString&t,QString*e){return finishDay(d,t,nullptr,nullptr,e);}
bool SearchIndex::clear(QString*error) {
    reset(error);if(!isOpen())return fail(error,"SEARCH_NOT_OPEN");
    Tx tx(mDb);return (tx.active&&exec(mDb,"DELETE FROM search_fts")&&exec(mDb,"DELETE FROM pending_index_update")&&tx.commit())||fail(error,"SEARCH_CLEAR_FAILED");
}

bool SearchIndex::search(const QString&path,const QString&query,QueryResult*out,QString*error) {
    reset(error);if(!out)return fail(error,"SEARCH_INVALID_ARGUMENT");*out={};
    if(query.size()>512)return fail(error,"SEARCH_INVALID_QUERY");
    if(cancelled())return fail(error,"SEARCH_CANCELLED");
    auto& tokenizer=threadTokenizer();
    if(!tokenizer.ready())return fail(error,"SEARCH_TOKENIZER_FAILED");
    const auto raw=tokenizer.tokenize(query);
    QList<Term> terms;
    for(const auto& t:raw.main) {
        if(t.encoded.isEmpty())continue;
        const bool prefix=t.start+t.length==query.size();
        auto i=std::find_if(terms.begin(),terms.end(),[&](const Term& v){return v.encoded==t.encoded;});
        if(i==terms.end())terms.append({t.encoded,prefix});else i->prefix=i->prefix&&prefix;
    }
    if(terms.isEmpty())return true;
    if(terms.size()>64)return fail(error,"SEARCH_INVALID_QUERY");
    QStringList expressions;
    for(const auto&t:terms)expressions.append("\""+t.encoded+"\""+(t.prefix?"*":""));
    if(cancelled())return fail(error,"SEARCH_CANCELLED");
    SearchIndex index;if(!index.connect(path,true,error))return false;
    if(!exec(index.mDb,"BEGIN"))return fail(error,"SEARCH_QUERY_FAILED");
    struct Candidate {Hit hit;QString body;};
    const auto better=[](const Candidate&a,const Candidate&b) {
        if(a.hit.tier!=b.hit.tier)return a.hit.tier>b.hit.tier;
        if(a.hit.score!=b.hit.score)return a.hit.score>b.hit.score;
        return a.hit.date>b.hit.date;
    };
    std::priority_queue<Candidate,std::vector<Candidate>,decltype(better)> top(better);
    constexpr int limit=30;
    const auto competitive=[&](const Candidate& c){return top.size()<limit||better(c,top.top());};
    const auto retain=[&](Candidate c) {
        if(!competitive(c))return;
        if(top.size()==limit)top.pop();
        top.push(std::move(c));
    };
    const auto phrase=query.trimmed();
    const int required=int(terms.size());
    const bool ambiguousPhrase=std::any_of(phrase.begin(),phrase.end(),[](QChar c){return c.script()==QChar::Script_Han||c.isHighSurrogate();});
    QSet<int> seen;
    bool completeFound=false;
    auto pass=[&](bool partial,bool literal)->bool {
        QSqlQuery q(index.mDb);
        if(literal) {
            q.prepare("SELECT rowid,body,terms_main,terms_expanded,0.0 FROM search_fts WHERE NOT EXISTS(SELECT 1 FROM pending_index_update p WHERE p.date=search_fts.rowid) ORDER BY rowid DESC");
        } else {
            q.prepare("SELECT rowid,body,terms_main,terms_expanded,bm25(search_fts,0.0,1.0,0.4,0.0,0.0) FROM search_fts WHERE search_fts MATCH ? AND NOT EXISTS(SELECT 1 FROM pending_index_update p WHERE p.date=search_fts.rowid) ORDER BY rowid DESC");
            q.addBindValue(expressions.join(partial?" OR ":" AND "));
        }
        if(!q.exec())return fail(error,"SEARCH_QUERY_FAILED");
        while(q.next()) {
            if(cancelled())return fail(error,"SEARCH_CANCELLED");
            Candidate c;c.hit.date=q.value(0).toInt();
            if(seen.contains(c.hit.date))continue;
            c.body=q.value(1).toString();
            const bool mayLiteral=c.body.contains(phrase,Qt::CaseInsensitive);
            if(literal&&!mayLiteral)continue;
            const auto all=storedEvidence(q.value(2).toString(),q.value(3).toString(),terms);
            c.hit.score=all.score - q.value(4).toDouble()*0.000001;
            const bool termsComplete=all.count==required;
            bool exact=false;
            QList<DailyRecord> records;
            bool parsed=false;
            auto parse=[&](){if(!parsed){records=FileManager::parseContent(c.body);parsed=true;}};
            if(mayLiteral) {
                c.hit.tier=4;
                // An exact upper bound already below the top30 cannot enter,
                // but completeFound remains true for complete encoded terms.
                if(!competitive(c)&&completeFound) {seen.insert(c.hit.date);continue;}
                parse();
                for(const auto& record:records){
                    if(cancelled())return fail(error,"SEARCH_CANCELLED");
                    if(literalAt(record.content,phrase)>=0){exact=true;break;}
                }
            }
            if(literal&&!exact)continue;
            if(exact||termsComplete) {
                if(partial&&!completeFound){while(!top.empty())top.pop();}
                completeFound=true;
                c.hit.tier=exact?4:required==1?3:2;
                if(!exact&&required>1) {
                    c.hit.tier=3;
                    if(!competitive(c)){seen.insert(c.hit.date);continue;}
                    parse();
                    c.hit.tier=2;
                    for(const auto& record:records) {
                        if(cancelled())return fail(error,"SEARCH_CANCELLED");
                        if(evidence(tokenizer.tokenize(record.content),terms).count==required){c.hit.tier=3;break;}
                    }
                }
            } else {
                if(completeFound||!partial||all.count<2||all.count*5<required*3)continue;
                c.hit.tier=1;
            }
            seen.insert(c.hit.date);retain(std::move(c));
        }
        return !q.lastError().isValid()||fail(error,"SEARCH_QUERY_FAILED");
    };
    if(!pass(false,false)||(ambiguousPhrase&&!pass(false,true)))return false;
    if(!completeFound&&required>=2) {
        seen.clear();
        if(!pass(true,false))return false;
    }
    if(cancelled())return fail(error,"SEARCH_CANCELLED");
    if(!exec(index.mDb,"COMMIT"))return fail(error,"SEARCH_QUERY_FAILED");
    QList<Candidate> selected;
    while(!top.empty()){selected.append(top.top());top.pop();}
    std::reverse(selected.begin(),selected.end());
    QueryResult result;
    result.partial=!completeFound&&!selected.isEmpty();
    for(auto& c:selected) {
        if(cancelled())return fail(error,"SEARCH_CANCELLED");
        summarize(c.hit,c.body,phrase,terms,tokenizer);
        if(cancelled())return fail(error,"SEARCH_CANCELLED");
        result.hits.append(std::move(c.hit));
    }
    *out=std::move(result);return true;
}
