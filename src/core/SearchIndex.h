#pragma once
#include <QString>
#include <QList>
#include <QMap>
#include <QPair>
#include <QSqlDatabase>

// Disposable cache; caller serializes authoritative root changes, validates
// paths and supplies stable source bytes/hash. Each instance is thread-owned.
class SearchIndex
{
public:
    struct Pending { int date = 0; QString token, state; };
    struct Hit {
        int date = 0;
        QString sentence;
        bool omittedBefore = false, omittedAfter = false;
        int tier = 0;
        double score = 0;
        QList<QPair<int,int>> highlights;
    };
    struct QueryResult { QList<Hit> hits; bool partial = false; };
    SearchIndex() = default;
    ~SearchIndex() { close(); }
    SearchIndex(const SearchIndex&) = delete;
    SearchIndex& operator=(const SearchIndex&) = delete;
    bool open(const QString &path, QString *error = nullptr);
    void close();
    bool isOpen() const { return mDb.isOpen(); }
    bool reconcile(const QMap<int,QString>& sha, QString *error = nullptr);
    QString prepare(int date, const QString &reason, QString *error = nullptr);
    bool ready(int date, const QString &token, QString *error = nullptr);
    QList<Pending> pending(QString *error = nullptr) const;
    int pendingCount(QString *error = nullptr) const;
    bool updateDay(int date, const QString &token, const QString &body,
                   const QString &sha, QString *error = nullptr);
    bool removeDay(int date, const QString &token, QString *error = nullptr);
    bool clear(QString *error = nullptr);
    static bool search(const QString &path, const QString &query,
                       QueryResult *out, QString *error = nullptr);
private:
    bool connect(const QString &, bool readOnly, QString *);
    bool finishDay(int, const QString &, const QString *, const QString *, QString *);
    bool finishDayTransaction(int, const QString &, const QString *, const QString *, QString *);
    QSqlDatabase mDb;
};
