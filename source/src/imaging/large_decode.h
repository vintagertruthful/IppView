#pragma once

#include <chrono>
#include <mutex>

namespace ippview {

// Serialize transient full-sensor and oversized JXL work, including export.
inline std::timed_mutex largeDecodeMutex;

inline std::unique_lock<std::timed_mutex> lockLargeDecode(const auto& cancelled) {
    std::unique_lock lock(largeDecodeMutex, std::defer_lock);
    while (!cancelled()) {
        if (lock.try_lock_for(std::chrono::milliseconds(30))) return lock;
    }
    return {};
}

} // namespace ippview
