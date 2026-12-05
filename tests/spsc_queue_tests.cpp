#include <catch2/catch_test_macros.hpp>

#include <dsp_core/SpscQueue.h>

#include <atomic>
#include <cstdint>
#include <thread>

using namespace stem_editor;

TEST_CASE("SpscQueue keeps FIFO order, reports full, and wraps", "[dsp][spsc]") {
    SpscQueue<int, 8> queue;
    CHECK(queue.isEmpty());
    CHECK(queue.capacity() == 7);

    for (int i = 0; i < 7; ++i) {
        REQUIRE(queue.tryPush(i));
    }
    CHECK(queue.isFull());
    CHECK_FALSE(queue.tryPush(99));
    CHECK(queue.sizeApprox() == 7);

    int value = -1;
    for (int i = 0; i < 7; ++i) {
        REQUIRE(queue.tryPop(value));
        CHECK(value == i);
    }
    CHECK(queue.isEmpty());
    CHECK_FALSE(queue.tryPop(value));

    // Many wraps: the indices are masked, not reset.
    for (int round = 0; round < 100; ++round) {
        REQUIRE(queue.tryPush(round));
        REQUIRE(queue.tryPop(value));
        CHECK(value == round);
    }
}

TEST_CASE("SpscQueue carries a producer stream to one consumer", "[dsp][spsc]") {
    constexpr int kCount = 200000;
    SpscQueue<int, 64> queue;

    std::thread producer([&queue] {
        for (int i = 0; i < kCount;) {
            if (queue.tryPush(i)) {
                ++i;
            }
        }
    });

    int expected = 0;
    int value = 0;
    while (expected < kCount) {
        if (queue.tryPop(value)) {
            REQUIRE(value == expected);
            ++expected;
        }
    }

    producer.join();
    CHECK(expected == kCount);
    CHECK(queue.isEmpty());
}
