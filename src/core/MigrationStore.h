#pragma once

#include <QJsonObject>
#include "RootManagementLock.h"
#include <QString>

// Stable state for one configured data-root. Keep this object alive for as
// long as the application uses the root, including during ordinary writes.
class MigrationStore
{
public:
    ~MigrationStore();
    bool open(const QString &configuredRoot, QString *error = nullptr);
    bool resolveLegacyRoot(bool useLegacy, QString *error = nullptr);
    void finishCleanup();
    // Only after the configured database has been opened and verified.
    // Completes a legacy original-path recovery before moving completed history.
    bool finalizeStateLayout(QString *error = nullptr);
    // Successful automatic legacy adoption is presented once, after the UI is ready.
    bool takeAutomaticLegacyMigrationNotice(QString *error = nullptr);
    bool requiresExistingDatabase() const { return mRequireExistingDatabase; }
    bool markDatabaseInitialized(QString *error = nullptr);
    QString legacyChoiceSummary() const { return mLegacySummary; }
    static bool validId(const QString &id);
    QString baseRoot() const { return mBaseRoot; }
    QString activeRoot() const { return mActiveRoot; }
    QString stateDir() const { return mStateDir; }
    QString taskDir(const QString &taskId) const;
    QString candidateRoot(const QString &importId) const;

    QJsonObject task() const { return mTask; }
    bool isLocked() const { return !mTask.isEmpty() || mPrepared; }
    bool hasPreparedCommit() const { return mPrepared; }
    bool saveTask(const QJsonObject &task, QString *error = nullptr);
    bool clearTask(QString *error = nullptr);
    bool discardTemporary(const QString &taskId, bool discardCandidate);

    QJsonObject receipt(const QString &exportId, QString *error = nullptr) const;
    QJsonObject lastImportReceipt(QString *error = nullptr) const;
    QJsonObject exportReceipt(const QString &exportId, QString *error = nullptr) const;
    bool saveExportReceipt(const QString &exportId, const QJsonObject &receipt,
                           QString *error = nullptr);

    // Records intent only. The live session may complete it under the write
    // gate; open() recovers an interrupted switch before opening the data root.
    bool prepareCommit(const QString &importId, const QString &exportId,
                       const QString &manifestHash, const QJsonObject &receipt,
                       QString *error = nullptr);
    bool completePreparedCommit(QString *error = nullptr);

    bool prepareLocalCommit(const QString &id, const QString &hash, QString *error = nullptr);
    bool hasImportedBackup(const QString &hash, QString *error = nullptr) const;
    static bool localTask(const QJsonObject &task);

private:
    bool openState(QString *error);
    bool validateInternalState(QString *error) const;
    QString transactionScope() const;
    bool resolveLegacyRootImpl(bool useLegacy, bool automatic, QString *error);
    void pruneEmptyStateDirs();
    void pruneDeliveredExports();
    QString transactionDir() const;
    QString legacyRoot(const QString &id) const;
    bool recoverReplacement(QString *error);
    bool writeIntent(const QJsonObject &intent, QString *error);
    bool cleanupIntent(const QJsonObject &intent);
    bool removeOwnedTree(const QString &path) const;
    bool readLegacyPointer(QJsonObject &pointer, QString *error) const;
    bool finalizeReplacement(QJsonObject &intent, QString *error);
    bool recordRollback(QJsonObject &intent, QString *error);
    bool clearTaskFile(QString *error);
    bool ensureReceipt(const QString &directory, const QString &exportId,
                       const QJsonObject &receipt, QString *error);
    QJsonObject readReceipt(const QString &directory, const QString &exportId,
                           const QString &state, QString *error) const;

    QString mBaseRoot;
    QString mActiveRoot;
    QString mStateDir;
    QJsonObject mTask;
    QJsonObject mLegacyPointer;
    QString mLegacyDigest;
    QString mConfiguredDigest;
    QString mLegacySummary;
    // Fixed root lock; legacy bridge locks are held only when old traces exist.
    RootManagementLock mRootLock;
    bool mUsingLegacyState = false;
    bool mPrepared = false;
    bool mLayoutKnown = false;
    bool mRequireExistingDatabase = false;
    bool mDatabaseInitialized = false;
};
