#include "MigrationData.h"
#include "FileManager.h"
#include "common/Constants.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStringDecoder>
#include <QUuid>
#include <algorithm>
#include <limits>

namespace MigrationData {
namespace {

constexpr qint64 MaximumDayBytes = 64 * 1024 * 1024;
constexpr qint64 MaximumMetadataBytes = 64 * 1024 * 1024;

struct Day {
    QString path;
    qint64 bytes = 0;
    int version = 1;
};
using Index = QMap<QDate, Day>;
using Batches = QMap<QString, QSet<QString>>;

bool fail(QString *error, const char *code)
{
    if (error) *error = QString::fromLatin1(code);
    return false;
}

bool linked(const QFileInfo &info)
{
    return info.isSymLink() || info.isJunction();
}

bool containsPath(const QString &parent, const QString &child)
{
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    const QString prefix = parent.endsWith('/') ? parent : parent + '/';
    return child.compare(parent, sensitivity) == 0 || child.startsWith(prefix, sensitivity);
}

bool disjoint(const QString &a, const QString &b)
{
    return !containsPath(a, b) && !containsPath(b, a);
}

QString existingRoot(const QString &path)
{
    if (path.trimmed().isEmpty()) return {};
    const QFileInfo info(path);
    if (!info.isDir() || linked(info)) return {};
    return QDir::fromNativeSeparators(info.canonicalFilePath());
}

// Resolve the nearest existing ancestor first, so a sibling path cannot alias a live root.
QString freshRoot(const QString &path)
{
    if (path.trimmed().isEmpty()) return {};
    QString cursor = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    QStringList tail;
    for (;;) {
        const QFileInfo info(cursor);
        if (linked(info)) return {};
        if (info.exists()) {
            const QString base = existingRoot(cursor);
            if (base.isEmpty()) return {};
            if (tail.isEmpty() && !QDir(base).entryList(
                    QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty())
                return {};
            return QDir::cleanPath(QDir(base).filePath(tail.join('/')));
        }
        const QString parent = info.absolutePath();
        if (parent == cursor || info.fileName().isEmpty()) return {};
        tail.prepend(info.fileName());
        cursor = parent;
    }
}

QString dayPath(const QDate &date)
{
    return QStringLiteral("data/") + date.toString(QStringLiteral("yyyy/MM/dd")) + QStringLiteral(".txt");
}

bool readBytes(const QString &path, qint64 limit, QByteArray &bytes)
{
    const QFileInfo info(path);
    if (!info.isFile() || linked(info) || info.size() > limit) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    bytes = file.read(limit + 1);
    return file.error() == QFileDevice::NoError && file.atEnd() && bytes.size() == info.size()
        && bytes.size() <= limit;
}

bool saveBytes(const QString &path, const QByteArray &bytes)
{
    const QFileInfo info(path);
    if (linked(info) || info.exists() || !QDir().mkpath(info.absolutePath())) return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QByteArray serializeOrdered(const QList<DailyRecord> &records)
{
    if (records.isEmpty()) return {};
    QStringList blocks;
    blocks.reserve(records.size());
    for (const auto &record : records)
        blocks.append(record.time + '\n' + record.content);
    return (blocks.join(QStringLiteral("\n\n")) + '\n').toUtf8();
}

bool strictDay(const QByteArray &bytes, QList<DailyRecord> &records)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString normalized = decoder.decode(bytes);
    if (decoder.hasError() || normalized.contains(QChar(u'\0'))) return false;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace('\r', '\n');
    records = FileManager::parseContent(normalized);
    const QByteArray canonical = serializeOrdered(records);
    // Accept the existing Windows CRLF layout and a missing final newline, never lossy parsing.
    const QByteArray comparable = normalized.toUtf8();
    return comparable == canonical
        || (!canonical.isEmpty() && comparable == canonical.first(canonical.size() - 1));
}

bool sameRecords(const QList<DailyRecord> &a, const QList<DailyRecord> &b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](const DailyRecord &left, const DailyRecord &right) {
            return left.time == right.time && left.content == right.content;
        });
}

bool scanDays(const QString &root, Index &index, QString *error)
{
    static const QRegularExpression yearRe(QStringLiteral("^[0-9]{4}$"));
    static const QRegularExpression monthRe(QStringLiteral("^[0-9]{2}$"));
    static const QRegularExpression filenameRe(QStringLiteral("^([0-9]{2})\\.txt$"));
    const QFileInfo dataInfo(QDir(root).filePath(QStringLiteral("data")));
    if (linked(dataInfo)) return fail(error, "INVALID_DATA_PATH");
    if (!dataInfo.exists()) return true;
    if (!dataInfo.isDir() || !dataInfo.isReadable()) return fail(error, "INVALID_DATA_PATH");
    const auto children = [](const QDir &dir) {
        return dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    };
    for (const auto &year : children(QDir(dataInfo.absoluteFilePath()))) {
        if (!yearRe.match(year.fileName()).hasMatch()) continue;
        if (!year.isDir() || linked(year) || !year.isReadable()) return fail(error, "INVALID_DATA_PATH");
        for (const auto &month : children(QDir(year.absoluteFilePath()))) {
            if (!monthRe.match(month.fileName()).hasMatch()) continue;
            if (!month.isDir() || linked(month) || !month.isReadable()) return fail(error, "INVALID_DATA_PATH");
            for (const auto &day : children(QDir(month.absoluteFilePath()))) {
                const auto match = filenameRe.match(day.fileName());
                if (!match.hasMatch()) continue; // Never export temporary files and batch snapshots.
                const QDate date(year.fileName().toInt(), month.fileName().toInt(), match.captured(1).toInt());
                if (!date.isValid() || !day.isFile() || linked(day) || day.size() > MaximumDayBytes)
                    return fail(error, "INVALID_DAY_FILE");
                index.insert(date, {dayPath(date), day.size(), 1});
            }
        }
    }
    return true;
}

class Connection {
public:
    explicit Connection(const QString &path, bool readOnly)
        : name(QStringLiteral("justdid_migration_") + QUuid::createUuid().toString(QUuid::WithoutBraces)),
          db(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name))
    {
        if (readOnly) db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        db.setDatabaseName(path);
        db.open();
    }

    ~Connection()
    {
        db.close();
        db = QSqlDatabase();
        QSqlDatabase::removeDatabase(name);
    }

    QString name;
    QSqlDatabase db;
};

bool validBatchId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9-]{1,128}$"));
    return pattern.match(id).hasMatch();
}

bool validBatchDate(const QString &value)
{
    const QDate date = QDate::fromString(value, QStringLiteral("yyyyMMdd"));
    return date.isValid() && date.toString(QStringLiteral("yyyyMMdd")) == value;
}

bool loadActive(const QString &root, Index &days, Batches &batches, bool strictIndex, QString *error)
{
    if (!scanDays(root, days, error)) return false;
    const QFileInfo database(QDir(root).filePath(QStringLiteral("just_do.db")));
    if (!database.isFile() || linked(database)) return fail(error, "SOURCE_DB_UNAVAILABLE");
    Connection conn(database.absoluteFilePath(), true);
    if (!conn.db.isOpen()) return fail(error, "SOURCE_DB_UNAVAILABLE");
    QSqlQuery q(conn.db);
    if (!q.exec(QStringLiteral("SELECT batch_id, dates, status FROM pc_batch_records")))
        return fail(error, "SYNC_STATE_UNKNOWN");
    while (q.next()) {
        if (q.value(2).toString() != QString::fromUtf8(Constants::BATCH_STATUS_DONE))
            return fail(error, "SYNC_BATCH_PENDING");
        const QString id = q.value(0).toString();
        if (!validBatchId(id) || batches.contains(id)) return fail(error, "INVALID_BATCH_METADATA");
        QSet<QString> dates;
        for (const QString &value : q.value(1).toString().split(',', Qt::SkipEmptyParts)) {
            if (!validBatchDate(value)) return fail(error, "INVALID_BATCH_METADATA");
            dates.insert(value);
        }
        batches.insert(id, dates);
    }
    if (q.lastError().isValid()) return fail(error, "SYNC_STATE_UNKNOWN");

    if (!q.exec(QStringLiteral("SELECT year, month, day, path, file_size, version FROM pc_daliy_report_index")))
        return fail(error, "INDEX_READ_FAILED");
    QSet<QDate> indexed;
    while (q.next()) {
        const QDate date(q.value(0).toInt(), q.value(1).toInt(), q.value(2).toInt());
        auto found = days.find(date);
        const int version = q.value(5).toInt();
        if (!date.isValid() || indexed.contains(date) || version < 1 || found == days.end())
            return fail(error, "INDEX_FILE_MISMATCH");
        const QString indexedPath = QDir::fromNativeSeparators(q.value(3).toString());
        if ((strictIndex && indexedPath != found->path)
            || (strictIndex && q.value(4).toLongLong() != found->bytes))
            return fail(error, "INDEX_FILE_MISMATCH");
        found->version = version;
        indexed.insert(date);
    }
    if (q.lastError().isValid()) return fail(error, "INDEX_READ_FAILED");
    if (strictIndex && indexed.size() != days.size()) return fail(error, "INDEX_FILE_MISMATCH");
    return true;
}

QJsonDocument readJson(const QString &path)
{
    QByteArray bytes;
    return readBytes(path, MaximumMetadataBytes, bytes) ? QJsonDocument::fromJson(bytes) : QJsonDocument();
}

QJsonDocument jsonEntries(const QJsonArray &entries)
{
    return QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("entries"), entries}});
}

bool readEntries(const QString &path, QJsonArray &entries)
{
    const auto doc = readJson(path);
    if (!doc.isObject()) return false;
    const QJsonObject object = doc.object();
    const auto entriesValue = object.value(QStringLiteral("entries"));
    if (object.value(QStringLiteral("version")).toInt(-1) != 1 || !entriesValue.isArray()) return false;
    entries = entriesValue.toArray();
    return true;
}

bool loadSnapshot(const QString &root, Index &days, Batches &batches, QString *error)
{
    if (!scanDays(root, days, error)) return false;
    const QString metadata = QDir(root).filePath(QStringLiteral("metadata"));
    if (linked(QFileInfo(metadata))) return fail(error, "INVALID_SNAPSHOT_METADATA");
    QJsonArray entries;
    if (!readEntries(QDir(metadata).filePath(QStringLiteral("index.json")), entries))
        return fail(error, "INVALID_SNAPSHOT_INDEX");
    QSet<QDate> indexed;
    for (const auto &value : entries) {
        const auto obj = value.toObject();
        const auto dateText = obj.value(QStringLiteral("date")).toString();
        const auto date = QDate::fromString(dateText, Qt::ISODate);
        auto found = days.find(date);
        const int version = obj.value(QStringLiteral("version")).toInt(-1);
        if (!date.isValid() || date.toString(Qt::ISODate) != dateText || found == days.end()
            || indexed.contains(date) || version < 1
            || obj.value(QStringLiteral("path")).toString() != found->path
            || obj.value(QStringLiteral("bytes")).toInteger(-1) != found->bytes)
            return fail(error, "INVALID_SNAPSHOT_INDEX");
        found->version = version;
        indexed.insert(date);
    }
    if (indexed.size() != days.size()) return fail(error, "INVALID_SNAPSHOT_INDEX");
    if (!readEntries(QDir(metadata).filePath(QStringLiteral("completed-batches.json")), entries))
        return fail(error, "INVALID_BATCH_METADATA");
    for (const auto &value : entries) {
        const auto obj = value.toObject();
        const auto id = obj.value(QStringLiteral("batchId")).toString();
        const auto dateArray = obj.value(QStringLiteral("dates"));
        if (!validBatchId(id) || batches.contains(id) || !dateArray.isArray())
            return fail(error, "INVALID_BATCH_METADATA");
        QSet<QString> dates;
        for (const auto &date : dateArray.toArray()) {
            if (!validBatchDate(date.toString())) return fail(error, "INVALID_BATCH_METADATA");
            dates.insert(date.toString());
        }
        batches.insert(id, dates);
    }
    return true;
}

QStringList sortedDates(const QSet<QString> &dates)
{
    QStringList result = dates.values();
    std::sort(result.begin(), result.end());
    return result;
}

bool writeIndex(const QString &root, const Index &days, const Batches &batches, QString *error)
{
    Connection conn(QDir(root).filePath(QStringLiteral("just_do.db")), false);
    if (!conn.db.isOpen() || !conn.db.transaction()) return fail(error, "CANDIDATE_DB_WRITE_FAILED");
    QSqlQuery q(conn.db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE pc_daliy_report_index (year INTEGER NOT NULL, month INTEGER NOT NULL, "
            "day INTEGER NOT NULL, path TEXT NOT NULL, file_size INTEGER NOT NULL, "
            "version INTEGER NOT NULL DEFAULT 1, PRIMARY KEY (year, month, day))"))
        || !q.exec(QStringLiteral(
            "CREATE TABLE pc_batch_records (batch_id TEXT PRIMARY KEY, dates TEXT NOT NULL, status TEXT NOT NULL)"))
        || !q.prepare(QStringLiteral("INSERT INTO pc_daliy_report_index VALUES (?,?,?,?,?,?)")))
        return fail(error, "CANDIDATE_DB_WRITE_FAILED");
    for (auto i = days.cbegin(); i != days.cend(); ++i) {
        q.bindValue(0, i.key().year());
        q.bindValue(1, i.key().month());
        q.bindValue(2, i.key().day());
        q.bindValue(3, i->path);
        q.bindValue(4, i->bytes);
        q.bindValue(5, i->version);
        if (!q.exec()) return fail(error, "CANDIDATE_DB_WRITE_FAILED");
    }
    if (!q.prepare(QStringLiteral("INSERT INTO pc_batch_records VALUES (?,?,?)")))
        return fail(error, "CANDIDATE_DB_WRITE_FAILED");
    for (auto i = batches.cbegin(); i != batches.cend(); ++i) {
        q.bindValue(0, i.key());
        QString dates = sortedDates(i.value()).join(',');
        if (dates.isNull()) dates = QStringLiteral("");
        q.bindValue(1, dates);
        q.bindValue(2, QString::fromUtf8(Constants::BATCH_STATUS_DONE));
        if (!q.exec()) return fail(error, "CANDIDATE_DB_WRITE_FAILED");
    }
    q.finish();
    return conn.db.commit() || fail(error, "CANDIDATE_DB_WRITE_FAILED");
}

} // namespace

bool createSnapshot(const QString &activeRoot, const QString &freshSnapshotRoot, QString *error)
{
    if (error) error->clear();
    const QString active = existingRoot(activeRoot);
    const QString snapshot = freshRoot(freshSnapshotRoot);
    if (active.isEmpty() || snapshot.isEmpty() || !disjoint(active, snapshot))
        return fail(error, "INVALID_ROOT");
    Index days;
    Batches batches;
    if (!loadActive(active, days, batches, false, error)) return false;
    if (!QDir().mkpath(snapshot)) return fail(error, "STAGING_WRITE_FAILED");

    QJsonArray index;
    for (auto i = days.cbegin(); i != days.cend(); ++i) {
        QByteArray bytes;
        QList<DailyRecord> records;
        if (!readBytes(QDir(active).filePath(i->path), MaximumDayBytes, bytes)
            || bytes.size() != i->bytes || !strictDay(bytes, records))
            return fail(error, "INVALID_DAY_FILE");
        if (!saveBytes(QDir(snapshot).filePath(i->path), bytes))
            return fail(error, "STAGING_WRITE_FAILED");
        index.append(QJsonObject{
            {QStringLiteral("date"), i.key().toString(Qt::ISODate)},
            {QStringLiteral("path"), i->path},
            {QStringLiteral("bytes"), i->bytes},
            {QStringLiteral("version"), i->version}});
    }
    QJsonArray ledger;
    for (auto i = batches.cbegin(); i != batches.cend(); ++i) {
        ledger.append(QJsonObject{{QStringLiteral("batchId"), i.key()},
            {QStringLiteral("dates"), QJsonArray::fromStringList(sortedDates(i.value()))}});
    }
    const QByteArray encodedIndex = jsonEntries(index).toJson(QJsonDocument::Compact);
    const QByteArray encodedLedger = jsonEntries(ledger).toJson(QJsonDocument::Compact);
    if (encodedIndex.size() > MaximumMetadataBytes || encodedLedger.size() > MaximumMetadataBytes)
        return fail(error, "METADATA_TOO_LARGE");
    if (!saveBytes(QDir(snapshot).filePath(QStringLiteral("metadata/index.json")), encodedIndex)
        || !saveBytes(QDir(snapshot).filePath(QStringLiteral("metadata/completed-batches.json")), encodedLedger))
        return fail(error, "STAGING_WRITE_FAILED");
    return true;
}

bool buildCandidate(const QString &activeRoot, const QString &verifiedSnapshotRoot,
                    const QString &freshCandidateRoot, Counts *counts, QString *error)
{
    if (error) error->clear();
    if (counts) *counts = {};
    const QString active = existingRoot(activeRoot);
    const QString snapshot = existingRoot(verifiedSnapshotRoot);
    const QString candidate = freshRoot(freshCandidateRoot);
    if (active.isEmpty() || snapshot.isEmpty() || candidate.isEmpty() || !disjoint(active, snapshot)
        || !disjoint(active, candidate) || !disjoint(snapshot, candidate))
        return fail(error, "INVALID_ROOT");
    Index base, incoming, result;
    Batches batches, otherBatches;
    if (!loadActive(active, base, batches, false, error)
        || !loadSnapshot(snapshot, incoming, otherBatches, error)) return false;
    if (!QDir().mkpath(candidate)) return fail(error, "STAGING_WRITE_FAILED");
    Counts summary;
    for (auto i = otherBatches.cbegin(); i != otherBatches.cend(); ++i) {
        if (batches.contains(i.key())) ++summary.overlappingBatches;
        batches[i.key()].unite(i.value());
    }

    QMap<QDate, Day> dates = base;
    for (auto i = incoming.cbegin(); i != incoming.cend(); ++i)
        if (!dates.contains(i.key())) dates.insert(i.key(), i.value());
    for (auto i = dates.cbegin(); i != dates.cend(); ++i) {
        auto oldDay = base.constFind(i.key());
        auto newDay = incoming.constFind(i.key());
        const QString path = i->path;
        QByteArray oldBytes, newBytes;
        QList<DailyRecord> oldRecords, newRecords;
        if (oldDay != base.cend()
            && (!readBytes(QDir(active).filePath(path), MaximumDayBytes, oldBytes)
                || oldBytes.size() != oldDay->bytes || !strictDay(oldBytes, oldRecords)))
            return fail(error, "INVALID_DAY_FILE");
        if (newDay != incoming.cend()
            && (!readBytes(QDir(snapshot).filePath(path), MaximumDayBytes, newBytes)
                || newBytes.size() != newDay->bytes || !strictDay(newBytes, newRecords)))
            return fail(error, "INVALID_DAY_FILE");

        const bool changes = !newRecords.isEmpty();
        summary.existing += oldRecords.size();
        summary.added += newRecords.size();
        if (changes) ++summary.affectedDays;
        if (oldDay != base.cend() && changes && oldDay->version == std::numeric_limits<int>::max())
            return fail(error, "INDEX_VERSION_EXHAUSTED");
        int version = oldDay == base.cend() ? 1 : oldDay->version + (changes ? 1 : 0);
        QList<DailyRecord> merged = oldRecords;
        merged.append(newRecords);
        QByteArray encoded = oldBytes;
        if (oldDay == base.cend() || changes) {
            std::stable_sort(merged.begin(), merged.end(),
                [](const DailyRecord &left, const DailyRecord &right) { return left.time < right.time; });
            encoded = serializeOrdered(merged);
        }
        if (encoded.size() > MaximumDayBytes) return fail(error, "DAY_TOO_LARGE");
        const QString output = QDir(candidate).filePath(path);
        if (!saveBytes(output, encoded)) return fail(error, "STAGING_WRITE_FAILED");
        QByteArray reread;
        QList<DailyRecord> actual;
        if (!readBytes(output, MaximumDayBytes, reread) || reread != encoded
            || !strictDay(reread, actual) || !sameRecords(merged, actual))
            return fail(error, "CANDIDATE_VERIFICATION_FAILED");
        result.insert(i.key(), {path, encoded.size(), version});
    }
    summary.total = summary.existing + summary.added;
    if (!writeIndex(candidate, result, batches, error) || !validateCandidate(candidate, error))
        return false;
    if (counts) *counts = summary;
    return true;
}

bool validateCandidate(const QString &candidateRoot, QString *error)
{
    if (error) error->clear();
    const QString root = existingRoot(candidateRoot);
    if (root.isEmpty()) return fail(error, "INVALID_ROOT");
    Index days;
    Batches batches;
    if (!loadActive(root, days, batches, true, error)) return false;
    for (const Day &day : days) {
        QByteArray bytes;
        QList<DailyRecord> records;
        if (!readBytes(QDir(root).filePath(day.path), MaximumDayBytes, bytes)
            || bytes.size() != day.bytes || !strictDay(bytes, records))
            return fail(error, "CANDIDATE_VERIFICATION_FAILED");
    }
    return true;
}

} // namespace MigrationData
