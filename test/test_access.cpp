#include "ui/security/AppAccessController.h"
#include "service/ReportService.h"
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QWindow>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#include <wtsapi32.h>
#endif
#define REQUIRE(c)                                                                                           \
    do {                                                                                                     \
        if (!(c)) {                                                                                          \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());
    {
        AppAccessController minimum(tmp.filePath("minimum.json"));
        REQUIRE(!minimum.enableProtection("12345", "12345"));
        REQUIRE(minimum.enableProtection("123456", "123456"));
        REQUIRE(!minimum.changePassword("123456", "65432", "65432"));
        REQUIRE(minimum.changePassword("123456", "654321", "654321"));
        minimum.lock();
        REQUIRE(!minimum.unlock("123456") && minimum.unlock("654321"));
        REQUIRE(minimum.disableProtection("654321"));
    }
    const auto path = tmp.filePath("policy.json");
    const QString pass = QStringLiteral("test-password-only"), next = QStringLiteral("new-test-password");
    {
        AppAccessController c(path);
        REQUIRE(!c.enabled() && !c.locked());
        REQUIRE(!c.enableProtection("short", "short"));
        REQUIRE(!c.enableProtection(pass, next));
        REQUIRE(c.enableProtection(pass, pass) && c.minutes() == 5);
        QFile f(path);
        REQUIRE(f.open(QIODevice::ReadOnly));
        auto first = f.readAll();
        f.close();
        REQUIRE(!first.contains(pass.toUtf8()) &&
                QJsonDocument::fromJson(first).object()["digest"].isString());
        REQUIRE(!c.enableProtection(next, next));
        REQUIRE(!c.setMinutes(3));
        REQUIRE(c.setMinutes(0));
        c.lock();
        REQUIRE(c.locked());
        ReportService gated(nullptr);
        gated.setLocalAccessCheck([&c]() { return !c.locked(); });
        REQUIRE(gated.getDailyRecords(2025, 1, 1).isEmpty());
        REQUIRE(gated.addRecord(2025, 1, 1, "no write") != ErrorCode::Success);
        REQUIRE(gated.clearDates({QDate(2025, 1, 1)}) == 0);
        REQUIRE(!gated.backupToZip({}, tmp.filePath("bad.zip")));
        REQUIRE(!QFile::exists(tmp.filePath("bad.zip")));
        REQUIRE(!c.setMinutes(1) && !c.disableProtection(pass) && !c.changePassword(pass, next, next));
        REQUIRE(!c.unlock("incorrect") && c.locked());
        REQUIRE(c.unlock(pass));
        REQUIRE(!c.locked());
        REQUIRE(!c.changePassword("incorrect", next, next));
        REQUIRE(c.changePassword(pass, next, next));
        REQUIRE(f.open(QIODevice::ReadOnly));
        auto updated = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        REQUIRE(updated["salt"] != QJsonDocument::fromJson(first).object()["salt"]);
        c.lock();
        REQUIRE(!c.unlock(pass));
        REQUIRE(c.unlock(next));
        REQUIRE(c.setMinutes(1));
        // The separate offscreen QML test waits for the actual one-minute idle timeout.
        REQUIRE(QMetaObject::invokeMethod(&c, "lock"));
        REQUIRE(c.locked());
    }
    {
        AppAccessController c(path);
        REQUIRE(c.enabled() && c.locked() && c.minutes() == 1);
        REQUIRE(c.unlock(next));
        REQUIRE(!c.disableProtection(pass));
#ifdef Q_OS_WIN
        QWindow w;
        c.attachWindow(&w);
        MSG m{};
        m.hwnd = reinterpret_cast<HWND>(w.winId());
        m.message = WM_WTSSESSION_CHANGE;
        m.wParam = WTS_SESSION_LOCK;
        c.nativeEventFilter({}, &m, nullptr);
        REQUIRE(c.locked());
        m.wParam = WTS_SESSION_UNLOCK;
        c.nativeEventFilter({}, &m, nullptr);
        REQUIRE(c.locked());
        REQUIRE(c.unlock(next));
#endif
        REQUIRE(c.disableProtection(next));
        REQUIRE(!c.enabled() && !QFile::exists(path));
    }
    {
        std::function<void(bool)> pending;
        WindowsHello::Provider fake;
        fake.account = []() { return QStringLiteral("test-account"); };
        fake.check = [](QObject *, auto callback) { callback(true); };
        QString purpose;
        fake.prompt = [&](WId, const QString &msg, QObject *, auto callback) {
            purpose = msg;
            pending = callback;
        };
        QWindow w;
        AppAccessController c(path, nullptr, fake);
        c.attachWindow(&w);
        REQUIRE(c.enableProtection(pass, pass) && c.canHello());
        c.lock();
        c.requestHello();
        REQUIRE(c.busy() && pending);
        pending(false);
        REQUIRE(c.locked() && !c.busy());
        c.requestHello();
        REQUIRE(c.busy());
        auto old = pending;
        c.lock();
        old(true);
        REQUIRE(c.locked() && !c.busy());
        c.requestHello();
        pending(true);
        REQUIRE(!c.locked());
        auto readPolicy = [&] {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly))
                return QByteArray{};
            return f.readAll();
        };
        const auto original = readPolicy();
        REQUIRE(!original.isEmpty());
        int finished = 0;
        bool changed = false;
        QObject::connect(&c, &AppAccessController::passwordChangeFinished, [&](bool ok) {
            ++finished;
            changed = ok;
        });
        REQUIRE(!c.changePasswordWithHello(next, pass));
        REQUIRE(!c.changePasswordWithHello("12345", "12345"));
        REQUIRE(!c.busy() && readPolicy() == original);
        REQUIRE(c.changePasswordWithHello(next, next));
        REQUIRE(c.busy() &&
                purpose == QStringLiteral("\u786e\u8ba4\u4fee\u6539 JustDid \u5e94\u7528\u5bc6\u7801"));
        REQUIRE(readPolicy() == original); // Available and pending are not authorization.
        REQUIRE(!c.changePassword(pass, next, next) && !c.disableProtection(pass));
        auto rejected = pending;
        rejected(false);
        REQUIRE(finished == 1 && !changed && !c.busy() && readPolicy() == original);
        rejected(true);
        REQUIRE(finished == 1 && readPolicy() == original);
        REQUIRE(c.changePasswordWithHello(next, next));
        auto canceled = pending;
        c.cancelProtectionVerification();
        canceled(true);
        REQUIRE(!c.busy() && finished == 1 && readPolicy() == original);
        REQUIRE(c.changePasswordWithHello(next, next));
        auto stale = pending;
        c.lock();
        REQUIRE(c.locked() && !c.busy() && c.unlock(pass));
        stale(true);
        REQUIRE(finished == 1 && readPolicy() == original);
        REQUIRE(c.changePasswordWithHello("654321", "654321"));
        auto authorized = pending;
        authorized(true);
        REQUIRE(finished == 2 && changed && !c.busy() && readPolicy() != original);
        auto after = readPolicy();
        authorized(true);
        REQUIRE(finished == 2 && readPolicy() == after);
        c.lock();
        REQUIRE(!c.unlock(pass) && c.unlock("654321"));
        const auto protectedPolicy = readPolicy();
        int disableFinished = 0;
        bool disabled = false;
        QObject::connect(&c, &AppAccessController::protectionDisabledFinished, [&](bool ok) {
            ++disableFinished;
            disabled = ok;
        });
        REQUIRE(c.disableProtectionWithHello());
        REQUIRE(c.busy() && c.enabled() &&
                purpose == QStringLiteral("\u786e\u8ba4\u5173\u95ed JustDid \u8bbf\u95ee\u4fdd\u62a4"));
        REQUIRE(readPolicy() == protectedPolicy);
        REQUIRE(!c.disableProtection("654321") && !c.changePasswordWithHello(pass, pass));
        auto deniedClose = pending;
        deniedClose(false);
        REQUIRE(disableFinished == 1 && !disabled && c.enabled() && !c.busy() &&
                readPolicy() == protectedPolicy);
        deniedClose(true);
        REQUIRE(disableFinished == 1 && c.enabled());
        REQUIRE(c.disableProtectionWithHello());
        auto closedPage = pending;
        c.cancelProtectionVerification();
        closedPage(true);
        REQUIRE(disableFinished == 1 && c.enabled() && !c.busy() && readPolicy() == protectedPolicy);
        REQUIRE(c.disableProtectionWithHello());
        auto timedOut = pending;
        auto *deadline = c.findChild<QTimer *>("helloProtectedOperationDeadline");
        REQUIRE(deadline && QMetaObject::invokeMethod(deadline, "timeout", Qt::DirectConnection));
        REQUIRE(disableFinished == 2 && !disabled && c.enabled() && !c.busy() &&
                readPolicy() == protectedPolicy);
        timedOut(true);
        REQUIRE(disableFinished == 2 && c.enabled());
        REQUIRE(c.disableProtectionWithHello());
        auto relocked = pending;
        c.lock();
        REQUIRE(c.locked() && !c.busy());
        relocked(true);
        REQUIRE(c.locked() && c.enabled() && c.unlock("654321") && readPolicy() == protectedPolicy);
        REQUIRE(c.disableProtectionWithHello());
        auto cross = pending;
        c.cancelProtectionVerification();
        REQUIRE(c.changePasswordWithHello(pass, pass));
        cross(true); // A stale disable result cannot authorize a new password change.
        REQUIRE(c.busy() && c.enabled() && readPolicy() == protectedPolicy);
        c.cancelProtectionVerification();
        REQUIRE(c.disableProtectionWithHello());
        auto close = pending;
        authorized(true); // A stale password change result cannot authorize disable.
        REQUIRE(c.enabled() && c.busy() && readPolicy() == protectedPolicy);
        close(true);
        REQUIRE(disableFinished == 3 && disabled && !c.enabled() && !c.busy() && !QFile::exists(path));
        REQUIRE(c.enableProtection(pass, pass));
        close(true); // The old successful result cannot disable a newly enabled policy.
        REQUIRE(c.enabled() && disableFinished == 3);
        REQUIRE(c.disableProtection(pass));
    }
    {
        WindowsHello::Provider unavailable;
        unavailable.account = []() { return QStringLiteral("test-account"); };
        unavailable.check = [](QObject *, auto cb) { cb(false); };
        unavailable.prompt = [](WId, const QString &, QObject *, auto cb) { cb(false); };
        QWindow w;
        AppAccessController c(path, nullptr, unavailable);
        c.attachWindow(&w);
        REQUIRE(c.enableProtection(pass, pass) && !c.canHello());
        REQUIRE(!c.changePasswordWithHello(next, next));
        REQUIRE(!c.disableProtectionWithHello());
        REQUIRE(c.changePassword(pass, next, next));
        REQUIRE(c.disableProtection(next));
    }
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("{}");
    }
    {
        AppAccessController corrupt(path);
        REQUIRE(corrupt.enabled() && corrupt.locked() && !corrupt.unlock(next));
        REQUIRE(!corrupt.enableProtection(next, next));
    }
    puts("PASS: enrollment, stored verifier, password rotation, wrong password, locked commands, restart, "
         "Windows session events, one-shot password change via Hello, rejected/canceled/stale callbacks, "
         "unavailable fallback, verified disable via Hello/password, timeout and operation binding, "
         "malformed policy");
    return 0;
}
