#include "MigrationHttpServer.h"

#include <QCryptographicHash>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ncrypt.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <cstring>
#endif
#include <QHash>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslServer>
#include <QSslSocket>
#include <QTimer>

#include <memory>
#include <optional>
#include <utility>

namespace {
using Server = MigrationHttpServer;
constexpr qint64 MaxHeaders = 16 * 1024;
constexpr qint64 MaxPart = 8 * 1024 * 1024;
constexpr qint64 MaxManifest = 2 * 1024 * 1024;
constexpr qint64 MaxCommand = 4096;
constexpr int MaxConnections = 6;
constexpr int TransferTimeoutMs = 120000;

struct Matched {
    Server::Route route;
    Server::Role role;
    const char *method;
    qint64 limit;
};

std::optional<Matched> matchRoute(const QList<QByteArray> &fields)
{
    if (fields.size() < 6 || fields.at(0) != "" || fields.at(1) != "migration"
        || fields.at(2) != "v1")
        return std::nullopt;
    using R = Server::Route;
    using Role = Server::Role;
    const bool oneSuffix = fields.size() == 6;
    const bool twoSuffixes = fields.size() == 7;
    const auto suffix = fields.at(5);
    if (fields.at(3) == "exports") {
        if (oneSuffix && suffix == "manifest") return Matched{R::ExportManifest, Role::Export, "GET", 0};
        if (twoSuffixes && suffix == "parts") return Matched{R::ExportPart, Role::Export, "GET", 0};
        if (oneSuffix && suffix == "receipt") return Matched{R::ExportReceipt, Role::Export, "POST", MaxCommand};
    }
    if (fields.at(3) == "imports") {
        if (oneSuffix && suffix == "manifest") return Matched{R::ImportManifest, Role::Import, "PUT", MaxManifest};
        if (oneSuffix && suffix == "status") return Matched{R::ImportStatus, Role::Import, "GET", 0};
        if (twoSuffixes && suffix == "parts") return Matched{R::ImportPart, Role::Import, "PUT", MaxPart};
        if (oneSuffix && suffix == "finish") return Matched{R::ImportFinish, Role::Import, "POST", MaxCommand};
    }
    return std::nullopt;
}

bool isTaskId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral(
        "\\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\z"));
    return pattern.match(id).hasMatch();
}

bool isHeaderName(const QByteArray &name)
{
    if (name.isEmpty())
        return false;
    for (unsigned char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || QByteArrayLiteral("!#$%&'*+-.^`_|~").contains(char(c))))
            return false;
    }
    return true;
}

bool isHeaderValue(const QByteArray &value)
{
    for (unsigned char c : value) {
        if ((c < 32 && c != '\t') || c == 127)
            return false;
    }
    return true;
}

bool isSha256(const QByteArray &value)
{
    if (value.size() != 64)
        return false;
    for (const auto c : value)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

bool secureEquals(const QByteArray &a, const QByteArray &b)
{
    if (a.size() != b.size())
        return false;
    volatile unsigned char delta = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        delta = static_cast<unsigned char>(delta | (a.at(i) ^ b.at(i)));
    return delta == 0;
}

std::optional<qint64> decimal(const QByteArray &text)
{
    if (text.isEmpty() || text.size() > 15 || (text.size() > 1 && text.at(0) == '0'))
        return std::nullopt;
    for (auto c : text)
        if (c < '0' || c > '9')
            return std::nullopt;
    bool ok = false;
    const auto amount = text.toLongLong(&ok);
    return ok ? std::optional<qint64>(amount) : std::nullopt;
}

const char *reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 417: return "Expectation Failed";
    case 422: return "Unprocessable Content";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 507: return "Insufficient Storage";
    default: return "Unknown";
    }
}

const char *messageFor(const QByteArray &code)
{
    if (code == "PAIRING_EXPIRED") return "Pairing token invalid or expired.";
    if (code == "ROLE_MISMATCH") return "Token is not authorized for this task or route.";
    if (code == "PART_HASH_MISMATCH") return "Part checksum does not match.";
    if (code == "MANIFEST_CONFLICT") return "Manifest checksum or identity conflicts.";
    if (code == "TASK_NOT_FOUND") return "Migration task not found.";
    if (code == "PART_NOT_FOUND") return "Migration part not found.";
    if (code == "MISSING_PARTS") return "Some parts have not been verified.";
    if (code == "INVALID_LENGTH") return "Content length is missing or invalid.";
    if (code == "PACKAGE_TOO_LARGE") return "Request exceeds the allowed size.";
    if (code == "INVALID_MANIFEST") return "Manifest is missing or invalid.";
    if (code == "INSUFFICIENT_STORAGE") return "Not enough disk space.";
    if (code == "TEMPORARILY_UNAVAILABLE") return "Migration endpoint is temporarily unavailable.";
    return "Migration request rejected.";
}

struct Connection {
    QByteArray head;
    Server::Request request{};
    qint64 wanted = -1;
    bool replied = false;
};

bool parseHeaders(const QByteArray &block, QList<QByteArray> &target,
                  QByteArray &method, QHash<QByteArray, QByteArray> &fields)
{
    QList<QByteArray> lines = block.split('\n');
    if (lines.isEmpty() || lines.size() > 65)
        return false;
    for (qsizetype i = 0; i + 1 < lines.size(); ++i) {
        if (!lines[i].endsWith('\r'))
            return false;
        lines[i].chop(1);
    }
    const auto start = lines.takeFirst().split(' ');
    if (start.size() != 3 || start.at(2) != "HTTP/1.1" || !start.at(1).startsWith('/'))
        return false;
    method = start.at(0);
    target = start.at(1).split('/');
    for (const auto &line : lines) {
        const auto colon = line.indexOf(':');
        if (colon < 1)
            return false;
        const auto rawName = line.left(colon);
        const auto rawValue = line.mid(colon + 1);
        const auto name = rawName.toLower();
        if (!isHeaderName(rawName) || !isHeaderValue(rawValue) || fields.contains(name))
            return false;
        fields.insert(name, rawValue.trimmed());
    }
    return !fields.value("host").isEmpty() && !fields.contains("transfer-encoding")
        && !fields.contains("content-encoding");
}

void writeResponse(QSslSocket *socket, Server::Response response, const QByteArray &allow = {})
{
    if (response.body.size() > MaxPart || !isHeaderValue(response.contentType)
        || (!response.manifestHash.isEmpty() && !isSha256(response.manifestHash))
        || (!response.partHash.isEmpty() && !isSha256(response.partHash)))
        response = Server::error(500, "INTERNAL_ERROR");
    QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status) + ' ' + reason(response.status);
    head += "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: " + response.contentType;
    head += "\r\nContent-Length: " + QByteArray::number(response.body.size());
    if (response.status == 401)
        head += "\r\nWWW-Authenticate: Bearer";
    if (!allow.isEmpty())
        head += "\r\nAllow: " + allow;
    if (!response.manifestHash.isEmpty())
        head += "\r\nX-Manifest-Sha256: " + response.manifestHash;
    if (!response.partHash.isEmpty())
        head += "\r\nX-Part-Sha256: " + response.partHash;
    head += "\r\n\r\n";
    socket->write(head);
    socket->write(response.body);
    socket->disconnectFromHost();
}
} // namespace

MigrationHttpServer::MigrationHttpServer(QObject *parent) : QObject(parent) {}
MigrationHttpServer::~MigrationHttpServer() { stop(); }

bool MigrationHttpServer::start(const QSslConfiguration &configuration, const QHostAddress &address,
                                quint16 requestedPort, Role role, const QString &taskId,
                                const QByteArray &token, const QDateTime &expires, Handler handler,
                                QString *error)
{
    stop();
    bool tokenOk = token.size() >= 24 && token.size() <= 128;
    for (auto c : token) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
              || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            tokenOk = false;
            break;
        }
    }
    if (address.isNull() || address.protocol() != QAbstractSocket::IPv4Protocol
        || !isTaskId(taskId) || !tokenOk || !expires.isValid()
        || expires <= QDateTime::currentDateTimeUtc() || !handler
        || !QSslSocket::supportsSsl() || configuration.localCertificate().isNull()
        || configuration.privateKey().isNull()) {
        if (error) *error = QStringLiteral("Invalid migration pairing or unavailable TLS configuration");
        return false;
    }

    auto *server = new QSslServer(this);
    QSslConfiguration hardened = configuration;
    hardened.setProtocol(QSsl::TlsV1_2OrLater);
    hardened.setPeerVerifyMode(QSslSocket::VerifyNone); // Server authenticates the phone via pairing token.
    hardened.setAllowedNextProtocols({});
    server->setSslConfiguration(hardened);
    server->setHandshakeTimeout(10000);
    server->setListenBacklogSize(MaxConnections);
    server->setMaxPendingConnections(MaxConnections);
    m_server = server;
    m_role = role;
    m_taskId = taskId;
    m_token = token;
    m_expires = expires;
    m_handler = std::move(handler);

    connect(server, &QSslServer::startedEncryptionHandshake, this, [server](QSslSocket *socket) {
        if (server->findChildren<QSslSocket *>(Qt::FindDirectChildrenOnly).size() > MaxConnections) {
            // Queue the abort; QSslServer is still wiring up the handshake in this signal.
            QTimer::singleShot(0, socket, [socket] { socket->abort(); socket->deleteLater(); });
        }
    });
    connect(server, &QTcpServer::pendingConnectionAvailable, this, [this, server] {
        while (server == m_server && server->hasPendingConnections()) {
            if (auto *socket = qobject_cast<QSslSocket *>(server->nextPendingConnection()))
                accept(socket);
        }
    });

    if (!server->listen(address, requestedPort)) {
        if (error) *error = server->errorString();
        stop();
        return false;
    }
    return true;
}

quint16 MigrationHttpServer::port() const { return m_server ? m_server->serverPort() : 0; }

bool MigrationHttpServer::hasRecentTransferActivity() const
{
    // A migration spans several HTTPS requests. Do not stop between parts.
    return m_transferActivity.isValid() && m_transferActivity.elapsed() < TransferTimeoutMs;
}

void MigrationHttpServer::stop()
{
    auto *server = std::exchange(m_server, nullptr);
    m_handler = {};
    m_token.clear();
    m_taskId.clear();
    m_activeRequests.clear();
    m_transferActivity.invalidate();
    if (!server)
        return;
    server->close();
    server->disconnect(this);
    for (auto *socket : server->findChildren<QSslSocket *>(Qt::FindDirectChildrenOnly))
        socket->abort();
    server->deleteLater();
}

void MigrationHttpServer::accept(QSslSocket *socket)
{
    if (!socket->isEncrypted()) {
        socket->abort();
        socket->deleteLater();
        return;
    }
    // Bound data buffered by both the parser and QSslSocket. No keep-alive or pipelining.
    socket->setReadBufferSize(64 * 1024);
    auto state = std::make_shared<Connection>();
    const auto generation = QPointer<QSslServer>(m_server);
    connect(socket, &QSslSocket::disconnected, this, [this, socket, generation] {
        if (generation && generation == m_server) m_activeRequests.remove(socket);
    });
    connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
    QTimer::singleShot(TransferTimeoutMs, socket, [socket] {
        socket->abort();
        socket->deleteLater();
    });
    auto receive = [this, socket, state, generation] {
        if (!generation || generation != m_server || state->replied)
            return;
        const auto reply = [socket, state](Response response, const QByteArray &allow = {}) {
            state->replied = true;
            writeResponse(socket, std::move(response), allow);
        };
        if (state->wanted < 0) {
            state->head.append(socket->read(MaxHeaders + 4 - state->head.size()));
            const auto separator = state->head.indexOf("\r\n\r\n");
            if (separator < 0) {
                if (state->head.size() >= MaxHeaders + 4)
                    reply(error(431, "INVALID_HEADERS"));
                return;
            }
            if (separator > MaxHeaders) {
                reply(error(431, "INVALID_HEADERS"));
                return;
            }
            QList<QByteArray> target;
            QByteArray method;
            QHash<QByteArray, QByteArray> fields;
            if (!parseHeaders(state->head.left(separator), target, method, fields)) {
                reply(error(400, "INVALID_HEADERS"));
                return;
            }
            const auto route = matchRoute(target);
            if (!route) {
                reply(error(404, "TASK_NOT_FOUND"));
                return;
            }
            if (method != route->method) {
                reply(error(405, "METHOD_NOT_ALLOWED"), route->method);
                return;
            }
            if (m_expires <= QDateTime::currentDateTimeUtc()
                || !secureEquals(fields.value("authorization"), "Bearer " + m_token)) {
                reply(error(401, "PAIRING_EXPIRED"));
                return;
            }
            const auto taskId = QString::fromLatin1(target.at(4));
            if (taskId != m_taskId || (route->role != m_role
                && !(m_role == Role::Receipt && route->route == Route::ImportStatus))) {
                reply(error(403, "ROLE_MISMATCH"));
                return;
            }
            state->request.taskId = taskId;
            state->request.route = route->route;
            if (target.size() == 7) {
                const auto index = decimal(target.at(6));
                if (!index || *index > 2147483647) {
                    reply(error(404, "PART_NOT_FOUND"));
                    return;
                }
                state->request.index = static_cast<int>(*index);
            }
            const auto length = fields.contains("content-length")
                ? decimal(fields.value("content-length")) : std::optional<qint64>(0);
            if (!length || (route->limit > 0 && *length == 0) || (route->limit == 0 && *length)) {
                reply(error(400, "INVALID_LENGTH"));
                return;
            }
            if (*length > route->limit) {
                reply(error(413, "PACKAGE_TOO_LARGE"));
                return;
            }
            const auto type = fields.value("content-type").split(';').value(0).trimmed().toLower();
            if (route->limit > 0 && type != (route->route == Route::ImportPart
                ? "application/octet-stream" : "application/json")) {
                reply(error(415, "INVALID_CONTENT_TYPE"));
                return;
            }
            state->request.manifestHash = fields.value("x-manifest-sha256");
            state->request.partHash = fields.value("x-part-sha256");
            if (route->route == Route::ImportManifest && !isSha256(state->request.manifestHash)) {
                reply(error(400, "INVALID_MANIFEST"));
                return;
            }
            if (route->route == Route::ImportPart && !isSha256(state->request.partHash)) {
                reply(error(422, "PART_HASH_MISMATCH", true));
                return;
            }
            const auto expect = fields.value("expect").toLower();
            if (!expect.isEmpty() && expect != "100-continue") {
                reply(error(417, "INVALID_EXPECTATION"));
                return;
            }
            m_activeRequests.insert(socket);
            if (route->route != Route::ImportStatus)
                m_transferActivity.start();
            state->wanted = *length;
            state->request.body = state->head.mid(separator + 4);
            state->head.clear();
            if (expect == "100-continue" && state->request.body.size() < state->wanted)
                socket->write("HTTP/1.1 100 Continue\r\n\r\n");
        }
        if (state->request.body.size() < state->wanted)
            state->request.body.append(socket->read(state->wanted - state->request.body.size()));
        if (state->request.body.size() > state->wanted || socket->bytesAvailable() > 0) {
            if (state->request.body.size() >= state->wanted) {
                reply(error(400, "INVALID_LENGTH"));
                return;
            }
        }
        if (state->request.body.size() < state->wanted)
            return;
        if (m_expires <= QDateTime::currentDateTimeUtc()) {
            reply(error(401, "PAIRING_EXPIRED"));
            return;
        }
        const auto handler = m_handler;
        state->replied = true;
        const auto response = handler ? handler(state->request) : error(503, "TEMPORARILY_UNAVAILABLE", true);
        if (generation && generation == m_server && state->request.route != Route::ImportStatus)
            m_transferActivity.start();
        if (generation && generation == m_server)
            writeResponse(socket, response);
    };
    connect(socket, &QSslSocket::readyRead, this, receive);
    receive();
}

MigrationHttpServer::Response MigrationHttpServer::json(int status, const QJsonObject &object)
{
    Response response;
    response.status = status;
    response.body = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return response;
}

MigrationHttpServer::Response MigrationHttpServer::error(int status, const QByteArray &code, bool retryable)
{
    return json(status, QJsonObject{{QStringLiteral("code"), QString::fromLatin1(code)},
                                    {QStringLiteral("message"), QString::fromLatin1(messageFor(code))},
                                    {QStringLiteral("retryable"), retryable}});
}

#ifdef Q_OS_WIN
namespace {
struct CngHandles {
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE key = 0;
    PCCERT_CONTEXT cert = nullptr;
    ~CngHandles()
    {
        if (cert) CertFreeCertificateContext(cert);
        if (key) NCryptFreeObject(key);
        if (provider) NCryptFreeObject(provider);
    }
};

QByteArray der(quint8 tag, const QByteArray &content)
{
    QByteArray data(1, static_cast<char>(tag));
    auto len = content.size();
    if (len < 128) {
        data.append(static_cast<char>(len));
    } else {
        QByteArray size;
        while (len > 0) {
            size.prepend(static_cast<char>(len & 0xff));
            len >>= 8;
        }
        data.append(static_cast<char>(0x80 | size.size()));
        data.append(size);
    }
    data.append(content);
    return data;
}

QByteArray derPositiveInteger(QByteArray number)
{
    while (number.size() > 1 && number.at(0) == 0)
        number.remove(0, 1);
    if (number.isEmpty() || (static_cast<quint8>(number.at(0)) & 0x80))
        number.prepend(char(0));
    return der(0x02, number);
}

QSslKey exportRsaKey(NCRYPT_KEY_HANDLE handle)
{
    DWORD length = 0;
    if (NCryptExportKey(handle, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr, nullptr, 0, &length, 0)
        != ERROR_SUCCESS || length < sizeof(BCRYPT_RSAKEY_BLOB) || length > 16384)
        return {};
    QByteArray blob(static_cast<qsizetype>(length), char(0));
    const auto code = NCryptExportKey(handle, 0, BCRYPT_RSAFULLPRIVATE_BLOB, nullptr,
        reinterpret_cast<PBYTE>(blob.data()), length, &length, 0);
    if (code != ERROR_SUCCESS || length != static_cast<DWORD>(blob.size())) {
        SecureZeroMemory(blob.data(), blob.size());
        return {};
    }
    BCRYPT_RSAKEY_BLOB header{};
    std::memcpy(&header, blob.constData(), sizeof(header));
    const quint64 expected = sizeof(header) + quint64(header.cbPublicExp)
        + 2 * quint64(header.cbModulus) + 3 * quint64(header.cbPrime1) + 2 * quint64(header.cbPrime2);
    if (header.Magic != BCRYPT_RSAFULLPRIVATE_MAGIC || header.BitLength != 2048
        || header.cbPublicExp == 0 || !header.cbModulus || !header.cbPrime1 || !header.cbPrime2
        || expected != length) {
        SecureZeroMemory(blob.data(), blob.size());
        return {};
    }
    qsizetype offset = sizeof(header);
    const auto next = [&blob, &offset](DWORD count) {
        auto result = derPositiveInteger(blob.mid(offset, count));
        offset += count;
        return result;
    };
    auto e = next(header.cbPublicExp);
    auto n = next(header.cbModulus);
    auto p = next(header.cbPrime1);
    auto q = next(header.cbPrime2);
    auto dp = next(header.cbPrime1);
    auto dq = next(header.cbPrime2);
    auto qInv = next(header.cbPrime1);
    auto d = next(header.cbModulus);
    QByteArray sequence = derPositiveInteger(QByteArray(1, char(0)));
    for (auto *piece : {&n, &e, &d, &p, &q, &dp, &dq, &qInv}) {
        sequence.append(*piece);
        SecureZeroMemory(piece->data(), piece->size());
    }
    auto encoded = der(0x30, sequence);
    QSslKey key(encoded, QSsl::Rsa, QSsl::Der, QSsl::PrivateKey);
    SecureZeroMemory(blob.data(), blob.size());
    SecureZeroMemory(sequence.data(), sequence.size());
    SecureZeroMemory(encoded.data(), encoded.size());
    return key;
}
} // namespace
#endif

bool MigrationHttpServer::generateIdentity(QSslConfiguration &out, QByteArray &fingerprintSha256,
                                           QString *error)
{
    out = {};
    fingerprintSha256.clear();
    const auto fail = [error](const char *message) {
        if (error) *error = QString::fromLatin1(message);
        return false;
    };
#ifndef Q_OS_WIN
    return fail("Migration TLS identity generation is available on Windows only");
#else
    if (!QSslSocket::supportsSsl())
        return fail("No functional Qt TLS backend");
    CngHandles cng;
    if (NCryptOpenStorageProvider(&cng.provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS
        || NCryptCreatePersistedKey(cng.provider, &cng.key, NCRYPT_RSA_ALGORITHM, nullptr, 0, 0)
            != ERROR_SUCCESS)
        return fail("Could not create an ephemeral Windows TLS key");
    DWORD bits = 2048;
    DWORD exportPolicy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
    if (NCryptSetProperty(cng.key, NCRYPT_LENGTH_PROPERTY,
                         reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0) != ERROR_SUCCESS
        || NCryptSetProperty(cng.key, NCRYPT_EXPORT_POLICY_PROPERTY,
                            reinterpret_cast<PBYTE>(&exportPolicy), sizeof(exportPolicy), 0) != ERROR_SUCCESS
        || NCryptFinalizeKey(cng.key, 0) != ERROR_SUCCESS)
        return fail("Could not finalize the ephemeral Windows TLS key");

    CERT_NAME_BLOB subject{};
    constexpr wchar_t name[] = L"CN=Just Did Local Migration";
    if (!CertStrToNameW(X509_ASN_ENCODING, name, CERT_X500_NAME_STR, nullptr,
                       nullptr, &subject.cbData, nullptr))
        return fail("Could not encode TLS certificate subject");
    QByteArray nameData(static_cast<qsizetype>(subject.cbData), char(0));
    subject.pbData = reinterpret_cast<PBYTE>(nameData.data());
    if (!CertStrToNameW(X509_ASN_ENCODING, name, CERT_X500_NAME_STR, nullptr,
                       subject.pbData, &subject.cbData, nullptr))
        return fail("Could not encode TLS certificate subject");

    CRYPT_ALGORITHM_IDENTIFIER signature{};
    signature.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
    const auto toSystemTime = [](const QDateTime &dt) {
        const auto date = dt.date();
        const auto time = dt.time();
        SYSTEMTIME value{};
        value.wYear = static_cast<WORD>(date.year());
        value.wMonth = static_cast<WORD>(date.month());
        value.wDay = static_cast<WORD>(date.day());
        value.wHour = static_cast<WORD>(time.hour());
        value.wMinute = static_cast<WORD>(time.minute());
        value.wSecond = static_cast<WORD>(time.second());
        return value;
    };
    auto notBefore = toSystemTime(QDateTime::currentDateTimeUtc().addSecs(-600));
    auto notAfter = toSystemTime(QDateTime::currentDateTimeUtc().addDays(2));
    cng.cert = CertCreateSelfSignCertificate(cng.key, &subject, CERT_CREATE_SELFSIGN_NO_KEY_INFO,
                                            nullptr, &signature, &notBefore, &notAfter, nullptr);
    if (!cng.cert)
        return fail("Could not create a self-signed TLS certificate");
    const auto certData = QByteArray(reinterpret_cast<const char *>(cng.cert->pbCertEncoded),
                                     cng.cert->cbCertEncoded);
    const QSslCertificate certificate(certData, QSsl::Der);
    const auto key = exportRsaKey(cng.key);
    if (certificate.isNull() || key.isNull())
        return fail("Qt TLS backend could not import the generated Windows certificate or key");
    out = QSslConfiguration::defaultConfiguration();
    out.setLocalCertificate(certificate);
    out.setPrivateKey(key);
    fingerprintSha256 = certificate.digest(QCryptographicHash::Sha256).toHex();
    return fingerprintSha256.size() == 64;
#endif
}