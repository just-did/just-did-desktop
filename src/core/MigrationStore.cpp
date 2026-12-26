#include "MigrationStore.h"
#include "MigrationData.h"
#include "DatabaseManager.h"
#include "ReplacementTransaction.h"
#include "RootHistoryAdoption.h"
#include <QDateTime>
#include <QUuid>

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#ifdef Q_OS_WIN
#  include <qt_windows.h>
#endif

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

constexpr int MaxMetadataBytes = 1024 * 1024;

bool fail(QString *error, const char *code)
{
    if (error) *error = QString::fromLatin1(code);
    return false;
}

bool samePath(const QString &left, const QString &right)
{
#ifdef Q_OS_WIN
    return left.compare(right, Qt::CaseInsensitive) == 0;
#else
    return left == right;
#endif
}

bool isLink(const QString &path)
{
    if (QFileInfo(path).isSymLink()) return true;
#ifdef Q_OS_WIN
    const QString native = nativeLongPath(path);
    const auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
#endif
    return false;
}

QByteArray candidateDigest(const QString &root)
{
    if (isLink(root) || !QFileInfo(root).isDir()) return {};
    QStringList files{QStringLiteral("just_do.db"), QStringLiteral("data")};
    if (!QFileInfo(QDir(root).filePath("data")).isDir()) return {};
    QDirIterator it(QDir(root).filePath("data"),
                    QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) files.append(QDir(root).relativeFilePath(it.next()));
    files.sort(Qt::CaseSensitive);
    QCryptographicHash combined(QCryptographicHash::Sha256);
    for (const auto &relative : files) {
        const auto path = QDir(root).filePath(relative);
        QFileInfo info(path);
        if (isLink(path) || (!info.isFile() && !info.isDir())) return {};
        combined.addData(relative.toUtf8());
        combined.addData(QByteArray(1, '\0'));
        if (info.isDir()) { combined.addData("D"); continue; }
        QFile file(path);
        QCryptographicHash item(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !item.addData(&file)) return {};
        combined.addData("F");
        combined.addData(item.result());
    }
    return combined.result().toHex();
}

using Entry = RootManagementLock::Entry;

bool present(const QString &path)
{
    // Unreadable/unsafe evidence is never mistaken for a missing file.
    return RootManagementLock::probe(path) != Entry::Missing;
}

bool safeDirectory(const QString &path, bool create, QString *error)
{
    auto entry = RootManagementLock::probe(path);
    if (entry == Entry::Unsafe) return fail(error, "MIGRATION_PATH_LINK");
    if (entry == Entry::Missing && create) {
        if (!QDir().mkpath(path)) return fail(error, "MIGRATION_DIRECTORY_UNAVAILABLE");
        entry = RootManagementLock::probe(path);
    }
    if (entry == Entry::Unsafe) return fail(error, "MIGRATION_PATH_LINK");
    return entry == Entry::Directory || fail(error, "MIGRATION_DIRECTORY_UNAVAILABLE");
}

bool readObject(const QString &path, QJsonObject &result, QString *error)
{
    result = {};
    const auto entry = RootManagementLock::probe(path);
    if (entry == Entry::Missing) return true;
    if (entry == Entry::Unavailable) return fail(error, "MIGRATION_METADATA_READ_FAILED");
    if (entry != Entry::RegularFile) return fail(error, "MIGRATION_METADATA_UNSAFE");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(error, "MIGRATION_METADATA_READ_FAILED");
    const auto bytes = file.read(MaxMetadataBytes + 1);
    QJsonParseError parse{};
    auto document = QJsonDocument::fromJson(bytes, &parse);
    if (file.error() != QFileDevice::NoError || !file.atEnd()
        || bytes.size() > MaxMetadataBytes || !document.isObject()
        || document.object().isEmpty() || parse.error != QJsonParseError::NoError)
        return fail(error, "MIGRATION_METADATA_INVALID");
    result = document.object();
    return true;
}

bool writeObject(const QString &path, const QJsonObject &object, QString *error)
{
    const auto entry = RootManagementLock::probe(path);
    if ((entry != Entry::Missing && entry != Entry::RegularFile)
        || RootManagementLock::probe(QFileInfo(path).absolutePath()) != Entry::Directory)
        return fail(error, "MIGRATION_METADATA_UNSAFE");
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (bytes.size() > MaxMetadataBytes || object.isEmpty())
        return fail(error, "MIGRATION_METADATA_INVALID");
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()
        || !file.commit())
        return fail(error, "MIGRATION_METADATA_WRITE_FAILED");
    return true;
}

bool removeMetadata(const QString &path, QString *error)
{
    const auto entry = RootManagementLock::probe(path);
    if (entry == Entry::Missing) return true;
    if (entry != Entry::RegularFile || !QFile::remove(path))
        return fail(error, "MIGRATION_METADATA_REMOVE_FAILED");
    return true;
}

bool validHash(const QString &hash)
{
    static const QRegularExpression re(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    return re.match(hash).hasMatch();
}

bool validTask(const QJsonObject &task)
{
    const auto id = task.value("taskId").toString();
    const auto role = task.value("role").toString();
    return MigrationStore::validId(id) && (role == "import" || role == "export" || MigrationStore::localTask(task))
        && !task.value("state").toString().isEmpty();
}

bool validReceipt(const QJsonObject &receipt, const QString &exportId, const QString &state)
{
    return receipt.value("state").toString() == state
        && receipt.value("exportId").toString() == exportId
        && validHash(receipt.value("manifestHash").toString())
        && (state != "COMPLETED" || MigrationStore::validId(receipt.value("importId").toString()));
}
}

bool MigrationStore::validId(const QString &id)
{
    static const QRegularExpression re(
        QStringLiteral("\\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\z"));
    return re.match(id).hasMatch() && id != QStringLiteral("00000000-0000-0000-0000-000000000000");
}

MigrationStore::~MigrationStore() = default;

bool MigrationStore::open(const QString &configuredRoot, QString *error)
{
    if (error) error->clear();
    if (mRootLock.isLocked()) return fail(error, "MIGRATION_ROOT_INVALID");
    if (!mRootLock.acquire(configuredRoot, error)) return false;
    mBaseRoot = mRootLock.baseRoot();
    mActiveRoot = mBaseRoot;

    // An old transaction still contains absolute journal paths. It may only
    // be recovered at its original location under the historical bridge;
    // copying only the intent or rebasing a journal would be unsafe.
    const auto legacy = mRootLock.legacyStateDir();
    RootHistoryAdoption::LegacyKind kind{};
    if (!RootHistoryAdoption::inspectLegacy(legacy, &kind, error)) return false;
    if (kind == RootHistoryAdoption::LegacyKind::RequiresOriginalRecovery) {
        if (!RootHistoryAdoption::emptyOrAbsentInternal(mRootLock.stateDir(), error))
            return false;
        if (!mRootLock.legacyWritable())
            return fail(error, "MIGRATION_LEGACY_STATE_NOT_WRITABLE");
        mUsingLegacyState = true;
        mStateDir = legacy;
        return openState(error);
    }

    // Copy/verify only known completed records, never active generations or
    // incomplete transactions. A durable copy marker permits safe retries
    // and recognizes a read-only retained old history on subsequent starts.
    mStateDir = mRootLock.stateDir();
    if (!RootHistoryAdoption::adoptCompleted(legacy, mStateDir, error)
        || !safeDirectory(mStateDir, true, error)
        || !validateInternalState(error)) return false;
    return openState(error);
}

bool MigrationStore::validateInternalState(QString *error) const
{
    if (RootManagementLock::probe(mStateDir) != Entry::Directory)
        return fail(error, "MIGRATION_DIRECTORY_UNAVAILABLE");
    const QSet<QString> directories{"receipts", "export-receipts", "backup-receipts",
                                    "tasks", "replacement", "generations"};
    const QSet<QString> files{"layout-state.json", "task.json", "replace-intent.json",
                              "legacy-adoption.json"};
    for (const auto &name : QDir(mStateDir).entryList(QDir::AllEntries | QDir::Hidden
                                                   | QDir::System | QDir::NoDotAndDotDot)) {
        if (name == "search") continue; // disposable cache validated by SearchController only
        const auto path = QDir(mStateDir).filePath(name);
        const auto entry = RootManagementLock::probe(path);
        if (directories.contains(name)) {
            if (entry != Entry::Directory)
                return fail(error, "MIGRATION_STATE_LAYOUT_CONFLICT");
            // New roots never have an active legacy generation. Do not
            // discard evidence if somebody manually moved such a directory.
            if (name == "generations"
                && !QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                        | QDir::NoDotAndDotDot).isEmpty())
                return fail(error, "LEGACY_ROOT_POINTER_MISSING");
        } else if (!files.contains(name) || entry != Entry::RegularFile) {
            return fail(error, "MIGRATION_STATE_LAYOUT_CONFLICT");
        }
    }
    return true;
}

QString MigrationStore::transactionScope() const
{
    // Existing v1.2.5 journals were validated against the parent of the
    // configured root. New journals are strictly within the configured root.
    return mUsingLegacyState ? QFileInfo(mBaseRoot).absolutePath() : mBaseRoot;
}

bool MigrationStore::openState(QString *error)
{
    if (!readObject(QDir(mStateDir).filePath("task.json"), mTask, error)) return false;
    if (!mTask.isEmpty() && !validTask(mTask))
        return fail(error, "MIGRATION_TASK_INVALID");

    // An already-confirmed v2 replacement has priority over legacy detection.
    if (!recoverReplacement(error)) return false;
    if (present(QDir(mStateDir).filePath("commit.json"))
        || present(QDir(mStateDir).filePath("local-commit.json"))
        || (!mTask.isEmpty() && mTask.value("schema").toInt() != 2))
        return fail(error, "LEGACY_MIGRATION_UNFINISHED");
    // Old unconfirmed v2 work cannot be relocated as completed history. A
    // v2 intent was recovered above at its old path; any surviving task (for
    // example a safely rolled back task) must be resolved by the old version.
    if (mUsingLegacyState && !mTask.isEmpty())
        return fail(error, "MIGRATION_LEGACY_UNFINISHED_V2");

    QJsonObject pointer, layout;
    if (!readObject(QDir(mStateDir).filePath("active-root.json"), pointer, error)
        || !readObject(QDir(mStateDir).filePath("layout-state.json"), layout, error)) return false;
    if (!layout.isEmpty() && (layout.value("schema").toInt() != 2
                             || layout.value("layout").toString() != "configured"))
        return fail(error, "MIGRATION_LAYOUT_INVALID");
    if (pointer.isEmpty()) {
        if (!layout.isEmpty()) {
            mLayoutKnown = true;
            const auto database = QDir(mBaseRoot).filePath("just_do.db");
            mRequireExistingDatabase = layout.value("requiresDatabase").toBool(true) || present(database);
            if (mRequireExistingDatabase && (!QFileInfo(database).isFile() || isLink(database)))
                return fail(error, "MIGRATION_COMMITTED_DATABASE_MISSING");
            if (!mRequireExistingDatabase) {
                MigrationData::RootInfo empty;
                if (!MigrationData::inspectRoot(mBaseRoot, &empty, error) || empty.records != 0)
                    return fail(error, "MIGRATION_COMMITTED_DATABASE_MISSING");
            }
        }
        if (layout.isEmpty()) {
            // Completed receipt history is optional and may be deliberately
            // cleaned. A missing layout alone must not prevent ordinary use
            // of the independently verified configured root. A surviving old
            // generation, however, may be newer than a valid-looking base.
            const auto generations = QDir(mStateDir).filePath("generations");
            if (present(generations)
                && (!safeDirectory(generations, false, error)
                    || !QDir(generations).entryList(QDir::AllEntries | QDir::Hidden
                                                   | QDir::System | QDir::NoDotAndDotDot).isEmpty()))
                return fail(error, "LEGACY_ROOT_POINTER_MISSING");
        }
        return true;
    }
    if (!layout.isEmpty() || !mTask.isEmpty())
        return fail(error, "LEGACY_ROOT_STATE_CONFLICT");
    if (!readLegacyPointer(pointer, error)) return false;

    const auto source = legacyRoot(pointer.value("importId").toString());
    MigrationData::RootInfo oldInfo, newInfo;
    // The choice screen is readonly. In particular cancelling must not
    // checkpoint or replace either user's database.
    if (!MigrationData::inspectRoot(source, &oldInfo, error)
        || !MigrationData::inspectRoot(mBaseRoot, &newInfo, error)) return false;
    mLegacyPointer = pointer;
    mLegacyDigest = oldInfo.digest;
    mConfiguredDigest = newInfo.digest;
    mLegacySummary = QStringLiteral("%1|%2|%3|%4")
        .arg(oldInfo.records).arg(oldInfo.days).arg(newInfo.records).arg(newInfo.days);

    if (oldInfo.records > 0 && newInfo.records > 0)
        return fail(error, "LEGACY_ROOT_CHOICE_REQUIRED");
    // Only actual diaries determine the policy; empty old data never overwrites
    // configured data. Completed ledgers are not merged across this decision.
    return resolveLegacyRootImpl(oldInfo.records > 0, true, error);
}

QString MigrationStore::transactionDir() const
{
    return QDir(mStateDir).filePath("replacement");
}

QString MigrationStore::legacyRoot(const QString &id) const
{
    if (!mUsingLegacyState || !validId(id) || mStateDir.isEmpty()) return {};
    const auto parent = RootManagementLock::probe(QDir(mStateDir).filePath("generations"));
    if (parent != Entry::Directory && parent != Entry::Missing) return {};
    const auto path = QDir(mStateDir).filePath("generations/" + id);
    return isLink(path) ? QString() : path;
}

bool MigrationStore::readLegacyPointer(QJsonObject &pointer, QString *error) const
{
    const auto id = pointer.value("importId").toString();
    const auto root = legacyRoot(id);
    if (pointer.value("schema").toInt() != 1 || root.isEmpty()
        || !safeDirectory(root, false, error)
        || !QFileInfo(QDir(root).filePath("just_do.db")).isFile()
        || isLink(QDir(root).filePath("just_do.db"))
        || pointer.contains("backupHash") == pointer.contains("exportId"))
        return fail(error, "MIGRATION_ROOT_POINTER_INVALID");
    const QSet<QString> ownedNames{"data", "just_do.db", "just_do.db-wal",
                                    "just_do.db-shm", "just_do.db-journal"};
    for (const auto &entry : QDir(root).entryList(QDir::AllEntries | QDir::Hidden
                                                | QDir::System | QDir::NoDotAndDotDot)) {
        if (!ownedNames.contains(entry))
            return fail(error, "LEGACY_ROOT_UNMANAGED_CONTENT");
    }
    if (pointer.contains("backupHash")) {
        const auto hash = pointer.value("backupHash").toString();
        QJsonObject saved;
        const auto directory = QDir(mStateDir).filePath("backup-receipts");
        if (!validHash(hash) || !safeDirectory(directory, false, error)
            || !readObject(QDir(directory).filePath(hash + ".json"), saved, error)
            || saved != pointer)
            return fail(error, "LEGACY_RECEIPT_MISMATCH");
    } else {
        const auto saved = receipt(pointer.value("exportId").toString(), error);
        if (saved.isEmpty() || saved.value("importId").toString() != id)
            return fail(error, "LEGACY_RECEIPT_MISMATCH");
    }
    return true;
}

bool MigrationStore::resolveLegacyRoot(bool useLegacy, QString *error)
{
    return resolveLegacyRootImpl(useLegacy, false, error);
}

bool MigrationStore::resolveLegacyRootImpl(bool useLegacy, bool automatic, QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || mPrepared || mLegacyPointer.isEmpty())
        return fail(error, "LEGACY_ROOT_CHOICE_INVALID");
    const auto old = legacyRoot(mLegacyPointer.value("importId").toString());
    MigrationData::RootInfo oldInfo, currentInfo;
    if (!MigrationData::inspectRoot(old, &oldInfo, error)
        || !MigrationData::inspectRoot(mBaseRoot, &currentInfo, error)) return false;
    if (oldInfo.digest != mLegacyDigest || currentInfo.digest != mConfiguredDigest)
        return fail(error, "LEGACY_ROOT_CHANGED");
    if (!useLegacy && oldInfo.hasUnmanagedFiles)
        return fail(error, "LEGACY_ROOT_UNMANAGED_CONTENT");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QJsonObject intent{{"schema", 2}, {"id", id}, {"kind", "legacy"},
                       {"useLegacy", useLegacy}, {"automaticLegacy", automatic && useLegacy},
                       {"legacyPointer", mLegacyPointer},
                       {"activeDigest", mLegacyDigest}, {"configuredDigest", mConfiguredDigest},
                       {"configuredHadDatabase", QFileInfo(QDir(mBaseRoot).filePath("just_do.db")).isFile()}};
    // Save the decision before materializing the legacy staging copy. A crash
    // during the copy cannot forget the user's choice or touch the old root.
    if (!writeIntent(intent, error) || !recoverReplacement(error)) return false;
    if (present(QDir(mStateDir).filePath("active-root.json")))
        return fail(error, "LEGACY_REPLACEMENT_ROLLED_BACK");
    mLegacyPointer = {};
    return true;
}

QString MigrationStore::taskDir(const QString &taskId) const
{
    if (mStateDir.isEmpty() || !validId(taskId)) return {};
    const auto parent = QDir(mStateDir).filePath("tasks");
    const auto parentEntry = RootManagementLock::probe(parent);
    if (parentEntry != Entry::Directory && parentEntry != Entry::Missing) return {};
    const auto path = QDir(parent).filePath(taskId);
    const auto entry = RootManagementLock::probe(path);
    return entry == Entry::Directory || entry == Entry::Missing ? path : QString();
}

QString MigrationStore::candidateRoot(const QString &importId) const
{
    if (!validId(importId) || mStateDir.isEmpty()) return {};
    const auto parent = transactionDir();
    const auto parentEntry = RootManagementLock::probe(parent);
    if (parentEntry != Entry::Directory && parentEntry != Entry::Missing) return {};
    const auto path = QDir(parent).filePath("stage-" + importId);
    const auto entry = RootManagementLock::probe(path);
    return entry == Entry::Directory || entry == Entry::Missing ? path : QString();
}

bool MigrationStore::saveTask(const QJsonObject &task, QString *error)
{
    if (error) error->clear();
    if (mTask.isEmpty() && present(QDir(mStateDir).filePath("replace-intent.json"))) {
        finishCleanup();
        if (present(QDir(mStateDir).filePath("replace-intent.json")))
            return fail(error, "MIGRATION_CLEANUP_PENDING");
    }
    if (!mRootLock.isLocked() || mPrepared || !validTask(task) || task.value("schema").toInt() != 2
        || (!mTask.isEmpty() && (task.value("taskId") != mTask.value("taskId")
                               || task.value("role") != mTask.value("role"))))
        return fail(error, "MIGRATION_TASK_CONFLICT");
    if (!writeObject(QDir(mStateDir).filePath("task.json"), task, error)) return false;
    mTask = task;
    return true;
}

bool MigrationStore::clearTask(QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || mPrepared)
        return fail(error, "MIGRATION_COMMIT_PREPARED");
    return clearTaskFile(error);
}

bool MigrationStore::removeOwnedTree(const QString &path) const
{
    if (path.isEmpty() || !mRootLock.isLocked()) return false;
    const auto base = QFileInfo(mStateDir).canonicalFilePath();
    if (base.isEmpty() || RootManagementLock::probe(mStateDir) != Entry::Directory)
        return false;
    const auto absolute = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const auto relative = QDir(base).relativeFilePath(absolute);
    const auto parts = relative.split('/');
    // A caller may delete only one of the specific task, stage or old
    // generation subtrees. Never remove the state dir, root or live data.
    if (parts.size() != 2 || samePath(path, mActiveRoot)) return false;
    const auto &group = parts.at(0);
    const auto &name = parts.at(1);
    if (!((group == "tasks" && validId(name))
          || (group == "replacement" && name.startsWith("stage-") && validId(name.mid(6)))
          || (mUsingLegacyState && group == "generations" && validId(name)))) return false;
    const auto entry = RootManagementLock::probe(absolute);
    if (entry == Entry::Missing) return true;
    if (entry != Entry::Directory) return false;
    const auto canonical = QFileInfo(absolute).canonicalFilePath();
    if (canonical.isEmpty() || !samePath(canonical, absolute)
        || !canonical.startsWith(base + '/', Qt::CaseInsensitive)) return false;
    QDirIterator it(absolute, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto child = RootManagementLock::probe(it.next());
        if (child != Entry::RegularFile && child != Entry::Directory) return false;
    }
    return QDir(absolute).removeRecursively();
}

bool MigrationStore::discardTemporary(const QString &taskId, bool discardCandidate)
{
    if (!validId(taskId) || !mRootLock.isLocked() || mPrepared || !mTask.isEmpty())
        return false;
    const bool taskGone = removeOwnedTree(taskDir(taskId));
    const bool complete = taskGone && (!discardCandidate || removeOwnedTree(candidateRoot(taskId)));
    if (complete) pruneEmptyStateDirs();
    return complete;
}

bool MigrationStore::clearTaskFile(QString *error)
{
    if (!removeMetadata(QDir(mStateDir).filePath("task.json"), error)) return false;
    mTask = {};
    return true;
}

QJsonObject MigrationStore::readReceipt(const QString &directory, const QString &exportId,
                                      const QString &state, QString *error) const
{
    if (error) error->clear();
    QJsonObject result;
    if (!mRootLock.isLocked() || !validId(exportId)) {
        fail(error, "MIGRATION_RECEIPT_REQUEST_INVALID");
        return {};
    }
    const auto dir = QDir(mStateDir).filePath(directory);
    if (!present(dir)) return {};
    if (!safeDirectory(dir, false, error)
        || !readObject(QDir(dir).filePath(exportId + ".json"), result, error)) return {};
    if (!result.isEmpty() && !validReceipt(result, exportId, state)) {
        fail(error, "MIGRATION_RECEIPT_INVALID");
        return {};
    }
    return result;
}

QJsonObject MigrationStore::receipt(const QString &exportId, QString *error) const
{
    return readReceipt("receipts", exportId, "COMPLETED", error);
}

QJsonObject MigrationStore::lastImportReceipt(QString *error) const
{
    if (error) error->clear();
    if (!mRootLock.isLocked()) {
        fail(error, "MIGRATION_RECEIPT_REQUEST_INVALID");
        return {};
    }
    QJsonObject layout;
    if (!readObject(QDir(mStateDir).filePath("layout-state.json"), layout, error)
        || layout.isEmpty()) return {};
    if (layout.value("schema").toInt() != 2 || layout.value("layout").toString() != "configured") {
        fail(error, "MIGRATION_LAYOUT_INVALID");
        return {};
    }
    const auto last = layout.value("lastApplied").toObject();
    if (last.value("kind").toString() != "qr") return {};
    auto result = receipt(last.value("exportId").toString(), error);
    // User-cleaned history cannot prove completion or regenerate a receipt.
    // Its absence is not a conflict with the ordinary configured data root.
    if (result.isEmpty()) return {};
    if (result.value("importId") != last.value("importId")) {
        fail(error, "MIGRATION_RECEIPT_CONFLICT");
        return {};
    }
    return result;
}

QJsonObject MigrationStore::exportReceipt(const QString &exportId, QString *error) const
{
    return readReceipt("export-receipts", exportId, "EXPORT_DELIVERED", error);
}

bool MigrationStore::ensureReceipt(const QString &directory, const QString &exportId,
                                  const QJsonObject &receipt, QString *error)
{
    if (!validId(exportId)) return fail(error, "MIGRATION_RECEIPT_INVALID");
    const auto dir = QDir(mStateDir).filePath(directory);
    if (!safeDirectory(dir, true, error)) return false;
    const auto path = QDir(dir).filePath(exportId + ".json");
    QJsonObject prior;
    if (!readObject(path, prior, error)) return false;
    if (!prior.isEmpty())
        return prior == receipt || fail(error, "MIGRATION_RECEIPT_CONFLICT");
    return writeObject(path, receipt, error);
}

bool MigrationStore::saveExportReceipt(const QString &exportId, const QJsonObject &receipt,
                                       QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || !validReceipt(receipt, exportId, "EXPORT_DELIVERED")
        || mTask.value("role").toString() != "export"
        || mTask.value("taskId").toString() != exportId
        || mTask.value("manifestHash") != receipt.value("manifestHash"))
        return fail(error, "MIGRATION_RECEIPT_INVALID");
    return ensureReceipt("export-receipts", exportId, receipt, error);
}

bool MigrationStore::writeIntent(const QJsonObject &intent, QString *error)
{
    const auto path = QDir(mStateDir).filePath("replace-intent.json");
    if (mPrepared || present(path)) return fail(error, "MIGRATION_COMMIT_PREPARED");
    if (!writeObject(path, intent, error)) return false;
    mPrepared = true;
    return true;
}

bool MigrationStore::prepareCommit(const QString &importId, const QString &exportId,
                                   const QString &manifestHash, const QJsonObject &receipt,
                                   QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || mPrepared || !mTask.value("confirmed").toBool() || !validId(importId)
        || !validId(exportId) || !validHash(manifestHash)
        || mTask.value("role").toString() != "import"
        || mTask.value("taskId").toString() != importId
        || mTask.value("exportId").toString() != exportId
        || mTask.value("manifestHash").toString() != manifestHash
        || !validReceipt(receipt, exportId, "COMPLETED")
        || receipt.value("importId").toString() != importId
        || receipt.value("manifestHash").toString() != manifestHash)
        return fail(error, "MIGRATION_COMMIT_REQUEST_INVALID");
    QString receiptError;
    const auto prior = this->receipt(exportId, &receiptError);
    if (!receiptError.isEmpty()) { if (error) *error = receiptError; return false; }
    if (!prior.isEmpty()) return fail(error, "MIGRATION_RECEIPT_CONFLICT");
    const auto stage = candidateRoot(importId);
    if (stage.isEmpty() || !MigrationData::validateCandidate(stage, error)) return false;
    const auto digest = candidateDigest(stage);
    if (digest.isEmpty()) return fail(error, "MIGRATION_CANDIDATE_HASH_FAILED");
    const auto baseDigest = mTask.value("activeDigest").toString();
    MigrationData::RootInfo base;
    if (!validHash(baseDigest) || !MigrationData::inspectRoot(mBaseRoot, &base, error)
        || base.digest != baseDigest) return fail(error, "MIGRATION_ROOT_CHANGED");
    return writeIntent({{"schema", 2}, {"id", importId}, {"kind", "qr"},
                        {"exportId", exportId}, {"manifestHash", manifestHash},
                        {"configuredDigest", baseDigest},
                        {"candidateSha256", QString::fromLatin1(digest)}, {"receipt", receipt}}, error);
}

bool MigrationStore::completePreparedCommit(QString *error)
{
    if (!mRootLock.isLocked() || !mPrepared)
        return fail(error, "MIGRATION_COMMIT_NOT_PREPARED");
    if (!recoverReplacement(error)) return false;
    if (mTask.value("state").toString() == "FAILED")
        return fail(error, "MIGRATION_REPLACEMENT_ROLLED_BACK");
    return true;
}

bool MigrationStore::localTask(const QJsonObject &task)
{
    const auto role = task.value("role").toString();
    return role == "local-import" || role == "local-export";
}

bool MigrationStore::hasImportedBackup(const QString &hash, QString *error) const
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || !validHash(hash))
        return fail(error, "BACKUP_RECEIPT_REQUEST_INVALID");
    const auto dir = QDir(mStateDir).filePath("backup-receipts");
    if (!present(dir)) return false;
    QJsonObject result;
    if (!safeDirectory(dir, false, error)
        || !readObject(QDir(dir).filePath(hash + ".json"), result, error) || result.isEmpty())
        return false;
    if (result.value("schema").toInt() != 1 || result.value("backupHash").toString() != hash
        || !validId(result.value("importId").toString()))
        return fail(error, "BACKUP_RECEIPT_INVALID");
    return true;
}

bool MigrationStore::prepareLocalCommit(const QString &id, const QString &hash, QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || mPrepared || !mTask.value("confirmed").toBool() || !validId(id) || !validHash(hash)
        || mTask.value("role").toString() != "local-import" || mTask.value("taskId").toString() != id)
        return fail(error, "BACKUP_COMMIT_REQUEST_INVALID");
    QString check;
    if (hasImportedBackup(hash, &check)) return fail(error, "BACKUP_ALREADY_IMPORTED");
    if (!check.isEmpty()) { if (error) *error = check; return false; }
    const auto stage = candidateRoot(id);
    if (stage.isEmpty() || !MigrationData::validateCandidate(stage, error)) return false;
    const auto digest = candidateDigest(stage);
    if (digest.isEmpty()) return fail(error, "MIGRATION_CANDIDATE_HASH_FAILED");
    const auto baseDigest = mTask.value("activeDigest").toString();
    MigrationData::RootInfo base;
    if (!validHash(baseDigest) || !MigrationData::inspectRoot(mBaseRoot, &base, error)
        || base.digest != baseDigest) return fail(error, "MIGRATION_ROOT_CHANGED");
    return writeIntent({{"schema", 2}, {"id", id}, {"kind", "backup"},
                        {"backupHash", hash}, {"configuredDigest", baseDigest},
                        {"candidateSha256", QString::fromLatin1(digest)}}, error);
}

bool MigrationStore::finalizeReplacement(QJsonObject &intent, QString *error)
{
    const auto kind = intent.value("kind").toString(), id = intent.value("id").toString();
    QJsonObject last;
    if (kind == "qr") {
        const auto exportId = intent.value("exportId").toString();
        QJsonObject result = intent.value("finalReceipt").toObject();
        if (result.isEmpty()) {
            result = intent.value("receipt").toObject();
            result["completedAt"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            intent["finalReceipt"] = result;
            if (!writeObject(QDir(mStateDir).filePath("replace-intent.json"), intent, error)) return false;
        }
        if (!validReceipt(result, exportId, "COMPLETED")
            || result.value("importId").toString() != id
            || result.value("manifestHash") != intent.value("manifestHash")
            || !ensureReceipt("receipts", exportId, result, error)) return false;
        last = {{"kind", "qr"}, {"importId", id}, {"exportId", exportId}};
    } else if (kind == "backup") {
        const auto hash = intent.value("backupHash").toString();
        const QJsonObject receipt{{"schema", 1}, {"importId", id}, {"backupHash", hash}};
        const auto directory = QDir(mStateDir).filePath("backup-receipts");
        if (!safeDirectory(directory, true, error)) return false;
        const auto path = QDir(directory).filePath(hash + ".json");
        QJsonObject prior;
        if (!readObject(path, prior, error)
            || (!prior.isEmpty() && prior != receipt)
            || (prior.isEmpty() && !writeObject(path, receipt, error))) return false;
        last = {{"kind", "backup"}, {"importId", id}, {"backupHash", hash}};
    } else if (kind == "legacy") {
        const auto pointer = intent.value("legacyPointer").toObject();
        if (intent.value("useLegacy").toBool()) {
            last = {{"importId", pointer.value("importId")}};
            if (pointer.contains("backupHash")) {
                last["kind"] = "backup"; last["backupHash"] = pointer.value("backupHash");
            } else {
                last["kind"] = "qr"; last["exportId"] = pointer.value("exportId");
            }
        }
    }
    const bool requiresDatabase = kind != "legacy" || intent.value("useLegacy").toBool()
                                  || intent.value("configuredHadDatabase").toBool()
                                  || present(QDir(mBaseRoot).filePath("just_do.db"));
    QJsonObject layout{{"schema", 2}, {"layout", "configured"},
                        {"lastApplied", last}, {"transactionId", id},
                        {"requiresDatabase", requiresDatabase}};
    // Only the automatic old-data adoption branch creates the notice. Keep
    // the pending marker until the normal UI has actually opened/unlocked.
    QJsonObject previousLayout;
    if (!readObject(QDir(mStateDir).filePath("layout-state.json"), previousLayout, error)) return false;
    if ((kind == "legacy" && intent.value("useLegacy").toBool()
         && intent.value("automaticLegacy").toBool())
        || previousLayout.value("autoLegacyNoticePending").toBool())
        layout["autoLegacyNoticePending"] = true;
    mLayoutKnown = true;
    mRequireExistingDatabase = requiresDatabase;
    if (!writeObject(QDir(mStateDir).filePath("layout-state.json"), layout, error))
        return false;
    if (kind == "legacy") {
        if (!removeMetadata(QDir(mStateDir).filePath("active-root.json"), error)) return false;
    } else if (!clearTaskFile(error)) return false;
    intent["finalized"] = true;
    // Record completion before any cleanup. Retrying may never re-apply data.
    if (!writeObject(QDir(mStateDir).filePath("replace-intent.json"), intent, error)) return false;
    mPrepared = false;
    mActiveRoot = mBaseRoot;
    return true;
}

bool MigrationStore::cleanupIntent(const QJsonObject &intent)
{
    const auto kind = intent.value("kind").toString(), id = intent.value("id").toString();
    ReplacementTransaction tx(transactionDir(), transactionScope());
    QString cleanupError;
    if (tx.exists() && (!tx.committed() || !tx.cleanup(&cleanupError))) return false;
    if (!removeOwnedTree(candidateRoot(id))) return false;
    if (kind == "legacy") {
        if (present(QDir(mStateDir).filePath("active-root.json"))) return false;
        const auto legacyId = intent.value("legacyPointer").toObject().value("importId").toString();
        if (!removeOwnedTree(legacyRoot(legacyId))) return false;
        // Only the superseded completed task's own staging files are managed here.
        if (!removeOwnedTree(taskDir(legacyId))) return false;
    } else if (!removeOwnedTree(taskDir(id))) return false;
    return removeMetadata(QDir(mStateDir).filePath("replace-intent.json"), &cleanupError);
}

bool MigrationStore::markDatabaseInitialized(QString *error)
{
    if (!mRootLock.isLocked() || mPrepared)
        return fail(error, "MIGRATION_DATABASE_NOT_READY");
    if (!mLayoutKnown) { mDatabaseInitialized = true; return true; }
    const auto db = QDir(mBaseRoot).filePath("just_do.db");
    if (!QFileInfo(db).isFile() || isLink(db))
        return fail(error, "MIGRATION_COMMITTED_DATABASE_MISSING");
    const auto path = QDir(mStateDir).filePath("layout-state.json");
    QJsonObject layout;
    if (!readObject(path, layout, error) || layout.value("schema").toInt() != 2
        || layout.value("layout").toString() != "configured")
        return fail(error, "MIGRATION_LAYOUT_INVALID");
    if (!layout.value("requiresDatabase").toBool()) {
        layout["requiresDatabase"] = true;
        if (!writeObject(path, layout, error)) return false;
    }
    mRequireExistingDatabase = true;
    mDatabaseInitialized = true;
    return true;
}

bool MigrationStore::takeAutomaticLegacyMigrationNotice(QString *error)
{
    if (error) error->clear();
    if (!mDatabaseInitialized || !mLayoutKnown || !mRootLock.isLocked() || mPrepared)
        return false;
    const auto path = QDir(mStateDir).filePath("layout-state.json");
    QJsonObject layout;
    if (!readObject(path, layout, error)) return false;
    if (layout.value("schema").toInt() != 2 || layout.value("layout").toString() != "configured")
        return fail(error, "MIGRATION_LAYOUT_INVALID");
    if (!layout.value("autoLegacyNoticePending").toBool()) return false;
    layout.remove("autoLegacyNoticePending");
    // Durable at-most-once consumption. A failed metadata write must not
    // display a success notice that could be repeated on the next launch.
    return writeObject(path, layout, error);
}

void MigrationStore::pruneEmptyStateDirs()
{
    if (!mRootLock.isLocked() || mPrepared || !mTask.isEmpty()) return;
    const QDir state(mStateDir);
    for (const auto *name : {"tasks", "replacement", "generations"}) {
        const auto path = state.filePath(QString::fromLatin1(name));
        if (isLink(path) || !QFileInfo(path).isDir()) continue;
        if (QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System |
                                QDir::NoDotAndDotDot).isEmpty())
            QDir(mStateDir).rmdir(QString::fromLatin1(name)); // never recursive
    }
}

void MigrationStore::pruneDeliveredExports()
{
    if (!mRootLock.isLocked() || mPrepared || !mTask.isEmpty()) return;
    const auto tasksPath = QDir(mStateDir).filePath("tasks");
    if (isLink(tasksPath) || !QFileInfo(tasksPath).isDir()) return;
    const auto entries = QDir(tasksPath).entryList(QDir::Dirs | QDir::Hidden |
                                                 QDir::System | QDir::NoDotAndDotDot);
    for (const auto &id : entries) {
        if (!validId(id)) continue;
        QString error;
        const auto receipt = exportReceipt(id, &error);
        if (!error.isEmpty() || receipt.isEmpty()) continue;
        const auto folder = taskDir(id), manifestPath = QDir(folder).filePath("manifest.json");
        if (folder.isEmpty() || isLink(manifestPath)) continue;
        QFile manifest(manifestPath);
        if (!manifest.open(QIODevice::ReadOnly)) continue;
        const auto bytes = manifest.read(MaxMetadataBytes + 1);
        if (bytes.size() > MaxMetadataBytes || !manifest.atEnd()
            || manifest.error() != QFileDevice::NoError) continue;
        manifest.close();
        // A durable delivered receipt must match the exact exported manifest.
        // Never infer that an arbitrary orphan folder belongs to a finished export.
        if (QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())
                != receipt.value("manifestHash").toString()
            || QJsonDocument::fromJson(bytes).object().value("exportId").toString() != id)
            continue;
        removeOwnedTree(folder);
    }
}

void MigrationStore::finishCleanup()
{
    if (!mRootLock.isLocked() || mPrepared) return;
    if (!markDatabaseInitialized(nullptr)) return;
    QJsonObject intent;
    if (readObject(QDir(mStateDir).filePath("replace-intent.json"), intent, nullptr)
        && intent.value("finalized").toBool() && !cleanupIntent(intent)) return;
    // Recover cleanup-only left-behind folders from older successful exports,
    // then remove only definitely empty owned parent directories.
    pruneDeliveredExports();
    pruneEmptyStateDirs();
}

bool MigrationStore::finalizeStateLayout(QString *error)
{
    if (error) error->clear();
    if (!mRootLock.isLocked() || !mDatabaseInitialized || mPrepared)
        return fail(error, "MIGRATION_DATABASE_NOT_READY");

    finishCleanup();
    const auto legacy = mRootLock.legacyStateDir();
    if (mUsingLegacyState) {
        // The official database is now verified open, so cleanup may have
        // finalized the original-path transaction. Move history only after
        // the old generation/journal/task is completely gone.
        if (!mTask.isEmpty())
            return fail(error, "MIGRATION_LEGACY_UNFINISHED_V2");
        RootHistoryAdoption::LegacyKind kind{};
        if (!RootHistoryAdoption::inspectLegacy(legacy, &kind, error)) return false;
        if (kind == RootHistoryAdoption::LegacyKind::RequiresOriginalRecovery)
            return fail(error, "MIGRATION_LEGACY_RECOVERY_REQUIRED");
        const auto internal = mRootLock.stateDir();
        if (!RootHistoryAdoption::adoptCompleted(legacy, internal, error)
            || !safeDirectory(internal, true, error))
            return false;
        mStateDir = internal;
        mUsingLegacyState = false;
        if (!validateInternalState(error)) return false;
    }

    // Only now is it safe to clear matched old records. A known read-only
    // historical sibling is retained with the verified adoption marker.
    if (!legacy.isEmpty() && mRootLock.legacyWritable()) {
        if (!RootHistoryAdoption::cleanupAdopted(legacy, mStateDir, error))
            return false;
        mRootLock.markLegacyCleanupReady();
    }
    return true;
}

bool MigrationStore::recordRollback(QJsonObject &intent, QString *error)
{
    const QDir state(mStateDir);
    intent["rolledBack"] = true;
    if (!writeObject(state.filePath("replace-intent.json"), intent, error)) return false;
    if (intent.value("kind").toString() != "legacy") {
        if (mTask.isEmpty()) return fail(error, "MIGRATION_JOURNAL_CONFLICT");
        mTask["state"] = "FAILED";
        mTask["confirmed"] = false;
        if (!writeObject(state.filePath("task.json"), mTask, error)) return false;
    }
    ReplacementTransaction tx(transactionDir(), transactionScope());
    if (tx.exists() && (!tx.rolledBack() || !tx.cleanup(error))) return false;
    if (intent.value("kind").toString() == "legacy"
        && !removeOwnedTree(candidateRoot(intent.value("id").toString()))) return false;
    if (!removeMetadata(state.filePath("replace-intent.json"), error)) return false;
    mPrepared = false;
    if (error) error->clear();
    return true;
}

bool MigrationStore::recoverReplacement(QString *error)
{
    if (error) error->clear();
    const QDir state(mStateDir);
    QJsonObject intent;
    if (!readObject(state.filePath("replace-intent.json"), intent, error)) return false;
    ReplacementTransaction tx(transactionDir(), transactionScope());
    if (intent.isEmpty()) {
        if (tx.exists()) return fail(error, "MIGRATION_JOURNAL_ORPHANED");
        const auto directory = transactionDir();
        if (present(directory)) {
            if (!safeDirectory(directory, false, error)) return false;
            // A backup-* is physical evidence a target may already have been
            // moved. Without the coordinating intent/journal we cannot guess
            // which version is authoritative. Orphan staging alone is not
            // proof of a moved target and is retained without auto-deletion.
            for (const auto &entry : QDir(directory).entryList(QDir::AllEntries | QDir::Hidden
                                                                 | QDir::System | QDir::NoDotAndDotDot)) {
                if (entry.startsWith("backup-", Qt::CaseInsensitive))
                    return fail(error, "MIGRATION_JOURNAL_ORPHANED");
            }
        }
        return true;
    }

    mPrepared = true;
    const auto id = intent.value("id").toString(), kind = intent.value("kind").toString();
    const bool legacy = kind == "legacy", qr = kind == "qr", backup = kind == "backup";
    const auto pointer = intent.value("legacyPointer").toObject();
    if (intent.value("schema").toInt() != 2 || !validId(id) || (!legacy && !qr && !backup)
        || !validHash(intent.value("configuredDigest").toString())
        || (intent.value("finalized").toBool() && intent.value("rolledBack").toBool())
        || (legacy && (!validId(pointer.value("importId").toString())
                       || pointer.value("schema").toInt() != 1
                       || !intent.value("useLegacy").isBool()
                       || !validHash(intent.value("activeDigest").toString())
                       || !validHash(intent.value("configuredDigest").toString())))
        || (qr && (!validHash(intent.value("manifestHash").toString())
                   || !validReceipt(intent.value("receipt").toObject(), intent.value("exportId").toString(), "COMPLETED")
                   || intent.value("receipt").toObject().value("importId").toString() != id
                   || intent.value("receipt").toObject().value("manifestHash") != intent.value("manifestHash")
                   || !validId(intent.value("exportId").toString())))
        || (backup && !validHash(intent.value("backupHash").toString())))
        return fail(error, "MIGRATION_JOURNAL_INVALID");
    const bool installing = !legacy || intent.value("useLegacy").toBool();
    const auto stage = candidateRoot(id);
    const bool copyLegacy = legacy && installing && !tx.exists()
        && intent.value("candidateSha256").toString().isEmpty()
        && !intent.value("finalized").toBool() && !intent.value("rolledBack").toBool();
    if (stage.isEmpty() || (installing && !copyLegacy
                            && !validHash(intent.value("candidateSha256").toString())
                            && !intent.value("rolledBack").toBool()))
        return fail(error, "MIGRATION_JOURNAL_INVALID");

    const QJsonObject context{{"schema", 2}, {"id", id}, {"kind", kind}};
    QList<ReplacementTransaction::Item> items;
    if (installing) {
        items.append({QDir(stage).filePath("data"), QDir(mBaseRoot).filePath("data")});
        items.append({QDir(stage).filePath("just_do.db"), QDir(mBaseRoot).filePath("just_do.db")});
    }
    if (tx.exists() && !tx.matches(items, context, error)) return false;

    if (intent.value("finalized").toBool()) {
        QJsonObject layout;
        if (!readObject(state.filePath("layout-state.json"), layout, error)
            || layout.value("transactionId").toString() != id
            || layout.value("layout").toString() != "configured"
            || (tx.exists() && !tx.committed()))
            return fail(error, "MIGRATION_FINALIZE_CONFLICT");
        // Committed data may have changed since a previous successful launch.
        // Cleanup-only retry must never compare it with the frozen stage hash.
        mPrepared = false;
        mActiveRoot = mBaseRoot;
        return true;
    }
    if (intent.value("rolledBack").toBool()) {
        if (tx.exists() && !tx.rolledBack()) return fail(error, "MIGRATION_ROLLBACK_CONFLICT");
        return recordRollback(intent, error);
    }

    if (!mTask.isEmpty() && (legacy || mTask.value("taskId").toString() != id
                            || mTask.value("schema").toInt() != 2
                            || (qr && mTask.value("role").toString() != "import")
                            || (backup && mTask.value("role").toString() != "local-import")))
        return fail(error, "MIGRATION_JOURNAL_CONFLICT");
    if (!tx.exists()) {
        if (!legacy && mTask.isEmpty()) return fail(error, "MIGRATION_JOURNAL_CONFLICT");
        if (legacy) {
            QJsonObject diskPointer;
            MigrationData::RootInfo oldInfo, currentInfo;
            if (!readObject(state.filePath("active-root.json"), diskPointer, error)
                || diskPointer != pointer || !readLegacyPointer(diskPointer, error)
                || !MigrationData::inspectRoot(legacyRoot(pointer.value("importId").toString()), &oldInfo, error)
                || !MigrationData::inspectRoot(mBaseRoot, &currentInfo, error)) return false;
            if (oldInfo.digest != intent.value("activeDigest").toString()
                || currentInfo.digest != intent.value("configuredDigest").toString())
                return recordRollback(intent, error);
            if (!installing && oldInfo.hasUnmanagedFiles)
                return fail(error, "LEGACY_ROOT_UNMANAGED_CONTENT");
            const auto oldRoot = legacyRoot(pointer.value("importId").toString());
            const auto oldDb = QDir(oldRoot).filePath("just_do.db");
            const auto newDb = QDir(mBaseRoot).filePath("just_do.db");
            if (!DatabaseManager::checkpointExisting(oldDb, error)
                || (present(newDb) && !DatabaseManager::checkpointExisting(newDb, error)))
                return false;
            if (copyLegacy) {
                if (!removeOwnedTree(stage)
                    || !MigrationData::stageRootCopy(oldRoot, mBaseRoot, stage, error))
                    return false;
                MigrationData::RootInfo checkedOld;
                if (!MigrationData::inspectRoot(oldRoot, &checkedOld, error)) return false;
                if (checkedOld.digest != intent.value("activeDigest").toString())
                    return recordRollback(intent, error);
                const auto digest = candidateDigest(stage);
                if (digest.isEmpty()) return fail(error, "MIGRATION_CANDIDATE_HASH_FAILED");
                intent["candidateSha256"] = QString::fromLatin1(digest);
                if (!writeObject(state.filePath("replace-intent.json"), intent, error)) return false;
            }
        }
        if (installing) {
            if (QString::fromLatin1(candidateDigest(stage)) != intent.value("candidateSha256").toString()
                || !MigrationData::validateCandidate(stage, error))
                return recordRollback(intent, error); // no target has changed
            MigrationData::RootInfo base;
            if (!MigrationData::inspectRoot(mBaseRoot, &base, error)) return false;
            if (base.digest != intent.value("configuredDigest").toString())
                return recordRollback(intent, error); // never overwrite a changed preview
            // The readonly inventory itself may create empty WAL sidecars.
            // Checkpoint and close last, with no more source SQL reads until
            // the entire filesystem transaction has completed.
            const auto existingDb = QDir(mBaseRoot).filePath("just_do.db");
            if (present(existingDb) && !DatabaseManager::checkpointExisting(existingDb, error)) return false;
            if (!safeDirectory(mBaseRoot, true, error)) return false;
        }
        if (!tx.prepare(items, context, error)) return false;
    }
    const bool resumed = tx.resume([&](QString *validationError) {
        if (installing) return QString::fromLatin1(candidateDigest(mBaseRoot))
                                   == intent.value("candidateSha256").toString()
                               && MigrationData::validateCandidate(mBaseRoot, validationError);
        MigrationData::RootInfo selected;
        return MigrationData::inspectRoot(mBaseRoot, &selected, validationError)
            && selected.digest == intent.value("configuredDigest").toString();
    }, error);
    if (!resumed) {
        if (tx.committed()) return false;
        // A failed move or validation can be safely compensated. If recovery
        // itself fails, retain both versions and the journal and fail closed.
        QString rollbackError;
        if (!tx.rolledBack() && !tx.rollback(&rollbackError)) {
            if (error && !rollbackError.isEmpty()) *error = rollbackError;
            return false;
        }
        return recordRollback(intent, error);
    }
    if (!tx.committed()) return fail(error, "MIGRATION_COMMIT_NOT_PREPARED");
    if (!finalizeReplacement(intent, error)) return false;
    // Cleanup is deferred until the caller opens the committed database.
    return true;
}
