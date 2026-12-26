#pragma once
#include "common/LocalUiGate.h"
#include <QObject>
#include <QUrl>
#include <QVariantMap>

class MigrationStore;
class DataManager;
class DatabaseManager;
class QThread;

class LocalBackup : public QObject, public LocalUiGate {
    Q_OBJECT
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(bool canCancel READ canCancel NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QVariantMap summary READ summary NOTIFY changed)
public:
    LocalBackup(MigrationStore &, DataManager &, DatabaseManager &, QObject *parent = nullptr);
    ~LocalBackup() override;
    bool locked() const { return !mId.isEmpty(); }
    bool canCancel() const;
    bool busy() const { return mWorker || mPhase == "applying"; }
    QString phase() const { return mPhase; }
    QString message() const { return mMessage; }
    QVariantMap summary() const { return mSummary; }
    Q_INVOKABLE QUrl suggestedExportFile(const QUrl &folder) const;
    Q_INVOKABLE void exportTo(const QUrl &file);
    Q_INVOKABLE void previewImport(const QUrl &file);
    Q_INVOKABLE void confirmImport();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void openFolder() const;
signals:
    void changed();
    void dataRootChanged();
private:
    void start(const QUrl &, bool importing);
    bool release(bool discardCandidate);
    void activate();
    void setState(const QString &, const QString &);
    MigrationStore &mStore;
    DataManager &mData;
    DatabaseManager &mDb;
    QString mId, mHash, mPhase, mMessage, mOutput;
    QVariantMap mSummary;
    QThread *mWorker = nullptr;
    bool mActivationAttempted = false;
};
