#include "AppAccessController.h"
#include "WindowsHello.h"
#include <QCoreApplication>
#include <QEvent>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QPasswordDigestor>
#include <QCryptographicHash>
#include <QDebug>
#ifdef Q_OS_WIN
#include <windows.h>
#include <bcrypt.h>
#include <wtsapi32.h>
#endif

namespace {
constexpr int Iterations = 600000;
constexpr int HelloOperationTimeoutMs = 120000;
bool validTime(int n) {
    return n == 0 || n == 1 || n == 5 || n == 10 || n == 30;
}
QByteArray randomSalt() {
    QByteArray salt(16, '\0');
    for (auto &b : salt)
        b = static_cast<char>(QRandomGenerator::system()->generate());
    return salt;
}
QByteArray derive(const QString &pass, const QByteArray &salt) {
    auto bytes = pass.toUtf8();
#ifdef Q_OS_WIN
    BCRYPT_ALG_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
        return {};
    QByteArray result(32, '\0');
    const auto status = BCryptDeriveKeyPBKDF2(
        h, reinterpret_cast<PUCHAR>(bytes.data()), ULONG(bytes.size()),
        reinterpret_cast<PUCHAR>(const_cast<char *>(salt.constData())), ULONG(salt.size()), Iterations,
        reinterpret_cast<PUCHAR>(result.data()), ULONG(result.size()), 0);
    SecureZeroMemory(bytes.data(), size_t(bytes.size()));
    BCryptCloseAlgorithmProvider(h, 0);
    return status >= 0 ? result : QByteArray{};
#else
    return QPasswordDigestor::deriveKeyPbkdf2(QCryptographicHash::Sha256, bytes, salt, Iterations, 32);
#endif
}
} // namespace
AppAccessController::AppAccessController(const QString &path, QObject *p, WindowsHello::Provider hello)
    : QObject(p), mHello(std::move(hello)), mPath(path), mAccount(mHello.account()) {
    QFile f(path);
    // Absence means no enrollment. Existing but unreadable, malformed or
    // unknown versions are protected, never silently reset to defaults.
    if (QFileInfo::exists(path)) {
        mLocked = mEnabled = true;
        mValid = false;
        if (f.open(QIODevice::ReadOnly) && f.size() <= 4096) {
            const auto obj = QJsonDocument::fromJson(f.readAll()).object();
            mSalt = QByteArray::fromBase64(obj["salt"].toString().toLatin1(),
                                           QByteArray::AbortOnBase64DecodingErrors);
            mDigest = QByteArray::fromBase64(obj["digest"].toString().toLatin1(),
                                             QByteArray::AbortOnBase64DecodingErrors);
            mMinutes = obj["idleMinutes"].toInt(-1);
            mHelloAccount = obj["helloAccount"].toString();
            mValid = obj["v"].toInt() == 1 && obj["kdf"] == "pbkdf2-sha256" &&
                     obj["iterations"].toInt() == Iterations && mSalt.size() == 16 && mDigest.size() == 32 &&
                     validTime(mMinutes) && obj["helloAccount"].isString();
        }
        if (!mValid)
            mMessage = tr("访问保护配置损坏或无法读取。请恢复原保护配置后重启。");
    }
    mIdle.setSingleShot(true);
    mIdle.setTimerType(Qt::PreciseTimer);
    connect(&mIdle, &QTimer::timeout, this, &AppAccessController::lock);
    mOperationDeadline = new QTimer(this);
    mOperationDeadline->setObjectName("helloProtectedOperationDeadline");
    mOperationDeadline->setSingleShot(true);
    mOperationDeadline->setTimerType(Qt::PreciseTimer);
    connect(mOperationDeadline, &QTimer::timeout, this, [this] {
        if (mPendingOperation == ProtectedOperation::None)
            return;
        const auto operation = mPendingOperation;
        clearHelloOperation();
        fail(tr("Windows Hello 验证超时，原设置未更改。"));
        finishHelloOperation(operation, false);
    });
    qApp->installEventFilter(this);
    qApp->installNativeEventFilter(this);
}
AppAccessController::~AppAccessController() {
    qApp->removeEventFilter(this);
    qApp->removeNativeEventFilter(this);
#ifdef Q_OS_WIN
    if (mRegistered)
        WTSUnRegisterSessionNotification(reinterpret_cast<HWND>(mWindowId));
#endif
}
void AppAccessController::attachWindow(QWindow *w) {
    if (!w)
        return;
#ifdef Q_OS_WIN
    // The startup migration choice and the main window have different HWNDs.
    // Move session notifications to the current window instead of retaining
    // a registration on the destroyed startup window.
    if (mRegistered && mWindowId != w->winId()) {
        WTSUnRegisterSessionNotification(reinterpret_cast<HWND>(mWindowId));
        mRegistered = false;
    }
#endif
    mWindow = w;
    mWindowId = w->winId();
#ifdef Q_OS_WIN
    if (!mRegistered) {
        mRegistered =
            WTSRegisterSessionNotification(reinterpret_cast<HWND>(mWindowId), NOTIFY_FOR_THIS_SESSION);
        if (!mRegistered)
            QTimer::singleShot(5000, this, [this] {
                if (mWindow && !mRegistered)
                    attachWindow(mWindow);
            });
    }
#endif
    mHello.check(this, [this](bool ok) {
        mHelloAvailable = ok;
        emit changed();
    });
}
bool AppAccessController::nativeEventFilter(const QByteArray &, void *ptr, qintptr *) {
#ifdef Q_OS_WIN
    auto *msg = static_cast<MSG *>(ptr);
    if (msg && msg->hwnd == reinterpret_cast<HWND>(mWindowId) && msg->message == WM_WTSSESSION_CHANGE &&
        (msg->wParam == WTS_SESSION_LOCK || msg->wParam == WTS_CONSOLE_DISCONNECT ||
         msg->wParam == WTS_REMOTE_DISCONNECT))
        lock();
#else
    Q_UNUSED(ptr)
#endif
    return false;
}
bool AppAccessController::eventFilter(QObject *, QEvent *e) {
    if (!mEnabled || mLocked || !mMinutes)
        return false;
    switch (e->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseMove:
    case QEvent::KeyPress:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::InputMethod:
        if (mSinceInput.isValid() && mSinceInput.elapsed() >= qint64(mMinutes) * 60000) {
            lock();
            return true;
        }
        armTimer();
        break;
    default:
        break;
    }
    return false;
}
void AppAccessController::armTimer() {
    mIdle.stop();
    if (mEnabled && !mLocked && mMinutes > 0) {
        mSinceInput.start();
        mIdle.start(mMinutes * 60000);
    }
}
bool AppAccessController::save(const QByteArray &salt, const QByteArray &hash, int mins,
                               const QString &account) {
    QSaveFile file(mPath);
    const auto data = QJsonDocument(QJsonObject{{"v", 1},
                                                {"kdf", "pbkdf2-sha256"},
                                                {"iterations", Iterations},
                                                {"salt", QString::fromLatin1(salt.toBase64())},
                                                {"digest", QString::fromLatin1(hash.toBase64())},
                                                {"idleMinutes", mins},
                                                {"helloAccount", account}})
                          .toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return fail(tr("无法保存保护设置，原设置未更改。"));
    mSalt = salt;
    mDigest = hash;
    mMinutes = mins;
    mHelloAccount = account;
    mValid = true;
    return true;
}
bool AppAccessController::fail(const QString &reason) {
    mMessage = reason;
    emit changed();
    return false;
}
bool AppAccessController::newPassword(const QString &pass, const QString &again) {
    if (pass.size() < 6 || pass.size() > 256 || pass.trimmed().isEmpty())
        return fail(tr("应用密码须为 6 至 256 个字符，不能全为空格。"));
    if (pass != again)
        return fail(tr("两次输入的密码不一致。"));
    return true;
}
bool AppAccessController::verify(const QString &pass) {
    if (!mValid || !mEnabled)
        return false;
    if (pass.isEmpty() || pass.size() > 256)
        return fail(tr("应用密码不正确。"));
    const auto h = derive(pass, mSalt);
    unsigned diff = 0;
    if (h.size() != 32 || mDigest.size() != 32)
        return fail(tr("密码验证未完成。"));
    for (int i = 0; i < 32; ++i)
        diff |= static_cast<unsigned char>(h[i] ^ mDigest[i]);
    return diff == 0 || fail(tr("应用密码不正确。"));
}
bool AppAccessController::enableProtection(const QString &pass, const QString &again) {
    if (mEnabled || !newPassword(pass, again))
        return false;
    const auto salt = randomSalt(), digest = derive(pass, salt);
    if (salt.size() != 16 || digest.size() != 32)
        return fail(tr("无法创建密码凭据。"));
    if (!save(salt, digest, 5, mAccount))
        return false;
    mEnabled = true;
    mMessage.clear();
    armTimer();
    emit changed();
    return true;
}
bool AppAccessController::changePassword(const QString &current, const QString &pass, const QString &again) {
    if (mLocked || mBusy || !verify(current) || !newPassword(pass, again))
        return false;
    const auto s = randomSalt(), d = derive(pass, s);
    if (s.size() != 16 || d.size() != 32 || !save(s, d, mMinutes, mHelloAccount))
        return false;
    mMessage.clear();
    emit changed();
    return true;
}
bool AppAccessController::changePasswordWithHello(const QString &pass, const QString &again) {
    if (!mEnabled || mLocked || mBusy || !canHello())
        return fail(tr("当前无法使用 Windows Hello 修改密码。"));
    if (!newPassword(pass, again))
        return false;
    const auto salt = randomSalt(), digest = derive(pass, salt);
    if (salt.size() != 16 || digest.size() != 32)
        return fail(tr("无法创建密码凭据。"));

    return beginHelloOperation(ProtectedOperation::ChangePassword, salt, digest);
}
bool AppAccessController::disableProtectionWithHello() {
    return beginHelloOperation(ProtectedOperation::DisableProtection);
}
bool AppAccessController::beginHelloOperation(ProtectedOperation operation, const QByteArray &salt,
                                              const QByteArray &digest) {
    if (!mEnabled || mLocked || mBusy || !canHello() || operation == ProtectedOperation::None)
        return fail(tr("当前无法使用 Windows Hello 执行此操作。"));
    // Bind this authorization to exactly one protected operation and this session.
    // No reusable authenticated flag and no pending plaintext password.
    mPendingSalt = salt;
    mPendingDigest = digest;
    mPendingOperation = operation;
    mBusy = true;
    mMessage.clear();
    const auto epoch = ++mEpoch;
    mOperationElapsed.start();
    mOperationDeadline->start(HelloOperationTimeoutMs);
    mOperationOwner = new QObject(this);
    emit changed();
    if (mPendingOperation != operation || epoch != mEpoch || !mOperationOwner)
        return false;
    const auto prompt = operation == ProtectedOperation::ChangePassword ? tr("确认修改 JustDid 应用密码")
                                                                        : tr("确认关闭 JustDid 访问保护");
    mHello.prompt(mWindowId, prompt, mOperationOwner, [this, epoch, operation](bool ok) {
        if (epoch != mEpoch || mPendingOperation != operation || mLocked || !mEnabled)
            return;
        const bool verified = ok && canHello() && !mOperationElapsed.hasExpired(HelloOperationTimeoutMs);
        auto salt = std::move(mPendingSalt), digest = std::move(mPendingDigest);
        clearHelloOperation();
        if (!verified) {
            fail(tr("Windows Hello 未完成验证，原设置未更改。"));
            finishHelloOperation(operation, false);
            return;
        }
        bool saved = false;
        if (operation == ProtectedOperation::ChangePassword) {
            saved = save(salt, digest, mMinutes, mHelloAccount);
            qInfo() << "App access password change via Windows Hello saved" << saved;
            if (saved) {
                mMessage.clear();
                emit changed();
            }
        } else if (operation == ProtectedOperation::DisableProtection) {
            saved = removeProtection();
            qInfo() << "App access protection disabled via Windows Hello" << saved;
        }
        finishHelloOperation(operation, saved);
    });
    return true;
}
void AppAccessController::clearHelloOperation() {
    if (mPendingOperation == ProtectedOperation::None)
        return;
    ++mEpoch;
    mPendingOperation = ProtectedOperation::None;
    mBusy = false;
    mOperationDeadline->stop();
    mOperationElapsed.invalidate();
    if (mOperationOwner) {
        mOperationOwner->deleteLater();
        mOperationOwner = nullptr;
    }
    mPendingSalt.clear();
    mPendingDigest.clear();
}
void AppAccessController::finishHelloOperation(ProtectedOperation operation, bool success) {
    if (operation == ProtectedOperation::ChangePassword)
        emit passwordChangeFinished(success);
    else if (operation == ProtectedOperation::DisableProtection)
        emit protectionDisabledFinished(success);
}
void AppAccessController::cancelProtectionVerification() {
    if (mPendingOperation == ProtectedOperation::None)
        return;
    clearHelloOperation();
    mMessage.clear();
    emit changed();
}
bool AppAccessController::disableProtection(const QString &current) {
    if (mLocked || mBusy || !verify(current))
        return false;
    return removeProtection();
}
bool AppAccessController::removeProtection() {
    if (!QFile::remove(mPath))
        return fail(tr("无法关闭保护，原设置未更改。"));
    mEnabled = false;
    mSalt.clear();
    mDigest.clear();
    mHelloAccount.clear();
    mMessage.clear();
    armTimer();
    emit changed();
    return true;
}
bool AppAccessController::setMinutes(int n) {
    if (!mEnabled || mLocked || mBusy || !validTime(n) || !save(mSalt, mDigest, n, mHelloAccount))
        return false;
    mMessage.clear();
    armTimer();
    emit changed();
    return true;
}
void AppAccessController::lock() {
    if (!mEnabled)
        return;
    clearHelloOperation();
    ++mEpoch;
    mBusy = false;
    if (mValid)
        mMessage.clear();
    bool was = mLocked;
    mLocked = true;
    mIdle.stop();
    if (!was)
        emit lockedChanged();
    emit changed();
}
void AppAccessController::success() {
    ++mEpoch;
    mBusy = false;
    mLocked = false;
    mMessage.clear();
    armTimer();
    emit lockedChanged();
    emit changed();
}
bool AppAccessController::unlock(const QString &pass) {
    if (!mLocked || mBusy || !verify(pass))
        return false;
    success();
    return true;
}
void AppAccessController::requestHello() {
    if (!mLocked || mBusy || !canHello())
        return;
    mMessage.clear();
    mBusy = true;
    emit changed();
    const auto epoch = ++mEpoch;
    mHello.prompt(mWindowId, tr("解锁 JustDid"), this, [this, epoch](bool ok) {
        if (epoch != mEpoch || !mLocked)
            return;
        mBusy = false;
        if (ok)
            success();
        else
            fail(tr("Windows Hello 未完成验证，仍然锁定。可重试或使用应用密码。"));
    });
}
