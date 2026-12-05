#include "RtAllocationProbe.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/AuditionTransport.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

using namespace stem_editor;

namespace {

constexpr double kRate = 48000.0;
constexpr int kRamp = 480; // 10 ms at 48 kHz

std::vector<std::vector<float>> render(AuditionTransport& transport, std::int64_t total,
                                       int blockSize, int channels = 2) {
    std::vector<std::vector<float>> out(static_cast<std::size_t>(channels),
                                        std::vector<float>(static_cast<std::size_t>(total), 0.0f));
    std::vector<std::vector<float>> in(static_cast<std::size_t>(channels),
                                       std::vector<float>(static_cast<std::size_t>(blockSize), 0.0f));
    std::vector<const float*> inPointers(static_cast<std::size_t>(channels), nullptr);
    std::vector<float*> outPointers(static_cast<std::size_t>(channels), nullptr);

    std::int64_t position = 0;
    while (position < total) {
        const auto count = static_cast<int>(
            std::min<std::int64_t>(blockSize, total - position));

        for (int c = 0; c < channels; ++c) {
            inPointers[static_cast<std::size_t>(c)] = in[static_cast<std::size_t>(c)].data();
            outPointers[static_cast<std::size_t>(c)] =
                out[static_cast<std::size_t>(c)].data() + position;
        }

        transport.process(inPointers.data(), channels, outPointers.data(), channels, count);
        position += count;
    }

    return out;
}

std::shared_ptr<AudioBuffer> makeBuffer(int channels, std::int64_t length,
                                        const std::function<float(int, std::int64_t)>& generator,
                                        std::atomic<int>* liveCount = nullptr) {
    auto* buffer = new AudioBuffer(channels, length, kRate);
    for (int c = 0; c < channels; ++c) {
        for (std::int64_t i = 0; i < length; ++i) {
            buffer->channelData(c)[i] = generator(c, i);
        }
    }

    if (liveCount != nullptr) {
        liveCount->fetch_add(1, std::memory_order_relaxed);
        return std::shared_ptr<AudioBuffer>(buffer, [liveCount](AudioBuffer* owned) {
            liveCount->fetch_sub(1, std::memory_order_relaxed);
            delete owned;
        });
    }
    return std::shared_ptr<AudioBuffer>(buffer);
}

std::unique_ptr<PlaybackSnapshot> makeSnapshot(std::shared_ptr<const AudioBuffer> mix,
                                               std::uint64_t documentId = 1) {
    auto snapshot = std::make_unique<PlaybackSnapshot>();
    snapshot->mix = std::move(mix);
    snapshot->sampleRate = kRate;
    snapshot->sourceRate = kRate;
    snapshot->documentId = documentId;
    snapshot->revision = 1;
    snapshot->length = snapshot->mix != nullptr ? snapshot->mix->numSamples() : 0;
    return snapshot;
}

} // namespace

TEST_CASE("AuditionTransport passes audio through bit exactly when stopped", "[dsp][transport]") {
    SnapshotExchange<PlaybackSnapshot> exchange;
    AuditionTransport transport(exchange);
    transport.prepare(kRate);

    std::vector<std::vector<float>> input(2, std::vector<float>(960));
    for (auto& channel : input) {
        for (std::size_t i = 0; i < channel.size(); ++i) {
            channel[i] = static_cast<float>(i) * 0.001f - 0.4f;
        }
    }

    std::vector<std::vector<float>> output(2, std::vector<float>(960, 0.0f));
    std::vector<const float*> inPointers{input[0].data(), input[1].data()};
    std::vector<float*> outPointers{output[0].data(), output[1].data()};

    rtprobe::reset();
    {
        rtprobe::Scope realtime;
        transport.process(inPointers.data(), 2, outPointers.data(), 2, 960);
    }

    CHECK(output[0] == input[0]);
    CHECK(output[1] == input[1]);
    CHECK(rtprobe::violations() == 0);
    CHECK_FALSE(transport.hasSnapshot());
}

TEST_CASE("AuditionTransport loops a selection exactly, whatever the block size",
          "[dsp][transport]") {
    constexpr std::int64_t kLength = 2000;
    constexpr std::int64_t kLoopStart = 200;
    constexpr std::int64_t kLoopEnd = 264;

    const auto checkBlockSize = [&](int blockSize) {
        SnapshotExchange<PlaybackSnapshot> exchange;
        AuditionTransport transport(exchange);
        transport.prepare(kRate);
        StemMixControls controls;
        transport.setMixControls(&controls);

        auto buffer = makeBuffer(2, kLength, [](int channel, std::int64_t index) {
            return 0.25f * static_cast<float>(channel) + static_cast<float>(index % 97) * 0.005f -
                   0.2f;
        });
        exchange.publish(makeSnapshot(buffer));

        transport.setLoop(true, kLoopStart, kLoopEnd);
        transport.play(kLoopStart);

        const auto output = render(transport, 12000, blockSize);

        INFO("block size " << blockSize);
        REQUIRE(transport.isLooping());

        for (std::int64_t n = kRamp; n < 12000; ++n) {
            const auto expectedIndex = kLoopStart + (n % (kLoopEnd - kLoopStart));
            for (int c = 0; c < 2; ++c) {
                INFO("sample " << n << " channel " << c);
                REQUIRE(output[static_cast<std::size_t>(c)][static_cast<std::size_t>(n)] ==
                        buffer->channelData(c)[expectedIndex]);
            }
        }

        const auto playhead = transport.playheadSourceSamples();
        CHECK(playhead >= kLoopStart);
        CHECK(playhead < kLoopEnd);
    };

    SECTION("block 1") { checkBlockSize(1); }
    SECTION("block 7") { checkBlockSize(7); }
    SECTION("block 512") { checkBlockSize(512); }
    SECTION("block 4096 (longer than the loop)") { checkBlockSize(4096); }
}

TEST_CASE("AuditionTransport applies gain, mute and solo with a smooth ramp", "[dsp][transport]") {
    SnapshotExchange<PlaybackSnapshot> exchange;
    AuditionTransport transport(exchange);
    transport.prepare(kRate);

    std::atomic<float> gain0{1.0f}, gain1{1.0f};
    std::atomic<float> mute0{0.0f}, mute1{0.0f};
    std::atomic<float> solo0{0.0f}, solo1{0.0f};

    StemMixControls controls;
    controls.set(0, &gain0, &mute0, &solo0);
    controls.set(1, &gain1, &mute1, &solo1);
    transport.setMixControls(&controls);

    auto stem0 = makeBuffer(2, 400000, [](int, std::int64_t) { return 0.5f; });
    auto stem1 = makeBuffer(2, 400000, [](int, std::int64_t) { return 0.25f; });

    auto snapshot = makeSnapshot(nullptr);
    snapshot->mix = stem0;
    snapshot->stems = {std::shared_ptr<const AudioBuffer>(stem0),
                       std::shared_ptr<const AudioBuffer>(stem1)};
    snapshot->stemNames = {"one", "two"};
    snapshot->length = 400000;
    exchange.publish(std::move(snapshot));

    transport.play(0);

    const auto levelAfter = [&](std::int64_t samples) {
        const auto output = render(transport, samples, 256);
        return output[0].back();
    };

    CHECK(std::abs(levelAfter(kRamp + 512) - 0.75f) < 1e-4f);

    solo0.store(1.0f);
    CHECK(std::abs(levelAfter(kRamp) - 0.5f) < 1e-4f);

    solo0.store(0.0f);
    mute1.store(1.0f);
    CHECK(std::abs(levelAfter(kRamp) - 0.5f) < 1e-4f);

    mute0.store(1.0f);
    CHECK(std::abs(levelAfter(kRamp)) < 1e-4f);

    mute0.store(0.0f);
    mute1.store(0.0f);
    gain0.store(0.25f);
    CHECK(std::abs(levelAfter(kRamp) - 0.375f) < 1e-4f);
}

TEST_CASE("AuditionTransport declicks a snapshot swap and retires the old one after it",
          "[dsp][transport]") {
    std::atomic<int> liveBuffers{0};
    SnapshotExchange<PlaybackSnapshot> exchange;
    AuditionTransport transport(exchange);
    transport.prepare(kRate);
    StemMixControls controls;
    transport.setMixControls(&controls);

    auto first = makeBuffer(1, 40000, [](int, std::int64_t) { return 0.5f; }, &liveBuffers);
    exchange.publish(makeSnapshot(first));
    first.reset(); // only the exchange and the transport may keep a snapshot alive now
    transport.play(0);

    auto output = render(transport, 2048, 512);
    CHECK(std::abs(output[0].back() - 0.5f) < 1e-4f);

    auto second = makeBuffer(1, 40000, [](int, std::int64_t) { return -0.5f; }, &liveBuffers);
    exchange.publish(makeSnapshot(second, 1));
    second.reset();

    rtprobe::reset();
    output = render(transport, kRamp * 2, 128);
    CHECK(rtprobe::violations() == 0);

    // The old snapshot is still owned by the audio thread until the fade finishes.
    CHECK(liveBuffers.load() >= 2);

    float largestStep = 0.0f;
    float previous = 0.5f;
    for (const auto sample : output[0]) {
        largestStep = std::max(largestStep, std::abs(sample - previous));
        previous = sample;
    }
    CHECK(largestStep < 0.02f); // 1.0 of change spread over 480 samples is ~0.002 per sample
    CHECK(std::abs(output[0].back() + 0.5f) < 1e-4f);

    exchange.collect();
    CHECK(liveBuffers.load() == 1);
}

TEST_CASE("AuditionTransport stops at the end without a click", "[dsp][transport]") {
    SnapshotExchange<PlaybackSnapshot> exchange;
    AuditionTransport transport(exchange);
    transport.prepare(kRate);
    StemMixControls controls;
    transport.setMixControls(&controls);

    auto buffer = makeBuffer(1, 1000, [](int, std::int64_t) { return 0.4f; });
    exchange.publish(makeSnapshot(buffer));
    transport.play(0);

    const auto output = render(transport, 4000, 512);

    CHECK_FALSE(transport.isPlaying());
    CHECK(std::abs(output[0][1500]) < 1e-4f);  // well past the 10 ms fade
    CHECK(std::abs(output[0][3999]) < 1e-4f);

    float largestStep = 0.0f;
    float previous = 0.0f;
    for (const auto sample : output[0]) {
        largestStep = std::max(largestStep, std::abs(sample - previous));
        previous = sample;
    }
    CHECK(largestStep <= 0.401f); // the attack ramp, and no discontinuity afterwards
}

TEST_CASE("AuditionTransport never allocates on the audio thread across a full run",
          "[dsp][transport][stress]") {
    SnapshotExchange<PlaybackSnapshot> exchange;
    AuditionTransport transport(exchange);
    transport.prepare(kRate);
    StemMixControls controls;
    transport.setMixControls(&controls);

    auto buffer = makeBuffer(2, 48000 * 4, [](int channel, std::int64_t index) {
        return 0.3f * std::sin(static_cast<float>(index) * 0.01f + static_cast<float>(channel));
    });
    exchange.publish(makeSnapshot(buffer));
    transport.setLoop(true, 1000, 40000);
    transport.play(0);

    std::vector<std::vector<float>> output(2, std::vector<float>(4096, 0.0f));
    std::vector<std::vector<float>> input(2, std::vector<float>(4096, 0.0f));
    std::vector<const float*> inPointers{input[0].data(), input[1].data()};
    std::vector<float*> outPointers{output[0].data(), output[1].data()};

    rtprobe::reset();
    {
        rtprobe::Scope realtime;
        for (int block = 0; block < 2000; ++block) {
            transport.process(inPointers.data(), 2, outPointers.data(), 2, 4096);
        }
    }

    CHECK(rtprobe::violations() == 0);
    for (const auto& channel : output) {
        for (const auto sample : channel) {
            REQUIRE(std::isfinite(sample));
        }
    }
}
