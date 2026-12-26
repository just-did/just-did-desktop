#include "HttpRequestParser.h"
#include <llhttp.h>
#include <QUrl>
#include <algorithm>
#include <limits>

namespace {
bool validHeaderValue(const QByteArray &value) {
    for (unsigned char c : value)
        if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
    return true;
}
bool singleton(const QByteArray &name) {
    return name == "host" || name == "content-length" || name == "transfer-encoding"
        || name == "x-batch-id" || name == "expect" || name == "upgrade";
}
bool forbiddenTrailer(const QByteArray &name) {
    return singleton(name) || name == "connection" || name == "trailer";
}
bool tokenPresent(const QByteArray &value, const QByteArray &token) {
    for (const auto &part : value.toLower().split(','))
        if (part.trimmed() == token) return true;
    return false;
}
bool validHost(const QByteArray &host) {
    if (host.isEmpty()) return false;
    for (unsigned char c : host)
        if (c <= 0x20 || c >= 0x7f || QByteArray("/\\@#?,").contains(char(c))) return false;
    const QUrl url = QUrl::fromEncoded("http://" + host, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() && url.path().isEmpty()
        && !url.hasQuery() && !url.hasFragment();
}
bool addBounded(qsizetype &counter, qsizetype add, qsizetype limit) {
    if (add < 0 || counter > limit || add > limit - counter) return false;
    counter += add;
    return true;
}
}

struct HttpRequestParser::Impl {
    Limits limits;
    llhttp_settings_t settings {};
    llhttp_t parser {};
    HttpRequest req;
    QByteArray field, value;
    qsizetype headerWire = 0, headerText = 0, headerCount = 0, trailerBytes = 0;
    qsizetype chunkWire = 0, bodyLimit = 0;
    bool headersParsed = false;
    char previous = 0;
    Event event = Event::NeedMore;
    int error = 0;
    std::function<bool(qsizetype)> reserve;

    explicit Impl(const Limits &l) : limits(l) {
        llhttp_settings_init(&settings);
        settings.on_url = [](llhttp_t *p, const char *at, size_t len) {
            auto &m = self(p);
            if (len > size_t(m.limits.maxTargetBytes - m.req.target.size()))
                return m.fail(414);
            m.req.target.append(at, qsizetype(len));
            return 0;
        };
        settings.on_header_field = [](llhttp_t *p, const char *at, size_t len) {
            auto &m = self(p);
            if (!m.addHeaderText(len)) return m.fail(431);
            m.field.append(at, qsizetype(len));
            return 0;
        };
        settings.on_header_value = [](llhttp_t *p, const char *at, size_t len) {
            auto &m = self(p);
            if (!m.addHeaderText(len)) return m.fail(431);
            m.value.append(at, qsizetype(len));
            return 0;
        };
        settings.on_header_value_complete = [](llhttp_t *p) {
            auto &m = self(p);
            if (++m.headerCount > m.limits.maxHeaderCount || !m.addHeaderText(4))
                return m.fail(431);
            const QByteArray name = m.field.toLower();
            const bool validValue = validHeaderValue(m.value);
            const QByteArray value = m.value.trimmed();
            m.field.clear();
            m.value.clear();
            if (name.isEmpty() || !validValue) return m.fail(400);
            if (m.headersParsed) {
                // Trailers never replace the original request's framing or ID.
                if (forbiddenTrailer(name)) return m.fail(400);
                return 0;
            }
            auto it = m.req.headers.find(name);
            if (it != m.req.headers.end()) {
                if (singleton(name)) return m.fail(400);
                it.value().append(", ").append(value);
            } else {
                m.req.headers.insert(name, value);
            }
            return 0;
        };
        settings.on_headers_complete = [](llhttp_t *p) {
            auto &m = self(p);
            const auto major = llhttp_get_http_major(p);
            const auto minor = llhttp_get_http_minor(p);
            if (major != 1 || minor > 1) return m.fail(400);
            m.req.http10 = minor == 0;
            m.req.method = llhttp_method_name(static_cast<llhttp_method_t>(llhttp_get_method(p)));
            if (m.req.target.isEmpty() || m.req.target.startsWith("//") ||
                m.req.target.contains('#') || m.req.target.contains('\\') ||
                m.req.target.contains('\0')) return m.fail(400);
            const QUrl url = QUrl::fromEncoded(m.req.target, QUrl::StrictMode);
            if (!url.isValid() || url.hasFragment()) return m.fail(400);
            const bool origin = m.req.target.startsWith('/') && url.scheme().isEmpty()
                && url.host().isEmpty();
            // The old QHttpServer accepts HTTP absolute-form request targets
            // as well. This remains a local router, never a forward proxy.
            const bool absolute = url.scheme().compare("http", Qt::CaseInsensitive) == 0
                && !url.host().isEmpty() && !url.authority().contains('@');
            if (!origin && !absolute) return m.fail(400);
            m.req.path = url.path().toUtf8();
            if (m.req.path.isEmpty()) m.req.path = "/";
            if (m.req.path.contains('\0') || m.req.path.contains('\r') || m.req.path.contains('\n'))
                return m.fail(400);
            const auto &h = m.req.headers;
            if ((!m.req.http10 || h.contains("host")) && !validHost(h.value("host")))
                return m.fail(400);
            if (absolute && h.contains("host")) {
                const QUrl authority = QUrl::fromEncoded("http://" + h.value("host"), QUrl::StrictMode);
                if (authority.host().compare(url.host(), Qt::CaseInsensitive) != 0 ||
                    authority.port(80) != url.port(80)) return m.fail(400);
            }
            if (m.req.method == "CONNECT" || h.contains("upgrade") ||
                tokenPresent(h.value("connection"), "upgrade") || llhttp_get_upgrade(p))
                return m.fail(400);
            if (h.contains("content-length")) {
                const auto v = h.value("content-length");
                if (v.isEmpty()) return m.fail(400);
                for (unsigned char c : v) if (c < '0' || c > '9') return m.fail(400);
                bool ok = false;
                const auto len = v.toULongLong(&ok, 10);
                if (!ok) return m.fail(400);
                m.req.contentLength = len;
            }
            if (h.contains("transfer-encoding")) {
                if (m.req.contentLength || m.req.http10 ||
                    h.value("transfer-encoding").toLower() != "chunked") return m.fail(400);
                m.req.chunked = true;
            }
            if (h.contains("trailer")) {
                if (!m.req.chunked) return m.fail(400);
                for (const auto &v : h.value("trailer").toLower().split(',')) {
                    const auto name = v.trimmed();
                    if (name.isEmpty() || forbiddenTrailer(name)) return m.fail(400);
                }
            }
            if (h.contains("expect")) {
                if (m.req.http10 || h.value("expect").toLower() != "100-continue")
                    return m.fail(417);
                m.req.expectContinue = true;
            }
            m.headersParsed = true;
            m.event = Event::HeadersComplete;
            return int(HPE_PAUSED);
        };
        settings.on_chunk_header = [](llhttp_t *p) {
            auto &m = self(p);
            if (p->content_length > quint64(m.bodyLimit - m.req.body.size()))
                return m.fail(413);
            return 0;
        };
        settings.on_body = [](llhttp_t *p, const char *at, size_t len) {
            auto &m = self(p);
            if (len > size_t(m.bodyLimit - m.req.body.size())) return m.fail(413);
            const qsizetype next = m.req.body.size() + qsizetype(len);
            if (m.reserve && !m.reserve(next)) return m.fail(503);
            m.req.body.append(at, qsizetype(len));
            return 0;
        };
        settings.on_message_complete = [](llhttp_t *p) {
            auto &m = self(p);
            m.req.keepAlive = llhttp_should_keep_alive(p) != 0;
            m.event = Event::MessageComplete;
            return int(HPE_PAUSED);
        };
        reset();
    }

    static Impl &self(llhttp_t *p) { return *static_cast<Impl *>(p->data); }
    int fail(int status) {
        error = status;
        event = Event::Error;
        return -1;
    }
    bool addHeaderText(size_t len) {
        if (len > size_t(std::numeric_limits<qsizetype>::max())) return false;
        const auto n = qsizetype(len);
        if (headersParsed) return addBounded(trailerBytes, n, limits.maxHeaderBytes - headerWire);
        return addBounded(headerText, n, limits.maxHeaderBytes);
    }
    void reset() {
        req = HttpRequest{};
        field.clear(); value.clear(); reserve = {};
        headerWire = 0; headerText = 0; headerCount = 0; trailerBytes = 0;
        chunkWire = 0; bodyLimit = 0; headersParsed = false; previous = 0;
        error = 0; event = Event::NeedMore;
        llhttp_init(&parser, HTTP_REQUEST, &settings);
        parser.data = this;
    }
};

HttpRequestParser::HttpRequestParser(const Limits &limits) : d(std::make_unique<Impl>(limits)) {}
HttpRequestParser::~HttpRequestParser() = default;
const HttpRequest &HttpRequestParser::request() const { return d->req; }
int HttpRequestParser::errorStatus() const { return d->error; }
void HttpRequestParser::reset() { d->reset(); }

bool HttpRequestParser::allowBody(qsizetype limit, std::function<bool(qsizetype)> budget) {
    if (d->event != Event::HeadersComplete || limit < 0) return false;
    if (d->req.contentLength && *d->req.contentLength > quint64(limit)) {
        d->fail(413);
        return false;
    }
    d->bodyLimit = limit;
    d->reserve = std::move(budget);
    if (d->req.contentLength) {
        const auto len = qsizetype(*d->req.contentLength);
        if (d->reserve && !d->reserve(len)) {
            d->fail(503);
            return false;
        }
        d->req.body.reserve(len);
    }
    d->event = Event::NeedMore;
    llhttp_resume(&d->parser);
    return true;
}

HttpRequestParser::Result HttpRequestParser::feed(QByteArrayView bytes) {
    auto &m = *d;
    if (m.event != Event::NeedMore) return {m.event, 0, m.error};
    // Bound actual wire bytes, not only normalized field values (extra OWS,
    // request-line bytes and chunk extensions cannot bypass limits).
    const bool headers = !m.headersParsed;
    const auto wireLimit = m.bodyLimit + std::max<qsizetype>(64 * 1024, 2 * m.bodyLimit);
    const auto remaining = headers ? m.limits.maxHeaderBytes - m.headerWire
                                   : wireLimit - m.chunkWire;
    if (remaining < 0 || (remaining == 0 && !bytes.empty())) {
        m.fail(headers ? 431 : 413);
        return {Event::Error, 0, m.error};
    }
    const qsizetype size = std::min(bytes.size(), remaining);
    // A zero-length execute is needed to advance zero-body messages after
    // pausing at on_headers_complete.
    const char blank = 0;
    const char *data = size ? bytes.data() : &blank;
    const auto rc = llhttp_execute(&m.parser, data, size_t(size));
    qsizetype consumed = size;
    if (rc != HPE_OK) {
        const auto *end = llhttp_get_error_pos(&m.parser);
        consumed = end && end >= data && end <= data + size ? end - data : 0;
    }
    if (headers) {
        m.headerWire += consumed;
        // llhttp validates most syntax; explicitly refuse obsolete line folding
        // and bare line feeds in the request head.
        for (qsizetype i = 0; i < consumed; ++i) {
            const char c = data[i];
            if ((m.previous == '\n' && (c == ' ' || c == '\t')) ||
                (c == '\n' && m.previous != '\r') ||
                (m.previous == '\r' && c != '\n')) {
                m.fail(400);
                break;
            }
            m.previous = c;
        }
    } else {
        m.chunkWire += consumed;
    }
    if (m.error) return {Event::Error, consumed, m.error};
    if (rc == HPE_PAUSED && (m.event == Event::HeadersComplete || m.event == Event::MessageComplete))
        return {m.event, consumed, 0};
    if (rc != HPE_OK) {
        m.fail(400);
        return {Event::Error, consumed, m.error};
    }
    if (consumed == remaining && size > 0) {
        m.fail(headers ? 431 : 413);
        return {Event::Error, consumed, m.error};
    }
    return {Event::NeedMore, consumed, 0};
}
