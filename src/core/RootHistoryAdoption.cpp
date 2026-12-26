#include "RootHistoryAdoption.h"
#include "RootManagementLock.h"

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
#include <QStringList>
#ifdef Q_OS_WIN
# include <qt_windows.h>
#endif

namespace RootHistoryAdoption {
namespace {
using Entry = RootManagementLock::Entry;
constexpr qint64 MaxMarkerBytes = 64LL * 1024 * 1024;
constexpr qint64 CopyChunkBytes = 1024 * 1024;
const QString MarkerName = QStringLiteral("legacy-adoption.json");

struct Fingerprint {
    qint64 size = 0;
    QString sha256;
    bool operator==(const Fingerprint &other) const {
        return size == other.size && sha256 == other.sha256;
    }
};
using Files = QMap<QString, Fingerprint>;

struct Inventory {
    Files files;
    bool directoryExists = false;
    bool requiresRecovery = false;
};

struct Marker {
    QString phase;
    QString source;
    Files files;
};

bool fail(QString *error, const char *code) {
    if (error) *error = QString::fromLatin1(code);
    return false;
}

QString abs(const QString &path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

bool equalPath(const QString &a, const QString &b) {
#ifdef Q_OS_WIN
    return a.compare(b, Qt::CaseInsensitive) == 0;
#else
    return a == b;
#endif
}

bool overlaps(const QString &a, const QString &b) {
    if (equalPath(a, b)) return true;
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    return a.startsWith(b + '/', sensitivity) || b.startsWith(a + '/', sensitivity);
}

bool expectedEntry(Entry actual, Entry expected, QString *error) {
    if (actual == expected) return true;
    if (actual == Entry::Unavailable) return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
    return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
}

bool validId(const QString &name) {
    static const QRegularExpression re(
        QStringLiteral(R"(\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\z)"));
    return re.match(name).hasMatch() && name != "00000000-0000-0000-0000-000000000000";
}

bool validHash(const QString &name) {
    static const QRegularExpression re(QStringLiteral(R"(\A[0-9a-f]{64}\z)"));
    return re.match(name).hasMatch();
}

bool validLegacyName(const QString &name) {
    static const QString prefix = QStringLiteral(".justdid-migration-");
    return name.startsWith(prefix) && validHash(name.mid(prefix.size()));
}

bool receiptDirectory(const QString &name) {
    return name == "receipts" || name == "export-receipts" || name == "backup-receipts";
}

bool workDirectory(const QString &name) {
    return name == "tasks" || name == "replacement" || name == "generations";
}

bool workFile(const QString &name) {
    return name == "active-root.json" || name == "task.json" || name == "commit.json"
        || name == "local-commit.json" || name == "replace-intent.json";
}

bool knownHistoryPath(const QString &relative) {
    if (relative == "layout-state.json") return true;
    const auto parts = relative.split('/');
    if (parts.size() != 2 || !receiptDirectory(parts.first()) || !parts.last().endsWith(".json"))
        return false;
    const auto key = parts.last().chopped(5);
    return parts.first() == "backup-receipts" ? validHash(key) : validId(key);
}

#ifdef Q_OS_WIN
QString nativeLongPath(const QString &path) {
    const auto native = QDir::toNativeSeparators(abs(path));
    const QString slash(QLatin1Char(92));
    const auto prefix = slash + slash + "?" + slash;
    if (native.startsWith(prefix)) return native;
    if (native.startsWith(slash + slash)) return prefix + "UNC" + slash + native.mid(2);
    return prefix + native;
}
#endif

bool entries(const QString &path, QStringList &out, QString *error) {
    out.clear();
    if (!expectedEntry(RootManagementLock::probe(path), Entry::Directory, error)) return false;
#ifdef Q_OS_WIN
    const auto pattern = nativeLongPath(path) + "\\*";
    WIN32_FIND_DATAW item{};
    HANDLE find = FindFirstFileW(reinterpret_cast<LPCWSTR>(pattern.utf16()), &item);
    if (find == INVALID_HANDLE_VALUE) {
        const auto code = GetLastError();
        // An actually empty directory is not an unavailable directory.
        if ((code == ERROR_FILE_NOT_FOUND || code == ERROR_NO_MORE_FILES)
            && RootManagementLock::probe(path) == Entry::Directory) return true;
        return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
    }
    do {
        const auto name = QString::fromWCharArray(item.cFileName);
        if (name != "." && name != "..") out.append(name);
    } while (FindNextFileW(find, &item));
    const auto code = GetLastError();
    FindClose(find);
    if (code != ERROR_NO_MORE_FILES) return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
#else
    const QDir dir(path);
    if (!dir.isReadable()) return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
    out = dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
#endif
    out.sort(Qt::CaseSensitive);
    return true;
}

bool fingerprint(const QString &path, Fingerprint &out, QString *error) {
    if (!expectedEntry(RootManagementLock::probe(path), Entry::RegularFile, error)) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(error, "MIGRATION_HISTORY_READ_FAILED");
    const auto length = file.size();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (length < 0 || !hash.addData(&file) || file.error() != QFileDevice::NoError
        || !file.atEnd() || file.pos() != length || file.size() != length)
        return fail(error, "MIGRATION_HISTORY_READ_FAILED");
    out = {length, QString::fromLatin1(hash.result().toHex())};
    return true;
}

bool inventory(const QString &state, bool internal, bool allowMarker,
               Inventory &out, QString *error) {
    out = {};
    if (state.isEmpty()) {
        if (internal) return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
        return true;
    }
    const auto rootType = RootManagementLock::probe(state);
    if (rootType == Entry::Missing) return true;
    if (!expectedEntry(rootType, Entry::Directory, error)) return false;
    out.directoryExists = true;
    QStringList children;
    if (!entries(state, children, error)) return false;
    for (const auto &name : children) {
        if (internal && name == "search") continue; // derived cache is never adopted
        const auto path = QDir(state).filePath(name);
        const auto type = RootManagementLock::probe(path);
        if (type == Entry::Unsafe) return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
        if (type == Entry::Unavailable || type == Entry::Missing)
            return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
        if (!internal && name == "root.lock") {
            if (!expectedEntry(type, Entry::RegularFile, error)) return false;
        } else if (name == MarkerName && internal) {
            if (!allowMarker) return fail(error, "MIGRATION_HISTORY_INTERNAL_NOT_EMPTY");
            if (!expectedEntry(type, Entry::RegularFile, error)) return false;
        } else if (name == "layout-state.json") {
            Fingerprint item;
            if (!fingerprint(path, item, error)) return false;
            out.files.insert(name, item);
        } else if (receiptDirectory(name)) {
            if (!expectedEntry(type, Entry::Directory, error)) return false;
            QStringList receipts;
            if (!entries(path, receipts, error)) return false;
            for (const auto &receipt : receipts) {
                const auto relative = name + '/' + receipt;
                if (!knownHistoryPath(relative))
                    return fail(error, "MIGRATION_HISTORY_UNKNOWN_ENTRY");
                Fingerprint item;
                if (!fingerprint(QDir(path).filePath(receipt), item, error)) return false;
                out.files.insert(relative, item);
            }
        } else if (workFile(name)) {
            if (!expectedEntry(type, Entry::RegularFile, error)) return false;
            out.requiresRecovery = true;
        } else if (workDirectory(name)) {
            if (!expectedEntry(type, Entry::Directory, error)) return false;
            QStringList work;
            if (!entries(path, work, error)) return false;
            if (!work.isEmpty()) {
                // Its contents belong to the original recovery protocol,
                // not this history adoption. Never traverse or copy them.
                for (const auto &entry : work) {
                    const auto child = RootManagementLock::probe(QDir(path).filePath(entry));
                    if (child == Entry::Unsafe) return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
                    if (child != Entry::Directory && child != Entry::RegularFile)
                        return fail(error, "MIGRATION_HISTORY_UNAVAILABLE");
                }
                out.requiresRecovery = true;
            }
        } else {
            return fail(error, "MIGRATION_HISTORY_UNKNOWN_ENTRY");
        }
    }
    return true;
}

bool subset(const Files &current, const Files &recorded) {
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        const auto expected = recorded.constFind(it.key());
        if (expected == recorded.cend() || !(*expected == *it)) return false;
    }
    return true;
}

bool safeRoots(const QString &legacy, const QString &state, QString *error) {
    if (state.trimmed().isEmpty()) return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
    if (!legacy.isEmpty()) {
        if (!validLegacyName(QFileInfo(abs(legacy)).fileName()))
            return fail(error, "MIGRATION_HISTORY_LEGACY_NAME_INVALID");
        if (overlaps(abs(legacy), abs(state))) return fail(error, "MIGRATION_HISTORY_PATH_UNSAFE");
    }
    return true;
}

bool readMarker(const QString &state, Marker &marker, bool &exists, QString *error) {
    exists = false;
    marker = {};
    const auto stateEntry = RootManagementLock::probe(state);
    if (stateEntry == Entry::Missing) return true;
    if (!expectedEntry(stateEntry, Entry::Directory, error)) return false;
    const auto path = QDir(state).filePath(MarkerName);
    const auto type = RootManagementLock::probe(path);
    if (type == Entry::Missing) return true;
    if (!expectedEntry(type, Entry::RegularFile, error)) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fail(error, "MIGRATION_HISTORY_READ_FAILED");
    const auto length = file.size();
    if (length <= 0 || length > MaxMarkerBytes) return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    const auto data = file.read(MaxMarkerBytes + 1);
    QJsonParseError parse{};
    const auto doc = QJsonDocument::fromJson(data, &parse);
    if (file.error() != QFileDevice::NoError || !file.atEnd() || data.size() != length
        || file.size() != length || parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    const auto object = doc.object();
    const auto phase = object.value("phase").toString(), source = object.value("source").toString();
    const auto list = object.value("files");
    if (object.size() != 4 || object.value("schema").toInt(-1) != 1
        || (phase != "COPYING" && phase != "COMPLETE") || !validLegacyName(source)
        || !list.isArray() || list.toArray().isEmpty())
        return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    Files result;
    for (const auto &value : list.toArray()) {
        if (!value.isObject()) return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
        const auto item = value.toObject();
        const auto relative = item.value("path").toString();
        const auto sha = item.value("sha256").toString();
        const auto sizeValue = item.value("size");
        const auto size = sizeValue.toInteger(-1);
        if (item.size() != 3 || !knownHistoryPath(relative) || !validHash(sha) || size < 0
            || !sizeValue.isDouble() || sizeValue != QJsonValue(size) || result.contains(relative))
            return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
        result.insert(relative, {size, sha});
    }
    marker = {phase, source, result};
    exists = true;
    return true;
}

bool writeMarker(const QString &state, const Marker &marker, QString *error) {
    if (!expectedEntry(RootManagementLock::probe(state), Entry::Directory, error)) return false;
    QJsonArray list;
    for (auto it = marker.files.cbegin(); it != marker.files.cend(); ++it)
        list.append(QJsonObject{{"path", it.key()}, {"sha256", it->sha256}, {"size", it->size}});
    const auto bytes = QJsonDocument(QJsonObject{{"schema", 1}, {"phase", marker.phase},
                            {"source", marker.source}, {"files", list}}).toJson(QJsonDocument::Compact);
    if (bytes.size() > MaxMarkerBytes) return fail(error, "MIGRATION_HISTORY_MANIFEST_TOO_LARGE");
    const auto path = QDir(state).filePath(MarkerName);
    const auto type = RootManagementLock::probe(path);
    if (type != Entry::Missing && !expectedEntry(type, Entry::RegularFile, error)) return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return fail(error, "MIGRATION_HISTORY_MARKER_WRITE_FAILED");
    return true;
}

bool ensureDirectory(const QString &path, QString *error) {
    const auto type = RootManagementLock::probe(path);
    if (type == Entry::Directory) return true;
    if (type != Entry::Missing) return expectedEntry(type, Entry::Directory, error);
    if (!QDir().mkpath(path)) return fail(error, "MIGRATION_HISTORY_DESTINATION_UNAVAILABLE");
    return expectedEntry(RootManagementLock::probe(path), Entry::Directory, error);
}

bool sourceMatches(const QString &legacy, const Marker &marker, const Inventory &source,
                   bool exact, QString *error) {
    const bool sameSource = !legacy.isEmpty() && QFileInfo(abs(legacy)).fileName() == marker.source;
    if (exact && (!source.directoryExists || source.files.isEmpty()))
        return fail(error, "MIGRATION_HISTORY_SOURCE_MISSING");
    if (source.requiresRecovery)
        return fail(error, "MIGRATION_HISTORY_SOURCE_CONFLICT");
    if (!sameSource) {
        if (exact || !source.files.isEmpty()) return fail(error, "MIGRATION_HISTORY_SOURCE_CONFLICT");
        return true; // completed root can move, changing its old path hash
    }
    if (!subset(source.files, marker.files) || (exact && source.files != marker.files))
        return fail(error, "MIGRATION_HISTORY_SOURCE_CHANGED");
    return true;
}

bool copyKnown(const QString &source, const QString &target, const Fingerprint &expected,
               QString *error) {
    if (!expectedEntry(RootManagementLock::probe(source), Entry::RegularFile, error)) return false;
    const auto destination = RootManagementLock::probe(target);
    if (destination != Entry::Missing) {
        Fingerprint actual;
        if (!fingerprint(target, actual, error)) return false;
        return actual == expected || fail(error, "MIGRATION_HISTORY_TARGET_CONFLICT");
    }
    if (!ensureDirectory(QFileInfo(target).absolutePath(), error)) return false;
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly) || input.size() != expected.size)
        return fail(error, "MIGRATION_HISTORY_SOURCE_CHANGED");
    QSaveFile output(target);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) return fail(error, "MIGRATION_HISTORY_COPY_FAILED");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 size = 0;
    while (!input.atEnd()) {
        const auto bytes = input.read(CopyChunkBytes);
        if (bytes.isEmpty() || input.error() != QFileDevice::NoError
            || size > expected.size || bytes.size() > expected.size - size)
            return fail(error, "MIGRATION_HISTORY_SOURCE_CHANGED");
        size += bytes.size();
        hash.addData(bytes);
        if (output.write(bytes) != bytes.size()) return fail(error, "MIGRATION_HISTORY_COPY_FAILED");
    }
    if (input.error() != QFileDevice::NoError || input.size() != expected.size || size != expected.size
        || QString::fromLatin1(hash.result().toHex()) != expected.sha256)
        return fail(error, "MIGRATION_HISTORY_SOURCE_CHANGED");
    // Do not overwrite a destination that appeared during the copy.
    if (RootManagementLock::probe(target) != Entry::Missing) {
        output.cancelWriting();
        Fingerprint actual;
        if (!fingerprint(target, actual, error)) return false;
        return actual == expected || fail(error, "MIGRATION_HISTORY_TARGET_CONFLICT");
    }
    if (!output.commit()) return fail(error, "MIGRATION_HISTORY_COPY_FAILED");
    Fingerprint written;
    if (!fingerprint(target, written, error)) return false;
    return written == expected || fail(error, "MIGRATION_HISTORY_TARGET_CONFLICT");
}

} // namespace

bool inspectLegacy(const QString &legacyState, LegacyKind *kind, QString *error) {
    if (error) error->clear();
    if (kind) *kind = LegacyKind::Empty;
    if (!legacyState.isEmpty() && !validLegacyName(QFileInfo(abs(legacyState)).fileName()))
        return fail(error, "MIGRATION_HISTORY_LEGACY_NAME_INVALID");
    Inventory source;
    if (!inventory(legacyState, false, false, source, error)) return false;
    if (kind) *kind = source.requiresRecovery ? LegacyKind::RequiresOriginalRecovery
        : (source.files.isEmpty() ? LegacyKind::Empty : LegacyKind::CompletedHistory);
    return true;
}

bool emptyOrAbsentInternal(const QString &state, QString *error) {
    if (error) error->clear();
    Inventory target;
    if (!inventory(state, true, false, target, error)) return false;
    return (target.files.isEmpty() && !target.requiresRecovery)
        || fail(error, "MIGRATION_HISTORY_INTERNAL_NOT_EMPTY");
}

bool adoptCompleted(const QString &legacyState, const QString &newState, QString *error) {
    if (error) error->clear();
    if (!safeRoots(legacyState, newState, error)) return false;
    Marker marker;
    bool hasMarker = false;
    if (!readMarker(newState, marker, hasMarker, error)) return false;
    Inventory source;
    if (!inventory(legacyState, false, false, source, error)) return false;
    if (hasMarker && marker.phase == "COMPLETE")
        return sourceMatches(legacyState, marker, source, false, error);
    if (source.requiresRecovery) return fail(error, "MIGRATION_HISTORY_LEGACY_RECOVERY_REQUIRED");
    if (!hasMarker && source.files.isEmpty()) return true;
    Inventory target;
    if (!inventory(newState, true, hasMarker, target, error)) return false;
    if (!hasMarker) {
        if (target.requiresRecovery || !target.files.isEmpty())
            return fail(error, "MIGRATION_HISTORY_INTERNAL_NOT_EMPTY");
        if (!ensureDirectory(newState, error)) return false;
        marker = {"COPYING", QFileInfo(abs(legacyState)).fileName(), source.files};
        if (!writeMarker(newState, marker, error)) return false;
    }
    if (!sourceMatches(legacyState, marker, source, true, error)) return false;
    if (target.requiresRecovery || !subset(target.files, marker.files))
        return fail(error, "MIGRATION_HISTORY_TARGET_CONFLICT");
    for (auto it = marker.files.cbegin(); it != marker.files.cend(); ++it) {
        if (!copyKnown(QDir(legacyState).filePath(it.key()), QDir(newState).filePath(it.key()), *it, error))
            return false;
    }
    Inventory currentSource, currentTarget;
    if (!inventory(legacyState, false, false, currentSource, error)
        || !sourceMatches(legacyState, marker, currentSource, true, error)
        || !inventory(newState, true, true, currentTarget, error)) return false;
    if (currentTarget.requiresRecovery || currentTarget.files != marker.files)
        return fail(error, "MIGRATION_HISTORY_TARGET_CONFLICT");
    Marker currentMarker;
    bool markerExists = false;
    if (!readMarker(newState, currentMarker, markerExists, error)) return false;
    if (!markerExists || currentMarker.phase != marker.phase || currentMarker.source != marker.source
        || currentMarker.files != marker.files)
        return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    marker.phase = "COMPLETE";
    return writeMarker(newState, marker, error);
}

bool cleanupAdopted(const QString &legacyState, const QString &newState, QString *error) {
    if (error) error->clear();
    if (!safeRoots(legacyState, newState, error)) return false;
    Marker marker;
    bool hasMarker = false;
    if (!readMarker(newState, marker, hasMarker, error)) return false;
    Inventory source;
    if (!inventory(legacyState, false, false, source, error)) return false;
    if (!hasMarker) {
        return (!source.requiresRecovery && source.files.isEmpty())
            || fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    }
    if (marker.phase != "COMPLETE") return fail(error, "MIGRATION_HISTORY_MARKER_INVALID");
    if (!sourceMatches(legacyState, marker, source, false, error)) return false;
    if (!source.directoryExists || QFileInfo(abs(legacyState)).fileName() != marker.source)
        return true;
    // Recheck every file immediately before unlinking it. Failed deletions
    // are deliberately non-fatal; a restart accepts the same-hash subset.
    for (auto it = source.files.cbegin(); it != source.files.cend(); ++it) {
        const auto path = QDir(legacyState).filePath(it.key());
        if (RootManagementLock::probe(path) == Entry::Missing) continue;
        Fingerprint actual;
        if (!fingerprint(path, actual, error)) return false;
        if (!(actual == *it)) return fail(error, "MIGRATION_HISTORY_SOURCE_CHANGED");
        (void)QFile::remove(path);
    }
    const QDir legacy(legacyState);
    for (const auto *name : {"receipts", "export-receipts", "backup-receipts",
                             "tasks", "replacement", "generations"}) {
        const auto path = legacy.filePath(QString::fromLatin1(name));
        if (RootManagementLock::probe(path) != Entry::Directory) continue;
        QStringList remaining;
        QString ignored;
        if (entries(path, remaining, &ignored) && remaining.isEmpty())
            (void)legacy.rmdir(QString::fromLatin1(name));
    }
    // The caller's bridge lock remains present and owned. Never touch it or
    // recursively remove the old state directory.
    return true;
}

} // namespace RootHistoryAdoption
