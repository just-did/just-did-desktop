#pragma once
#include <functional>
#include <utility>
// Per-instance policy for commands issued locally. Background synchronization
// and migration transports never depend on whether the UI session is locked.
class LocalUiGate {
  public:
    void setLocalAccessCheck(std::function<bool()> allowed) {
        mAllowed = std::move(allowed);
    }

  protected:
    bool localAccessAllowed() const {
        return !mAllowed || mAllowed();
    }

  private:
    std::function<bool()> mAllowed;
};
