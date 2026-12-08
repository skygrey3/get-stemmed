#pragma once

#include <dsp_core/SpscQueue.h>

#include <atomic>
#include <cassert>
#include <cstddef>
#include <memory>

namespace stem_editor {

// Publishes immutable snapshots from a background thread to the audio thread without locks, without
// heap traffic on the audio thread, and without ever destroying a snapshot on the audio thread.
//
// How it stays safe:
//   * `pending_` is the only cross-thread handoff. The writer stores a new snapshot there with an
//     atomic exchange. If the audio thread never picked up an older pending snapshot, the writer
//     deletes it. The audio thread never saw that snapshot.
//   * `current_` is owned by the audio thread alone: `tryAcquire()` is the only place it changes.
//     There is therefore no read/write window that could race, so no hazard pointers or epochs.
//   * A retired snapshot is pushed into a preallocated SPSC queue that only the non-real-time caller
//     drains in `collect()`. That is the only place a snapshot is destroyed, so the audio thread can
//     never drop the last reference to a buffer.
//   * `tryAcquire()` refuses to swap unless the retire queue has room for the snapshot it hands
//     back, so the audio thread is never left holding a pointer it cannot retire.
//
// Thread contract:
//   publish()  - one non-real-time writer (the worker thread).
//   tryAcquire(), current(), retire() - the audio thread only.
//   collect()  - one non-real-time reader (the worker thread), may run concurrently with the audio
//                thread.
//   reset()    - only while the audio thread is known to be stopped (shutdown), and only when
//                collect() is not running.
template <typename Snapshot>
class SnapshotExchange {
    static_assert(std::is_default_constructible_v<Snapshot>,
                  "SnapshotExchange needs a default-constructible snapshot");

public:
    static constexpr std::size_t kRetireCapacity = 32;

    SnapshotExchange() = default;
    ~SnapshotExchange() { reset(); }

    SnapshotExchange(const SnapshotExchange&) = delete;
    SnapshotExchange& operator=(const SnapshotExchange&) = delete;

    // Hands a freshly built snapshot to the audio thread. A snapshot that is still pending from an
    // earlier publish (the audio thread has not run since) is discarded here, on this thread.
    void publish(std::unique_ptr<Snapshot> snapshot) noexcept {
        Snapshot* previous = pending_.exchange(snapshot.release(), std::memory_order_acq_rel);
        delete previous;
    }

    [[nodiscard]] bool hasPending() const noexcept {
        return pending_.load(std::memory_order_acquire) != nullptr;
    }

    // The snapshot the audio thread is playing. Audio thread only.
    [[nodiscard]] Snapshot* current() const noexcept { return current_; }

    // Audio thread. Returns true when a new snapshot became current. `previous` is the snapshot that
    // was current before (nullptr on the first acquisition). The caller now owns it and
    // must hand it back through retire(). Returns false when nothing is pending or the retire queue
    // has no room. It then leaves the current snapshot untouched.
    bool tryAcquire(Snapshot*& previous) noexcept {
        if (retire_.sizeApprox() + 2 > retire_.capacity()) {
            return false;
        }

        Snapshot* next = pending_.exchange(nullptr, std::memory_order_acquire);
        if (next == nullptr) {
            return false;
        }

        previous = current_;
        current_ = next;
        return true;
    }

    // Audio thread. Hands a snapshot back for destruction on the background thread. Room for this
    // was reserved by the tryAcquire() that produced it, and only this thread pushes.
    void retire(Snapshot* snapshot) noexcept {
        if (snapshot == nullptr) {
            return;
        }
        const bool pushed = retire_.tryPush(snapshot);
        assert(pushed && "SnapshotExchange retire queue overflowed");
        (void)pushed;
    }

    // Background thread. Destroys every retired snapshot and returns the count. You can call it at
    // any time, including when nothing is retired, and on every wakeup of the worker loop.
    std::size_t collect() noexcept {
        std::size_t count = 0;
        Snapshot* retired = nullptr;
        while (retire_.tryPop(retired)) {
            delete retired;
            ++count;
        }
        return count;
    }

    // Shutdown only, after the audio thread has stopped. Destroys the current, pending and retired
    // snapshots. The destructor calls this too, so the owner must keep the exchange alive until the
    // audio thread and the worker are both finished.
    void reset() noexcept {
        collect();
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        delete current_;
        current_ = nullptr;
    }

private:
    std::atomic<Snapshot*> pending_{nullptr};
    Snapshot* current_ = nullptr; // audio thread owned
    SpscQueue<Snapshot*, kRetireCapacity> retire_{};
};

} // namespace stem_editor
