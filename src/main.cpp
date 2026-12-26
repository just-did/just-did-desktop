#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QStringList>
#include <QLockFile>
#include <QStandardPaths>
#include <QEventLoop>
#include <QUrl>
#include "ui/security/AppAccessController.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QDate>
#include <QQuickWindow>
#include <QTimer>
#include <QDebug>
#include <QIcon>
#include <QClipboard>
#include <QSaveFile>
#include <QImage>
#include <QVariantMap>
#include "ui/StartupErrorInfo.h"
#include "core/AppCore.h"
#include "core/DataManager.h"
#include "service/ReportService.h"
#include "service/LocalBackup.h"
#include "service/SyncService.h"
#include "service/HttpServer.h"
#include "service/MigrationSession.h"
#include "core/DatabaseManager.h"
#include "ui/viewmodels/CalendarViewModel.h"
#include "ui/viewmodels/TimelineViewModel.h"
#include "ui/viewmodels/FloatingInputViewModel.h"
#include "ui/viewmodels/StorageViewModel.h"
#include "ui/viewmodels/StorageCleanupViewModel.h"
#include "ui/viewmodels/ConnectionViewModel.h"
#include "ui/viewmodels/ToastViewModel.h"
#include "ui/models/CalendarModel.h"
#include "ui/models/RecordListModel.h"
#include "ui/QRCodeProvider.h"

#ifdef JUSTDID_ISOLATED_ACCESS_TEST
#include "../test/access_ui_driver.h"
#include <QFontDatabase>
#endif

// Global pointer for Qt message handler (must be accessible without capture)
static QFile *g_debugLog = nullptr;

static void debugMessageHandler(QtMsgType, const QMessageLogContext &, const QString &msg)
{
    if (g_debugLog && g_debugLog->isOpen()) {
        QTextStream s(g_debugLog);
        s << msg << "\n";
        s.flush();
    }
}

// Dedicated startup window: no diary models, service or HTTP listener exist yet.
static QString qmlDirectory()
{
    QString dir = QCoreApplication::applicationDirPath() + "/qml";
    if (!QDir(dir).exists())
        dir = QCoreApplication::applicationDirPath() + "/../../src/ui/qml";
    return dir;
}

// Before data/service initialization, render only a classified error code and
// generic guidance. Never place real diary contents or filesystem paths here.
static void showStartupFailure(const QString &error)
{
    const auto info = startupErrorInfo(error);
    QQmlApplicationEngine engine;
    const auto dir = qmlDirectory();
    engine.addImportPath(dir);
    engine.rootContext()->setContextProperty("startupFailure", QVariantMap{
        {"title", info.title}, {"reason", info.reason}, {"impact", info.impact},
        {"action", info.action}, {"code", info.code}});
    engine.load(QUrl::fromLocalFile(dir + "/StartupFailure.qml"));
    auto *window = engine.rootObjects().isEmpty() ? nullptr
        : qobject_cast<QQuickWindow *>(engine.rootObjects().first());
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    const bool test = QCoreApplication::arguments().contains("--startup-error-ui-test");
    if (test && !window) {
        QFile log("startup-error-ui.txt");
        if (log.open(QIODevice::WriteOnly)) log.write("FAIL startup-error-window\n");
        return;
    }
#endif
    if (window) {
        QEventLoop loop;
        QObject::connect(window, &QWindow::visibleChanged, &loop,
                         [&](bool visible) { if (!visible) loop.quit(); });
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
        window->setIcon(QIcon(":/app.ico"));
        window->show();
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
        if (test) {
            QTimer::singleShot(0, window, [&] {
                QSaveFile log("startup-error-ui.txt");
                bool ok = log.open(QIODevice::WriteOnly);
                auto check = [&](bool passed, const char *label) {
                    log.write(passed ? "PASS " : "FAIL ");
                    log.write(label); log.write("\n");
                    ok = ok && passed;
                };
                QTest::qWait(400);
                auto textMatches = [&](const char *name, const QString &text) {
                    auto *item = window->findChild<QQuickItem *>(name);
                    return item && item->isVisible() && item->property("text").toString() == text;
                };
                check(window->isVisible() && window->objectName() == "startupFailureWindow",
                      "startup-error-window");
                check(textMatches("startupFailureTitle", info.title), "specific-title");
                check(textMatches("startupFailureReason", info.reason), "specific-reason");
                check(textMatches("startupFailureImpact", info.impact), "specific-impact");
                check(textMatches("startupFailureAction", info.action), "safe-next-steps");
                check(textMatches("startupFailureCode", info.code), "technical-code");
                check(!window->findChild<QObject *>("diaryContent"), "no-diary-content");
                const QImage screenshot = window->grabWindow();
                check(!screenshot.isNull() && screenshot.save("startup-error-ui.png"), "screenshot");
                auto click = [&](const char *name) {
                    auto *item = window->findChild<QQuickItem *>(name);
                    if (!item || !item->isVisible() || !item->isEnabled()) return false;
                    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                                      item->mapToScene(item->boundingRect().center()).toPoint());
                    QTest::qWait(100);
                    return true;
                };
                check(click("copyStartupFailureCode")
                      && QGuiApplication::clipboard()->text() == info.code, "copy-technical-code");
                check(click("exitAfterStartupFailure") && !window->isVisible(), "close-window");
                if (window->isVisible()) window->close();
                log.write(ok ? "PASS all\n" : "FAIL overall\n");
                log.commit();
            });
        }
#endif
        if (window->isVisible()) loop.exec();
        return;
    }
#ifdef Q_OS_WIN
    // Keep a useful native fallback if QML runtime/resources are unavailable.
    const auto message = startupErrorText(info);
    MessageBoxW(nullptr, reinterpret_cast<LPCWSTR>(message.utf16()), L"JustDid", MB_OK | MB_ICONWARNING);
#endif
}

static std::optional<bool> chooseLegacyRoot(AppAccessController &access, const QString &summary)
{
    QQmlApplicationEngine engine;
    const auto dir = qmlDirectory();
    engine.addImportPath(dir);
    engine.rootContext()->setContextProperty("appAccess", &access);
    engine.rootContext()->setContextProperty("legacySummary", summary);
    engine.load(QUrl::fromLocalFile(dir + "/LegacyRootChoice.qml"));
    if (engine.rootObjects().isEmpty()) return std::nullopt;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!window) return std::nullopt;

    QEventLoop loop;
    QObject::connect(window, &QWindow::visibleChanged, &loop, [&](bool visible) {
        if (!visible) loop.quit();
    });
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
    window->setIcon(QIcon(":/app.ico"));
    access.attachWindow(window);
    window->show();
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    const auto arguments = QCoreApplication::arguments();
    if (arguments.contains("--legacy-ui-old") || arguments.contains("--legacy-ui-new")
        || arguments.contains("--legacy-ui-cancel")) {
        QTimer::singleShot(0, window, [&] {
            QSaveFile log(QDir::current().absoluteFilePath("legacy-ui.txt"));
            bool ok = log.open(QIODevice::WriteOnly);
            auto check = [&](bool passed, const char *label) {
                log.write(passed ? "PASS " : "FAIL ");
                log.write(label); log.write("\n");
                ok = ok && passed;
                return passed;
            };
            auto click = [&](const char *name) {
                auto *item = window->findChild<QQuickItem *>(name);
                if (!item || !item->isVisible() || !item->isEnabled()) return false;
                QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                                  item->mapToScene(item->boundingRect().center()).toPoint());
                QTest::qWait(100);
                return true;
            };
            QTest::qWait(250);
            if (access.locked()) {
                check(!window->findChild<QObject *>("legacySummaryLabel")
                    && !window->findChild<QObject *>("useLegacyData"), "locked:no-data-or-choice");
                const auto *ignored = window->findChild<QObject *>("unlockView");
                check(ignored != nullptr, "locked:existing-unlock-view");
                if (auto *password = window->findChild<QObject *>("unlockPassword")) {
                    password->setProperty("text", "wrong");
                    check(click("passwordUnlock") && access.locked(), "wrong-password");
                    password->setProperty("text", "123456");
                    check(click("passwordUnlock") && !access.locked(), "correct-password");
                } else check(false, "password-field");
            }
            check(window->findChild<QObject *>("legacySummaryLabel") != nullptr, "unlocked:summary");
            const char *name = arguments.contains("--legacy-ui-old") ? "useLegacyData"
                : arguments.contains("--legacy-ui-new") ? "keepConfiguredData" : "cancelLegacyChoice";
            if (ok) check(click(name), "clicked-real-choice-button");
            else window->close();
            log.commit();
        });
    }
#endif
    if (window->isVisible()) loop.exec();
    const int selection = window->property("selection").toInt();
    if (access.locked() || (selection != 0 && selection != 1)) return std::nullopt;
    return selection == 1;
}

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);

    // Keep the policy outside diary/backup/config paths; consistently resolve
    // it for this Windows account regardless of working directory or upgrade.
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    if (app.platformName()=="offscreen") {
        QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf");
        QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
        app.setFont(QFont(QStringLiteral("Microsoft YaHei UI")));
    }
    // This is a different, non-distributed binary. Never put a policy/profile
    // override switch in the production executable.
    const QString policyDir=QCoreApplication::applicationDirPath()+"/acceptance-profile";
    if (!QDir().mkpath(policyDir) || !QDir::setCurrent(policyDir)) return -1;
    if (!QFile::exists("config.yml")) {
        QFile cfg("config.yml");
        if(!cfg.open(QIODevice::WriteOnly | QIODevice::NewOnly) || cfg.write("data-root: acceptance-data\n")<0) return -1;
    }
#else
    const QString policyDir=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)+"/JustDid";
#endif
    if (!QDir().mkpath(policyDir)) {
        showStartupFailure(QStringLiteral("STARTUP_POLICY_DIRECTORY_UNAVAILABLE"));
        return -1;
    }
    QLockFile uiInstance(policyDir+"/ui-session.lock");
    uiInstance.setStaleLockTime(0);
    if (!uiInstance.tryLock()) {
        showStartupFailure(uiInstance.error() == QLockFile::LockFailedError
            ? QStringLiteral("STARTUP_UI_INSTANCE_RUNNING")
            : QStringLiteral("STARTUP_UI_LOCK_UNAVAILABLE"));
        return -1;
    }
    AppAccessController access(policyDir+"/access-v1.json");
    const auto uiAllowed=[&access]{return !access.locked();};
    // Initialize core
    auto *appCore = AppCore::instance();
    QString startupError;
    QObject::connect(appCore, &AppCore::startupFailed, &app,
                     [&](const QString &error) { startupError = error; });
    if (!appCore->init([&](const QString &summary) { return chooseLegacyRoot(access, summary); })) {
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
        if (app.platformName() == "offscreen" || app.arguments().contains("--startup-error-ui-test")) {
            QFile diagnostic("startup-error.txt");
            if (diagnostic.open(QIODevice::WriteOnly)) diagnostic.write(startupError.toUtf8());
            if (!app.arguments().contains("--startup-error-ui-test")) return -1;
        }
#endif
        if (startupError != QStringLiteral("LEGACY_ROOT_CHOICE_CANCELLED"))
            showStartupFailure(startupError);
        return -1;
    }

#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    if (app.arguments().contains("--legacy-ui-old") || app.arguments().contains("--legacy-ui-new")
        || app.arguments().contains("--legacy-ui-cancel")) {
        appCore->shutdown();
        return 0;
    }
#endif
    // Create service layer objects
    ReportService reportService(appCore->dataManager());
    reportService.setLocalAccessCheck(uiAllowed);
    SyncService syncService(appCore->dataManager(), appCore->databaseManager());
    HttpServer httpServer(&syncService);

    // Create UI models
    CalendarModel calendarModel;
    RecordListModel recordListModel;

    // Create ViewModels
    CalendarViewModel calendarVM(&reportService);
    TimelineViewModel timelineVM(&reportService, &recordListModel);
    FloatingInputViewModel floatingInputVM(&reportService);
    StorageViewModel storageVM(&reportService);
    StorageCleanupViewModel storageCleanupVM(&reportService);
    ToastViewModel toastVM;
    // QR code image provider
    QRCodeProvider *qrProvider = new QRCodeProvider();

    ConnectionViewModel connectionVM(&httpServer, &syncService, qrProvider);

    connectionVM.setLocalAccessCheck(uiAllowed);

    // QML engine
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("appAccess", &access);
    engine.addImageProvider("qrcode", qrProvider);
    auto *migrationProvider = new QRCodeProvider();
    engine.addImageProvider("migrationqr", migrationProvider);
    LocalBackup backupVM(appCore->migrationStore(), *appCore->dataManager(),
                         *appCore->databaseManager());
    backupVM.setLocalAccessCheck(uiAllowed);
    engine.rootContext()->setContextProperty("backupVM", &backupVM);
    MigrationSession migrationVM(appCore->migrationStore(), *appCore->dataManager(),
                                 *appCore->databaseManager(),
                                 [migrationProvider](const QString &data) { migrationProvider->setUrl(data); });
    migrationVM.setLocalAccessCheck(uiAllowed);
    engine.rootContext()->setContextProperty("migrationVM", &migrationVM);
    auto refreshDataViews = [&]() {
        if(access.locked()) return;
        calendarVM.loadMonth(calendarVM.currentYear(), calendarVM.currentMonth());
        timelineVM.selectDate(timelineVM.selectedYear(), timelineVM.selectedMonth(),
                              timelineVM.selectedDay());
        storageVM.refreshStats();
        storageCleanupVM.resetAfterDataRootChanged();
    };
    QObject::connect(&migrationVM, &MigrationSession::dataRootChanged, &app, refreshDataViews);
    QObject::connect(&backupVM, &LocalBackup::dataRootChanged, &app, refreshDataViews);
    QObject::connect(&backupVM, &LocalBackup::changed, &migrationVM, &MigrationSession::changed);

    // Find QML directory relative to executable
    QString qmlDir = QCoreApplication::applicationDirPath() + "/qml";
    if (!QDir(qmlDir).exists()) {
        // Fallback: running from project root during development
        qmlDir = QCoreApplication::applicationDirPath() + "/../../src/ui/qml";
    }
    engine.addImportPath(qmlDir);

    engine.rootContext()->setContextProperty("calendarVM", &calendarVM);
    engine.rootContext()->setContextProperty("timelineVM", &timelineVM);
    engine.rootContext()->setContextProperty("floatingInputVM", &floatingInputVM);
    engine.rootContext()->setContextProperty("storageVM", &storageVM);
    engine.rootContext()->setContextProperty("storageCleanupVM", &storageCleanupVM);
    engine.rootContext()->setContextProperty("toastVM", &toastVM);
    engine.rootContext()->setContextProperty("connectionVM", &connectionVM);
    engine.rootContext()->setContextProperty("calendarModel", &calendarModel);
    engine.rootContext()->setContextProperty("recordListModel", &recordListModel);

    // Sync calendar data when month changes
    QObject::connect(&calendarVM, &CalendarViewModel::markedDaysChanged, [&]() {
        QList<int> days;
        for (const auto &v : calendarVM.markedDays()) {
            QVariantMap m = v.toMap();
            if (m["hasReport"].toBool())
                days.append(m["day"].toInt());
        }
        QDate today = QDate::currentDate();
        calendarModel.setMonthData(calendarVM.currentYear(), calendarVM.currentMonth(), days,
                                   today.year(), today.month(), today.day(),
                                   calendarVM.selectedYear(), calendarVM.selectedMonth(), calendarVM.selectedDay());
    });

    // Sync calendar selection highlight when selected date changes
    QObject::connect(&calendarVM, &CalendarViewModel::selectedDateChanged, [&]() {
        calendarModel.setSelectedDate(calendarVM.selectedYear(), calendarVM.selectedMonth(), calendarVM.selectedDay());
    });

    // Sync calendar selection when timeline date changes
    QObject::connect(&timelineVM, &TimelineViewModel::selectedDateChanged, [&]() {
        calendarVM.setSelectedDate(timelineVM.selectedYear(), timelineVM.selectedMonth(), timelineVM.selectedDay());
    });

    // After submitting a record, navigate to today
    QObject::connect(&floatingInputVM, &FloatingInputViewModel::recordSubmitted, [&]() {
        QDate today = QDate::currentDate();
        calendarVM.loadMonth(today.year(), today.month());
        timelineVM.selectDate(today.year(), today.month(), today.day());
    });

    // 数据变更后自动刷新 UI（同步覆盖、本地记录、清空等统一走 dataChanged）
    QObject::connect(appCore->dataManager(), &DataManager::dataChanged,
                     &app, [&](int year, int month, int day) {
        if(access.locked()) return;
        calendarVM.loadMonth(calendarVM.currentYear(), calendarVM.currentMonth());
        if (year == timelineVM.selectedYear() && month == timelineVM.selectedMonth()
            && day == timelineVM.selectedDay()) {
            timelineVM.selectDate(year, month, day);
        }
        storageVM.refreshStats();
    });

    auto loadSession = [&]() {
        if(access.locked()) { recordListModel.setRecords({}); return; }
        const QDate today=QDate::currentDate();
        calendarVM.loadMonth(calendarVM.currentYear(),calendarVM.currentMonth());
        if(timelineVM.selectedYear()) timelineVM.selectDate(timelineVM.selectedYear(),timelineVM.selectedMonth(),timelineVM.selectedDay());
        else timelineVM.selectDate(today.year(),today.month(),today.day());
        storageVM.refreshStats();
    };
    QObject::connect(&access,&AppAccessController::lockedChanged,&app,loadSession);
    loadSession();

    // 启动同步恢复：事件循环第一拍执行（注册时机先于窗口 show 定时器，用户看到窗口前已完成）。
    // 与提交接口共用同步锁；失败批次 toast 提示 1 秒，无需用户操作。
    // UI 刷新由 dataChanged 接线统一处理（恢复产生的变更会自动触发）。
    QTimer::singleShot(0, &app, [&]() {
        if (migrationVM.locked()) return;
        const QStringList failed = syncService.recoverPendingBatches();
        if (!failed.isEmpty()) {
            toastVM.show(QString("%1 个批次恢复失败，无需操作").arg(failed.size()));
        }
    });

    // Redirect Qt messages to file for debugging
    QString logPath = QCoreApplication::applicationDirPath() + "/qt_debug.log";
    g_debugLog = new QFile(logPath);
    g_debugLog->open(QIODevice::WriteOnly | QIODevice::Truncate);
    qInstallMessageHandler(debugMessageHandler);

    // Load QML (window starts with visible=false)
    QString mainQml = qmlDir + "/main.qml";
    engine.load(mainQml);

    if (engine.rootObjects().isEmpty()) {
        return -1;
    }

    // The notice is consumed only when a diary window is actually visible and
    // authenticated. If a normal toast is already active, wait for it to finish.
    const QString legacyNotice = QStringLiteral("\u65e7\u7248\u6570\u636e\u5df2\u81ea\u52a8\u8fc1\u79fb\u5230\u5f53\u524d\u6570\u636e\u76ee\u5f55\u3002");
    bool legacyNoticeChecked = false;
    auto showLegacyNotice = [&](QQuickWindow *window) {
        if (legacyNoticeChecked || access.locked() || !window->isVisible()
            || !window->findChild<QObject *>("diaryContent") || !toastVM.message().isEmpty()) return;
        legacyNoticeChecked = true;
        QString error;
        if (appCore->migrationStore().takeAutomaticLegacyMigrationNotice(&error))
            toastVM.showFor(legacyNotice, 3500);
        else if (!error.isEmpty())
            qWarning() << "Automatic legacy migration notice:" << error;
    };

    // Set window background before showing to avoid black flash
    auto windows = engine.rootObjects();
    for (auto *obj : windows) {
        auto *win = qobject_cast<QQuickWindow *>(obj);
        if (win) {
            win->setIcon(QIcon(":/app.ico"));   // 窗口/任务栏图标（qrc 内嵌）
            win->setColor(QColor("#ffffff"));
            access.attachWindow(win);
            const auto queueLegacyNotice = [&, win] {
                QTimer::singleShot(0, win, [&, win] { showLegacyNotice(win); });
            };
            QObject::connect(win, &QWindow::visibleChanged, win, queueLegacyNotice);
            QObject::connect(&access, &AppAccessController::lockedChanged, win, queueLegacyNotice);
            QObject::connect(&toastVM, &ToastViewModel::messageChanged, win, queueLegacyNotice);
            // Show after one event loop cycle to ensure QML is fully rendered
            QTimer::singleShot(0, win, &QQuickWindow::show);
        }
    }

#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    for(const auto &arg:app.arguments()) {
        if (arg == "--legacy-auto-notice-check" || arg == "--legacy-auto-notice-absent") {
            QTimer::singleShot(0, &app, [&, arg] {
                QSaveFile log("legacy-auto-notice-ui.txt");
                bool ok = log.open(QIODevice::WriteOnly);
                auto check = [&](bool passed, const char *label) {
                    log.write(passed ? "PASS " : "FAIL ");
                    log.write(label); log.write("\n");
                    ok = ok && passed;
                };
                auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
                const bool expected = arg == "--legacy-auto-notice-check";
                QTest::qWait(300);
                if (access.locked()) {
                    check(toastVM.message().isEmpty() && !window->findChild<QObject *>("diaryContent"),
                          "locked:notice-not-consumed-or-shown");
                    auto *pwd = window->findChild<QObject *>("unlockPassword");
                    auto *btn = window->findChild<QQuickItem *>("passwordUnlock");
                    check(pwd && btn, "existing-unlock-controls");
                    if (pwd && btn) {
                        auto click = [&] {
                            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                                              btn->mapToScene(btn->boundingRect().center()).toPoint());
                            QTest::qWait(300);
                        };
                        pwd->setProperty("text", "wrong");
                        click();
                        check(access.locked() && toastVM.message().isEmpty(), "wrong-password-no-notice");
                        pwd->setProperty("text", "123456");
                        click();
                        check(!access.locked(), "correct-password");
                    }
                }
                QTest::qWait(150);
                auto *toast = window->findChild<QQuickItem *>("mainToast");
                check(toast != nullptr, "existing-main-toast");
                check(expected ? toastVM.message() == legacyNotice && toast && toast->isVisible()
                               : toastVM.message().isEmpty() && toast && !toast->isVisible(),
                      expected ? "automatic-migration-notice-visible" : "notice-not-repeated");
                if (expected) {
                    QTest::qWait(1200);
                    check(toastVM.message() == legacyNotice, "automatic-notice-outlasts-normal-toast");
                    QTest::qWait(2500);
                    check(toastVM.message().isEmpty(), "automatic-notice-cleared");
                }
                toastVM.show("normal toast");
                QTest::qWait(1200);
                check(toastVM.message().isEmpty(), "normal-toast-duration-unchanged");
                if (!log.commit()) ok = false;
                app.exit(ok ? 0 : 1);
            });
            continue;
        }
        if(arg!="--ui-first" && arg!="--ui-restart")continue;
        QTimer::singleShot(0,&app,[&,arg]{app.exit(checkUi(qobject_cast<QQuickWindow*>(engine.rootObjects().first()),
            access,connectionVM,backupVM,migrationVM,httpServer,reportService,arg.mid(5)));});
    }
#endif
    int ret = app.exec();
    appCore->shutdown();
    return ret;
}
