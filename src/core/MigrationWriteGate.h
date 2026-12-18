#pragma once

#include <QMutex>
#include <QString>
#include <functional>

class MigrationWriteGate
{
public:
    enum class Entry { Entered, Busy, SyncInProgress, PendingSync, UnknownSync, SaveFailed };
    class Write
    {
    public:
        explicit Write(MigrationWriteGate &gate, bool sync = false)
            : mGate(gate), mSync(sync)
        {
            mGate.mMutex.lock();
            if (mGate.mLocked) {
                mGate.mMutex.unlock();
                return;
            }
            mHeld = true;
            ++mGate.mWrites;
            if (mSync) ++mGate.mSyncs;
        }
        ~Write() { if (mHeld) { if (mSync) --mGate.mSyncs; --mGate.mWrites; mGate.mMutex.unlock(); } }
        Write(const Write &) = delete;
        Write &operator=(const Write &) = delete;
        explicit operator bool() const { return mHeld; }
    private:
        MigrationWriteGate &mGate;
        bool mSync;
        bool mHeld = false;
    };

    Entry enter(const std::function<bool(bool &pending)> &check,
                const std::function<bool()> &persist)
    {
        if (!mMutex.tryLock()) return Entry::SyncInProgress;
        struct Unlock { QRecursiveMutex &mutex; ~Unlock() { mutex.unlock(); } } guard{mMutex};
        if (mLocked) return Entry::Busy;
        if (mSyncs) return Entry::SyncInProgress;
        if (mWrites) return Entry::Busy;
        bool pending = false;
        if (!check(pending)) return Entry::UnknownSync;
        if (pending) return Entry::PendingSync;
        if (!persist()) return Entry::SaveFailed;
        mLocked = true;
        return Entry::Entered;
    }

    void restore(bool locked) { QMutexLocker guard(&mMutex); mLocked = locked; }
    bool locked() const { QMutexLocker guard(&mMutex); return mLocked; }

private:
    mutable QRecursiveMutex mMutex;
    bool mLocked = false;
    int mSyncs = 0;
    int mWrites = 0;
};
