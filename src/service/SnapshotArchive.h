#pragma once

#include <QString>
#include <QtTypes>

namespace SnapshotArchive {

inline constexpr qint64 MaxArchiveBytes = 2LL * 1024 * 1024 * 1024;
inline constexpr qint64 MaxUnpackedBytes = 2LL * 1024 * 1024 * 1024;
inline constexpr qint64 MaxEntryBytes = 128LL * 1024 * 1024;
inline constexpr int MaxFiles = 40000;

struct Inventory {
    qint64 unpackedBytes = 0;
    int fileCount = 0;
};

// Writes to a nonexistent file in a private work directory. Publish it only after success.
bool write(const QString &snapshotRoot, const QString &archivePath, Inventory &out,
           QString *error = nullptr);
// Extracts only supported snapshot entries into a private, empty staging directory.
// Callers must discard staging on failure and verify transport integrity before calling.
bool extract(const QString &archive, const QString &staging, const Inventory &inventory,
             QString *error = nullptr);

// Local backups share the snapshot payload but require a distinct format marker.
bool writeBackup(const QString &snapshotRoot, const QString &archivePath, Inventory &out,
                 QString *error = nullptr);
bool extractBackup(const QString &archive, const QString &staging, Inventory &out,
                   QString *error = nullptr);

} // namespace SnapshotArchive
