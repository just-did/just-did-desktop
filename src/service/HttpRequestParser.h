#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <functional>
#include <memory>
#include <optional>

struct HttpRequest {
    QByteArray method;
    QByteArray target;
    QByteArray path;
    QHash<QByteArray, QByteArray> headers; // lower-case names; trailers are never merged
    QByteArray body;
    std::optional<quint64> contentLength;
    bool chunked = false;
    bool expectContinue = false;
    bool keepAlive = false;
    bool http10 = false;
};

// Transport framing only. llhttp callbacks never invoke business code. A parser
// pauses at headers (admission/100-continue) and at one complete message.
class HttpRequestParser {
public:
    struct Limits {
        qsizetype maxHeaderBytes = 16 * 1024;
        qsizetype maxTargetBytes = 2048;
        qsizetype maxHeaderCount = 64;
    };
    enum class Event { NeedMore, HeadersComplete, MessageComplete, Error };
    struct Result { Event event; qsizetype consumed; int errorStatus = 0; };
    explicit HttpRequestParser(const Limits &limits);
    ~HttpRequestParser();
    HttpRequestParser(const HttpRequestParser &) = delete;
    HttpRequestParser &operator=(const HttpRequestParser &) = delete;

    Result feed(QByteArrayView bytes);
    const HttpRequest &request() const;
    // budget(nextBodySize) is called before growing the body, never after.
    bool allowBody(qsizetype limit, std::function<bool(qsizetype)> budget);
    int errorStatus() const;
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
