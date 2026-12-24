// Compiled into the isolated preview only. Exercise the real QML entry points.
#pragma once
#include <QQuickItem>
#include <QTest>
#include <QTextStream>
#include <QSaveFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <functional>
static int checkUi(QQuickWindow *w, AppAccessController &access, ConnectionViewModel &net,
                   LocalBackup &backup, MigrationSession &migration, HttpServer &http, ReportService &reports,
                   const QString &phase) {
    auto item = [w](const char *s) { return w->findChild<QObject *>(QString::fromLatin1(s)); };
    auto click = [&](const char *s) {
        auto *q = qobject_cast<QQuickItem *>(item(s));
        if (!q || !q->isVisible() || !q->isEnabled())
            return false;
        QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier,
                          q->mapToScene(q->boundingRect().center()).toPoint());
        QTest::qWait(80);
        return true;
    };
    auto type = [&](const char *s, const QString &v) {
        auto o = item(s);
        return o && o->setProperty("text", v);
    };
    QSaveFile out(QDir::current().absoluteFilePath("ui-" + phase + ".txt"));
    if (!out.open(QIODevice::WriteOnly))
        return 1;
    auto rec = [&](bool ok, const char *what) {
        out.write(ok ? "PASS " : "FAIL ");
        out.write(what);
        out.write("\n");
        return ok;
    };
#define UI(c)                                                                                                \
    do {                                                                                                     \
        if (!rec(bool(c), #c)) {                                                                             \
            out.commit();                                                                                    \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
    QTest::qWait(300);
    int port = 0;
    QObject::connect(&http, &HttpServer::started, w, [&port](int p) { port = p; }, Qt::SingleShotConnection);
    auto fetchIndex = [&] {
        QNetworkAccessManager manager;
        QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1/sync/fetch-index").arg(port)));
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        auto *reply = manager.post(req, R"({"dates":["20241223"]})");
        QElapsedTimer t;
        t.start();
        while (!reply->isFinished() && t.elapsed() < 4000)
            QTest::qWait(10);
        return reply->isFinished() &&
               reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
               QJsonDocument::fromJson(reply->readAll()).object()["code"].toInt(-1) == 0;
    };
    if (phase == "restart") {
        UI(access.locked());
        UI(!item("diaryContent") && item("unlockView"));
        UI(type("unlockPassword", "123456"));
        UI(click("passwordUnlock"));
        UI(!access.locked() && item("diaryContent"));
        UI(click("openSettingsButton"));
        UI(click("settingsAccessButton"));
        UI(click("disableAccess"));
        if (access.canHello()) {
            UI(click("disableByHello"));
            UI(!item("currentAppPassword")->property("visible").toBool());
            UI(item("saveAccessSettings")->property("enabled").toBool());
            w->grabWindow().save(QDir::current().absoluteFilePath("disable-protection-hello.png"));
            UI(click("disableByPassword"));
            UI(item("currentAppPassword")->property("visible").toBool());
        }
        UI(type("currentAppPassword", "wrong"));
        UI(click("saveAccessSettings"));
        UI(access.enabled());
        UI(type("currentAppPassword", "123456"));
        UI(click("saveAccessSettings"));
        UI(!access.enabled());
    } else {
        UI(!access.enabled());
        UI(item("diaryContent") && !item("unlockView"));
        UI(click("openSettingsButton"));
        // All four overview entry buttons use the same label; in-progress tasks
        // retain their separate "continue" state.
        const QString enter = QStringLiteral("\u8fdb\u5165");
        UI(item("settingsMigrationButton")->property("text").toString() == enter);
        UI(item("settingsStorageButton")->property("text").toString() == enter);
        UI(item("settingsBackupButton")->property("text").toString() == enter);
        UI(item("settingsAccessButton")->property("text").toString() == enter);
        // Capture the actual data-management overview as well as the locked screen.
        w->grabWindow().save(QDir::current().absoluteFilePath("data-management.png"));
        UI(click("settingsAccessButton"));
        UI(type("newAppPassword", "12345"));
        UI(type("confirmAppPassword", "12345"));
        UI(click("saveAccessSettings"));
        UI(!access.enabled());
        UI(type("newAppPassword", "123456"));
        UI(type("confirmAppPassword", "123456"));
        UI(click("saveAccessSettings"));
        UI(access.enabled() && !access.locked() && access.minutes() == 5);
        w->grabWindow().save(QDir::current().absoluteFilePath("access-settings.png"));
        UI(click("changeAppPassword"));
        if (access.canHello()) {
            UI(click("passwordChangeByHello"));
            UI(!item("currentAppPassword")->property("visible").toBool());
            w->grabWindow().save(QDir::current().absoluteFilePath("password-change-hello.png"));
            UI(type("newAppPassword", "12345"));
            UI(type("confirmAppPassword", "12345"));
            UI(click("saveAccessSettings"));
            UI(!access.busy()); // Five characters cannot initiate Hello verification.
            UI(type("newAppPassword", "654321"));
            UI(type("confirmAppPassword", "111111"));
            UI(click("saveAccessSettings"));
            UI(!access.busy()); // Mismatched passwords must never invoke the real Hello prompt.
            UI(click("passwordChangeByPassword"));
            UI(item("currentAppPassword")->property("visible").toBool());
        }
        UI(type("currentAppPassword", "123456"));
        UI(type("newAppPassword", "12345"));
        UI(type("confirmAppPassword", "12345"));
        UI(click("saveAccessSettings"));
        UI(item("currentAppPassword")->property("visible").toBool());
        UI(type("currentAppPassword", "123456"));
        UI(type("newAppPassword", "654321"));
        UI(type("confirmAppPassword", "654321"));
        UI(click("saveAccessSettings"));
        UI(click("changeAppPassword"));
        UI(type("currentAppPassword", "654321"));
        UI(type("newAppPassword", "123456"));
        UI(type("confirmAppPassword", "123456"));
        UI(click("saveAccessSettings"));
        UI(click("closeSettings"));
        UI(type("mainDraftEditor", "unfinished main draft"));
        UI(reports.addRecord(2024, 12, 23, "synthetic sync fixture") == ErrorCode::Success);
        UI(http.startOnAddress(0, "127.0.0.1") && port > 0);
        UI(fetchIndex());
        UI(click("lockApplication"));
        UI(access.locked() && !item("diaryContent") && item("unlockView"));
        UI(!item("openSettingsButton")->property("visible").toBool());
        UI(!w->property("floatingWin").value<QObject *>());
        w->grabWindow().save(QDir::current().absoluteFilePath("locked-window.png"));
        UI(net.started() && fetchIndex());
        UI(type("unlockPassword", "wrong"));
        UI(click("passwordUnlock"));
        UI(access.locked());
        UI(type("unlockPassword", "123456"));
        UI(click("passwordUnlock"));
        UI(item("diaryContent") && item("mainDraftEditor")->property("text") == "unfinished main draft");
        // Switching to the floating window must not create a separate authenticated session.
        UI(click("switchToFloating"));
        auto *fw = qobject_cast<QQuickWindow *>(w->property("floatingWin").value<QObject *>());
        UI(fw && fw->isVisible() && !w->isVisible());
        fw->setProperty("expanded", true);
        QTest::qWait(50);
        auto *draft = fw->findChild<QObject *>("floatingDraftEditor");
        UI(draft && draft->setProperty("text", "unfinished floating draft"));
        access.lock();
        QTest::qWait(100);
        UI(w->isVisible() && item("unlockView") && !w->property("floatingWin").value<QObject *>());
        const auto phaseBefore = backup.phase(), stateBefore = migration.state();
        backup.previewImport(QUrl::fromLocalFile("unused"));
        migration.startExport();
        UI(phaseBefore == backup.phase() && stateBefore == migration.state());
        const int configuredPort = net.port();
        net.setPort(configuredPort + 1);
        UI(net.port() == configuredPort);
        UI(type("unlockPassword", "123456"));
        UI(click("passwordUnlock"));
        UI(!access.locked());
        fw = qobject_cast<QQuickWindow *>(w->property("floatingWin").value<QObject *>());
        UI(fw);
        draft = fw->findChild<QObject *>("floatingDraftEditor");
        UI(draft && draft->property("text") == "unfinished floating draft");
        UI(access.setMinutes(1)); // real idle timeout in the smoke test
        QTest::qWait(61000);
        UI(access.locked() && item("unlockView") && !item("diaryContent"));
    }
#undef UI
    return out.commit() ? 0 : 1;
}
