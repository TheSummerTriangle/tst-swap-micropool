// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include <functional>
#include <mutex>
#include <utility>

namespace tst::micropool {

// MP-007B P1-A: owner-loop wakeup hook.
//
// A producer thread (template source, daemon bridge worker, persistence
// worker, submission transport worker) calls notify() AFTER it has made new
// owner-loop work visible and released its own queue lock. The server installs
// the callback before run() and the callback is non-blocking, coalescing and
// thread-safe. A hook with no callback installed is a no-op, so components
// remain usable without a server (unit tests, CLI tools).
//
// The hook may be installed while the producer thread is already running
// (the bridge and transport workers start in their constructors), so the
// callback is guarded by a mutex. notify() never runs owner-loop code.
class OwnerWakeHook {
public:
    void set(std::function<void()> notify) {
        std::lock_guard<std::mutex> lock(mutex_);
        notify_ = std::move(notify);
    }
    void notify() const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (notify_) notify_();
    }
    bool installed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<bool>(notify_);
    }

private:
    mutable std::mutex mutex_;
    std::function<void()> notify_;
};

} // namespace tst::micropool
