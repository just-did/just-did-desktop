#include "RecordListModel.h"

RecordListModel::RecordListModel(QObject *parent) : QAbstractListModel(parent) {}

int RecordListModel::rowCount(const QModelIndex &) const { return mRecords.size(); }

QVariant RecordListModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= mRecords.size()) return {};
    const auto &r = mRecords[index.row()];
    switch (role) {
    case TimeRole: return r.time;
    case ContentRole: return r.content;
    default: return {};
    }
}

QHash<int, QByteArray> RecordListModel::roleNames() const
{
    return {{TimeRole, "time"}, {ContentRole, "content"}};
}

void RecordListModel::setRecords(const QList<DailyRecord> &records)
{
    QList<DailyRecord> grouped;
    grouped.reserve(records.size());
    QHash<QString, qsizetype> rowsByTime;
    for (const auto &record : records) {
        const auto prior = rowsByTime.constFind(record.time);
        if (prior == rowsByTime.cend()) {
            rowsByTime.insert(record.time, grouped.size());
            grouped.append(record);
        } else {
            // This is a one-day display projection, not a data deduplication.
            // Preserve each original body (including repeats) in input order.
            auto &body = grouped[*prior].content;
            body += QLatin1Char('\n');
            body += record.content;
        }
    }

    beginResetModel();
    mRecords.swap(grouped);
    endResetModel();
}
