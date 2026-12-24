#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <QStringList>
#include <QLockFile>
#include <QStandardPaths>
#include "ui/security/AppAccessController.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QDate>
#include <QQuickWindow>
#include <QTimer>
#include <QIcon>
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
    if(!QDir().mkpath(policyDir)) return -1;
    QLockFile uiInstance(policyDir+"/ui-session.lock");
    uiInstance.setStaleLockTime(0);
    if (!uiInstance.tryLock()) {
#ifdef Q_OS_WIN
        MessageBoxW(nullptr, uiInstance.error() == QLockFile::LockFailedError
            ? L"JustDid \u5df2\u5728\u8fd0\u884c\uff0c\u8bf7\u5207\u6362\u5230\u5df2\u6709\u7684\u4e3b\u7a97\u53e3\u6216\u60ac\u6d6e\u7a97\u3002"
            : L"\u65e0\u6cd5\u6253\u5f00\u5e94\u7528\u4f1a\u8bdd\uff0c\u8bf7\u68c0\u67e5\u672c\u673a\u914d\u7f6e\u662f\u5426\u53ef\u8bfb\u5199\u3002",
            L"JustDid", MB_OK | MB_ICONINFORMATION);
#endif
        return -1;
    }
    AppAccessController access(policyDir+"/access-v1.json");
    const auto uiAllowed=[&access]{return !access.locked();};
    // Initialize core
    auto *appCore = AppCore::instance();
    if (!appCore->init()) {
        return -1;
    }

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

    // Set window background before showing to avoid black flash
    auto windows = engine.rootObjects();
    for (auto *obj : windows) {
        auto *win = qobject_cast<QQuickWindow *>(obj);
        if (win) {
            win->setIcon(QIcon(":/app.ico"));   // 窗口/任务栏图标（qrc 内嵌）
            win->setColor(QColor("#ffffff"));
            access.attachWindow(win);
            // Show after one event loop cycle to ensure QML is fully rendered
            QTimer::singleShot(0, win, &QQuickWindow::show);
        }
    }

#ifdef JUSTDID_ISOLATED_ACCESS_TEST
    for(const auto &arg:app.arguments()) {
        if(arg!="--ui-first" && arg!="--ui-restart")continue;
        QTimer::singleShot(0,&app,[&,arg]{app.exit(checkUi(qobject_cast<QQuickWindow*>(engine.rootObjects().first()),
            access,connectionVM,backupVM,migrationVM,httpServer,reportService,arg.mid(5)));});
    }
#endif
    int ret = app.exec();
    appCore->shutdown();
    return ret;
}
