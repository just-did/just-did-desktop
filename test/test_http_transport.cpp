#include "service/HttpServer.h"
#include "service/SyncService.h"

#include "core/DataManager.h"
#include "core/DatabaseManager.h"
#include "core/FileManager.h"
#include "common/Constants.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkProxy>
#include <QTemporaryDir>
#include <QTcpSocket>
#include <QThread>
#include <QUrl>
#include <QDebug>
#include <cstdio>
#include <mz.h>
#include <mz_os.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#expr); return 1; } } while (false)

namespace {
bool spin(const std::function<bool()> &predicate, int ms=5000) {
    QElapsedTimer elapsed; elapsed.start();
    while (!predicate() && elapsed.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(1);
    }
    return predicate();
}

struct Response {
    int status = 0;
    QMap<QByteArray,QByteArray> headers;
    QByteArray body;
    QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
};

class Client {
public:
    Client() { socket.setProxy(QNetworkProxy::NoProxy); }
    bool open(const QUrl &url) {
        const auto signal = QObject::connect(&socket,&QTcpSocket::connected,&socket,[this]{connected=true;});
        socket.connectToHost(url.host(),static_cast<quint16>(url.port()));
        const auto ok=spin([&] {return connected||socket.state()==QAbstractSocket::ConnectedState;});
        QObject::disconnect(signal);return ok;
    }
    bool send(const QByteArray &request, int fragments=0) {
        qsizetype offset=0; quint32 rng=0x1f02ab3c;
        while(offset<request.size()) {
            if (socket.state()!=QAbstractSocket::ConnectedState) return false;
            int n;
            if (fragments==1) n=1;
            else if (fragments>1) {rng=rng*1664525u+1013904223u;n=1+int(rng%quint32(fragments));}
            else n=int(request.size()-offset);
            n=qMin<qsizetype>(n,request.size()-offset);
            const auto sent=socket.write(request.constData()+offset,n);
            if(sent<=0)return false;
            offset+=sent;
            socket.flush();
            if(fragments) QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        }
        return true;
    }
    Response receive(int ms=5000, bool head=false) {
        Response out;
        const auto ready=[&] {
            buffer+=socket.readAll();
            const auto end=buffer.indexOf("\r\n\r\n");
            if(end<0)return false;
            const auto lines=buffer.left(end).split('\n');
            if(lines.isEmpty()) return false;
            const auto first=lines.first().trimmed().split(' ');
            if(first.size()<2||!first[0].startsWith("HTTP/")) return false;
            bool valid=false; const int status=first[1].toInt(&valid);
            if(!valid)return false;
            QMap<QByteArray,QByteArray> headers;
            for(qsizetype i=1;i<lines.size();++i) {
                const auto line=lines[i].trimmed();
                const auto colon=line.indexOf(':');
                if(colon>0)headers.insert(line.left(colon).toLower(),line.mid(colon+1).trimmed());
            }
            const auto rawLength=headers.value("content-length");
            qint64 length=0;
            if(!rawLength.isEmpty()) {
                length=rawLength.toLongLong(&valid);
                if(!valid||length<0||length>32*1024*1024)return false;
            } else if(status>=200&&status!=204&&status!=304) {
                // Transport error may close without an explicit length. Only
                // accept its body once EOF is observed.
                if(socket.state()!=QAbstractSocket::UnconnectedState)return false;
                length=buffer.size()-end-4;
            }
            if(head)length=0;
            if(buffer.size()<end+4+length)return false;
            out={status,headers,buffer.mid(end+4,length)};
            buffer.remove(0,end+4+length);
            return true;
        };
        // Parse only once: spin's predicate can be called twice after success.
        bool done=false;
        spin([&] { if(!done)done=ready();return done;},ms);
        return out;
    }
    bool disconnected(int ms=5000) {
        return spin([&]{return socket.state()==QAbstractSocket::UnconnectedState;},ms);
    }
    QTcpSocket socket;
private:
    QByteArray buffer;
    bool connected=false;
};

QByteArray request(const QByteArray &method,const QByteArray &path,
                   const QByteArray &body={},const QByteArray &extra={},
                   const QByteArray &connection="close", const QByteArray &version="HTTP/1.1") {
    QByteArray r=method+" "+path+" "+version+"\r\nHost: localhost\r\n";
    if(!connection.isEmpty())r+="Connection: "+connection+"\r\n";
    if(method=="POST"||!body.isEmpty())r+="Content-Length: "+QByteArray::number(body.size())+"\r\n";
    return r+extra+"\r\n"+body;
}

QByteArray chunked(const QByteArray &path,const QByteArray &body,const QByteArray &extra={},bool trailer=false) {
    QByteArray out="POST "+path+" HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n"+extra;
    if(trailer)out+="Trailer: X-Trace\r\n";
    out+="\r\n";
    for(qsizetype i=0;i<body.size();) {
        auto n=qMin<qsizetype>(17,body.size()-i);
        out+=QByteArray::number(n,16)+(i==0?";part=first":"")+"\r\n"+body.mid(i,n)+"\r\n";
        i+=n;
    }
    out+="0\r\n";
    if(trailer)out+="X-Trace: complete\r\n";
    return out+"\r\n";
}

Response call(const QUrl &url,const QByteArray &wire,int fragments=0) {
    Client c;
    if(!c.open(url))return {};
    c.send(wire,fragments);
    return c.receive();
}

bool health(const Response &r) {
    const auto obj=r.json();
    return r.status==200&&r.headers.value("content-type").startsWith("application/json")
        &&obj.value("status")=="ok"&&QDateTime::fromString(obj.value("timestamp").toString(),Qt::ISODate).isValid();
}

QByteArray zipFor(const QTemporaryDir &dir,const QString &batch,const QByteArray &content,int day=1) {
    const auto filePath=dir.filePath("upload-"+batch+".zip");
    const auto encodedFile=filePath.toUtf8();
    const auto name=(batch+QString("/staging-202612%1.txt").arg(day,2,10,QChar('0'))).toUtf8();
    void *writer=nullptr; mz_zip_writer_create(&writer);
    if(!writer)return {};
    bool ok=mz_zip_writer_open_file(writer,encodedFile.constData(),0,0)==MZ_OK;
    if(ok) {
        mz_zip_file info={};
        info.version_madeby=MZ_VERSION_MADEBY;
        info.compression_method=MZ_COMPRESS_METHOD_STORE;
        info.flag=MZ_ZIP_FLAG_UTF8;
        info.filename=name.constData();
        info.filename_size=uint16_t(name.size());
        ok=mz_zip_writer_add_buffer(writer,const_cast<char*>(content.constData()),int32_t(content.size()),&info)==MZ_OK;
        ok=mz_zip_writer_close(writer)==MZ_OK&&ok;
    }
    mz_zip_writer_delete(&writer);
    if(!ok)return {};
    QFile file(filePath); return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
}
bool unzipOne(const QByteArray &zip,const QByteArray &expectedName,const QByteArray &expectedBody) {
    if(zip.size()<4||zip.left(2)!="PK")return false;
    void *reader=nullptr; mz_zip_reader_create(&reader);
    if(!reader)return false;
    bool open=mz_zip_reader_open_buffer(reader,reinterpret_cast<uint8_t*>(const_cast<char*>(zip.constData())),
                                       int32_t(zip.size()),0)==MZ_OK;
    bool ok=false;
    if(open&&mz_zip_reader_goto_first_entry(reader)==MZ_OK) {
        mz_zip_file *info=nullptr;
        if(mz_zip_reader_entry_get_info(reader,&info)==MZ_OK&&info
           &&QByteArray(info->filename)==expectedName&&mz_zip_reader_entry_open(reader)==MZ_OK) {
            QByteArray payload;char buffer[4096];qint32 n;
            while((n=mz_zip_reader_entry_read(reader,buffer,sizeof(buffer)))>0) payload.append(buffer,n);
            ok=n==0&&payload==expectedBody&&mz_zip_reader_entry_close(reader)==MZ_OK
                &&mz_zip_reader_goto_next_entry(reader)==MZ_END_OF_LIST;
        }
    }
    if(open)mz_zip_reader_close(reader);mz_zip_reader_delete(&reader);
    return ok;
}

bool sameJson(const Response &wire,const SyncService::FetchResponse &logic) {
    return wire.status==logic.httpStatus&&wire.headers.value("content-type").startsWith("application/json")
        && wire.json()==(logic.httpStatus==200?QJsonDocument::fromJson(logic.body).object():logic.errorJson);
}

bool status(const QUrl &url,const QByteArray &wire,int expected) {
    const auto r=call(url,wire);
    if(r.status!=expected) std::fprintf(stderr,"Expected %d got %d for %.120s\n",expected,r.status,wire.constData());
    return r.status==expected;
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir dir;CHECK(dir.isValid());
    DatabaseManager db;CHECK(db.open(dir.filePath("just_do.db")));
    FileManager files(dir.path());DataManager data(&files,&db);SyncService sync(&data,&db);

    HttpServer server(&sync);
    CHECK(!server.startOnAddress(0,"0.0.0.0"));
    CHECK(!server.startOnAddress(0,"::1"));
    CHECK(server.startOnAddress(0,"127.0.0.1"));
    CHECK(!server.startOnAddress(0,"127.0.0.1"));
    const QUrl url(server.qrCodeUrl());CHECK(url.host()=="127.0.0.1"&&url.port()>0);

    CHECK(health(call(url,request("GET","/health"),1)));
    CHECK(health(call(url,request("GET","/health?test=1"),13)));
    CHECK(health(call(url,request("POST","/health"))));
    CHECK(health(call(url,request("GET","/%68ealth"))));
    CHECK(health(call(url,request("GET","http://localhost/health"))));
    { Client c; CHECK(c.open(url)&&c.send(request("HEAD","/health"))); const auto h=c.receive(5000,true); CHECK(h.status==200&&h.headers.value("content-type").startsWith("application/json")&&h.body.isEmpty()); }
    CHECK(!server.hasActiveSync());
    {
        Client c;CHECK(c.open(url));
        CHECK(c.send(request("GET","/health",{}, {},"keep-alive")+
                     request("GET","/health",{}, {},"keep-alive")+
                     request("GET","/health"),7));
        CHECK(health(c.receive())&&health(c.receive())&&health(c.receive())&&c.disconnected());
    }
    {
        Client c;CHECK(c.open(url));
        CHECK(c.send("GET /health HTTP/1.0\r\nConnection: keep-alive\r\n\r\n"));
        CHECK(health(c.receive()));
        CHECK(c.send("GET /health HTTP/1.0\r\n\r\n"));
        CHECK(health(c.receive())&&c.disconnected());
    }

    const QByteArray b1="raw-binary", b2="chunked-binary", b3="blocked-before-dispatch";
    const QByteArray note1=FileManager::serializeRecords({{"08:10",QString::fromUtf8(u8"第一条同步记录")}}).toUtf8();
    const QByteArray note2=FileManager::serializeRecords({{"09:20",QString::fromUtf8(u8"第二条同步记录")}}).toUtf8();
    const QByteArray zip1=zipFor(dir,QString::fromLatin1(b1),note1);
    const QByteArray zip2=zipFor(dir,QString::fromLatin1(b2),note2);
    const QByteArray zip3=zipFor(dir,QString::fromLatin1(b3),note1,2);
    CHECK(!zip1.isEmpty()&&zip1.contains('\0')&&!zip2.isEmpty()&&!zip3.isEmpty());
    CHECK(unzipOne(zip1,b1+"/staging-20261201.txt",note1));
    auto first=call(url,request("POST","/sync/submit",zip1,"x-bAtCh-iD: "+b1+"\r\nContent-Type: application/zip\r\n"),1);
    if(first.status!=200||first.json().value("code")!=0||first.json().value("message")!=QString::fromUtf8(u8"同步成功")) std::fprintf(stderr,"first upload status=%d json=[%s]\n",first.status,first.body.constData());
    CHECK(first.status==200&&first.json().value("code")==0&&first.json().value("message")==QString::fromUtf8(u8"同步成功"));
    CHECK(first.json().value("updated_index").toArray().size()==1);
    CHECK(files.readDailyFile(2026,12,1).size()==1&&server.hasActiveSync());
    auto replay=call(url,request("POST","/sync/submit","not-even-a-zip","X-Batch-ID: "+b1+"\r\n"));
    CHECK(replay.status==200&&replay.json()==first.json()&&files.readDailyFile(2026,12,1).size()==1);
    auto second=call(url,chunked("/sync/submit",zip2,"X-Batch-ID: "+b2+"\r\n",true),9);
    CHECK(second.status==200&&second.json().value("code")==0&&files.readDailyFile(2026,12,1).size()==2);

    const QJsonObject dates{{"dates",QJsonArray{"20261201"}}};
    const QByteArray json=QJsonDocument(dates).toJson(QJsonDocument::Compact);
    auto index=call(url,request("POST","/sync/fetch-index",json,"Content-Type: application/json\r\n"),5);
    CHECK(sameJson(index,sync.fetchIndex(dates)));
    auto fetch=call(url,chunked("/sync/fetch",json,{},true),3);
    const auto expected=FileManager::serializeRecords(files.readDailyFile(2026,12,1)).toUtf8();
    CHECK(fetch.status==200&&fetch.headers.value("content-type").startsWith("application/zip")
          &&unzipOne(fetch.body,"2026/12/01.txt",expected));
    for(const QByteArray &path:QList<QByteArray>{"/sync/fetch","/sync/fetch-index"}) {
        const bool isFetch=path=="/sync/fetch";
        for(const QJsonObject &query:QList<QJsonObject>{{{"dates",QJsonArray{"20261231"}}},
                 {{"dates",QJsonArray{"bad"}}}, {},{{"dates",QJsonArray{QString("2026-12-01")}}}}) {
            const QByteArray queryBody=QJsonDocument(query).toJson(QJsonDocument::Compact);
            auto actual=call(url,request("POST",path,queryBody));
            CHECK(sameJson(actual,isFetch?sync.fetch(query):sync.fetchIndex(query)));
        }
        const auto bad=call(url,request("POST",path,"[]"));
        CHECK(bad.status==400&&bad.json().value("code")==-3
              &&bad.json().value("message")==QString::fromUtf8(u8"请求体不是有效 JSON"));
    }
    auto missing=call(url,request("POST","/sync/submit",zip3));
    CHECK(missing.status==400&&missing.json().value("code")==-3
          &&missing.json().value("message")==QString::fromUtf8(u8"缺少 X-Batch-ID Header"));
    for(const QByteArray &badBatch:QList<QByteArray>{"bad/id","bad_id"}) {
        const auto bad=call(url,request("POST","/sync/submit",zip3,"X-Batch-ID: "+badBatch+"\r\n"));
        const auto expectedBad=sync.submit(zip3,QString::fromLatin1(badBatch));
        CHECK(bad.status==400&&bad.json()==expectedBad);
    }
    auto badZip=call(url,request("POST","/sync/submit","not-a-zip","X-Batch-ID: "+b3+"\r\n"));
    CHECK(badZip.status==400&&badZip.json()==sync.submit("not-a-zip",QString::fromLatin1(b3)));
    data.writeGate().restore(true);
    auto locked=call(url,request("POST","/sync/submit",zip3,"X-Batch-ID: "+b3+"\r\n"));
    CHECK(locked.status==409&&locked.json().value("code")==-6&&locked.json().value("reason")=="MIGRATION_IN_PROGRESS"
          &&locked.json()==sync.submit(zip3,QString::fromLatin1(b3)));
    data.writeGate().restore(false);
    CHECK(db.getBatchStatus(QString::fromLatin1(b3)).isEmpty()&&!files.existsDailyFile(2026,12,2));

    const QByteArray huge=zipFor(dir,"too-big",QByteArray(Constants::MAX_BATCH_UNZIPPED_SIZE+1,'x'));
    CHECK(!huge.isEmpty());
    auto big=call(url,request("POST","/sync/submit",huge,"X-Batch-ID: too-big\r\n"));
    CHECK(big.status==400&&big.json().value("code")==-2);

    // Valid 100 Continue is interim only. The business route must wait for all bytes.
    {
        Client c;CHECK(c.open(url));
        const QByteArray header="POST /sync/fetch-index HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nExpect: 100-continue\r\nContent-Length: "+
            QByteArray::number(json.size())+"\r\n\r\n";
        CHECK(c.send(header,1)&&c.receive().status==100);
        CHECK(c.send(json,1)&&sameJson(c.receive(),sync.fetchIndex(dates))&&c.disconnected());
    }

    { const auto r=call(url,request("GET","/unknown")); CHECK(r.status==404&&r.body.isEmpty()&&r.headers.value("content-type")=="application/x-empty"); }
    for(const QByteArray &path:QList<QByteArray>{"/sync/submit","/sync/fetch","/sync/fetch-index"})
        { const auto r=call(url,request("GET",path)); CHECK(r.status==405&&r.body.isEmpty()&&r.headers.value("content-type")=="application/x-empty"); }

    // Strict framing: reject every ambiguous/malformed message before route dispatch,
    // including a pipelined valid request behind an ambiguous framing attempt.
    const QList<QByteArray> malformed{
        "GET /health HTTP/1.1\r\n\r\n",
        "GET /health HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n",
        "GET /health HTTP/1.1\r\nHost:\r\n\r\n",
        "GET http://different.example/health HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "GET /health#fragment HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "GET /health HTTP/1.1\r\nHost: localhost\r\nBad Header: x\r\n\r\n",
        "GET /health HTTP/1.1\r\nHost: localhost\r\n folded: x\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nContent-Length: 1\r\n\r\nX",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\n\r\n",
        "POST /sync/submit HTTP/1.1\r\nHost: localhost\r\nX-Batch-ID: a\r\nx-batch-id: a\r\nContent-Length: 0\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\nG\r\na\r\n0\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 0\r\n\r\n",
        "POST /sync/submit HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nX-Batch-ID: a\r\n\r\n0\r\nX-Batch-ID: b\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: -1\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 18446744073709551616\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0, 0\r\n\r\n",
        "POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "GET /health HTTP/1.1\r\nHost: local host\r\n\r\n",
        "GET * HTTP/1.1\r\nHost: localhost\r\n\r\n",
    };
    for(const auto &wire:malformed) CHECK(status(url,wire,400));
    {
        Client c;CHECK(c.open(url));
        CHECK(c.send(malformed[9]+request("GET","/health")));
        CHECK(c.receive().status==400&&c.disconnected());
        CHECK(c.receive(100).status==0);
    }
    CHECK(status(url,"POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nExpect: nope\r\n\r\n",417));

    // A truncated upload must never create the batch or mutate diary records.
    {
        Client c;CHECK(c.open(url));
        const auto wire=request("POST","/sync/submit",zip3,"X-Batch-ID: "+b3+"\r\n");
        CHECK(c.send(wire.left(wire.size()-10)));
        c.socket.disconnectFromHost();CHECK(c.disconnected());
        CHECK(db.getBatchStatus(QString::fromLatin1(b3)).isEmpty()&&!files.existsDailyFile(2026,12,2));
    }
    // Stop/restart discards old partial requests, clears activity and binds only
    // the newly selected IPv4 interface, not every interface.
    {
        Client stale;CHECK(stale.open(url));
        const auto wire=request("POST","/sync/submit",zip3,"X-Batch-ID: "+b3+"\r\n");
        CHECK(stale.send(wire.left(wire.size()-5)));
        server.stop();
        CHECK(server.qrCodeUrl().isEmpty()&&!server.hasActiveSync()&&stale.disconnected());
        CHECK(server.startOnAddress(url.port(),"127.0.0.2"));
        const QUrl moved(server.qrCodeUrl()); CHECK(moved.host()=="127.0.0.2");
        CHECK(health(call(moved,request("GET","/health"))));
        CHECK(db.getBatchStatus(QString::fromLatin1(b3)).isEmpty()&&!files.existsDailyFile(2026,12,2));
        server.stop();
    }

    // A fresh generation can pipeline a binary submit followed immediately
    // by a dependent JSON index request, preserving response and commit order.
    CHECK(server.startOnAddress(0,"127.0.0.1"));
    {
        const QUrl fresh(server.qrCodeUrl());
        Client c;CHECK(c.open(fresh));
        const QJsonObject nextDate{{"dates",QJsonArray{"20261202"}}};
        const auto nextJson=QJsonDocument(nextDate).toJson(QJsonDocument::Compact);
        CHECK(c.send(request("POST","/sync/submit",zip3,"X-Batch-ID: "+b3+"\r\n","keep-alive")
                     +request("POST","/sync/fetch-index",nextJson),11));
        const auto submitted=c.receive();
        CHECK(submitted.status==200&&submitted.json().value("code")==0);
        CHECK(sameJson(c.receive(),sync.fetchIndex(nextDate))&&c.disconnected());
        CHECK(files.readDailyFile(2026,12,2).size()==1);
    }
    server.stop();

    // Small limits make real socket resource/deadline checks inexpensive.
    HttpServer::Options options;
    options.maxConnections=2;options.maxHeaderBytes=256;options.maxTargetBytes=32;options.maxHeaderCount=6;
    options.maxJsonBodyBytes=32;options.maxSubmitBodyBytes=64;options.maxAggregateBodyBytes=80;
    options.headerTimeoutMs=400;options.bodyIdleTimeoutMs=400;options.requestTimeoutMs=900;
    options.keepAliveTimeoutMs=400;options.writeIdleTimeoutMs=400;
    HttpServer bounded(&sync,options);
    CHECK(bounded.startOnAddress(0,"127.0.0.1"));
    const QUrl limited(bounded.qrCodeUrl());
    CHECK(status(limited,"GET /"+QByteArray(40,'a')+" HTTP/1.1\r\nHost: localhost\r\n\r\n",414));
    CHECK(status(limited,"GET /health HTTP/1.1\r\nHost: localhost\r\nX-Large: "+QByteArray(300,'x')+"\r\n\r\n",431));
    CHECK(status(limited,"GET /health HTTP/1.1\r\nHost: localhost\r\nA:1\r\nB:1\r\nC:1\r\nD:1\r\nE:1\r\nF:1\r\n\r\n",431));
    CHECK(status(limited,"POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 33\r\nExpect: 100-continue\r\n\r\n",413));
    CHECK(status(limited,chunked("/sync/fetch",QByteArray(33,'x')),413));
    {
        Client c;CHECK(c.open(limited)&&c.send("GET /hea"));
        CHECK(c.receive(3000).status==408&&c.disconnected());
    }
    {
        Client c;CHECK(c.open(limited)&&c.send("POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 10\r\n\r\nx"));
        CHECK(c.receive(3000).status==408&&c.disconnected());
    }
    {
        Client c;CHECK(c.open(limited)&&c.send(request("GET","/health",{},{},"keep-alive")));
        CHECK(health(c.receive())&&c.disconnected(3000));
    }
    {
        Client a,b,c;CHECK(a.open(limited)&&b.open(limited));
        CHECK(a.send("GET /")&&b.send("GET /")&&c.open(limited));
        CHECK(c.receive(3000).status==503);
        a.socket.abort();b.socket.abort();
        CHECK(spin([&]{return a.socket.state()==QAbstractSocket::UnconnectedState
                               &&b.socket.state()==QAbstractSocket::UnconnectedState;}));
    }
    // A client that dribbles bytes below the body idle deadline must still
    // hit the absolute request deadline rather than starve a connection slot.
    {
        Client c;CHECK(c.open(limited));
        CHECK(c.send("POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nContent-Length: 20\r\n\r\n"));
        QElapsedTimer deadline;deadline.start();
        while(deadline.elapsed()<1300&&c.socket.state()==QAbstractSocket::ConnectedState) {
            c.send("x");
            QElapsedTimer gap;gap.start();
            while(gap.elapsed()<180&&c.socket.state()==QAbstractSocket::ConnectedState) {
                QCoreApplication::processEvents();QThread::msleep(2);
            }
        }
        CHECK(c.receive(3000).status==408&&c.disconnected());
    }
    // Aggregate cap is reserved before receiving known-length bodies;
    // aborting a partial body must release its reservation.
    {
        Client a,b;CHECK(a.open(limited));
        CHECK(a.send("POST /sync/submit HTTP/1.1\r\nHost: localhost\r\nX-Batch-ID: reserve-a\r\nContent-Length: 64\r\n\r\n"));
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        CHECK(b.open(limited)&&b.send("POST /sync/submit HTTP/1.1\r\nHost: localhost\r\nX-Batch-ID: reserve-b\r\nContent-Length: 64\r\n\r\n"));
        CHECK(b.receive(3000).status==503);
        a.socket.abort();
        for(int i=0;i<10;++i){QCoreApplication::processEvents();QThread::msleep(5);}
        CHECK(health(call(limited,request("GET","/health"))));
    }
    // A chunked body also draws from the aggregate cap, even though its
    // total length is not announced in the headers.
    {
        Client a,b;CHECK(a.open(limited));
        CHECK(a.send("POST /sync/submit HTTP/1.1\r\nHost: localhost\r\nX-Batch-ID: reserve-a\r\nContent-Length: 64\r\n\r\n"));
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        CHECK(b.open(limited));
        CHECK(b.send("POST /sync/fetch HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n11\r\n"+QByteArray(17,'x')+"\r\n"));
        CHECK(b.receive(3000).status==503);
        a.socket.abort();
        for(int i=0;i<10;++i){QCoreApplication::processEvents();QThread::msleep(5);}
        CHECK(health(call(limited,request("GET","/health"))));
    }
    bounded.stop();
    CHECK(db.getBatchStatus("reserve-a").isEmpty()&&db.getBatchStatus("reserve-b").isEmpty());
    qInfo()<<"HTTP transport and legacy business contract: passed";
    return 0;
}
