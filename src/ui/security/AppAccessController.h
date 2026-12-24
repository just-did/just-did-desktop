#pragma once
#include <QObject>
#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QTimer>
#include <QElapsedTimer>
#include <QWindow>
#include <QPointer>
#include "WindowsHello.h"

class AppAccessController final : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    Q_PROPERTY(bool locked READ locked NOTIFY changed)
    Q_PROPERTY(bool canHello READ canHello NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int minutes READ minutes NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
  public:
    explicit AppAccessController(const QString &policyFile, QObject *parent = nullptr,
                                 WindowsHello::Provider hello = {});
    ~AppAccessController() override;
    bool enabled() const {
        return mEnabled;
    }
    bool locked() const {
        return mLocked;
    }
    bool busy() const {
        return mBusy;
    }
    bool canHello() const {
        return mValid && mWindow && mHelloAvailable && !mAccount.isEmpty() && mAccount == mHelloAccount;
    }
    int minutes() const {
        return mMinutes;
    }
    QString message() const {
        return mMessage;
    }
    void attachWindow(QWindow *);
    Q_INVOKABLE bool enableProtection(const QString &password, const QString &confirmation);
    Q_INVOKABLE bool changePassword(const QString &current, const QString &password,
                                    const QString &confirmation);
    Q_INVOKABLE bool changePasswordWithHello(const QString &password, const QString &confirmation);
    Q_INVOKABLE void cancelProtectionVerification();
    Q_INVOKABLE bool disableProtectionWithHello();
    Q_INVOKABLE bool disableProtection(const QString &current);
    Q_INVOKABLE bool setMinutes(int minutes);
    Q_INVOKABLE void lock();
    Q_INVOKABLE bool unlock(const QString &password);
    Q_INVOKABLE void requestHello();
    bool eventFilter(QObject *, QEvent *) override;
    bool nativeEventFilter(const QByteArray &, void *, qintptr *) override;
  signals:
    void changed();
    void lockedChanged();
    void passwordChangeFinished(bool success);
    void protectionDisabledFinished(bool success);

  private:
    void armTimer();
    bool verify(const QString &password);
    bool newPassword(const QString &, const QString &);
    bool save(const QByteArray &salt, const QByteArray &digest, int minutes, const QString &account);
    bool fail(const QString &reason);
    void success();
    enum class ProtectedOperation {
        None,
        ChangePassword,
        DisableProtection
    };
    bool beginHelloOperation(ProtectedOperation operation, const QByteArray &salt = {},
                             const QByteArray &digest = {});
    void clearHelloOperation();
    void finishHelloOperation(ProtectedOperation operation, bool success);
    bool removeProtection();
    WindowsHello::Provider mHello;
    QString mPath, mAccount, mHelloAccount, mMessage;
    QByteArray mSalt, mDigest;
    QByteArray mPendingSalt, mPendingDigest;
    ProtectedOperation mPendingOperation = ProtectedOperation::None;
    QPointer<QObject> mOperationOwner;
    QTimer *mOperationDeadline = nullptr;
    QElapsedTimer mOperationElapsed;
    bool mEnabled = false, mLocked = false, mValid = true, mBusy = false, mHelloAvailable = false,
         mRegistered = false;
    int mMinutes = 5;
    quint64 mEpoch = 0;
    QPointer<QWindow> mWindow;
    WId mWindowId = 0;
    QTimer mIdle;
    QElapsedTimer mSinceInput;
};
