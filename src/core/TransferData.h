#pragma once

#include <QString>
#include <QtTypes>

namespace TransferData {

struct Counts {
    qint64 existing = 0;
    qint64 added = 0;
    qint64 total = 0;
    int affectedDays = 0;
    int overlappingBatches = 0;
};

struct Preview {
    Counts counts;
    QString activeDigest, snapshotDigest;
    int overlappingDays = 0;
};
struct RootInfo {
    qint64 records = 0;
    int days = 0;
    QString digest;
    bool hasUnmanagedFiles = false;
};
bool validateRecoveryDayFile(const QString &path, qint64 *size, QString *error = nullptr);
bool validateStartupRoot(const QString &root, bool *databaseExists, QString *error = nullptr);
bool inspectRoot(const QString &root, RootInfo *info, QString *error = nullptr);
bool analyzeImport(const QString &activeRoot, const QString &snapshotRoot,
                   Preview *preview, QString *error = nullptr);
// Requires a frozen source and a checkpointed, closed database.
bool stageRootCopy(const QString &source, const QString &configuredRoot,
                   const QString &stage, QString *error = nullptr);


// The caller must hold the business-write gate for activeRoot.
// Outputs must be fresh, disjoint directories or fixed app-owned task/stage paths under .justdid.
// Failure may leave staging files.
bool createSnapshot(const QString &activeRoot, const QString &freshSnapshotRoot,
                    QString *error = nullptr);
bool buildCandidate(const QString &activeRoot, const QString &verifiedSnapshotRoot,
                    const QString &freshCandidateRoot, Counts *counts = nullptr,
                    QString *error = nullptr);
bool validateCandidate(const QString &candidateRoot, QString *error = nullptr);

} // namespace TransferData
