#include "MigrationPackage.h"

#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QUuid>

#include <mz.h>
#include <mz_os.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include <algorithm>

namespace {
using Manifest = MigrationPackage::Manifest;
using Part = MigrationPackage::Part;
constexpr int BufferBytes = 64 * 1024;
constexpr qint64 ReserveBytes = 16 * 1024 * 1024;
const QString IndexPath = QStringLiteral("metadata/index.json");
const QString LedgerPath = QStringLiteral("metadata/completed-batches.json");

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

bool validEntry(const QString &path)
{
    if (path == IndexPath || path == LedgerPath)
        return true;
    static const QRegularExpression pattern(
        QStringLiteral("\\Adata/([0-9]{4})/([0-9]{2})/([0-9]{2})\\.txt\\z"));
    const auto m = pattern.match(path);
    return m.hasMatch() &&
           QDate(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()).isValid();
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

struct Writer {
    void *handle = nullptr;
    Writer() { mz_zip_writer_create(&handle); }
    ~Writer() { if (handle) mz_zip_writer_delete(&handle); }
};

struct Reader {
    void *handle = nullptr;
    Reader() { mz_zip_reader_create(&handle); }
    ~Reader() { if (handle) mz_zip_reader_delete(&handle); }
};

bool writeEntry(void *writer, const QString &root, const QString &name, qint64 &unpacked)
{
    const QFileInfo info(QDir(root).filePath(name));
    if (!info.isFile() || isLink(info) || info.size() < 0 ||
        info.size() > MigrationPackage::MaxEntryBytes ||
        info.size() > MigrationPackage::MaxUnpackedBytes - unpacked)
        return false;

    QFile source(info.absoluteFilePath());
    if (!source.open(QIODevice::ReadOnly))
        return false;

    const QByteArray nameUtf8 = name.toUtf8();
    mz_zip_file entry{};
    entry.version_madeby = MZ_VERSION_MADEBY;
    entry.flag = MZ_ZIP_FLAG_UTF8;
    entry.filename = nameUtf8.constData();
    entry.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
    entry.uncompressed_size = info.size();

    if (mz_zip_writer_entry_open(writer, &entry) != MZ_OK)
        return false;

    QByteArray buffer(BufferBytes, '\0');
    qint64 written = 0;
    bool ok = true;
    while (true) {
        const auto n = source.read(buffer.data(), buffer.size());
        if (n == 0)
            break;
        if (n < 0 || n > info.size() - written ||
            mz_zip_writer_entry_write(writer, buffer.constData(), static_cast<int32_t>(n)) != n) {
            ok = false;
            break;
        }
        written += n;
    }
    const bool closed = mz_zip_writer_entry_close(writer) == MZ_OK;
    if (!ok || !closed || written != info.size())
        return false;
    unpacked += written;
    return true;
}

bool writeArchive(const QString &snapshotRoot, const QString &archivePath, Manifest &manifest,
                  QString *error)
{
    const QFileInfo root(snapshotRoot);
    const QDir dir(snapshotRoot);
    const QFileInfo data(dir.filePath(QStringLiteral("data")));
    const QFileInfo metadata(dir.filePath(QStringLiteral("metadata")));
    if (!root.isDir() || isLink(root) || isLink(data) || (data.exists() && !data.isDir()) ||
        !metadata.isDir() || isLink(metadata))
        return fail(error, "INVALID_SNAPSHOT");

    QStringList names{IndexPath, LedgerPath};
    if (data.isDir()) {
        QDirIterator it(data.absoluteFilePath(), QDir::AllEntries | QDir::NoDotAndDotDot |
                                                    QDir::Hidden | QDir::System,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const auto info = it.fileInfo();
            if (isLink(info))
                return fail(error, "INVALID_SNAPSHOT");
            if (info.isDir())
                continue;
            const QString name = dir.relativeFilePath(info.absoluteFilePath());
            if (!info.isFile() || !validEntry(name) || names.size() >= MigrationPackage::MaxFiles)
                return fail(error, "INVALID_SNAPSHOT");
            names.append(name);
        }
    }
    std::sort(names.begin(), names.end());
    qint64 expectedBytes = 0;
    for (const auto &name : names) {
        const QFileInfo info(dir.filePath(name));
        if (!info.isFile() || isLink(info) || info.size() < 0 ||
            info.size() > MigrationPackage::MaxEntryBytes ||
            info.size() > MigrationPackage::MaxUnpackedBytes - expectedBytes)
            return fail(error, "INVALID_SNAPSHOT");
        expectedBytes += info.size();
    }
    if (!hasRoom(QFileInfo(archivePath).absolutePath(), expectedBytes * 2))
        return fail(error, "INSUFFICIENT_STORAGE");

    Writer writer;
    if (!writer.handle ||
        mz_zip_writer_open_file(writer.handle, archivePath.toUtf8().constData(), 0, 0) != MZ_OK)
        return fail(error, "PACKAGE_WRITE_FAILED");
    bool ok = true;
    for (const auto &name : names) {
        if (!writeEntry(writer.handle, snapshotRoot, name, manifest.unpackedBytes)) {
            ok = false;
            break;
        }
    }
    const bool closed = mz_zip_writer_close(writer.handle) == MZ_OK;
    if (!ok || !closed || manifest.unpackedBytes != expectedBytes)
        return fail(error, "PACKAGE_WRITE_FAILED");
    manifest.fileCount = static_cast<int>(names.size());
    return true;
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

bool unzip(const QString &archive, const QString &staging, const Manifest &manifest, QString *error)
{
    Reader reader;
    if (!reader.handle ||
        mz_zip_reader_open_file(reader.handle, archive.toUtf8().constData()) != MZ_OK)
        return fail(error, "ARCHIVE_INVALID");

    QSet<QString> seen;
    qint64 total = 0;
    QByteArray buffer(BufferBytes, '\0');
    auto state = mz_zip_reader_goto_first_entry(reader.handle);
    while (state == MZ_OK) {
        mz_zip_file *entry = nullptr;
        if (mz_zip_reader_entry_get_info(reader.handle, &entry) != MZ_OK || !entry ||
            !entry->filename || !entry->filename_size || entry->filename_size > 64 ||
            (entry->linkname && *entry->linkname) || mz_zip_reader_entry_is_dir(reader.handle) == MZ_OK ||
            mz_zip_attrib_is_symlink(entry->external_fa, entry->version_madeby) == MZ_OK ||
            (((entry->external_fa >> 16) & 0170000u) != 0 &&
             ((entry->external_fa >> 16) & 0170000u) != 0100000u) ||
            (entry->external_fa & 0x400u) || (entry->flag & MZ_ZIP_FLAG_ENCRYPTED) ||
            (entry->compression_method != MZ_COMPRESS_METHOD_STORE &&
             entry->compression_method != MZ_COMPRESS_METHOD_DEFLATE) ||
            entry->uncompressed_size < 0 ||
            entry->uncompressed_size > MigrationPackage::MaxEntryBytes ||
            entry->uncompressed_size > manifest.unpackedBytes - total)
            return fail(error, "ARCHIVE_INVALID");

        const QByteArrayView raw(entry->filename, entry->filename_size);
        const QString name = QString::fromLatin1(raw);
        if (!validEntry(name) || seen.contains(name) || seen.size() >= manifest.fileCount)
            return fail(error, "ARCHIVE_INVALID");

        const QString target = QDir(staging).filePath(name);
        if (!QDir().mkpath(QFileInfo(target).absolutePath()))
            return fail(error, "PACKAGE_WRITE_FAILED");
        QSaveFile output(target);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly))
            return fail(error, "PACKAGE_WRITE_FAILED");

        const qint64 declared = entry->uncompressed_size;
        if (mz_zip_reader_entry_open(reader.handle) != MZ_OK)
            return fail(error, "ARCHIVE_INVALID");
        qint64 done = 0;
        while (true) {
            const auto n = mz_zip_reader_entry_read(reader.handle, buffer.data(), BufferBytes);
            if (n == 0)
                break;
            if (n < 0 || n > declared - done)
                return fail(error, "ARCHIVE_INVALID");
            if (output.write(buffer.constData(), n) != n)
                return fail(error, "PACKAGE_WRITE_FAILED");
            done += n;
        }
        const bool closed = mz_zip_reader_entry_close(reader.handle) == MZ_OK;
        if (!closed || done != declared)
            return fail(error, "ARCHIVE_INVALID");
        if (!output.commit())
            return fail(error, "PACKAGE_WRITE_FAILED");

        seen.insert(name);
        total += done;
        state = mz_zip_reader_goto_next_entry(reader.handle);
    }
    const bool closed = mz_zip_reader_close(reader.handle) == MZ_OK;
    if (!closed || state != MZ_END_OF_LIST || total != manifest.unpackedBytes ||
        seen.size() != manifest.fileCount || !seen.contains(IndexPath) || !seen.contains(LedgerPath))
        return fail(error, "ARCHIVE_INVALID");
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
    if (!writeArchive(snapshotRoot, archivePath, manifest, error))
        return false;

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
                               const QString &freshStagingRoot, QString *error)
{
    if (!validManifest(manifest))
        return fail(error, "INVALID_MANIFEST");
    if (!freshDestination(freshStagingRoot) || !QFileInfo(partsDir).isDir() ||
        isLink(QFileInfo(partsDir)))
        return fail(error, "INVALID_PACKAGE_DESTINATION");
    const auto parent = QFileInfo(freshStagingRoot).absolutePath();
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

    if (!unzip(archive, staging, manifest, error))
        return false;
    if (!QDir().rename(staging, QFileInfo(freshStagingRoot).absoluteFilePath()))
        return fail(error, "PACKAGE_WRITE_FAILED");
    return true;
}
