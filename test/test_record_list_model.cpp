#include "ui/models/RecordListModel.h"

#include <QCoreApplication>
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    RecordListModel model;
    const QList<DailyRecord> merged{
        {"08:10", "B item\nB continuation"}, {"08:11", "other minute"},
        {"08:10", "A item"}, {"08:12", "same text"},
        {"08:12", "same text"}, {"08:13", "untouched"}
    };
    model.setRecords(merged);
    CHECK(model.rowCount() == 4);
    CHECK(model.data(model.index(0), RecordListModel::TimeRole).toString() == "08:10");
    CHECK(model.data(model.index(0), RecordListModel::ContentRole).toString()
          == "B item\nB continuation\nA item");
    CHECK(model.data(model.index(1), RecordListModel::TimeRole).toString() == "08:11");
    CHECK(model.data(model.index(1), RecordListModel::ContentRole).toString() == "other minute");
    CHECK(model.data(model.index(2), RecordListModel::TimeRole).toString() == "08:12");
    CHECK(model.data(model.index(2), RecordListModel::ContentRole).toString() == "same text\nsame text");
    CHECK(model.data(model.index(3), RecordListModel::TimeRole).toString() == "08:13");
    CHECK(model.data(model.index(3), RecordListModel::ContentRole).toString() == "untouched");
    CHECK(merged.size() == 6 && merged.at(0).content == "B item\nB continuation");

    model.setRecords({{"08:10", "another day"}});
    CHECK(model.rowCount() == 1);
    CHECK(model.data(model.index(0), RecordListModel::ContentRole).toString() == "another day");
    model.setRecords({});
    CHECK(model.rowCount() == 0);
    return 0;
}
