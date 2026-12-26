#include "HttpConnection.h"
#include <QTcpSocket>
#include <algorithm>

namespace {
constexpr qint64 ReadWindow = 64 * 1024;
constexpr qint64 WriteWindow = 64 * 1024;
constexpr qint64 ReadSlice = 16 * 1024;
QByteArray reason(int status) {
    switch (status) {
    case 100: return "Continue";
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 417: return "Expectation Failed";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}
bool syncRoute(const HttpRequest &r) {
    return r.method == "POST" && (r.path == "/sync/submit" ||
        r.path == "/sync/fetch" || r.path == "/sync/fetch-index");
}
}

HttpConnection::HttpConnection(HttpServer &owner, QTcpSocket *socket, quint64 generation)
    : QObject(&owner), mOwner(owner), mSocket(socket), mGeneration(generation),
      mParser({owner.mOptions.maxHeaderBytes, owner.mOptions.maxTargetBytes, owner.mOptions.maxHeaderCount})
{
    mSocket->setParent(this);
    mSocket->setReadBufferSize(ReadWindow);
    mDeadline.setSingleShot(true);
    mIdle.setSingleShot(true);
    connect(&mDeadline, &QTimer::timeout, this, [this] {
        if (mMode == Mode::Header || mMode == Mode::Body) fail(408);
        else abort();
    });
    connect(&mIdle, &QTimer::timeout, this, [this] {
        if (mMode == Mode::Body || mMode == Mode::Header) fail(408);
        else abort();
    });
    connect(mSocket, &QTcpSocket::readyRead, this, [this] { readAvailable(); });
    connect(mSocket, &QTcpSocket::bytesWritten, this, [this](qint64 count) {
        if (mMode == Mode::Sending) {
            if (count > 0) mIdle.start(mOwner.mOptions.writeIdleTimeoutMs);
            pumpOutput();
        }
    });
    connect(mSocket, &QTcpSocket::disconnected, this, [this] { finish(); });
    connect(mSocket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError) abort();
    });
}

void HttpConnection::begin() {
    if (!mOwner.isCurrent(mGeneration)) return abort();
    beginRequest();
    scheduleRead();
}

void HttpConnection::beginRequest() {
    mMode = Mode::Header;
    mIdle.stop();
    mRequestAge.start();
    mDeadline.start(std::min(mOwner.mOptions.headerTimeoutMs, mOwner.mOptions.requestTimeoutMs));
}

void HttpConnection::scheduleRead() {
    if (mReadScheduled || mMode == Mode::Closed) return;
    mReadScheduled = true;
    QTimer::singleShot(0, this, [this] { mReadScheduled = false; readAvailable(); });
}

void HttpConnection::readAvailable() {
    if (mMode == Mode::Closed || mMode == Mode::Closing || mMode == Mode::Sending || mReading) return;
    if (!mOwner.isCurrent(mGeneration)) return abort();
    mReading = true;
    struct Reset { bool &b; ~Reset() { b = false; } } reset{mReading};
    // Give the Qt event loop a turn after at most 16 bounded slices. In
    // particular an untrusted LAN sender cannot monopolize the GUI thread.
    for (int i = 0; i < 16; ++i) {
        if (mMode == Mode::Idle) {
            if (mInput.isEmpty() && !mSocket->bytesAvailable()) break;
            beginRequest();
        }
        if (mMode != Mode::Header && mMode != Mode::Body) break;
        if (mInput.isEmpty() && mSocket->bytesAvailable()) mInput = mSocket->read(ReadSlice);
        if (mInput.isEmpty() && !mAdvanceParser) break;
        mAdvanceParser = false;
        const auto result = mParser.feed(QByteArrayView(mInput));
        if (result.consumed) {
            mInput.remove(0, result.consumed);
            if (mMode == Mode::Body) mIdle.start(mOwner.mOptions.bodyIdleTimeoutMs);
        }
        switch (result.event) {
        case HttpRequestParser::Event::Error:
            fail(result.errorStatus ? result.errorStatus : 400);
            return;
        case HttpRequestParser::Event::HeadersComplete:
            if (!admitHeaders()) return;
            continue;
        case HttpRequestParser::Event::MessageComplete:
            dispatchComplete();
            return;
        case HttpRequestParser::Event::NeedMore:
            if (!result.consumed && !mInput.isEmpty()) { fail(400); return; }
            break;
        }
        if (!result.consumed && mInput.isEmpty() && !mSocket->bytesAvailable()) break;
    }
    if ((mMode == Mode::Header || mMode == Mode::Body || mMode == Mode::Idle)
        && (!mInput.isEmpty() || mSocket->bytesAvailable() || mAdvanceParser)) scheduleRead();
}

bool HttpConnection::reserveTo(qsizetype size) {
    if (!mOwner.isCurrent(mGeneration)) return false;
    if (size <= mReserved) return true;
    if (!mOwner.reserveBody(size - mReserved)) return false;
    mReserved = size;
    return true;
}

void HttpConnection::releaseBody() {
    if (mReserved) { mOwner.releaseBody(mReserved); mReserved = 0; }
}

bool HttpConnection::admitHeaders() {
    const auto &r = mParser.request();
    const auto limit = r.method == "POST" && r.path == "/sync/submit"
        ? mOwner.mOptions.maxSubmitBodyBytes : mOwner.mOptions.maxJsonBodyBytes;
    if (!mParser.allowBody(limit, [this](qsizetype next) { return reserveTo(next); })) {
        fail(mParser.errorStatus() ? mParser.errorStatus() : 400);
        return false;
    }
    const auto remaining = mOwner.mOptions.requestTimeoutMs - mRequestAge.elapsed();
    if (remaining <= 0) { fail(408); return false; }
    mActive = syncRoute(r);
    mMode = Mode::Body;
    mDeadline.start(int(remaining));
    mIdle.start(mOwner.mOptions.bodyIdleTimeoutMs);
    if (r.expectContinue && (r.chunked || r.contentLength.value_or(0) > 0)) {
        if (mSocket->write("HTTP/1.1 100 Continue\r\n\r\n") < 0) { abort(); return false; }
    }
    mAdvanceParser = true; // zero-byte resume of llhttp's header pause
    return true;
}

void HttpConnection::dispatchComplete() {
    if (!mOwner.isCurrent(mGeneration)) return abort();
    mDeadline.stop(); mIdle.stop();
    // A local snapshot remains valid even if a Qt signal re-enters stop().
    const HttpRequest request = mParser.request();
    mParser.reset();
    const auto response = mOwner.dispatch(request, this, mGeneration);
    releaseBody();
    if (mMode == Mode::Closed || !mOwner.isCurrent(mGeneration)) return abort();
    sendResponse(response, request.http10, request.keepAlive, request.method == "HEAD");
}

void HttpConnection::fail(int status) {
    if (mMode == Mode::Closed || mMode == Mode::Closing || mMode == Mode::Sending) return;
    mDeadline.stop(); mIdle.stop();
    const bool http10 = mParser.request().http10;
    mParser.reset(); releaseBody();
    mInput.clear();
    mActive = false;
    sendResponse(HttpServer::transportError(status), http10, false, false);
}

QByteArray HttpConnection::responseHeader(const HttpResponse &r, bool http10, bool keepAlive) {
    QByteArray header = http10 ? "HTTP/1.0 " : "HTTP/1.1 ";
    header += QByteArray::number(r.status) + ' ' + reason(r.status) + "\r\n";
    header += "Content-Type: " + r.contentType + "\r\n";
    header += "Content-Length: " + QByteArray::number(r.body.size()) + "\r\n";
    header += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    return header;
}

void HttpConnection::sendResponse(HttpResponse r, bool http10, bool keepAlive, bool headOnly) {
    if (mMode == Mode::Closed || !mOwner.isCurrent(mGeneration)) return abort();
    mMode = Mode::Sending;
    mKeepAlive = keepAlive;
    mDeadline.stop(); mIdle.stop();
    mOutHeader = responseHeader(r, http10, keepAlive);
    mOutBody = headOnly ? QByteArray{} : std::move(r.body);
    mHeadOffset = mBodyOffset = 0;
    mDeadline.start(mOwner.mOptions.requestTimeoutMs);
    mIdle.start(mOwner.mOptions.writeIdleTimeoutMs);
    pumpOutput();
}

void HttpConnection::pumpOutput() {
    if (mMode != Mode::Sending) return;
    if (!mOwner.isCurrent(mGeneration)) return abort();
    // QTcpSocket owns only a bounded copy of pending output. SyncService's
    // existing ZIP QByteArray is shared/moved, not duplicated into the socket.
    while (mSocket->bytesToWrite() < WriteWindow) {
        const QByteArray *source = nullptr;
        qsizetype *offset = nullptr;
        if (mHeadOffset < mOutHeader.size()) { source = &mOutHeader; offset = &mHeadOffset; }
        else if (mBodyOffset < mOutBody.size()) { source = &mOutBody; offset = &mBodyOffset; }
        else break;
        const auto n = std::min<qint64>(source->size() - *offset,
                                       WriteWindow - mSocket->bytesToWrite());
        const auto written = mSocket->write(source->constData() + *offset, n);
        if (written < 0) return abort();
        if (!written) break;
        *offset += qsizetype(written);
    }
    if (!mDrainScheduled && mHeadOffset == mOutHeader.size() &&
        mBodyOffset == mOutBody.size() && !mSocket->bytesToWrite()) {
        mDrainScheduled = true;
        QTimer::singleShot(0, this, [this] { mDrainScheduled = false; outputDrained(); });
    }
}

void HttpConnection::outputDrained() {
    if (mMode != Mode::Sending || mSocket->bytesToWrite()) return;
    mOutBody = QByteArray{}; mOutHeader = QByteArray{};
    mDeadline.stop(); mIdle.stop();
    mOwner.releaseFetch(this);
    mActive = false;
    if (!mKeepAlive) {
        mMode = Mode::Closing;
        mDeadline.start(mOwner.mOptions.writeIdleTimeoutMs);
        mSocket->disconnectFromHost();
        if (mSocket->state() == QAbstractSocket::UnconnectedState) finish();
        return;
    }
    mMode = Mode::Idle;
    mIdle.start(mOwner.mOptions.keepAliveTimeoutMs);
    scheduleRead();
}

void HttpConnection::finish() {
    if (mMode == Mode::Closed) return;
    mMode = Mode::Closed;
    mDeadline.stop(); mIdle.stop();
    mActive = false;
    mParser.reset(); releaseBody();
    mInput = QByteArray{}; mOutBody = QByteArray{}; mOutHeader = QByteArray{};
    mOwner.forget(this);
    deleteLater();
}

void HttpConnection::abort() {
    if (mMode == Mode::Closed) return;
    // Invalidate before abort() can synchronously emit disconnected.
    finish();
    mSocket->abort();
}
