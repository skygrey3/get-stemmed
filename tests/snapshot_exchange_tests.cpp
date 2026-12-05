#include "RtAllocationProbe.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/SnapshotExchange.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

using namespace stem_editor;

namespace {

struct ProbeStats {
    std::atomic<int> live{0};
    std::atomic<int> created{0};
    std::atomic<int> destroyed{0};
    std::atomic<int> destroyedOnReader{0};
    std::atomic<bool> readerMarked{false};
    std::thread::id readerThread;
};

// A snapshot that records where it is destroyed: the whole point of the exchange is that this is
// never the audio thread.
struct ProbeSnapshot {
    ProbeStats* stats = nullptr;
    std::uint64_t generation = 0;
    std::uint64_t payload[16]{};

    ~ProbeSnapshot() {
        if (stats == nullptr) {
            return;
        }
        stats->live.fetch_sub(1, std::memory_order_relaxed);
        stats->destroyed.fetch_add(1, std::memory_order_relaxed);
        if (stats->readerMarked.load(std::memory_order_relaxed) &&
            std::this_thread::get_id() == stats->readerThread) {
            stats->destroyedOnReader.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void fill(std::uint64_t value) {
        generation = value;
        for (auto& word : payload) {
            word = value * 2654435761ull + 17ull;
        }
    }

    [[nodiscard]] bool intact() const noexcept {
        for (const auto word : payload) {
            if (word != generation * 2654435761ull + 17ull) {
                return false;
            }
        }
        return true;
    }
};

std::unique_ptr<ProbeSnapshot> makeSnapshot(ProbeStats& stats, std::uint64_t generation) {
    auto snapshot = std::make_unique<ProbeSnapshot>();
    snapshot->stats = &stats;
    snapshot->fill(generation);
    stats.live.fetch_add(1, std::memory_order_relaxed);
    stats.created.fetch_add(1, std::memory_order_relaxed);
    return snapshot;
}

} // namespace

TEST_CASE("SnapshotExchange hands snapshots over and only frees them on collect", "[dsp][snapshot]") {
    SnapshotExchange<ProbeSnapshot> exchange;
    ProbeStats stats;

    exchange.publish(makeSnapshot(stats, 1));
    CHECK(stats.live.load() == 1);

    ProbeSnapshot* previous = nullptr;
    REQUIRE(exchange.tryAcquire(previous));
    CHECK(previous == nullptr);
    REQUIRE(exchange.current() != nullptr);
    CHECK(exchange.current()->generation == 1);
    CHECK(exchange.collect() == 0);

    exchange.publish(makeSnapshot(stats, 2));
    REQUIRE(exchange.tryAcquire(previous));
    REQUIRE(previous != nullptr);
    CHECK(previous->generation == 1);
    CHECK(exchange.current()->generation == 2);

    // The retired snapshot is still alive until the background collector runs.
    exchange.retire(previous);
    CHECK(stats.live.load() == 2);
    CHECK(stats.destroyed.load() == 0);

    CHECK(exchange.collect() == 1);
    CHECK(stats.live.load() == 1);
    CHECK(stats.destroyed.load() == 1);

    exchange.reset();
    CHECK(stats.live.load() == 0);
}

TEST_CASE("SnapshotExchange discards a pending snapshot the reader never saw", "[dsp][snapshot]") {
    SnapshotExchange<ProbeSnapshot> exchange;
    ProbeStats stats;

    exchange.publish(makeSnapshot(stats, 1));
    CHECK(stats.live.load() == 1);

    // Two publishes without an acquire: the first one is dropped by the writer, never by the reader.
    exchange.publish(makeSnapshot(stats, 2));
    CHECK(stats.live.load() == 1);
    CHECK(stats.destroyed.load() == 1);

    ProbeSnapshot* previous = nullptr;
    REQUIRE(exchange.tryAcquire(previous));
    CHECK(exchange.current()->generation == 2);
    exchange.reset();
    CHECK(stats.live.load() == 0);
}

TEST_CASE("SnapshotExchange refuses to acquire when the retire queue is full", "[dsp][snapshot]") {
    SnapshotExchange<ProbeSnapshot> exchange;
    ProbeStats stats;

    int acquired = 0;
    for (std::size_t i = 0; i < SnapshotExchange<ProbeSnapshot>::kRetireCapacity + 4; ++i) {
        exchange.publish(makeSnapshot(stats, i + 1));
        ProbeSnapshot* previous = nullptr;
        if (!exchange.tryAcquire(previous)) {
            break;
        }
        ++acquired;
        if (previous != nullptr) {
            exchange.retire(previous); // never collected on purpose
        }
    }

    // Two slots are reserved for the acquire, so the queue can hold capacity - 1 retired items
    // before the audio thread is asked to stop swapping.
    CHECK(acquired >= 4);
    CHECK(acquired < static_cast<int>(SnapshotExchange<ProbeSnapshot>::kRetireCapacity) + 4);

    // Nothing has leaked: reset frees the current snapshot, the pending one and every retired one.
    exchange.reset();
    CHECK(stats.live.load() == 0);
    CHECK(stats.created.load() == stats.destroyed.load());
}

TEST_CASE("SnapshotExchange survives 10k concurrent publishes without RT allocation or RT free",
          "[dsp][snapshot][stress]") {
    SnapshotExchange<ProbeSnapshot> exchange;
    ProbeStats stats;

    constexpr std::uint64_t kSnapshots = 10000;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> acquired{0};
    std::atomic<std::uint64_t> badPayload{0};
    std::atomic<std::uint64_t> outOfOrder{0};
    std::uint64_t lastGeneration = 0;

    rtprobe::reset();

    std::thread reader([&] {
        stats.readerThread = std::this_thread::get_id();
        stats.readerMarked.store(true, std::memory_order_relaxed);

        rtprobe::Scope realtime;
        while (!stop.load(std::memory_order_acquire)) {
            ProbeSnapshot* previous = nullptr;
            if (!exchange.tryAcquire(previous)) {
                continue;
            }

            const auto* current = exchange.current();
            if (current == nullptr || !current->intact()) {
                badPayload.fetch_add(1, std::memory_order_relaxed);
            } else {
                if (current->generation < lastGeneration) {
                    outOfOrder.fetch_add(1, std::memory_order_relaxed);
                }
                lastGeneration = current->generation;
            }

            acquired.fetch_add(1, std::memory_order_relaxed);
            if (previous != nullptr) {
                exchange.retire(previous);
            }
        }

        stats.readerMarked.store(false, std::memory_order_relaxed);
    });

    for (std::uint64_t generation = 1; generation <= kSnapshots; ++generation) {
        exchange.publish(makeSnapshot(stats, generation));
        if ((generation % 16) == 0) {
            exchange.collect();
        }
    }

    stop.store(true, std::memory_order_release);
    reader.join();

    exchange.collect();
    CHECK(badPayload.load() == 0);
    CHECK(outOfOrder.load() == 0);
    CHECK(stats.destroyedOnReader.load() == 0);
    CHECK(rtprobe::violations() == 0);
    CHECK(acquired.load() > 0);

    exchange.reset();
    CHECK(stats.live.load() == 0);
    CHECK(stats.created.load() == stats.destroyed.load());
}
