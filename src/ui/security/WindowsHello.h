#pragma once
#include <functional>
#include <QString>
#include <QtGui/qwindowdefs.h>
class QObject;
namespace WindowsHello {
QString accountSid();
void available(QObject *recipient, std::function<void(bool)> done);
void verify(WId window, const QString &message, QObject *recipient, std::function<void(bool)> done);
struct Provider {
    std::function<QString()> account = accountSid;
    std::function<void(QObject *, std::function<void(bool)>)> check = available;
    std::function<void(WId, const QString &, QObject *, std::function<void(bool)>)> prompt = verify;
};
} // namespace WindowsHello
