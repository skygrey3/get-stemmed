#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace stem_editor {

// Single-producer / single-consumer ring buffer for hand-off between a hard real-time thread and a
// background thread.
//
// tryPush() may only be called from the producer thread, tryPop() only from the consumer thread;
// everything else (isEmpty, sizeApprox) is a relaxed snapshot and may be called from anywhere.
// Neither operation allocates, locks, or constructs an object: the storage is preallocated and the
// item is copied in and out. Capacity is the usable number of items, so the array holds Capacity + 1.
template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2, "an SpscQueue needs room for at least two items");
    static_assert((Capacity & (Capacity - 1)) == 0, "the capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>, "queued items must be trivially copyable");
    static_assert(std::is_default_constructible_v<T>, "queued items must be default constructible");

public:
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity - 1; }

    bool tryPush(const T& item) noexcept {
        const auto head = head_.load(std::memory_order_relaxed);
        const auto next = (head + 1) & kMask;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool tryPop(T& out) noexcept {
        const auto tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out = buffer_[tail];
        tail_.store((tail + 1) & kMask, std::memory_order_release);
        return true;
    }

    // Only exact for the consumer thread (or when both threads are quiescent).
    [[nodiscard]] std::size_t sizeApprox() const noexcept {
        const auto head = head_.load(std::memory_order_acquire);
        const auto tail = tail_.load(std::memory_order_acquire);
        return (head + Capacity - tail) & kMask;
    }

    [[nodiscard]] bool isEmpty() const noexcept { return sizeApprox() == 0; }
    [[nodiscard]] bool isFull() const noexcept { return sizeApprox() == capacity(); }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    std::array<T, Capacity> buffer_{};
    std::atomic<std::size_t> head_{0}; // next write index
    std::atomic<std::size_t> tail_{0}; // next read index
};

} // namespace stem_editor
