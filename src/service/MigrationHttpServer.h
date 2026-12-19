#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSet>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QSslConfiguration>
#include <QString>

#include <functional>

class QSslServer;
class QSslSocket;

class MigrationHttpServer : public QObject
{
public:
    enum class Role { Export, Import, Receipt };
    enum class Route {
        ExportManifest, ExportPart, ExportReceipt,
        ImportManifest, ImportStatus, ImportPart, ImportFinish
    };

    struct Request {
        Route route;
        QString taskId;
        int index = -1;
        QByteArray body;
        QByteArray manifestHash;
        QByteArray partHash;
    };

    struct Response {
        int status = 200;
        QByteArray body;
        QByteArray contentType = "application/json; charset=utf-8";
        QByteArray manifestHash;
        QByteArray partHash;
    };

    using Handler = std::function<Response(const Request &)>;

    explicit MigrationHttpServer(QObject *parent = nullptr);
    ~MigrationHttpServer() override;

    bool start(const QSslConfiguration &configuration, const QHostAddress &address,
               quint16 requestedPort, Role role, const QString &taskId,
               const QByteArray &token, const QDateTime &expires, Handler handler,
               QString *error = nullptr);
    quint16 port() const;
    void stop();
    bool hasActiveRequests() const { return !m_activeRequests.isEmpty(); }
    bool hasRecentTransferActivity() const;

    static bool generateIdentity(QSslConfiguration &out, QByteArray &fingerprintSha256, QString *error = nullptr);

    static Response json(int status, const QJsonObject &object);
    static Response error(int status, const QByteArray &code, bool retryable = false);

private:
    void accept(QSslSocket *socket);

    QSslServer *m_server = nullptr;
    Role m_role = Role::Receipt;
    QString m_taskId;
    QByteArray m_token;
    QDateTime m_expires;
    Handler m_handler;
    QSet<QSslSocket *> m_activeRequests;
    QElapsedTimer m_transferActivity;
};
