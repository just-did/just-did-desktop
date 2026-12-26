#include "TransferData.h"
#include "FileManager.h"
#include "DatabaseManager.h"
#include "common/Constants.h"

#include <QDate>
#include <QCryptographicHash>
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
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace TransferData {
namespace {
#ifdef Q_OS_WIN
QString nativeLongPath(const QString &path)
{
    const auto native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const QString slash(QLatin1Char(92));
    const auto prefix = slash + slash + "?" + slash;
    if (native.startsWith(prefix)) return native;
    if (native.startsWith(slash + slash))
        return prefix + "UNC" + slash + native.mid(2);
    return prefix + native;
}
#endif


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
    if (info.isSymLink() || info.isJunction()) return true;
#ifdef Q_OS_WIN
    const auto native = nativeLongPath(info.absoluteFilePath());
    const auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return false;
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

// Reject lexical traversal and a reparse point anywhere in the directory chain,
// rather than only checking the final directory (canonical resolution alone
// would otherwise disguise an unsafe alias).
bool safePathChain(const QString &path)
{
    if (path.trimmed().isEmpty() || QDir::fromNativeSeparators(path).split('/').contains(QStringLiteral("..")))
        return false;
    QString cursor = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    for (;;) {
        const QFileInfo info(cursor);
        if (linked(info) || (info.exists() && !info.isDir())) return false;
        const QString parent = info.absolutePath();
        if (parent == cursor) break;
        cursor = parent;
    }
    return true;
}

bool sameResolvedPath(const QString &a, const QString &b)
{
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}

enum class InternalPath { Snapshot, Candidate };

bool allowedWorkingPath(const QString &active, const QString &work, InternalPath kind)
{
    if (disjoint(active, work)) return true;
    if (sameResolvedPath(active, work) || !containsPath(active, work)) return false;
    const QString rel = QDir(active).relativeFilePath(work);
    static const QString uuid = QStringLiteral("(?!00000000-0000-0000-0000-000000000000)[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}");
#ifdef Q_OS_WIN
    constexpr auto options = QRegularExpression::CaseInsensitiveOption;
#else
    constexpr auto options = QRegularExpression::NoPatternOption;
#endif
    static const QRegularExpression snapshot(QStringLiteral("\\A\\.justdid/tasks/") + uuid
        + QStringLiteral("/(?:snapshot|snapshot-") + uuid
        + QStringLiteral("|export-[A-Za-z0-9]{6}/snapshot)\\z"), options);
    static const QRegularExpression candidate(QStringLiteral("\\A\\.justdid/replacement/stage-") + uuid
        + QStringLiteral("\\z"), options);
    return (kind == InternalPath::Snapshot ? snapshot : candidate).match(rel).hasMatch();
}

QString existingRoot(const QString &path)
{
    if (!safePathChain(path)) return {};
    const QFileInfo info(path);
    if (!info.isDir() || linked(info)) return {};
    const auto canonical = QDir::fromNativeSeparators(info.canonicalFilePath());
    const auto absolute = QDir::cleanPath(QDir::fromNativeSeparators(info.absoluteFilePath()));
    return sameResolvedPath(canonical, absolute) ? canonical : QString{};
}


// Resolve the nearest existing ancestor first, so a sibling path cannot alias a live root.
QString freshRoot(const QString &path)
{
    if (!safePathChain(path)) return {};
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
    if (strictIndex) {
        if (!q.exec(QStringLiteral("PRAGMA quick_check")) || !q.next()
            || q.value(0).toString() != QStringLiteral("ok") || q.next())
            return fail(error, "SOURCE_DB_INTEGRITY_FAILED");
    }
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

struct TreeEntry {
    bool dir = false;
    QByteArray hash;
};
using Tree = QMap<QString, TreeEntry>;

bool inspectTree(const QString &root, Tree &tree, QString *error, const QString &rel = QStringLiteral("data"))
{
    const QFileInfo info(QDir(root).filePath(rel));
    if (linked(info)) return fail(error, "UNSAFE_DATA_PATH");
    if (!info.exists() && rel == QStringLiteral("data")) return true;
    if (!info.isDir() || !info.isReadable()) return fail(error, "INVALID_DATA_PATH");
    static const QRegularExpression temp(QStringLiteral("(?:\\.tmp(?:$|[-.])|\\.pending(?:$|[-.])|^.+-[0-9]{2}\\.txt$)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto entries = QDir(info.absoluteFilePath()).entryInfoList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto &child : entries) {
        const auto path = rel + '/' + child.fileName();
        if (linked(child) || temp.match(child.fileName()).hasMatch())
            return fail(error, "UNSAFE_OR_PENDING_DATA_ENTRY");
        if (child.isDir()) {
            tree.insert(path, {true, {}});
            if (!inspectTree(root, tree, error, path)) return false;
        } else {
            QFile file(child.absoluteFilePath());
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!child.isFile() || !file.open(QIODevice::ReadOnly) || !hash.addData(&file)
                || !file.atEnd() || file.error() != QFileDevice::NoError || file.pos() != child.size())
                return fail(error, "INVALID_DATA_PATH");
            tree.insert(path, {false, hash.result()});
        }
    }
    return true;
}

void field(QCryptographicHash &hash, const QByteArray &bytes)
{
    hash.addData(QByteArray::number(bytes.size()) + ':');
    hash.addData(bytes);
}

QString logicalDigest(const Index &days, const Batches &batches, const Tree &tree, bool initialized = true)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    field(hash, initialized ? QByteArray("initialized") : QByteArray("empty"));
    for (auto i = tree.cbegin(); i != tree.cend(); ++i) {
        field(hash, i.key().toUtf8());
        field(hash, i->dir ? QByteArray("dir") : QByteArray("file"));
        field(hash, i->hash);
    }
    field(hash, QByteArray("index"));
    for (const auto &day : days) {
        field(hash, day.path.toUtf8());
        field(hash, QByteArray::number(day.bytes));
        field(hash, QByteArray::number(day.version));
    }
    field(hash, QByteArray("ledger"));
    for (auto i = batches.cbegin(); i != batches.cend(); ++i) {
        field(hash, i.key().toUtf8());
        field(hash, sortedDates(i.value()).join(',').toUtf8());
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool readDay(const QString &root, const Day &day, QList<DailyRecord> &records, QString *error)
{
    QByteArray bytes;
    if (!readBytes(QDir(root).filePath(day.path), MaximumDayBytes, bytes)
        || bytes.size() != day.bytes || !strictDay(bytes, records))
        return fail(error, "INVALID_DAY_FILE");
    return true;
}

bool inspectActive(const QString &root, Index &days, Batches &batches, Tree &tree,
                   bool &initialized, QString *error)
{
    const QFileInfo info(root);
    if (root.trimmed().isEmpty() || linked(info)) return fail(error, "INVALID_ROOT");
    if (!info.exists()) {
        initialized = false;
        return !freshRoot(root).isEmpty() || fail(error, "INVALID_ROOT");
    }
    if (!info.isDir() || existingRoot(root).isEmpty()) return fail(error, "INVALID_ROOT");
    if (!inspectTree(root, tree, error)) return false;
    const QFileInfo database(QDir(root).filePath(QStringLiteral("just_do.db")));
    initialized = database.exists();
    if (linked(database)) return fail(error, "SOURCE_DB_UNAVAILABLE");
    if (!initialized) {
        if (!scanDays(root, days, error)) return false;
        for (const auto *suffix : {"-wal", "-shm", "-journal"}) {
            const QFileInfo side(database.absoluteFilePath() + QString::fromLatin1(suffix));
            if (side.exists() || linked(side)) return fail(error, "SOURCE_DB_UNAVAILABLE");
        }
        return days.isEmpty() || fail(error, "INDEX_FILE_MISMATCH");
    }
    return loadActive(root, days, batches, true, error);
}

bool copyUnmanaged(const QString &source, const Tree &tree, const Index &managed,
                   const QString &destination, QString *error)
{
    QSet<QString> managedNames;
    for (const auto &day : managed) managedNames.insert(day.path);
    for (auto i = tree.cbegin(); i != tree.cend(); ++i) {
        const QString target = QDir(destination).filePath(i.key());
        const QFileInfo existing(target);
        if (linked(existing)) return fail(error, "UNMANAGED_FILE_CONFLICT");
        if (i->dir) {
            if (existing.exists() && !existing.isDir()) return fail(error, "UNMANAGED_FILE_CONFLICT");
            if (!QDir().mkpath(target)) return fail(error, "STAGING_WRITE_FAILED");
        } else if (!managedNames.contains(i.key())) {
            if (!existing.exists() && (!QDir().mkpath(existing.absolutePath())
                || !QFile::copy(QDir(source).filePath(i.key()), target)))
                return fail(error, "STAGING_WRITE_FAILED");
            QFile copied(target);
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!QFileInfo(target).isFile() || !copied.open(QIODevice::ReadOnly)
                || !hash.addData(&copied) || !copied.atEnd() || hash.result() != i->hash)
                return fail(error, "UNMANAGED_FILE_CONFLICT");
        }
    }
    return true;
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

// Startup may see the normal sync protocol mid-cover. Unlike migration
// inspection, it must not reject a valid covering batch or erase its snapshots.
bool scanStartupStaging(const QString &root, const QString &relative,
                        QMap<QString, QPair<QString, QDate>> &snapshots,
                        bool &temporary, QString *error)
{
    const QFileInfo info(QDir(root).filePath(relative));
    if (linked(info)) return fail(error, "STARTUP_UNSAFE_DATA_PATH");
    if (!info.exists() && relative == QStringLiteral("data")) return true;
    if (!info.isDir() || !info.isReadable()) return fail(error, "STARTUP_UNSAFE_DATA_PATH");
    static const QRegularExpression tmp(
        QStringLiteral("^data/([0-9]{4})/([0-9]{2})/([0-9]{2})\\.txt\\.tmp$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression snapshot(
        QStringLiteral("^data/([0-9]{4})/([0-9]{2})/([A-Za-z0-9-]+)-([0-9]{2})\\.txt$"));
    const auto entries = QDir(info.absoluteFilePath()).entryInfoList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto &child : entries) {
        const QString path = relative + '/' + child.fileName();
        if (linked(child)) return fail(error, "STARTUP_UNSAFE_DATA_PATH");
        const auto tmpMatch = tmp.match(path);
        const auto snapMatch = snapshot.match(path);
        if (tmpMatch.hasMatch() || snapMatch.hasMatch()) {
            const auto &match = tmpMatch.hasMatch() ? tmpMatch : snapMatch;
            const QDate date(match.captured(1).toInt(), match.captured(2).toInt(),
                             match.captured(tmpMatch.hasMatch() ? 3 : 4).toInt());
            if (!child.isFile() || !date.isValid()) return fail(error, "STARTUP_INVALID_STAGING");
            temporary = true;
            if (snapMatch.hasMatch())
                snapshots.insert(path, {snapMatch.captured(3), date});
        } else if (child.isDir()) {
            if (!scanStartupStaging(root, path, snapshots, temporary, error)) return false;
        } else if (!child.isFile()) {
            return fail(error, "STARTUP_UNSAFE_DATA_PATH");
        }
    }
    return true;
}

bool startupSchema(QSqlDatabase &db, QString *error)
{
    struct Column { QString name, type; int notNull, pk; };
    const auto check = [&](const QString &table, const QList<Column> &expected) {
        QSqlQuery query(db);
        if (!query.prepare(QStringLiteral("SELECT type FROM sqlite_master WHERE name=?"))
            || (query.addBindValue(table), !query.exec()) || !query.next()
            || query.value(0).toString() != QStringLiteral("table") || query.next())
            return false;
        if (!query.exec(QStringLiteral("PRAGMA table_info(") + table + ')')) return false;
        qsizetype i = 0;
        while (query.next()) {
            if (i >= expected.size()) return false;
            const auto &column = expected.at(i++);
            if (query.value(1).toString() != column.name
                || query.value(2).toString().trimmed().compare(column.type, Qt::CaseInsensitive) != 0
                || query.value(3).toInt() != column.notNull || query.value(5).toInt() != column.pk)
                return false;
        }
        return !query.lastError().isValid() && i == expected.size();
    };
    if (!check(QStringLiteral("pc_daliy_report_index"), {
            {"year","INTEGER",1,1}, {"month","INTEGER",1,2}, {"day","INTEGER",1,3},
            {"path","TEXT",1,0}, {"file_size","INTEGER",1,0}, {"version","INTEGER",1,0}})
        || !check(QStringLiteral("pc_batch_records"), {
            {"batch_id","TEXT",0,1}, {"dates","TEXT",1,0}, {"status","TEXT",1,0}}))
        return fail(error, "STARTUP_SCHEMA_INVALID");
    return true;
}


} // namespace

bool createSnapshot(const QString &activeRoot, const QString &freshSnapshotRoot, QString *error)
{
    if (error) error->clear();
    const QString active = existingRoot(activeRoot);
    const QString snapshot = freshRoot(freshSnapshotRoot);
    if (active.isEmpty() || snapshot.isEmpty() || !allowedWorkingPath(active, snapshot, InternalPath::Snapshot))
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

bool validateRecoveryDayFile(const QString &path, qint64 *size, QString *error)
{
    if (error) error->clear();
    if (size) *size = 0;
    QByteArray bytes;
    QList<DailyRecord> records;
    if (path.trimmed().isEmpty() || !readBytes(path, MaximumDayBytes, bytes) || !strictDay(bytes, records))
        return fail(error, "STARTUP_INVALID_RECOVERY_DAY");
    if (size) *size = bytes.size();
    return true;
}

bool validateStartupRoot(const QString &root, bool *databaseExists, QString *error)
{
    if (error) error->clear();
    if (databaseExists) *databaseExists = false;
    const QFileInfo rootInfo(root);
    if (root.trimmed().isEmpty() || linked(rootInfo)) return fail(error, "STARTUP_ROOT_INVALID");
    if (!rootInfo.exists())
        return !freshRoot(root).isEmpty() || fail(error, "STARTUP_ROOT_INVALID");
    if (!rootInfo.isDir() || existingRoot(root).isEmpty())
        return fail(error, "STARTUP_ROOT_INVALID");

    Index days;
    QMap<QString, QPair<QString, QDate>> snapshots;
    bool temporary = false;
    if (!scanDays(root, days, error) || !scanStartupStaging(root, "data", snapshots, temporary, error))
        return false;
    for (const auto &day : days) {
        QList<DailyRecord> records;
        if (!readDay(root, day, records, error)) return false;
    }
    const QFileInfo database(QDir(root).filePath(QStringLiteral("just_do.db")));
    if (linked(database) || (database.exists() && !database.isFile()))
        return fail(error, "STARTUP_DATABASE_INVALID");
    for (const auto *suffix : {"-wal", "-shm", "-journal"}) {
        const QFileInfo side(database.absoluteFilePath() + QString::fromLatin1(suffix));
        if (linked(side) || (side.exists() && (!side.isFile() || !database.exists())))
            return fail(error, "STARTUP_DATABASE_INVALID");
    }
    if (!database.exists()) {
        // An empty or never initialized root is safe. Never let normal startup
        // silently create a new DB over diary or app-owned recovery artifacts.
        return (days.isEmpty() && !temporary) || fail(error, "STARTUP_DATABASE_MISSING");
    }
    Connection conn(database.absoluteFilePath(), true);
    if (!conn.db.isOpen()) return fail(error, "STARTUP_DATABASE_OPEN_FAILED");
    if (!startupSchema(conn.db, error)) return false;
    QSqlQuery q(conn.db);
    if (!q.exec(QStringLiteral("PRAGMA quick_check")) || !q.next()
        || q.value(0).toString() != QStringLiteral("ok") || q.next())
        return fail(error, "STARTUP_DATABASE_CORRUPT");

    QSet<QString> batchIds;
    QMap<QString, QSet<QDate>> covering;
    QSet<QDate> pendingDates;
    if (!q.exec(QStringLiteral("SELECT batch_id, dates, status FROM pc_batch_records")))
        return fail(error, "STARTUP_BATCH_READ_FAILED");
    while (q.next()) {
        const QString id = q.value(0).toString(), status = q.value(2).toString();
        const bool pending = status == QString::fromUtf8(Constants::BATCH_STATUS_COVERING);
        if (!validBatchId(id) || batchIds.contains(id) || q.value(1).isNull()
            || (!pending && status != QString::fromUtf8(Constants::BATCH_STATUS_DONE)))
            return fail(error, "STARTUP_BATCH_INVALID");
        batchIds.insert(id);
        QSet<QDate> dates;
        const QString raw = q.value(1).toString();
        if (!raw.isEmpty()) {
            for (const QString &value : raw.split(',')) {
                if (!validBatchDate(value)) return fail(error, "STARTUP_BATCH_INVALID");
                const auto date = QDate::fromString(value, QStringLiteral("yyyyMMdd"));
                if (dates.contains(date)) return fail(error, "STARTUP_BATCH_INVALID");
                dates.insert(date);
            }
        }
        if (pending) {
            if (dates.isEmpty()) return fail(error, "STARTUP_BATCH_INVALID");
            if (pendingDates.intersects(dates)) return fail(error, "STARTUP_BATCH_OVERLAP");
            covering.insert(id, dates);
            pendingDates.unite(dates);
        }
    }
    if (q.lastError().isValid()) return fail(error, "STARTUP_BATCH_READ_FAILED");

    // A present snapshot in a confirmed COVERING batch will be renamed into
    // place by recovery, so validate it before letting that code consume it.
    QMap<QString, QSet<QDate>> presentSnapshots;
    for (auto i = snapshots.cbegin(); i != snapshots.cend(); ++i) {
        const auto batch = covering.constFind(i->first);
        if (batch == covering.cend() || !batch->contains(i->second)) continue;
        QByteArray bytes;
        QList<DailyRecord> records;
        if (!readBytes(QDir(root).filePath(i.key()), MaximumDayBytes, bytes) || !strictDay(bytes, records))
            return fail(error, "STARTUP_INVALID_STAGING");
        presentSnapshots[i->first].insert(i->second);
    }
    // Every covering date must still have its own snapshot, or a formal
    // file from an already completed rename. Neither file means lost data,
    // not a normal rename/DB update crash window.
    for (auto i = covering.cbegin(); i != covering.cend(); ++i)
        for (const auto &date : i.value())
            if (!days.contains(date) && !presentSnapshots.value(i.key()).contains(date))
                return fail(error, "STARTUP_COVERING_DATA_MISSING");

    QSet<QDate> indexed;
    if (!q.exec(QStringLiteral("SELECT year, month, day, path, file_size, version,"
                               "typeof(year), typeof(month), typeof(day), typeof(file_size), typeof(version)"
                               " FROM pc_daliy_report_index")))
        return fail(error, "STARTUP_INDEX_READ_FAILED");
    while (q.next()) {
        bool yOk, mOk, dOk, sizeOk, versionOk;
        const int year = q.value(0).toInt(&yOk), month = q.value(1).toInt(&mOk), day = q.value(2).toInt(&dOk);
        const auto size = q.value(4).toLongLong(&sizeOk);
        const auto version = q.value(5).toInt(&versionOk);
        for (int column = 6; column <= 10; ++column)
            if (q.value(column).toString() != QStringLiteral("integer"))
                return fail(error, "STARTUP_INDEX_INVALID");
        const QDate date(year, month, day);
        if (!yOk || !mOk || !dOk || !sizeOk || !versionOk || !date.isValid() || indexed.contains(date)
            || size < 0 || size > MaximumDayBytes || version < 1
            || QDir::fromNativeSeparators(q.value(3).toString()) != dayPath(date))
            return fail(error, "STARTUP_INDEX_INVALID");
        indexed.insert(date);
        const auto actual = days.constFind(date);
        if (!pendingDates.contains(date) && (actual == days.cend() || actual->bytes != size))
            return fail(error, "STARTUP_INDEX_FILE_MISMATCH");
    }
    if (q.lastError().isValid()) return fail(error, "STARTUP_INDEX_READ_FAILED");
    for (auto i = days.cbegin(); i != days.cend(); ++i)
        if (!pendingDates.contains(i.key()) && !indexed.contains(i.key()))
            return fail(error, "STARTUP_INDEX_FILE_MISMATCH");
    if (databaseExists) *databaseExists = true;
    return true;
}


bool inspectRoot(const QString &root, RootInfo *info, QString *error)
{
    if (error) error->clear();
    if (info) *info = {};
    Index days;
    Batches batches;
    Tree tree;
    bool initialized = false;
    if (!inspectActive(root, days, batches, tree, initialized, error)) return false;
    RootInfo result;
    for (const Day &day : days) {
        QList<DailyRecord> records;
        if (!readDay(root, day, records, error)) return false;
        result.records += records.size();
        if (!records.isEmpty()) ++result.days;
    }
    QSet<QString> managed;
    for (const auto &day : days) managed.insert(day.path);
    for (auto i = tree.cbegin(); i != tree.cend(); ++i) {
        if (!i->dir && !managed.contains(i.key())) {
            result.hasUnmanagedFiles = true;
            break;
        }
    }
    result.digest = logicalDigest(days, batches, tree, initialized);
    if (info) *info = result;
    return true;
}

bool analyzeImport(const QString &activeRoot, const QString &snapshotRoot,
                   Preview *preview, QString *error)
{
    if (error) error->clear();
    if (preview) *preview = {};
    const auto active = existingRoot(activeRoot), snapshot = existingRoot(snapshotRoot);
    if (active.isEmpty() || snapshot.isEmpty() || !allowedWorkingPath(active, snapshot, InternalPath::Snapshot))
        return fail(error, "INVALID_ROOT");
    Index base, incoming;
    Batches batches, otherBatches;
    Tree activeTree, incomingTree;
    bool initialized = false;
    if (!inspectActive(active, base, batches, activeTree, initialized, error)
        || !loadSnapshot(snapshot, incoming, otherBatches, error)
        || !inspectTree(snapshot, incomingTree, error)) return false;
    if (!initialized) return fail(error, "SOURCE_DB_UNAVAILABLE");
    Preview result;
    result.activeDigest = logicalDigest(base, batches, activeTree);
    result.snapshotDigest = logicalDigest(incoming, otherBatches, incomingTree);
    for (auto i = otherBatches.cbegin(); i != otherBatches.cend(); ++i)
        if (batches.contains(i.key())) ++result.counts.overlappingBatches;
    Index dates = base;
    for (auto i = incoming.cbegin(); i != incoming.cend(); ++i)
        if (!dates.contains(i.key())) dates.insert(i.key(), i.value());
    for (auto i = dates.cbegin(); i != dates.cend(); ++i) {
        const auto oldDay = base.constFind(i.key()), newDay = incoming.constFind(i.key());
        QList<DailyRecord> oldRecords, newRecords;
        if (oldDay != base.cend() && !readDay(active, *oldDay, oldRecords, error)) return false;
        if (newDay != incoming.cend() && !readDay(snapshot, *newDay, newRecords, error)) return false;
        result.counts.existing += oldRecords.size();
        result.counts.added += newRecords.size();
        if (!oldRecords.isEmpty() && !newRecords.isEmpty()) ++result.overlappingDays;
        if (!newRecords.isEmpty()) {
            ++result.counts.affectedDays;
            if (oldDay != base.cend() && oldDay->version == std::numeric_limits<int>::max())
                return fail(error, "INDEX_VERSION_EXHAUSTED");
            const auto a = serializeOrdered(oldRecords).size(), b = serializeOrdered(newRecords).size();
            if (a + b + (a && b ? 1 : 0) > MaximumDayBytes) return fail(error, "DAY_TOO_LARGE");
        }
    }
    result.counts.total = result.counts.existing + result.counts.added;
    if (preview) *preview = result;
    return true;
}

bool stageRootCopy(const QString &sourceRoot, const QString &configuredRoot,
                   const QString &stageRoot, QString *error)
{
    if (error) error->clear();
    const auto source = existingRoot(sourceRoot), stage = freshRoot(stageRoot);
    const auto configured = QFileInfo(configuredRoot).exists()
        ? existingRoot(configuredRoot) : freshRoot(configuredRoot);
    if (source.isEmpty() || configured.isEmpty() || stage.isEmpty()
        || !disjoint(source, configured) || !disjoint(source, stage) || !allowedWorkingPath(configured, stage, InternalPath::Candidate))
        return fail(error, "INVALID_ROOT");
    Index sourceDays, configDays;
    Batches sourceBatches, configBatches;
    Tree sourceTree, configTree;
    bool sourceInit = false, configInit = false;
    if (!inspectActive(source, sourceDays, sourceBatches, sourceTree, sourceInit, error)
        || !inspectActive(configured, configDays, configBatches, configTree, configInit, error))
        return false;
    if (!sourceInit) return fail(error, "SOURCE_DB_UNAVAILABLE");
    for (const auto &day : sourceDays) {
        QList<DailyRecord> records;
        if (!readDay(source, day, records, error)) return false;
    }
    for (const auto &day : configDays) {
        QList<DailyRecord> records;
        if (!readDay(configured, day, records, error)) return false;
    }
    if (!QDir().mkpath(QDir(stage).filePath(QStringLiteral("data"))))
        return fail(error, "STAGING_WRITE_FAILED");
    if (!copyUnmanaged(source, sourceTree, Index{}, stage, error)
        || !copyUnmanaged(configured, configTree, configDays, stage, error)) return false;
    const auto db = QDir(source).filePath(QStringLiteral("just_do.db"));
    // Read-only inspection of a WAL database can leave WAL/SHM companions.
    // Re-checkpoint and close before copying the authoritative single DB file.
    if (!DatabaseManager::checkpointExisting(db, error)) return false;
    for (const auto *suffix : {"-wal", "-shm", "-journal"}) {
        const QFileInfo side(db + QString::fromLatin1(suffix));
        if (side.exists() || linked(side)) return fail(error, "SOURCE_DB_NOT_CLOSED");
    }
    const auto stagedDb = QDir(stage).filePath(QStringLiteral("just_do.db"));
    if (!QFile::copy(db, stagedDb))
        return fail(error, "STAGING_WRITE_FAILED");
    // Only the staged copy changes journal mode, preventing validation from
    // creating WAL companions when the replacement engine moves a single DB.
    {
        Connection conn(stagedDb, false);
        if (!conn.db.isOpen()) return fail(error, "STAGING_DB_OPEN_FAILED");
        QSqlQuery query(conn.db);
        if (!query.exec(QStringLiteral("PRAGMA journal_mode=DELETE")) || !query.next()
            || query.value(0).toString().compare(QStringLiteral("delete"), Qt::CaseInsensitive) != 0)
            return fail(error, "STAGING_DB_JOURNAL_FAILED");
        query.finish();
    }
    for (const auto *suffix : {"-wal", "-shm", "-journal"}) {
        const QFileInfo side(stagedDb + QString::fromLatin1(suffix));
        if (side.exists() || linked(side)) return fail(error, "STAGING_DB_NOT_CLOSED");
    }
    return validateCandidate(stage, error);
}


bool buildCandidate(const QString &activeRoot, const QString &verifiedSnapshotRoot,
                    const QString &freshCandidateRoot, Counts *counts, QString *error)
{
    if (error) error->clear();
    if (counts) *counts = {};
    const QString active = existingRoot(activeRoot);
    const QString snapshot = existingRoot(verifiedSnapshotRoot);
    const QString candidate = freshRoot(freshCandidateRoot);
    if (active.isEmpty() || snapshot.isEmpty() || candidate.isEmpty() || !allowedWorkingPath(active, snapshot, InternalPath::Snapshot)
        || !allowedWorkingPath(active, candidate, InternalPath::Candidate) || !disjoint(snapshot, candidate))
        return fail(error, "INVALID_ROOT");
    Index base, incoming, result;
    Batches batches, otherBatches;
    if (!loadActive(active, base, batches, true, error)
        || !loadSnapshot(snapshot, incoming, otherBatches, error)) return false;
    Tree existingTree; if (!inspectTree(active, existingTree, error)) return false;
    if (!QDir().mkpath(QDir(candidate).filePath(QStringLiteral("data")))) return fail(error, "STAGING_WRITE_FAILED");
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
    if (!copyUnmanaged(active, existingTree, base, candidate, error)
        || !writeIndex(candidate, result, batches, error) || !validateCandidate(candidate, error))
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

} // namespace TransferData
