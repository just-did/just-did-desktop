#pragma once

#include "SnapshotArchive.h"

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>

class MigrationPackage final {
public:
    static constexpr qint64 PartBytes = 8 * 1024 * 1024;
    static constexpr qint64 MaxArchiveBytes = SnapshotArchive::MaxArchiveBytes;
    static constexpr qint64 MaxUnpackedBytes = SnapshotArchive::MaxUnpackedBytes;
    static constexpr qint64 MaxEntryBytes = SnapshotArchive::MaxEntryBytes;
    static constexpr int MaxFiles = SnapshotArchive::MaxFiles;
    static constexpr int MaxManifestBytes = 128 * 1024;

    struct Part {
        int index = 0;
        qint64 bytes = 0;
        QByteArray sha256;
    };

    struct Manifest {
        int protocolVersion = 1;
        QString exportId;
        QDateTime snapshotAt;
        qint64 archiveBytes = 0;
        QByteArray archiveSha256;
        qint64 unpackedBytes = 0;
        int fileCount = 0;
        QList<Part> parts;
    };

    static QByteArray manifestHash(const QByteArray &raw);
    static bool parseManifest(const QByteArray &raw, Manifest &out, QString *error = nullptr);
    static QByteArray serializeManifest(const Manifest &manifest);
    static QString partPath(const QString &partsDir, int index);
    static bool verifyPart(const QString &path, const Part &part, QString *error = nullptr);

    // Output paths must not exist. The caller-provided parents must be private task directories.
    static bool build(const QString &snapshotRoot, const QString &partsDir,
                      const QString &exportId, Manifest &out, QString *error = nullptr,
                      const QDateTime &snapshotAt = {});
    static bool extract(const Manifest &manifest, const QString &partsDir,
                        const QString &freshStagingRoot, QString *error = nullptr,
                        const QString &retainedArchive = {});
};
