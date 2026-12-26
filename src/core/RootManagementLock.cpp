#include "RootManagementLock.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QStringList>
#include <vector>

#ifdef Q_OS_WIN
#  include <qt_windows.h>
#else
#  include <sys/stat.h>
#  include <dirent.h>
#  include <fcntl.h>
#  include <unistd.h>
#  include <cerrno>
#endif

namespace {
using Entry = RootManagementLock::Entry;
bool fail(QString *error, const char *reason)
{
    if (error) *error = QString::fromLatin1(reason);
    return false;
}
bool equal(const QString &a, const QString &b)
{
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}
QString absolutePath(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
}
QString hashRoot(const QString &path)
{
    QString key = path;
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return QString::fromLatin1(QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex());
}
QString independentPath(const QString &root)
{
    return QDir(QFileInfo(root).absolutePath()).filePath(".justdid-root-" + hashRoot(root) + ".lock");
}

#ifdef Q_OS_WIN
QString nativeLongPath(const QString &path)
{
    const auto native = QDir::toNativeSeparators(absolutePath(path));
    const QString slash(QLatin1Char(92));
    const auto prefix = slash + slash + "?" + slash;
    if (native.startsWith(prefix)) return native;
    if (native.startsWith(slash + slash)) return prefix + "UNC" + slash + native.mid(2);
    return prefix + native;
}
bool absentError(DWORD e)
{
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
}
Entry attributes(const QString &path)
{
    const auto native = nativeLongPath(path);
    const DWORD value = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
    if (value == INVALID_FILE_ATTRIBUTES)
        return absentError(GetLastError()) ? Entry::Missing : Entry::Unavailable;
    if (value & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))
        return Entry::Unsafe;
    return value & FILE_ATTRIBUTE_DIRECTORY ? Entry::Directory : Entry::RegularFile;
}
Entry checkReadable(const QString &path, Entry type)
{
    if (type == Entry::Directory) {
        const auto pattern = nativeLongPath(QDir(path).filePath("*"));
        WIN32_FIND_DATAW data {};
        const HANDLE search = FindFirstFileW(reinterpret_cast<LPCWSTR>(pattern.utf16()), &data);
        if (search == INVALID_HANDLE_VALUE) {
            const auto err = GetLastError();
            // An empty directory can report FILE_NOT_FOUND. Reconfirm the
            // directory still exists instead of interpreting a missing path
            // or a denied listing as an empty history.
            if ((err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES)
                    && attributes(path) == Entry::Directory)
                return Entry::Directory;
            return Entry::Unavailable;
        }
        FindClose(search);
        return attributes(path) == Entry::Directory ? Entry::Directory : Entry::Unavailable;
    }
    if (type == Entry::RegularFile) {
        const auto native = nativeLongPath(path);
        const HANDLE file = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return Entry::Unavailable;
        BY_HANDLE_FILE_INFORMATION info {};
        const bool regular = GetFileType(file) == FILE_TYPE_DISK
            && GetFileInformationByHandle(file, &info)
            && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
        CloseHandle(file);
        if (!regular) return Entry::Unavailable;
        return info.nNumberOfLinks == 1 ? Entry::RegularFile : Entry::Unsafe;
    }
    return type;
}
QString canonicalDirectory(const QString &path)
{
    const auto native = nativeLongPath(path);
    const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info {};
    if (!GetFileInformationByHandle(h, &info)
            || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(h); return {};
    }
    const DWORD needed = GetFinalPathNameByHandleW(h, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!needed || needed > 65536) { CloseHandle(h); return {}; }
    std::vector<wchar_t> buffer(size_t(needed) + 1);
    const DWORD length = GetFinalPathNameByHandleW(h, buffer.data(), DWORD(buffer.size()),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (!length || length >= buffer.size()) return {};
    QString result = QString::fromWCharArray(buffer.data(), int(length));
    const QString slash(QLatin1Char(92));
    const auto prefix = slash + slash + "?" + slash;
    if (result.startsWith(prefix + "UNC" + slash))
        result = slash + slash + result.mid(prefix.size() + 4);
    else if (result.startsWith(prefix))
        result = result.mid(prefix.size());
    else return {};
    return absolutePath(result);
}
bool permissionDenied(DWORD e)
{
    return e == ERROR_ACCESS_DENIED || e == ERROR_PRIVILEGE_NOT_HELD || e == ERROR_WRITE_PROTECT;
}
#else
Entry attributes(const QString &path)
{
    struct stat s {};
    const auto encoded = QFile::encodeName(path);
    if (::lstat(encoded.constData(), &s) != 0)
        return (errno == ENOENT || errno == ENOTDIR) ? Entry::Missing : Entry::Unavailable;
    if (S_ISLNK(s.st_mode)) return Entry::Unsafe;
    if (S_ISDIR(s.st_mode)) return Entry::Directory;
    if (S_ISREG(s.st_mode)) return Entry::RegularFile;
    return Entry::Unsafe;
}
Entry checkReadable(const QString &path, Entry type)
{
    const auto encoded = QFile::encodeName(path);
    if (type == Entry::Directory) {
        DIR *dir = ::opendir(encoded.constData());
        if (!dir) return Entry::Unavailable;
        ::closedir(dir);
        return Entry::Directory;
    }
    if (type == Entry::RegularFile) {
        const int fd = ::open(encoded.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return Entry::Unavailable;
        struct stat s {};
        const bool regular = ::fstat(fd, &s) == 0 && S_ISREG(s.st_mode);
        ::close(fd);
        if (!regular) return Entry::Unavailable;
        return s.st_nlink == 1 ? Entry::RegularFile : Entry::Unsafe;
    }
    return type;
}
QString canonicalDirectory(const QString &path)
{
    return QFileInfo(path).canonicalFilePath();
}
#endif

enum class LockResult { Acquired, ReadOnly, Busy, Unsafe, Unavailable, GuardFailed };
struct HeldLock {
    std::unique_ptr<QLockFile> lock;
#ifdef Q_OS_WIN
    HANDLE guard = INVALID_HANDLE_VALUE;
#endif
    ~HeldLock() { release(); }
    void release()
    {
#ifdef Q_OS_WIN
        if (guard != INVALID_HANDLE_VALUE) {
            CloseHandle(guard);
            guard = INVALID_HANDLE_VALUE;
        }
#endif
        lock.reset();
    }
    bool held() const { return lock && lock->isLocked(); }
    LockResult acquire(const QString &path, bool allowReadOnly)
    {
        const auto before = RootManagementLock::probe(path);
        if (before == Entry::Unsafe || before == Entry::Directory) return LockResult::Unsafe;
        if (before == Entry::Unavailable) return LockResult::Unavailable;
        auto candidate = std::make_unique<QLockFile>(path);
        candidate->setStaleLockTime(0);
        if (!candidate->tryLock(0)) {
            if (candidate->error() == QLockFile::LockFailedError) return LockResult::Busy;
            // Only a reliably absent lock plus a definite permission failure
            // permits the compatibility-only read path. Existing/unknown
            // locks could belong to a live older application.
            if (allowReadOnly && before == Entry::Missing
                    && candidate->error() == QLockFile::PermissionError
                    && RootManagementLock::probe(path) == Entry::Missing)
                return LockResult::ReadOnly;
            return LockResult::Unavailable;
        }
        if (RootManagementLock::probe(path) != Entry::RegularFile)
            return LockResult::GuardFailed;
#ifdef Q_OS_WIN
        const auto native = nativeLongPath(path);
        guard = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (guard == INVALID_HANDLE_VALUE) return LockResult::GuardFailed;
        BY_HANDLE_FILE_INFORMATION info {};
        if (!GetFileInformationByHandle(guard, &info)
                || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            CloseHandle(guard); guard = INVALID_HANDLE_VALUE;
            return LockResult::GuardFailed;
        }
#endif
        lock = std::move(candidate);
        return LockResult::Acquired;
    }
};
const char *lockError(LockResult result, bool legacy)
{
    switch(result) {
    case LockResult::Busy: return "MIGRATION_ROOT_IN_USE";
    case LockResult::Unsafe: return legacy ? "MIGRATION_LEGACY_PATH_UNSAFE" : "MIGRATION_ROOT_UNSAFE";
    case LockResult::GuardFailed: return legacy ? "MIGRATION_LEGACY_LOCK_GUARD_FAILED" : "MIGRATION_ROOT_LOCK_GUARD_FAILED";
    default: return legacy ? "MIGRATION_LEGACY_LOCK_UNAVAILABLE" : "MIGRATION_ROOT_LOCK_UNAVAILABLE";
    }
}
struct LegacyCandidate {
    QString state, independent;
    Entry stateType = Entry::Missing, lockType = Entry::Missing;
    bool trace() const { return stateType != Entry::Missing || lockType != Entry::Missing; }
};
}

struct RootManagementLock::Impl {
    QString root, state, legacy, bridgeDir;
    HeldLock fixed, independent, bridge;
    bool cleanupReady = false, createdBridge = false;
    ~Impl()
    {
        // Keep the fixed lock until old locks and possible empty-directory
        // cleanup are finished. Never delete a live or nonempty old folder.
        bridge.release();
        if ((cleanupReady || createdBridge) && !bridgeDir.isEmpty()
                && RootManagementLock::probe(bridgeDir) == Entry::Directory)
            QDir().rmdir(bridgeDir);
        independent.release();
        fixed.release();
    }
};

RootManagementLock::RootManagementLock() = default;
RootManagementLock::~RootManagementLock() = default;

RootManagementLock::Entry RootManagementLock::probe(const QString &path)
{
    if (path.trimmed().isEmpty()) return Entry::Unavailable;
    const auto absolute = absolutePath(path);
    QString parent = QFileInfo(absolute).absolutePath();
    while (!parent.isEmpty() && !equal(parent, absolute)) {
        const auto type = attributes(parent);
        if (type == Entry::Unsafe || type == Entry::RegularFile) return Entry::Unsafe;
        if (type == Entry::Unavailable) return Entry::Unavailable;
        // Continue walking even when a parent is missing: an existing
        // ancestor may itself be a reparse point or inaccessible.
        const auto next = QFileInfo(parent).absolutePath();
        if (equal(parent, next)) break;
        parent = next;
    }
    return checkReadable(absolute, attributes(absolute));
}

QString RootManagementLock::legacyStatePath(const QString &canonicalRoot)
{
    if (canonicalRoot.trimmed().isEmpty()) return {};
    const QFileInfo root(absolutePath(canonicalRoot));
    // Caller supplies the canonical-root identity. Its original v1.2.5
    // sibling path is a hash of parent/name, case-folded on Windows.
    return QDir(root.absolutePath()).filePath(".justdid-migration-" + hashRoot(root.absoluteFilePath()));
}

bool RootManagementLock::acquire(const QString &configuredRoot, QString *error)
{
    if (error) error->clear();
    if (d || configuredRoot.trimmed().isEmpty()) return fail(error, "MIGRATION_ROOT_INVALID");
    const QString configured = absolutePath(configuredRoot);
    if (QDir(configured).isRoot() || QFileInfo(configured).fileName().isEmpty())
        return fail(error, "MIGRATION_ROOT_INVALID");
    const auto type = probe(configured);
    if (type == Entry::Unsafe || type == Entry::RegularFile)
        return fail(error, "MIGRATION_ROOT_UNSAFE");
    if (type == Entry::Unavailable) return fail(error, "MIGRATION_ROOT_UNAVAILABLE");
    if (type == Entry::Missing && !QDir().mkpath(configured))
        return fail(error, "MIGRATION_ROOT_CREATE_FAILED");
    if (probe(configured) != Entry::Directory) return fail(error, "MIGRATION_ROOT_UNSAFE");

    auto next = std::make_unique<Impl>();
    next->root = canonicalDirectory(configured);
    if (next->root.isEmpty() || QDir(next->root).isRoot() || probe(next->root) != Entry::Directory)
        return fail(error, "MIGRATION_ROOT_UNSAFE");
    next->state = QDir(next->root).filePath(".justdid");
    // A root may be writable even when its parent is strictly read-only.
    // This is the only file a fresh startup has to create outside management.
    auto fixed = next->fixed.acquire(QDir(next->root).filePath(".justdid.lock"), false);
    if (fixed != LockResult::Acquired) return fail(error, lockError(fixed, false));

    const QFileInfo original(configured);
    const QString oldParent = QFileInfo(original.absolutePath()).canonicalFilePath();
    if (oldParent.isEmpty() || probe(oldParent) != Entry::Directory)
        return fail(error, "MIGRATION_LEGACY_PATH_UNAVAILABLE");
    const QString oldIdentity = QDir(oldParent).filePath(original.fileName());
    QList<LegacyCandidate> traces;
    QStringList seen;
    QStringList identities{next->root, oldIdentity};
#ifdef Q_OS_WIN
    // Old releases retain the final configured name even when it is an
    // existing 8.3 alias. Detect that exact historical identity as well.
    const auto native = nativeLongPath(next->root);
    const DWORD shortSize = GetShortPathNameW(reinterpret_cast<LPCWSTR>(native.utf16()), nullptr, 0);
    if (shortSize && shortSize <= 65536) {
        std::vector<wchar_t> alias(size_t(shortSize) + 1);
        const DWORD count = GetShortPathNameW(reinterpret_cast<LPCWSTR>(native.utf16()),
                                              alias.data(), DWORD(alias.size()));
        if (count && count < alias.size()) {
            const auto aliasName = QFileInfo(QDir::fromNativeSeparators(
                QString::fromWCharArray(alias.data(), int(count)))).fileName();
            if (!aliasName.isEmpty()) identities.append(QDir(oldParent).filePath(aliasName));
        }
    }
#endif
    for (const auto &root : identities) {
        LegacyCandidate c;
        c.state = legacyStatePath(root);
        c.independent = independentPath(root);
        bool duplicate = false;
        for (const auto &p : seen) if (equal(p,c.state)) { duplicate = true; break; }
        if (duplicate) continue;
        seen.append(c.state);
        if (equal(c.state,next->root) || equal(c.independent,next->root))
            return fail(error, "MIGRATION_LEGACY_PATH_UNSAFE");
        c.stateType = probe(c.state);
        c.lockType = probe(c.independent);
        if (c.stateType == Entry::Unavailable || c.lockType == Entry::Unavailable)
            return fail(error, "MIGRATION_LEGACY_PATH_UNAVAILABLE");
        if ((c.stateType != Entry::Missing && c.stateType != Entry::Directory)
                || (c.lockType != Entry::Missing && c.lockType != Entry::RegularFile))
            return fail(error, "MIGRATION_LEGACY_PATH_UNSAFE");
        if (c.trace()) traces.append(c);
    }
    if (traces.size() > 1) return fail(error, "MIGRATION_LEGACY_IDENTITY_CONFLICT");
    if (traces.isEmpty()) {
        // Important: do NOT create an old-style sibling lock or .justdid.
        d = std::move(next);
        return true;
    }

    const auto c = traces.first();
    const auto independent = next->independent.acquire(c.independent, true);
    if (independent != LockResult::Acquired && independent != LockResult::ReadOnly)
        return fail(error, lockError(independent, true));

    auto legacyType = probe(c.state);
    if (legacyType != Entry::Directory && legacyType != Entry::Missing)
        return fail(error, legacyType == Entry::Unsafe || legacyType == Entry::RegularFile
                    ? "MIGRATION_LEGACY_PATH_UNSAFE" : "MIGRATION_LEGACY_PATH_UNAVAILABLE");
    if (legacyType == Entry::Missing && c.stateType == Entry::Directory)
        return fail(error, "MIGRATION_LEGACY_PATH_UNAVAILABLE");
    if (legacyType == Entry::Directory) next->legacy = c.state;
    next->bridgeDir = c.state;

    if (legacyType == Entry::Missing) {
        // An old independent lock alone is evidence of a previous/current
        // v1.2.5 startup. Hold a bridge for older builds too if permitted,
        // but never report a newly-created empty bridge as migration history.
        bool created = false, permission = false;
#ifdef Q_OS_WIN
        const auto native = nativeLongPath(c.state);
        created = CreateDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16()), nullptr) != 0;
        if (!created) permission = permissionDenied(GetLastError());
#else
        created = ::mkdir(QFile::encodeName(c.state).constData(), 0700) == 0;
        if (!created) permission = errno == EACCES || errno == EPERM || errno == EROFS;
#endif
        const auto after = probe(c.state);
        if (after == Entry::Missing && permission) {
            // Same-account old releases cannot create the analogous lock.
            // There is no legacy history to read or clean in this case.
            d = std::move(next);
            return true;
        }
        if (after != Entry::Directory)
            return fail(error, "MIGRATION_LEGACY_PATH_UNAVAILABLE");
        next->createdBridge = created;
        if (!created) next->legacy = c.state; // another process created it; inspect normally
    }

    const auto bridge = next->bridge.acquire(QDir(c.state).filePath("root.lock"), true);
    if (bridge != LockResult::Acquired && bridge != LockResult::ReadOnly)
        return fail(error, lockError(bridge, true));
    // A denied, definitely absent old lock permits read-only completed
    // history adoption. Never recover or remove legacy mutable state then.
    d = std::move(next);
    return true;
}

QString RootManagementLock::baseRoot() const { return d ? d->root : QString{}; }
QString RootManagementLock::stateDir() const { return d ? d->state : QString{}; }
QString RootManagementLock::legacyStateDir() const { return d ? d->legacy : QString{}; }
bool RootManagementLock::isLocked() const { return d && d->fixed.held(); }
bool RootManagementLock::legacyWritable() const { return d && !d->legacy.isEmpty() && d->bridge.held(); }
void RootManagementLock::markLegacyCleanupReady()
{
    if (legacyWritable()) d->cleanupReady = true;
}
