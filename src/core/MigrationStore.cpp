#include "MigrationStore.h"
#include "MigrationData.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

#ifdef Q_OS_WIN
#  include <qt_windows.h>
#endif

namespace {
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
    const QString native = QDir::toNativeSeparators(path);
    const auto attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
#endif
    return false;
}

QByteArray candidateDigest(const QString &root)
{
    QStringList files{QStringLiteral("just_do.db")};
    QDirIterator it(QDir(root).filePath("data"), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) files.append(QDir(root).relativeFilePath(it.next()));
    files.sort(Qt::CaseSensitive);
    QCryptographicHash combined(QCryptographicHash::Sha256);
    for (const auto &relative : files) {
        const auto path = QDir(root).filePath(relative);
        if (isLink(path)) return {};
        QFile file(path);
        QCryptographicHash item(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !item.addData(&file)) return {};
        combined.addData(relative.toUtf8());
        combined.addData(QByteArray(1, '\0'));
        combined.addData(item.result());
    }
    return combined.result().toHex();
}

bool present(const QString &path)
{
    return QFileInfo::exists(path) || isLink(path);
}

bool safeDirectory(const QString &path, bool create, QString *error)
{
    if (isLink(path)) return fail(error, "MIGRATION_PATH_LINK");
    if (!QFileInfo::exists(path)) {
        if (!create || !QDir().mkpath(path))
            return fail(error, "MIGRATION_DIRECTORY_UNAVAILABLE");
    }
    if (isLink(path) || !QFileInfo(path).isDir())
        return fail(error, "MIGRATION_DIRECTORY_UNAVAILABLE");
    return true;
}

bool readObject(const QString &path, QJsonObject &result, QString *error)
{
    result = {};
    if (!present(path)) return true;
    if (isLink(path) || !QFileInfo(path).isFile())
        return fail(error, "MIGRATION_METADATA_UNSAFE");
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
    if (isLink(path) || (present(path) && !QFileInfo(path).isFile()))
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
    if (!present(path)) return true;
    if (isLink(path) || !QFileInfo(path).isFile() || !QFile::remove(path))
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

bool MigrationStore::open(const QString &configuredRoot, QString *error)
{
    if (error) error->clear();
    if (mLock || configuredRoot.trimmed().isEmpty())
        return fail(error, "MIGRATION_ROOT_INVALID");
    const QString absolute = QDir::cleanPath(QFileInfo(configuredRoot).absoluteFilePath());
    const QFileInfo base(absolute);
    if (QDir(absolute).isRoot() || base.fileName().isEmpty()
        || !safeDirectory(base.absolutePath(), true, error))
        return fail(error, "MIGRATION_ROOT_INVALID");

    const QString parent = QFileInfo(base.absolutePath()).canonicalFilePath();
    if (parent.isEmpty() || isLink(absolute) || (base.exists() && !base.isDir()))
        return fail(error, "MIGRATION_ROOT_UNSAFE");
    mBaseRoot = QDir(parent).filePath(base.fileName());
    mActiveRoot = mBaseRoot;

    QString key = mBaseRoot;
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    const QString suffix = QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex());
    mStateDir = QDir(parent).filePath(".justdid-migration-" + suffix);
    if (samePath(mStateDir, mBaseRoot) || !safeDirectory(mStateDir, true, error)) return false;
    const QString lockPath = QDir(mStateDir).filePath("root.lock");
    if (isLink(lockPath)) return fail(error, "MIGRATION_PATH_LINK");

    auto lock = std::make_unique<QLockFile>(lockPath);
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) return fail(error, "MIGRATION_ROOT_IN_USE");
    mLock = std::move(lock);

    QJsonObject pointer;
    if (!readObject(QDir(mStateDir).filePath("active-root.json"), pointer, error)
        || !readObject(QDir(mStateDir).filePath("task.json"), mTask, error))
        return false;
    if (!pointer.isEmpty()) {
        const auto id = pointer.value("importId").toString();
        if (pointer.value("schema").toInt() != 1 || !validId(id))
            return fail(error, "MIGRATION_ROOT_POINTER_INVALID");
        mActiveRoot = candidateRoot(id);
        if (!safeDirectory(QDir(mStateDir).filePath("generations"), false, error)
            || !safeDirectory(mActiveRoot, false, error)
            || !QFileInfo::exists(QDir(mActiveRoot).filePath("just_do.db"))
            || isLink(QDir(mActiveRoot).filePath("just_do.db")))
            return fail(error, "MIGRATION_ACTIVE_ROOT_MISSING");
    }
    if (!mTask.isEmpty() && !validTask(mTask))
        return fail(error, "MIGRATION_TASK_INVALID");
    return recoverLocalCommit(error) && recoverCommit(error);
}

QString MigrationStore::taskDir(const QString &taskId) const
{
    if (mStateDir.isEmpty() || !validId(taskId)
        || isLink(QDir(mStateDir).filePath("tasks"))) return {};
    const auto path = QDir(mStateDir).filePath("tasks/" + taskId);
    return isLink(path) ? QString() : path;
}

QString MigrationStore::candidateRoot(const QString &importId) const
{
    if (mStateDir.isEmpty() || !validId(importId)
        || isLink(QDir(mStateDir).filePath("generations"))) return {};
    const auto path = QDir(mStateDir).filePath("generations/" + importId);
    return isLink(path) ? QString() : path;
}

bool MigrationStore::saveTask(const QJsonObject &task, QString *error)
{
    if (error) error->clear();
    if (!mLock || !mLock->isLocked() || mPrepared || !validTask(task)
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
    if (!mLock || !mLock->isLocked() || mPrepared)
        return fail(error, "MIGRATION_COMMIT_PREPARED");
    return clearTaskFile(error);
}

bool MigrationStore::discardTemporary(const QString &taskId, bool discardCandidate)
{
    if (!validId(taskId) || !mLock || !mLock->isLocked() || mPrepared || !mTask.isEmpty())
        return false;
    const auto discard = [&](const QString &path) {
        if (!present(path)) return true;
        const QFileInfo node(path);
        if (isLink(path) || !node.isDir() || samePath(path, mActiveRoot)) return false;
        const auto base = QFileInfo(mStateDir).canonicalFilePath();
        const auto canonical = node.canonicalFilePath();
        if (base.isEmpty() || canonical.isEmpty()
            || !canonical.startsWith(base + '/', Qt::CaseInsensitive)) return false;
        QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) if (isLink(it.next())) return false;
        return QDir(path).removeRecursively();
    };
    const bool taskGone = discard(taskDir(taskId));
    return taskGone && (!discardCandidate || discard(candidateRoot(taskId)));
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
    if (!mLock || !mLock->isLocked() || !validId(exportId)) {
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
    if (!mLock || !mLock->isLocked()) {
        fail(error, "MIGRATION_RECEIPT_REQUEST_INVALID");
        return {};
    }
    QJsonObject pointer;
    if (!readObject(QDir(mStateDir).filePath("active-root.json"), pointer, error)
        || pointer.isEmpty()) return {};
    if (pointer.contains("backupHash")) return {};
    auto result = receipt(pointer.value("exportId").toString(), error);
    if (!result.isEmpty() && result.value("importId") != pointer.value("importId")) {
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
    if (!mLock || !mLock->isLocked() || !validReceipt(receipt, exportId, "EXPORT_DELIVERED")
        || mTask.value("role").toString() != "export"
        || mTask.value("taskId").toString() != exportId
        || mTask.value("manifestHash") != receipt.value("manifestHash"))
        return fail(error, "MIGRATION_RECEIPT_INVALID");
    return ensureReceipt("export-receipts", exportId, receipt, error);
}

bool MigrationStore::prepareCommit(const QString &importId, const QString &exportId,
                                   const QString &manifestHash, const QJsonObject &receipt,
                                   QString *error)
{
    if (error) error->clear();
    if (!mLock || !mLock->isLocked() || mPrepared || !validId(importId)
        || !validId(exportId) || !validHash(manifestHash)
        || mTask.value("role").toString() != "import"
        || mTask.value("taskId").toString() != importId
        || mTask.value("exportId").toString() != exportId
        || mTask.value("manifestHash").toString() != manifestHash
        || !validReceipt(receipt, exportId, "COMPLETED")
        || receipt.value("importId").toString() != importId
        || receipt.value("manifestHash").toString() != manifestHash)
        return fail(error, "MIGRATION_COMMIT_REQUEST_INVALID");
    const auto candidate = candidateRoot(importId);
    if (candidate.isEmpty() || samePath(candidate, mActiveRoot)
        || !safeDirectory(candidate, false, error)
        || !MigrationData::validateCandidate(candidate, error)) return false;

    QString receiptError;
    const auto prior = this->receipt(exportId, &receiptError);
    if (!receiptError.isEmpty()) {
        if (error) *error = receiptError;
        return false;
    }
    if (!prior.isEmpty()) return fail(error, "MIGRATION_RECEIPT_CONFLICT");
    const auto path = QDir(mStateDir).filePath("commit.json");
    if (present(path)) return fail(error, "MIGRATION_COMMIT_PREPARED");
    QJsonObject oldPointer;
    if (!readObject(QDir(mStateDir).filePath("active-root.json"), oldPointer, error)) return false;
    const auto digest = candidateDigest(candidate);
    if (digest.isEmpty()) return fail(error, "MIGRATION_CANDIDATE_HASH_FAILED");
    const QJsonObject journal{{"schema", 1}, {"stage", "PREPARED"}, {"importId", importId},
                              {"exportId", exportId}, {"manifestHash", manifestHash},
                              {"oldRoot", mActiveRoot}, {"oldPointer", oldPointer},
                              {"candidateSha256", QString::fromLatin1(digest)}, {"receipt", receipt}};
    if (!writeObject(path, journal, error)) return false;
    mPrepared = true;
    return true;
}

bool MigrationStore::completePreparedCommit(QString *error)
{
    if (!mLock || !mLock->isLocked() || !mPrepared)
        return fail(error, "MIGRATION_COMMIT_NOT_PREPARED");
    return localTask(mTask) || present(QDir(mStateDir).filePath("local-commit.json"))
        ? recoverLocalCommit(error) : recoverCommit(error);
}

bool MigrationStore::recoverCommit(QString *error)
{
    const auto path = QDir(mStateDir).filePath("commit.json");
    QJsonObject journal;
    if (!readObject(path, journal, error)) return false;
    if (journal.isEmpty()) return true;
    mPrepared = true;
    const auto importId = journal.value("importId").toString();
    const auto exportId = journal.value("exportId").toString();
    const auto manifestHash = journal.value("manifestHash").toString();
    const auto oldRoot = journal.value("oldRoot").toString();
    const auto candidate = candidateRoot(importId);
    const auto result = journal.value("receipt").toObject();
    const auto oldId = QFileInfo(oldRoot).fileName();
    const auto expectedOldGeneration = candidateRoot(oldId);
    if (journal.value("schema").toInt() != 1 || journal.value("stage").toString() != "PREPARED"
        || candidate.isEmpty() || !validId(exportId) || !validHash(manifestHash)
        || oldRoot.isEmpty() || samePath(oldRoot, candidate)
        || (!samePath(oldRoot, mBaseRoot)
            && (expectedOldGeneration.isEmpty() || !samePath(oldRoot, expectedOldGeneration)))
        || (!samePath(oldRoot, mActiveRoot) && !samePath(candidate, mActiveRoot))
        || !validReceipt(result, exportId, "COMPLETED")
        || result.value("manifestHash").toString() != manifestHash
        || result.value("importId").toString() != importId)
        return fail(error, "MIGRATION_JOURNAL_INVALID");

    QString receiptError;
    const auto existing = receipt(exportId, &receiptError);
    if (!receiptError.isEmpty()) {
        if (error) *error = receiptError;
        return false;
    }
    if ((!existing.isEmpty() && (existing != result || !samePath(candidate, mActiveRoot)))
        || (mTask.isEmpty() && existing.isEmpty())
        || (!mTask.isEmpty() && (mTask.value("role").toString() != "import"
                                || mTask.value("taskId").toString() != importId
                                || mTask.value("exportId").toString() != exportId
                                || mTask.value("manifestHash").toString() != manifestHash)))
        return fail(error, "MIGRATION_JOURNAL_CONFLICT");

    const auto expectedDigest = journal.value("candidateSha256").toString();
    if (!validHash(expectedDigest)) return fail(error, "MIGRATION_JOURNAL_INVALID");
    if (!safeDirectory(candidate, false, error)
        || QString::fromLatin1(candidateDigest(candidate)) != expectedDigest
        || !MigrationData::validateCandidate(candidate, error)) {
        if (!existing.isEmpty() || !safeDirectory(oldRoot, false, error)
            || !QFileInfo(QDir(oldRoot).filePath("just_do.db")).isFile())
            return fail(error, "MIGRATION_RECOVERY_REQUIRES_REVIEW");

        // No successful receipt exists. Restore only the previously verified root pointer.
        if (!samePath(oldRoot, mActiveRoot)) {
            const auto oldPointer = journal.value("oldPointer").toObject();
            const auto pointer = QDir(mStateDir).filePath("active-root.json");
            if (samePath(oldRoot, mBaseRoot)) {
                if (!oldPointer.isEmpty() || !removeMetadata(pointer, error))
                    return fail(error, "MIGRATION_ROLLBACK_FAILED");
            } else {
                const auto oldExport = oldPointer.value("exportId").toString();
                bool verified = false;
                if (oldPointer.contains("backupHash")) {
                    verified = hasImportedBackup(oldPointer.value("backupHash").toString(), error);
                } else {
                    const auto oldReceipt = receipt(oldExport, error);
                    verified = !oldReceipt.isEmpty() && oldReceipt.value("importId").toString() == oldId;
                }
                if (oldPointer.value("schema").toInt() != 1 || oldPointer.value("importId").toString() != oldId
                    || !verified || !writeObject(pointer, oldPointer, error))
                    return fail(error, "MIGRATION_ROLLBACK_FAILED");
            }
            mActiveRoot = oldRoot;
        }
        mTask["state"] = "FAILED";
        mTask["recoveryReason"] = "CANDIDATE_INVALID";
        if (!writeObject(QDir(mStateDir).filePath("task.json"), mTask, error)
            || !removeMetadata(path, error)) return false;
        mPrepared = false;
        if (error) error->clear();
        return true;
    }
    if (!samePath(candidate, mActiveRoot)) {
        if (!writeObject(QDir(mStateDir).filePath("active-root.json"),
                         QJsonObject{{"schema", 1}, {"importId", importId}, {"exportId", exportId}}, error))
            return false;
        mActiveRoot = candidate;
    }
    if (!ensureReceipt("receipts", exportId, result, error) || !clearTaskFile(error)
        || !removeMetadata(path, error)) return false;
    mPrepared = false;
    discardTemporary(importId, false);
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
    if (!mLock || !mLock->isLocked() || !validHash(hash))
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
    const QDir state(mStateDir);
    const auto path = state.filePath("local-commit.json");
    const auto candidate = candidateRoot(id);
    if (!mLock || !mLock->isLocked() || mPrepared || !validId(id) || !validHash(hash)
        || mTask.value("role").toString() != "local-import" || mTask.value("taskId").toString() != id
        || candidate.isEmpty() || samePath(candidate, mActiveRoot)
        || present(path) || present(state.filePath("commit.json")))
        return fail(error, "BACKUP_COMMIT_REQUEST_INVALID");
    QString check;
    if (hasImportedBackup(hash, &check)) return fail(error, "BACKUP_ALREADY_IMPORTED");
    if (!check.isEmpty()) { if (error) *error = check; return false; }
    if (!safeDirectory(candidate, false, error) || !MigrationData::validateCandidate(candidate, error))
        return false;
    const auto digest = candidateDigest(candidate);
    if (digest.isEmpty()) return fail(error, "MIGRATION_CANDIDATE_HASH_FAILED");
    QJsonObject oldPointer;
    if (!readObject(state.filePath("active-root.json"), oldPointer, error)) return false;
    const QJsonObject journal{{"schema", 1}, {"importId", id}, {"backupHash", hash},
                              {"oldRoot", mActiveRoot}, {"oldPointer", oldPointer},
                              {"candidateSha256", QString::fromLatin1(digest)}};
    if (!writeObject(path, journal, error)) return false;
    mPrepared = true;
    return true;
}

bool MigrationStore::recoverLocalCommit(QString *error)
{
    if (error) error->clear();
    const QDir state(mStateDir);
    const auto path = state.filePath("local-commit.json");
    QJsonObject journal;
    if (!readObject(path, journal, error)) return false;
    if (journal.isEmpty()) return true;
    mPrepared = true;
    const auto id = journal.value("importId").toString();
    const auto hash = journal.value("backupHash").toString();
    const auto digest = journal.value("candidateSha256").toString();
    const auto oldRoot = journal.value("oldRoot").toString();
    const auto oldPointer = journal.value("oldPointer").toObject();
    const auto candidate = candidateRoot(id);
    const auto oldId = QFileInfo(oldRoot).fileName();
    const auto oldCandidate = candidateRoot(oldId);
    const auto pointer = state.filePath("active-root.json");
    const QJsonObject newPointer{{"schema", 1}, {"importId", id}, {"backupHash", hash}};
    QJsonObject diskPointer;
    if (!readObject(pointer, diskPointer, error)) return false;
    const bool pointedAtNew = samePath(mActiveRoot, candidate);
    if (journal.value("schema").toInt() != 1 || !validHash(hash) || !validHash(digest)
        || candidate.isEmpty() || samePath(oldRoot, candidate)
        || (samePath(oldRoot, mBaseRoot) ? !oldPointer.isEmpty()
            : (oldCandidate.isEmpty() || !samePath(oldCandidate, oldRoot)
               || oldPointer.value("schema").toInt() != 1
               || oldPointer.value("importId").toString() != oldId))
        || (pointedAtNew ? diskPointer != newPointer
            : (!samePath(mActiveRoot, oldRoot) || diskPointer != oldPointer))
        || (!mTask.isEmpty() && (mTask.value("role").toString() != "local-import"
                                || mTask.value("taskId").toString() != id)))
        return fail(error, "BACKUP_JOURNAL_INVALID");
    const auto dir = state.filePath("backup-receipts");
    if (!safeDirectory(dir, true, error)) return false;
    const auto receiptPath = QDir(dir).filePath(hash + ".json");
    QJsonObject receipt;
    if (!readObject(receiptPath, receipt, error)) return false;
    if ((!receipt.isEmpty() && (receipt != newPointer || !pointedAtNew))
        || (mTask.isEmpty() && receipt.isEmpty()))
        return fail(error, "BACKUP_JOURNAL_CONFLICT");

    if (!safeDirectory(candidate, false, error)
        || QString::fromLatin1(candidateDigest(candidate)) != digest
        || !MigrationData::validateCandidate(candidate, error)) {
        if (!receipt.isEmpty() || !MigrationData::validateCandidate(oldRoot, error))
            return fail(error, "BACKUP_RECOVERY_REQUIRES_REVIEW");
        if (pointedAtNew) {
            if (oldPointer.isEmpty() ? !removeMetadata(pointer, error)
                                     : !writeObject(pointer, oldPointer, error))
                return false;
            mActiveRoot = oldRoot;
        }
        if (!removeMetadata(path, error)) return false;
        mPrepared = false;
        if (error) error->clear();
        return true; // Keep the uncommitted task locked until explicit cleanup.
    }

    if (!pointedAtNew) {
        if (!writeObject(pointer, newPointer, error)) return false;
        mActiveRoot = candidate;
    }
    if ((receipt.isEmpty() && !writeObject(receiptPath, newPointer, error))
        || !clearTaskFile(error) || !removeMetadata(path, error)) return false;
    mPrepared = false;
    discardTemporary(id, false);
    return true;
}
