#pragma once

#include "HttpServer.h"
#include "HttpRequestParser.h"
#include <QObject>
#include <QTimer>
#include <QElapsedTimer>

class QTcpSocket;

// One bounded connection. No blocking socket calls, no worker-thread database
// access. The owner invalidates its generation before aborting all sockets.
class HttpConnection final : public QObject {
public:
    HttpConnection(HttpServer &owner, QTcpSocket *socket, quint64 generation);
    void begin();
    void abort();
    bool active() const { return mActive; }
    static QByteArray responseHeader(const HttpResponse &response, bool http10, bool keepAlive);
private:
    enum class Mode { Header, Body, Sending, Idle, Closing, Closed };
    void beginRequest();
    void scheduleRead();
    void readAvailable();
    bool admitHeaders();
    bool reserveTo(qsizetype size);
    void releaseBody();
    void dispatchComplete();
    void fail(int status);
    void sendResponse(HttpResponse response, bool http10, bool keepAlive, bool headOnly);
    void pumpOutput();
    void outputDrained();
    void finish();

    HttpServer &mOwner;
    QTcpSocket *mSocket;
    quint64 mGeneration;
    HttpRequestParser mParser;
    QTimer mDeadline, mIdle;
    QElapsedTimer mRequestAge;
    QByteArray mInput, mOutHeader, mOutBody;
    qsizetype mHeadOffset = 0, mBodyOffset = 0, mReserved = 0;
    Mode mMode = Mode::Header;
    bool mActive = false, mReading = false, mReadScheduled = false;
    bool mAdvanceParser = false, mKeepAlive = false, mDrainScheduled = false;
};
