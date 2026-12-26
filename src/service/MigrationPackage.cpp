#include "MigrationPackage.h"
#include "SnapshotArchive.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>

namespace {
using Manifest = MigrationPackage::Manifest;
using Part = MigrationPackage::Part;
constexpr int BufferBytes = 64 * 1024;
constexpr qint64 ReserveBytes = 16 * 1024 * 1024;

bool fail(QString *error, const char *code)
{
    if (error)
        *error = QString::fromLatin1(code);
    return false;
}

bool isLink(const QFileInfo &info)
{
    return info.isSymLink() || info.isJunction();
}

bool validHash(const QByteArray &value)
{
    return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool validId(const QString &value)
{
    const QUuid id(value);
    return !id.isNull() && id.toString(QUuid::WithoutBraces) == value;
}

bool validManifest(const Manifest &manifest)
{
    if (manifest.protocolVersion != 1 || !validId(manifest.exportId) ||
        !manifest.snapshotAt.isValid() || manifest.archiveBytes <= 0 ||
        manifest.archiveBytes > MigrationPackage::MaxArchiveBytes ||
        !validHash(manifest.archiveSha256) || manifest.unpackedBytes < 0 ||
        manifest.unpackedBytes > MigrationPackage::MaxUnpackedBytes ||
        manifest.fileCount < 2 || manifest.fileCount > MigrationPackage::MaxFiles)
        return false;

    const qint64 expectedCount = (manifest.archiveBytes - 1) / MigrationPackage::PartBytes + 1;
    if (manifest.parts.size() != expectedCount)
        return false;
    for (int i = 0; i < manifest.parts.size(); ++i) {
        const auto &part = manifest.parts.at(i);
        const qint64 expectedBytes = std::min(
            MigrationPackage::PartBytes,
            manifest.archiveBytes - static_cast<qint64>(i) * MigrationPackage::PartBytes);
        if (part.index != i || part.bytes != expectedBytes || !validHash(part.sha256))
            return false;
    }
    return true;
}

bool hasRoom(const QString &path, qint64 bytes)
{
    const QStorageInfo storage(path);
    return storage.isValid() && storage.isReady() && storage.bytesAvailable() >= bytes + ReserveBytes;
}

bool freshDestination(const QString &path)
{
    if (path.isEmpty())
        return false;
    const QFileInfo info(path);
    const QFileInfo parent(info.absolutePath());
    return !info.exists() && !isLink(info) && parent.isDir() && !isLink(parent) &&
           info.fileName() != QStringLiteral(".") && info.fileName() != QStringLiteral("..");
}

bool copyVerifiedPart(const QString &path, const Part &part, QIODevice *dest,
                      QCryptographicHash *archiveHash, QString *error)
{
    if (part.index < 0 || part.bytes <= 0 || part.bytes > MigrationPackage::PartBytes ||
        !validHash(part.sha256))
        return fail(error, "INVALID_MANIFEST");

    const QFileInfo info(path);
    if (isLink(info) || !info.isFile())
        return fail(error, "PART_NOT_FOUND");
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly))
        return fail(error, "PART_READ_FAILED");
    if (input.size() != part.bytes)
        return fail(error, "PART_HASH_MISMATCH");

    QCryptographicHash digest(QCryptographicHash::Sha256);
    QByteArray buffer(BufferBytes, '\0');
    qint64 done = 0;
    while (true) {
        const auto n = input.read(buffer.data(), buffer.size());
        if (n == 0)
            break;
        if (n < 0 || n > part.bytes - done)
            return fail(error, "PART_HASH_MISMATCH");
        const QByteArrayView view(buffer.constData(), n);
        digest.addData(view);
        if (archiveHash)
            archiveHash->addData(view);
        if (dest && dest->write(buffer.constData(), n) != n)
            return fail(error, "PACKAGE_WRITE_FAILED");
        done += n;
    }
    if (done != part.bytes || digest.result().toHex() != part.sha256)
        return fail(error, "PART_HASH_MISMATCH");
    return true;
}

} // namespace

QByteArray MigrationPackage::manifestHash(const QByteArray &raw)
{
    return QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex();
}

bool MigrationPackage::parseManifest(const QByteArray &raw, Manifest &out, QString *error)
{
    if (raw.isEmpty() || raw.size() > MaxManifestBytes)
        return fail(error, "INVALID_MANIFEST");
    QJsonParseError parseError{};
    const auto doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return fail(error, "INVALID_MANIFEST");
    const auto o = doc.object();
    const int version = o.value(QStringLiteral("protocolVersion")).toInt(-1);
    if (version != 1)
        return fail(error, version < 0 ? "INVALID_MANIFEST" : "UNSUPPORTED_PROTOCOL");
    if (o.value(QStringLiteral("archiveFormat")).toString() != QStringLiteral("zip"))
        return fail(error, "INVALID_MANIFEST");

    Manifest parsed;
    parsed.exportId = o.value(QStringLiteral("exportId")).toString();
    const auto stamp = o.value(QStringLiteral("snapshotAt")).toString();
    static const QRegularExpression timeOffset(QStringLiteral("(?:Z|[+-][0-9]{2}:[0-9]{2})\\z"));
    if (!timeOffset.match(stamp).hasMatch())
        return fail(error, "INVALID_MANIFEST");
    parsed.snapshotAt = QDateTime::fromString(stamp, Qt::ISODateWithMs);
    parsed.archiveBytes = o.value(QStringLiteral("archiveBytes")).toInteger(-1);
    parsed.archiveSha256 = o.value(QStringLiteral("archiveSha256")).toString().toLatin1();
    parsed.unpackedBytes = o.value(QStringLiteral("unpackedBytes")).toInteger(-1);
    parsed.fileCount = o.value(QStringLiteral("fileCount")).toInt(-1);
    if (!o.value(QStringLiteral("parts")).isArray())
        return fail(error, "INVALID_MANIFEST");
    const auto parts = o.value(QStringLiteral("parts")).toArray();
    if (parts.isEmpty() || parts.size() > MaxArchiveBytes / PartBytes)
        return fail(error, "INVALID_MANIFEST");
    for (const auto &element : parts) {
        if (!element.isObject())
            return fail(error, "INVALID_MANIFEST");
        const auto p = element.toObject();
        parsed.parts.append(Part{p.value(QStringLiteral("index")).toInt(-1),
                                 p.value(QStringLiteral("bytes")).toInteger(-1),
                                 p.value(QStringLiteral("sha256")).toString().toLatin1()});
    }
    if (!validManifest(parsed))
        return fail(error, "INVALID_MANIFEST");
    out = std::move(parsed);
    return true;
}

QByteArray MigrationPackage::serializeManifest(const Manifest &manifest)
{
    if (!validManifest(manifest))
        return {};
    QJsonArray parts;
    for (const auto &part : manifest.parts)
        parts.append(QJsonObject{{QStringLiteral("index"), part.index},
                                 {QStringLiteral("bytes"), part.bytes},
                                 {QStringLiteral("sha256"), QString::fromLatin1(part.sha256)}});
    const QJsonObject object{
        {QStringLiteral("protocolVersion"), manifest.protocolVersion},
        {QStringLiteral("exportId"), manifest.exportId},
        {QStringLiteral("snapshotAt"), manifest.snapshotAt.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("archiveFormat"), QStringLiteral("zip")},
        {QStringLiteral("archiveBytes"), manifest.archiveBytes},
        {QStringLiteral("archiveSha256"), QString::fromLatin1(manifest.archiveSha256)},
        {QStringLiteral("unpackedBytes"), manifest.unpackedBytes},
        {QStringLiteral("fileCount"), manifest.fileCount},
        {QStringLiteral("parts"), parts}
    };
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString MigrationPackage::partPath(const QString &partsDir, int index)
{
    return QDir(partsDir).filePath(QStringLiteral("part-%1.bin").arg(index));
}

bool MigrationPackage::verifyPart(const QString &path, const Part &part, QString *error)
{
    return copyVerifiedPart(path, part, nullptr, nullptr, error);
}

bool MigrationPackage::build(const QString &snapshotRoot, const QString &partsDir,
                             const QString &exportId, Manifest &out, QString *error,
                             const QDateTime &snapshotAt)
{
    if (!freshDestination(partsDir) || !validId(exportId))
        return fail(error, "INVALID_PACKAGE_DESTINATION");
    const auto parent = QFileInfo(partsDir).absolutePath();
    QTemporaryDir work(QDir(parent).filePath(QStringLiteral(".migration-export-XXXXXX")));
    if (!work.isValid() || !QDir(work.path()).mkdir(QStringLiteral("parts")))
        return fail(error, "PACKAGE_WRITE_FAILED");
    const QString archivePath = work.filePath(QStringLiteral("package.zip"));
    const QString tempParts = work.filePath(QStringLiteral("parts"));
    Manifest manifest;
    manifest.exportId = exportId;
    manifest.snapshotAt = snapshotAt.isValid() ? snapshotAt.toUTC() : QDateTime::currentDateTimeUtc();
    SnapshotArchive::Inventory inventory;
    if (!SnapshotArchive::write(snapshotRoot, archivePath, inventory, error))
        return false;
    manifest.fileCount = inventory.fileCount;
    manifest.unpackedBytes = inventory.unpackedBytes;

    QFile archive(archivePath);
    if (!archive.open(QIODevice::ReadOnly))
        return fail(error, "PACKAGE_READ_FAILED");
    manifest.archiveBytes = archive.size();
    if (manifest.archiveBytes <= 0 || manifest.archiveBytes > MaxArchiveBytes)
        return fail(error, "PACKAGE_TOO_LARGE");
    if (!hasRoom(parent, manifest.archiveBytes))
        return fail(error, "INSUFFICIENT_STORAGE");

    QCryptographicHash digest(QCryptographicHash::Sha256);
    QByteArray buffer(BufferBytes, '\0');
    for (qint64 remaining = manifest.archiveBytes; remaining > 0;) {
        const qint64 size = std::min(remaining, PartBytes);
        const int index = static_cast<int>(manifest.parts.size());
        QSaveFile output(partPath(tempParts, index));
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly))
            return fail(error, "PACKAGE_WRITE_FAILED");
        QCryptographicHash partHash(QCryptographicHash::Sha256);
        for (qint64 todo = size; todo > 0;) {
            const auto n = archive.read(buffer.data(), std::min(todo, qint64(buffer.size())));
            if (n <= 0)
                return fail(error, "PACKAGE_READ_FAILED");
            if (output.write(buffer.constData(), n) != n)
                return fail(error, "PACKAGE_WRITE_FAILED");
            const QByteArrayView bytes(buffer.constData(), n);
            digest.addData(bytes);
            partHash.addData(bytes);
            todo -= n;
        }
        if (!output.commit())
            return fail(error, "PACKAGE_WRITE_FAILED");
        manifest.parts.append(Part{index, size, partHash.result().toHex()});
        remaining -= size;
    }
    manifest.archiveSha256 = digest.result().toHex();
    if (!validManifest(manifest) || !QDir().rename(tempParts, QFileInfo(partsDir).absoluteFilePath()))
        return fail(error, "PACKAGE_WRITE_FAILED");
    out = std::move(manifest);
    return true;
}

bool MigrationPackage::extract(const Manifest &manifest, const QString &partsDir,
                               const QString &freshStagingRoot, QString *error,
                               const QString &retainedArchive)
{
    if (!validManifest(manifest))
        return fail(error, "INVALID_MANIFEST");
    if (!freshDestination(freshStagingRoot) || !QFileInfo(partsDir).isDir() ||
        isLink(QFileInfo(partsDir)))
        return fail(error, "INVALID_PACKAGE_DESTINATION");
    const auto parent = QFileInfo(freshStagingRoot).absolutePath();
    if (!retainedArchive.isEmpty() &&
        (!freshDestination(retainedArchive) ||
         QFileInfo(retainedArchive).absolutePath() != parent ||
         QFileInfo(retainedArchive).absoluteFilePath() == QFileInfo(freshStagingRoot).absoluteFilePath()))
        return fail(error, "INVALID_ARCHIVE_DESTINATION");
    if (!hasRoom(parent, manifest.archiveBytes + manifest.unpackedBytes))
        return fail(error, "INSUFFICIENT_STORAGE");

    QTemporaryDir work(QDir(parent).filePath(QStringLiteral(".migration-import-XXXXXX")));
    if (!work.isValid() || !QDir(work.path()).mkdir(QStringLiteral("staging")))
        return fail(error, "PACKAGE_WRITE_FAILED");
    const QString archive = work.filePath(QStringLiteral("package.zip"));
    const QString staging = work.filePath(QStringLiteral("staging"));
    QFile combined(archive);
    if (!combined.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return fail(error, "PACKAGE_WRITE_FAILED");
    QCryptographicHash digest(QCryptographicHash::Sha256);
    for (const auto &part : manifest.parts)
        if (!copyVerifiedPart(partPath(partsDir, part.index), part, &combined, &digest, error))
            return false;
    if (combined.size() != manifest.archiveBytes || digest.result().toHex() != manifest.archiveSha256)
        return fail(error, "ARCHIVE_INVALID");
    if (!combined.flush())
        return fail(error, "PACKAGE_WRITE_FAILED");
    combined.close();

    if (!SnapshotArchive::extract(archive, staging, {manifest.unpackedBytes, manifest.fileCount}, error))
        return false;
    if (!retainedArchive.isEmpty() && !QFile::rename(archive, retainedArchive))
        return fail(error, "PACKAGE_WRITE_FAILED");
    if (!QDir().rename(staging, QFileInfo(freshStagingRoot).absoluteFilePath()))
        return fail(error, "PACKAGE_WRITE_FAILED");
    return true;
}
