#include "SnapshotArchive.h"

#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStorageInfo>

#include <mz.h>
#include <mz_os.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include <algorithm>

namespace {
using namespace SnapshotArchive;
constexpr int BufferBytes = 64 * 1024;
constexpr qint64 ReserveBytes = 16 * 1024 * 1024;
const QString IndexPath = QStringLiteral("metadata/index.json");
const QString LedgerPath = QStringLiteral("metadata/completed-batches.json");
const QString BackupPath = QStringLiteral("metadata/justdid-backup.json");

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

bool hasRoom(const QString &path, qint64 bytes)
{
    const QStorageInfo storage(path);
    return storage.isValid() && storage.isReady() && storage.bytesAvailable() >= bytes + ReserveBytes;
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
        info.size() > MaxEntryBytes ||
        info.size() > MaxUnpackedBytes - unpacked)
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

} // namespace

static bool writeSnapshotArchive(const QString &snapshotRoot, const QString &archivePath,
                                 SnapshotArchive::Inventory &out, bool backup, QString *error)
{
    const QFileInfo destination(archivePath);
    const QFileInfo parent(destination.absolutePath());
    if (archivePath.isEmpty() || destination.exists() || isLink(destination) ||
        !parent.isDir() || isLink(parent))
        return fail(error, "INVALID_PACKAGE_DESTINATION");
    Inventory manifest;
    const QFileInfo root(snapshotRoot);
    const QDir dir(snapshotRoot);
    const QFileInfo data(dir.filePath(QStringLiteral("data")));
    const QFileInfo metadata(dir.filePath(QStringLiteral("metadata")));
    if (!root.isDir() || isLink(root) || isLink(data) || (data.exists() && !data.isDir()) ||
        !metadata.isDir() || isLink(metadata))
        return fail(error, "INVALID_SNAPSHOT");

    QStringList names{IndexPath, LedgerPath};
    if (backup) names.append(BackupPath);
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
            if (!info.isFile() || !validEntry(name) || names.size() >= MaxFiles)
                return fail(error, "INVALID_SNAPSHOT");
            names.append(name);
        }
    }
    std::sort(names.begin(), names.end());
    qint64 expectedBytes = 0;
    for (const auto &name : names) {
        const QFileInfo info(dir.filePath(name));
        if (!info.isFile() || isLink(info) || info.size() < 0 ||
            info.size() > MaxEntryBytes ||
            info.size() > MaxUnpackedBytes - expectedBytes)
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
    out = manifest;
    return true;
}

static bool extractSnapshotArchive(const QString &archive, const QString &staging,
                                   const SnapshotArchive::Inventory *expected, bool backup,
                                   SnapshotArchive::Inventory *actual, QString *error)
{
    const QFileInfo source(archive), destination(staging);
    if (!source.isFile() || isLink(source) || source.size() <= 0 || source.size() > MaxArchiveBytes ||
        !destination.isDir() || isLink(destination) ||
        !QDir(staging).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty())
        return fail(error, "INVALID_PACKAGE_DESTINATION");
    const auto limit = expected ? *expected : SnapshotArchive::Inventory{MaxUnpackedBytes, MaxFiles};
    if (limit.fileCount < 2 || limit.fileCount > MaxFiles || limit.unpackedBytes < 0 ||
        limit.unpackedBytes > MaxUnpackedBytes)
        return fail(error, "ARCHIVE_INVALID");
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
            entry->uncompressed_size > MaxEntryBytes ||
            entry->uncompressed_size > limit.unpackedBytes - total)
            return fail(error, "ARCHIVE_INVALID");

        const QByteArrayView raw(entry->filename, entry->filename_size);
        const QString name = QString::fromLatin1(raw);
        if ((!validEntry(name) && !(backup && name == BackupPath)) ||
            seen.contains(name) || seen.size() >= limit.fileCount ||
            (name == BackupPath && entry->uncompressed_size > 4096))
            return fail(error, "ARCHIVE_INVALID");
        if (backup && !hasRoom(staging, entry->uncompressed_size))
            return fail(error, "INSUFFICIENT_STORAGE");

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
    if (!closed || state != MZ_END_OF_LIST ||
        (expected && (total != expected->unpackedBytes || seen.size() != expected->fileCount)) ||
        !seen.contains(IndexPath) || !seen.contains(LedgerPath) ||
        (backup && !seen.contains(BackupPath)))
        return fail(error, "ARCHIVE_INVALID");
    if (actual) *actual = {total, static_cast<int>(seen.size())};
    return true;
}

bool SnapshotArchive::write(const QString &snapshotRoot, const QString &archivePath,
                            Inventory &out, QString *error)
{
    return writeSnapshotArchive(snapshotRoot, archivePath, out, false, error);
}

bool SnapshotArchive::extract(const QString &archive, const QString &staging,
                              const Inventory &inventory, QString *error)
{
    return extractSnapshotArchive(archive, staging, &inventory, false, nullptr, error);
}

bool SnapshotArchive::writeBackup(const QString &snapshotRoot, const QString &archivePath,
                                  Inventory &out, QString *error)
{
    return writeSnapshotArchive(snapshotRoot, archivePath, out, true, error);
}

bool SnapshotArchive::extractBackup(const QString &archive, const QString &staging,
                                    Inventory &out, QString *error)
{
    return extractSnapshotArchive(archive, staging, nullptr, true, &out, error);
}
