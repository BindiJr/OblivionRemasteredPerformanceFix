#pragma once

#include <atomic>
#include <cstdint>

namespace opf {

// Tiny lock-free monotonic session high-water mark shared by retention fixes.
template <typename T = uint64_t>
struct SessionPeak {
    std::atomic<T> value{0};

    T Peak() const noexcept { return value.load(std::memory_order_relaxed); }

    // Records v if it exceeds the current peak; returns the resulting peak.
    T Observe(T v) noexcept
    {
        T cur = value.load(std::memory_order_relaxed);
        while (v > cur && !value.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
        }
        return v > cur ? v : cur;
    }

    void Reset() noexcept { value.store(0, std::memory_order_relaxed); }
};

}  // namespace opf
