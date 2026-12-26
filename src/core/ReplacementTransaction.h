#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>
#include <utility>

// Caller holds exclusive business/root lock and has closed all affected handles.
// The caller also owns input staging and must persist any business receipt before
// cleanup(). A committed transaction must never be rolled back.
class ReplacementTransaction
{
public:
    struct Item { QString source; QString target; };
    explicit ReplacementTransaction(QString journalDirectory, QString scopeRoot = {});
    bool prepare(const QList<Item>& items, const QJsonObject& context, QString* error = nullptr);
    bool resume(const std::function<bool(QString*)>& validate, QString* error = nullptr);
    bool rollback(QString* error = nullptr);
    bool cleanup(QString* error = nullptr);
    bool exists() const;
    bool committed() const;
    bool rolledBack() const;
    QJsonObject context() const;
    bool matches(const QList<Item>& items,const QJsonObject& context,QString* error = nullptr) const;

    // Deterministic interruption seam for isolated tests; false stops at checkpoint.
    void setCheckpoint(std::function<bool(const QString&)> checkpoint) { mCheckpoint = std::move(checkpoint); }

private:
    QString mDir, mScope;
    std::function<bool(const QString&)> mCheckpoint;
    bool read(QJsonObject& journal, QString* error) const;
    bool write(const QJsonObject& journal, QString* error) const;
    bool checkpoint(const QString& point, QString* error) const;
};
