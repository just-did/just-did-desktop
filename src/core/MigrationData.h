#pragma once

#include <QString>
#include <QtTypes>

namespace MigrationData {

struct Counts {
    qint64 existing = 0;
    qint64 added = 0;
    qint64 total = 0;
    int affectedDays = 0;
    int overlappingBatches = 0;
};

// The caller must hold the business-write gate for activeRoot.
// Outputs must be fresh, disjoint directories. Failure may leave staging files.
bool createSnapshot(const QString &activeRoot, const QString &freshSnapshotRoot,
                    QString *error = nullptr);
bool buildCandidate(const QString &activeRoot, const QString &verifiedSnapshotRoot,
                    const QString &freshCandidateRoot, Counts *counts = nullptr,
                    QString *error = nullptr);
bool validateCandidate(const QString &candidateRoot, QString *error = nullptr);

} // namespace MigrationData
