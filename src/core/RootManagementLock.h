#pragma once

#include <QString>
#include <memory>

// The configured root's fixed lock protects the data independently of optional
// migration-management files. Existing legacy siblings are locked only while
// their history is being bridged; a fresh root never writes to its parent.
class RootManagementLock
{
public:
    enum class Entry { Missing, Directory, RegularFile, Unsafe, Unavailable };
    static Entry probe(const QString &path);
    static QString legacyStatePath(const QString &canonicalRoot);

    RootManagementLock();
    ~RootManagementLock();
    RootManagementLock(const RootManagementLock &) = delete;
    RootManagementLock &operator=(const RootManagementLock &) = delete;

    bool acquire(const QString &configuredRoot, QString *error = nullptr);
    QString baseRoot() const;
    QString stateDir() const;
    QString legacyStateDir() const;
    bool isLocked() const;
    bool legacyWritable() const;
    // Called only after legacy data/history have been safely adopted. Cleanup
    // removes an empty old directory, never a tree or unknown contents.
    void markLegacyCleanupReady();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
