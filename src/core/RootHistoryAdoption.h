#pragma once

#include <QString>

// Caller owns the current root lock and (when old state exists) the legacy
// bridge lock for the entire operation. No diary files are read or changed.
namespace RootHistoryAdoption {

enum class LegacyKind { Empty, CompletedHistory, RequiresOriginalRecovery };

bool inspectLegacy(const QString &legacyState, LegacyKind *kind, QString *error = nullptr);
bool emptyOrAbsentInternal(const QString &state, QString *error = nullptr);
bool adoptCompleted(const QString &legacyState, const QString &newState, QString *error = nullptr);
bool cleanupAdopted(const QString &legacyState, const QString &newState, QString *error = nullptr);

} // namespace RootHistoryAdoption
