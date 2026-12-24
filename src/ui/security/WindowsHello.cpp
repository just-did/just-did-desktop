#include "WindowsHello.h"
#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <QDebug>
#include <type_traits>
#include <memory>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <sddl.h>
#include <roapi.h>
#if __has_include(<userconsentverifierinterop.h>)
#define JUSTDID_HELLO_INTEROP
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.UI.h>
#include <userconsentverifierinterop.h>
#endif
#endif

QString WindowsHello::accountSid() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    QByteArray buf(size, '\0');
    const bool ok = size && GetTokenInformation(token, TokenUser, buf.data(), size, &size);
    CloseHandle(token);
    LPWSTR str = nullptr;
    if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid, &str))
        return {};
    const auto result = QString::fromWCharArray(str);
    LocalFree(str);
    return result;
#else
    return {};
#endif
}

#ifdef JUSTDID_HELLO_INTEROP
namespace {
using namespace winrt::Windows::Security::Credentials::UI;
// Start and finish the WinRT operation on the GUI apartment, keep the event
// loop responsive while Windows owns the verification dialog, and time out
// without granting access. No PIN, biometric or token is exposed to JustDid.
template <class Op> struct PendingOperation {
    Op operation{nullptr};
    HRESULT initialized = RoInitialize(RO_INIT_SINGLETHREADED);
    ~PendingOperation() {
        if (operation) {
            try {
                using Status = winrt::Windows::Foundation::AsyncStatus;
                if (operation.Status() == Status::Started)
                    operation.Cancel();
            } catch (...) {
            }
            operation = nullptr;
        }
        if (SUCCEEDED(initialized))
            RoUninitialize();
    }
};
template <class Start, class Accept>
void run(QObject *recipient, Start start, Accept accept, std::function<void(bool)> done, const char *stage,
         int timeoutMs) {
    auto pending = std::make_shared<PendingOperation<std::invoke_result_t<Start>>>();
    try {
        if (FAILED(pending->initialized) && pending->initialized != RPC_E_CHANGED_MODE)
            winrt::check_hresult(pending->initialized);
        pending->operation = start();
    } catch (const winrt::hresult_error &e) {
        qInfo() << "Windows Hello" << stage << "start failed" << Qt::hex << quint32(e.code());
        done(false);
        return;
    } catch (...) {
        qInfo() << "Windows Hello" << stage << "start failed";
        done(false);
        return;
    }
    auto *timer = new QTimer(recipient);
    timer->setInterval(80);
    QElapsedTimer elapsed;
    elapsed.start();
    QObject::connect(timer, &QTimer::timeout, timer,
                     [pending, elapsed, timeoutMs, timer, done, accept, stage] {
                         bool verified = false;
                         try {
                             using Status = winrt::Windows::Foundation::AsyncStatus;
                             auto &op = pending->operation;
                             const auto status = op.Status();
                             if (status == Status::Started && !elapsed.hasExpired(timeoutMs))
                                 return;
                             if (elapsed.hasExpired(timeoutMs)) {
                                 qInfo() << "Windows Hello" << stage << "timed out";
                                 if (status == Status::Started)
                                     op.Cancel();
                             } else if (status == Status::Completed) {
                                 const auto result = op.GetResults();
                                 qInfo() << "Windows Hello" << stage << "result" << int(result);
                                 verified = accept(result);
                             } else {
                                 qInfo() << "Windows Hello" << stage << "async status" << int(status)
                                         << Qt::hex << quint32(op.ErrorCode());
                             }
                         } catch (const winrt::hresult_error &e) {
                             qInfo() << "Windows Hello" << stage << "failed" << Qt::hex << quint32(e.code());
                         } catch (...) {
                             qInfo() << "Windows Hello" << stage << "failed";
                         }
                         timer->stop();
                         timer->deleteLater();
                         done(verified);
                     });
    timer->start();
}
} // namespace
#endif
void WindowsHello::available(QObject *o, std::function<void(bool)> done) {
#ifdef JUSTDID_HELLO_INTEROP
    // Query the actual runtime interface; Windows 10 22H2 can expose it even
    // though the current SDK documentation lists build 22000 as minimum.
    run(
        o,
        []() {
            // QueryInterface must succeed in addition to a positive availability result.
            auto factory = winrt::get_activation_factory<UserConsentVerifier, IUserConsentVerifierInterop>();
            return UserConsentVerifier::CheckAvailabilityAsync();
        },
        [](auto v) { return v == UserConsentVerifierAvailability::Available; }, done, "availability", 15000);
#else
    Q_UNUSED(o)
    done(false);
#endif
}
void WindowsHello::verify(WId id, const QString &message, QObject *o, std::function<void(bool)> done) {
#ifdef JUSTDID_HELLO_INTEROP
    run(
        o,
        [id, message]() {
            using Op = winrt::Windows::Foundation::IAsyncOperation<UserConsentVerificationResult>;
            auto factory = winrt::get_activation_factory<UserConsentVerifier, IUserConsentVerifierInterop>();
            Op op{nullptr};
            winrt::hstring msg(message.toStdWString());
            winrt::check_hresult(factory->RequestVerificationForWindowAsync(
                reinterpret_cast<HWND>(id), reinterpret_cast<HSTRING>(winrt::get_abi(msg)),
                winrt::guid_of<Op>(), winrt::put_abi(op)));
            return op;
        },
        [](auto v) { return v == UserConsentVerificationResult::Verified; }, done, "verification", 120000);
#else
    Q_UNUSED(id)
    Q_UNUSED(message)
    Q_UNUSED(o)
    done(false);
#endif
}
