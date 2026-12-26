#include "AppCore.h"
#include "ConfigManager.h"
#include "LogManager.h"
#include "DatabaseManager.h"
#include "FileManager.h"
#include "DataManager.h"
#include "TransferData.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

AppCore::AppCore(QObject *parent) : QObject(parent) {}

AppCore *AppCore::instance()
{
    static AppCore inst;
    return &inst;
}

bool AppCore::init(const LegacyChoice &legacyChoice)
{
    // 1. LogManager
    if (!LogManager::instance()->init("logs")) {
        emit startupFailed(QStringLiteral("STARTUP_LOG_INITIALIZATION_FAILED"));
        return false;
    }
    LogManager::instance()->info("日志系统初始化完成");

    // 2. ConfigManager
    mConfigMgr.reset(new ConfigManager());
    if (!mConfigMgr->load("config.yml")) {
        LogManager::instance()->warn("配置文件加载失败，使用默认值");
    }
    LogManager::instance()->info("配置管理器初始化完成");

    // 3. 解析数据根：配置原始串缺失/空白 → 默认 just-did-data；相对路径按应用目录解析；绝对路径原样
    QString dataRoot = mConfigMgr->dataRoot().trimmed();
    if (dataRoot.isEmpty())
        dataRoot = "just-did-data";
    dataRoot = QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(dataRoot);
    LogManager::instance()->info(QString("数据根目录：%1").arg(dataRoot));

    QString migrationError;
    if (!mMigrationStore.open(dataRoot, &migrationError)) {
        if (migrationError == QStringLiteral("LEGACY_ROOT_CHOICE_REQUIRED") && legacyChoice) {
            const auto choice = legacyChoice(mMigrationStore.legacyChoiceSummary());
            if (!choice.has_value()) {
                emit startupFailed(QStringLiteral("LEGACY_ROOT_CHOICE_CANCELLED"));
                return false;
            }
            if (!mMigrationStore.resolveLegacyRoot(*choice, &migrationError)) {
                emit startupFailed(migrationError.isEmpty() ? QStringLiteral("LEGACY_ROOT_RESOLUTION_FAILED") : migrationError);
                return false;
            }
        } else {
            LogManager::instance()->error(QStringLiteral("Migration state prevents opening data: ") + migrationError);
            emit startupFailed(migrationError.isEmpty() ? QStringLiteral("STARTUP_MIGRATION_CHECK_FAILED") : migrationError);
            return false;
        }
    }
    dataRoot = mMigrationStore.activeRoot();

    // 4. Validate the configured root independently of migration history.
    // A missing database must never be silently recreated beside existing
    // diaries or sync artifacts, even if all migration metadata was removed.
    bool databaseExists = false;
    if (!TransferData::validateStartupRoot(dataRoot, &databaseExists, &migrationError)) {
        LogManager::instance()->error(QStringLiteral("Data validation prevents opening root: ") + migrationError);
        emit startupFailed(migrationError.isEmpty() ? QStringLiteral("STARTUP_ROOT_VALIDATION_FAILED") : migrationError);
        return false;
    }
    if (!databaseExists && mMigrationStore.requiresExistingDatabase()) {
        emit startupFailed(QStringLiteral("COMMITTED_DATABASE_MISSING"));
        return false;
    }

    mDbMgr.reset(new DatabaseManager());
    const auto dbPath = dataRoot + "/just_do.db";
    bool dbOpened = false;
    if (databaseExists) {
        dbOpened = mDbMgr->openExisting(dbPath);
    } else {
        // Avoid opening an unexpected path created after validation. Verify
        // schema again with existing-only access after initial creation.
        const QFileInfo current(dbPath);
        if (!current.exists() && !current.isSymLink() && !current.isJunction())
            dbOpened = mDbMgr->open(dbPath) && mDbMgr->openExisting(dbPath);
    }
    if (!dbOpened) {
        LogManager::instance()->error("数据库初始化失败");
        emit startupFailed(databaseExists ? QStringLiteral("STARTUP_DATABASE_REOPEN_FAILED")
                         : QStringLiteral("STARTUP_DATABASE_CREATE_FAILED"));
        return false;
    }
    LogManager::instance()->info("数据库初始化完成");

    if (!mMigrationStore.markDatabaseInitialized(&migrationError)) {
        mDbMgr->close();
        emit startupFailed(migrationError.isEmpty() ? QStringLiteral("STARTUP_DATABASE_MARK_FAILED") : migrationError);
        return false;
    }

    if (!mMigrationStore.finalizeStateLayout(&migrationError)) {
        mDbMgr->close();
        emit startupFailed(migrationError.isEmpty()
                           ? QStringLiteral("MIGRATION_STATE_ADOPTION_FAILED") : migrationError);
        return false;
    }

    // 5. FileManager
    mFileMgr.reset(new FileManager(dataRoot));
    LogManager::instance()->info("文件管理器初始化完成");

    // 6. DataManager
    mDataMgr.reset(new DataManager(mFileMgr.data(), mDbMgr.data()));
    mDataMgr->writeGate().restore(mMigrationStore.isLocked());
    LogManager::instance()->info("数据管理器初始化完成");

    // 7. HttpServer initialization is handled by service layer through startServer()

    mInitialized = true;
    LogManager::instance()->info("应用核心初始化完成");
    emit startupCompleted();
    return true;
}

void AppCore::shutdown()
{
    LogManager::instance()->info("应用正在关闭...");
    mInitialized = false;
    if (mDbMgr) {
        mDbMgr->close();
    }
}

ConfigManager *AppCore::configManager() const { return mConfigMgr.data(); }
LogManager *AppCore::logManager() const { return LogManager::instance(); }
DatabaseManager *AppCore::databaseManager() const { return mDbMgr.data(); }
FileManager *AppCore::fileManager() const { return mFileMgr.data(); }
DataManager *AppCore::dataManager() const { return mDataMgr.data(); }
