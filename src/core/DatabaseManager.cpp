#include "DatabaseManager.h"
#include "common/Constants.h"

#include <QSqlQuery>
#include <QSqlError>
#include <QSqlRecord>
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <QUuid>

bool DatabaseManager::open(const QString &dbPath)
{
    // Ensure directory exists
    QFileInfo fi(dbPath);
    QDir().mkpath(fi.absolutePath());

    close();
    mDb = QSqlDatabase::addDatabase("QSQLITE", "justdid-" + QUuid::createUuid().toString());
    mDb.setDatabaseName(dbPath);
    if (!mDb.open()) {
        return false;
    }

    setPragmas();
    migrate();
    return true;
}

void DatabaseManager::close()
{
    if (!mDb.isValid()) return;
    const auto name = mDb.connectionName();
    mDb.close();
    mDb = QSqlDatabase();
    QSqlDatabase::removeDatabase(name);
}

bool DatabaseManager::openExisting(const QString &dbPath, bool enableWal)
{
    close();
    const QFileInfo file(dbPath);
    if (!file.isFile() || file.isSymLink() || file.isJunction()) return false;
    for (const auto &suffix : {QStringLiteral("-wal"), QStringLiteral("-shm"), QStringLiteral("-journal")}) {
        const QFileInfo sidecar(dbPath + suffix);
        if (sidecar.isSymLink() || sidecar.isJunction() ||
            (sidecar.exists() && !sidecar.isFile())) return false;
    }
    mDb = QSqlDatabase::addDatabase("QSQLITE", "justdid-" + QUuid::createUuid().toString());
    mDb.setConnectOptions("QSQLITE_OPEN_URI");
    mDb.setDatabaseName(QString::fromLatin1(
        QUrl::fromLocalFile(file.absoluteFilePath()).toEncoded()) + "?mode=rw");
    bool ready = false;
    if (mDb.open()) {
        QSqlQuery query(mDb);
        ready = query.exec("SELECT year, month, day, path, file_size, version FROM pc_daliy_report_index LIMIT 0")
            && query.exec("SELECT batch_id, dates, status FROM pc_batch_records LIMIT 0");
        if (ready && enableWal) {
            ready = query.exec("PRAGMA journal_mode=WAL") && query.next()
                && query.value(0).toString().compare("wal", Qt::CaseInsensitive) == 0;
        }
    }
    if (!ready) close();
    return ready;
}

bool DatabaseManager::checkpointAndClose(QString *error)
{
    const auto fail = [&](const QString &reason) {
        if (error) *error = reason;
        return false;
    };
    if (!mDb.isOpen()) return fail(QStringLiteral("DATABASE_NOT_OPEN"));
    bool pending = false;
    if (!hasPendingBatches(pending) || pending)
        return fail(QStringLiteral("SYNC_BATCH_PENDING_OR_UNREADABLE"));
    bool checkpointed = false;
    {
        QSqlQuery query(mDb);
        checkpointed = query.exec("PRAGMA wal_checkpoint(TRUNCATE)") && query.next()
            && query.value(0).toInt() == 0
            && query.value(1).toInt() == query.value(2).toInt();
    }
    if (!checkpointed) return fail(QStringLiteral("DATABASE_CHECKPOINT_FAILED"));
    const QString dbPath = QUrl(mDb.databaseName()).isLocalFile()
        ? QUrl(mDb.databaseName()).toLocalFile() : mDb.databaseName();
    close();
    // A remaining WAL/journal may belong to another connection. Never unlink it.
    for (const auto &suffix : {QStringLiteral("-wal"), QStringLiteral("-shm"), QStringLiteral("-journal")}) {
        const QFileInfo sidecar(dbPath + suffix);
        if (sidecar.exists() || sidecar.isSymLink() || sidecar.isJunction())
            return fail(QStringLiteral("DATABASE_SIDECAR_REMAINS"));
    }
    return true;
}

bool DatabaseManager::checkpointExisting(const QString &dbPath, QString *error)
{
    DatabaseManager manager;
    if (!manager.openExisting(dbPath, false)) {
        if (error) *error = QStringLiteral("DATABASE_OPEN_EXISTING_FAILED");
        return false;
    }
    return manager.checkpointAndClose(error);
}

void DatabaseManager::setPragmas()
{
    QSqlQuery query(mDb);
    query.exec("PRAGMA journal_mode=WAL");
}

void DatabaseManager::migrate()
{
    QSqlQuery query(mDb);
    query.exec(
        "CREATE TABLE IF NOT EXISTS pc_daliy_report_index ("
        "  year INTEGER NOT NULL,"
        "  month INTEGER NOT NULL,"
        "  day INTEGER NOT NULL,"
        "  path TEXT NOT NULL,"
        "  file_size INTEGER NOT NULL,"
        "  version INTEGER NOT NULL DEFAULT 1,"
        "  PRIMARY KEY (year, month, day)"
        ")");

    query.exec(
        "CREATE TABLE IF NOT EXISTS pc_batch_records ("
        "  batch_id TEXT PRIMARY KEY,"
        "  dates TEXT NOT NULL,"
        "  status TEXT NOT NULL"
        ")");

    // 旧表直接删除，数据不迁移
    query.exec("DROP TABLE IF EXISTS pc_processed_batches");
}

std::optional<IndexEntry> DatabaseManager::getIndexEntry(int year, int month, int day)
{
    QSqlQuery query(mDb);
    query.prepare("SELECT year, month, day, path, file_size, version "
                  "FROM pc_daliy_report_index WHERE year=? AND month=? AND day=?");
    query.addBindValue(year);
    query.addBindValue(month);
    query.addBindValue(day);

    if (query.exec() && query.next()) {
        IndexEntry e;
        e.year = query.value(0).toInt();
        e.month = query.value(1).toInt();
        e.day = query.value(2).toInt();
        e.path = query.value(3).toString();
        e.fileSize = query.value(4).toLongLong();
        e.version = query.value(5).toInt();
        return e;
    }
    return std::nullopt;
}

void DatabaseManager::upsertIndexEntry(int year, int month, int day, const QString &path, qint64 fileSize)
{
    QSqlQuery query(mDb);
    query.prepare("INSERT OR REPLACE INTO pc_daliy_report_index "
                  "(year, month, day, path, file_size, version) "
                  "VALUES (?, ?, ?, ?, ?, "
                  "  COALESCE((SELECT version FROM pc_daliy_report_index "
                  "            WHERE year=? AND month=? AND day=?), 1)"
                  ")");
    query.addBindValue(year);
    query.addBindValue(month);
    query.addBindValue(day);
    query.addBindValue(path);
    query.addBindValue(fileSize);
    query.addBindValue(year);
    query.addBindValue(month);
    query.addBindValue(day);
    query.exec();
}

QList<IndexEntry> DatabaseManager::getIndexByMonth(int year, int month)
{
    QList<IndexEntry> result;
    QSqlQuery query(mDb);
    query.prepare("SELECT year, month, day, path, file_size, version "
                  "FROM pc_daliy_report_index WHERE year=? AND month=? "
                  "ORDER BY day");
    query.addBindValue(year);
    query.addBindValue(month);

    if (query.exec()) {
        while (query.next()) {
            IndexEntry e;
            e.year = query.value(0).toInt();
            e.month = query.value(1).toInt();
            e.day = query.value(2).toInt();
            e.path = query.value(3).toString();
            e.fileSize = query.value(4).toLongLong();
            e.version = query.value(5).toInt();
            result.append(e);
        }
    }
    return result;
}

bool DatabaseManager::getIndexByDates(const QList<QDate> &dates, QList<IndexEntry> &out)
{
    out.clear();
    if (dates.isEmpty())
        return true;

    QStringList placeholders;
    for (const auto &date : dates)
        placeholders.append("(?,?,?)");

    QSqlQuery query(mDb);
    query.prepare("SELECT year, month, day, path, file_size, version "
                  "FROM pc_daliy_report_index "
                  "WHERE (year, month, day) IN (" + placeholders.join(",") + ") "
                  "ORDER BY year, month, day");
    for (const auto &date : dates) {
        query.addBindValue(date.year());
        query.addBindValue(date.month());
        query.addBindValue(date.day());
    }

    if (!query.exec())
        return false;

    while (query.next()) {
        IndexEntry e;
        e.year = query.value(0).toInt();
        e.month = query.value(1).toInt();
        e.day = query.value(2).toInt();
        e.path = query.value(3).toString();
        e.fileSize = query.value(4).toLongLong();
        e.version = query.value(5).toInt();
        out.append(e);
    }
    return true;
}

bool DatabaseManager::getIndexOlderThan(const QDate &threshold, QList<IndexEntry> &out)
{
    out.clear();
    QSqlQuery query(mDb);
    query.prepare("SELECT year, month, day, path, file_size, version "
                  "FROM pc_daliy_report_index "
                  "WHERE (year < ?) OR (year = ? AND month < ?) OR (year = ? AND month = ? AND day < ?) "
                  "ORDER BY year, month, day");
    query.addBindValue(threshold.year());
    query.addBindValue(threshold.year());
    query.addBindValue(threshold.month());
    query.addBindValue(threshold.year());
    query.addBindValue(threshold.month());
    query.addBindValue(threshold.day());

    if (!query.exec())
        return false;

    while (query.next()) {
        IndexEntry e;
        e.year = query.value(0).toInt();
        e.month = query.value(1).toInt();
        e.day = query.value(2).toInt();
        e.path = query.value(3).toString();
        e.fileSize = query.value(4).toLongLong();
        e.version = query.value(5).toInt();
        out.append(e);
    }
    return true;
}

bool DatabaseManager::updateWithVersion(int year, int month, int day, const QString &path,
                                         qint64 fileSize, int expectedVersion)
{
    QSqlQuery query(mDb);
    query.prepare("UPDATE pc_daliy_report_index "
                  "SET path=?, file_size=?, version=version+1 "
                  "WHERE year=? AND month=? AND day=? AND version=?");
    query.addBindValue(path);
    query.addBindValue(fileSize);
    query.addBindValue(year);
    query.addBindValue(month);
    query.addBindValue(day);
    query.addBindValue(expectedVersion);

    return query.exec() && query.numRowsAffected() > 0;
}

void DatabaseManager::removeIndexEntry(int year, int month, int day)
{
    QSqlQuery query(mDb);
    query.prepare("DELETE FROM pc_daliy_report_index WHERE year=? AND month=? AND day=?");
    query.addBindValue(year);
    query.addBindValue(month);
    query.addBindValue(day);
    query.exec();
}

QString DatabaseManager::getBatchStatus(const QString &batchId)
{
    QSqlQuery query(mDb);
    query.prepare("SELECT status FROM pc_batch_records WHERE batch_id=?");
    query.addBindValue(batchId);

    if (query.exec() && query.next()) {
        return query.value(0).toString();
    }
    return {};
}

void DatabaseManager::insertBatchRecord(const QString &batchId, const QString &dates,
                                        const QString &status)
{
    QSqlQuery query(mDb);
    query.prepare("INSERT OR IGNORE INTO pc_batch_records (batch_id, dates, status) VALUES (?, ?, ?)");
    query.addBindValue(batchId);
    query.addBindValue(dates);
    query.addBindValue(status);
    query.exec();
}

void DatabaseManager::updateBatchStatus(const QString &batchId, const QString &status)
{
    QSqlQuery query(mDb);
    query.prepare("UPDATE pc_batch_records SET status=? WHERE batch_id=?");
    query.addBindValue(status);
    query.addBindValue(batchId);
    query.exec();
}

QStringList DatabaseManager::getBatchDates(const QString &batchId)
{
    QSqlQuery query(mDb);
    query.prepare("SELECT dates FROM pc_batch_records WHERE batch_id=?");
    query.addBindValue(batchId);

    if (query.exec() && query.next()) {
        return query.value(0).toString().split(",", Qt::SkipEmptyParts);
    }
    return {};
}

QList<QPair<QString, QString>> DatabaseManager::getCoveringBatches()
{
    QList<QPair<QString, QString>> result;
    if (!getCoveringBatches(result)) return {};
    return result;
}

bool DatabaseManager::getCoveringBatches(QList<QPair<QString, QString>> &out)
{
    out.clear();
    QSqlQuery query(mDb);
    query.prepare("SELECT batch_id, dates FROM pc_batch_records WHERE status=?");
    query.addBindValue(Constants::BATCH_STATUS_COVERING);
    if (!query.exec()) return false;
    while (query.next()) out.append({query.value(0).toString(), query.value(1).toString()});
    if (query.lastError().isValid()) {
        out.clear();
        return false;
    }
    return true;
}

bool DatabaseManager::hasPendingBatches(bool &out)
{
    QSqlQuery query(mDb);
    query.prepare("SELECT COUNT(*) FROM pc_batch_records WHERE status<>?");
    query.addBindValue(Constants::BATCH_STATUS_DONE);

    if (!query.exec() || !query.next())
        return false;
    out = query.value(0).toInt() > 0;
    return true;
}
