#pragma once

#include <QObject>
#include <QScopedPointer>
#include <functional>
#include <optional>
#include "MigrationStore.h"

class ConfigManager;
class LogManager;
class DatabaseManager;
class FileManager;
class DataManager;

class AppCore : public QObject
{
    Q_OBJECT
public:
    static AppCore *instance();

    using LegacyChoice = std::function<std::optional<bool>(const QString &summary)>;
    bool init(const LegacyChoice &legacyChoice = {});
    void shutdown();

    ConfigManager *configManager() const;
    LogManager *logManager() const;
    DatabaseManager *databaseManager() const;
    FileManager *fileManager() const;
    DataManager *dataManager() const;
    MigrationStore &migrationStore() { return mMigrationStore; }

signals:
    void startupCompleted();
    void startupFailed(QString reason);

private:
    explicit AppCore(QObject *parent = nullptr);

    QScopedPointer<ConfigManager> mConfigMgr;
    QScopedPointer<DatabaseManager> mDbMgr;
    QScopedPointer<FileManager> mFileMgr;
    QScopedPointer<DataManager> mDataMgr;
    MigrationStore mMigrationStore;
    bool mInitialized = false;
};
