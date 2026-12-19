#pragma once

#include <QJsonObject>
#include <QLockFile>
#include <QString>
#include <memory>

// Stable state for one configured data-root. Keep this object alive for as
// long as the application uses the root, including during ordinary writes.
class MigrationStore
{
public:
    bool open(const QString &configuredRoot, QString *error = nullptr);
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
    bool recoverCommit(QString *error);
    bool recoverLocalCommit(QString *error);
    bool clearTaskFile(QString *error);
    bool ensureReceipt(const QString &directory, const QString &exportId,
                       const QJsonObject &receipt, QString *error);
    QJsonObject readReceipt(const QString &directory, const QString &exportId,
                           const QString &state, QString *error) const;

    QString mBaseRoot;
    QString mActiveRoot;
    QString mStateDir;
    QJsonObject mTask;
    std::unique_ptr<QLockFile> mLock;
    bool mPrepared = false;
};
