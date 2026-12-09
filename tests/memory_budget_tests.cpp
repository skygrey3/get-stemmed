#include <catch2/catch_test_macros.hpp>

#include <dsp_core/MemoryBudget.h>
#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SnapshotExchange.h>
#include <dsp_core/TimelineMapping.h>
#include <inference/StemEngine.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>

using namespace get_stemmed;
namespace fs = std::filesystem;

namespace {

// Four stems, each a copy of the padded window. Fast, so the budget check is what the test sees.
class CopySeparator final : public IStemSeparator {
public:
    [[nodiscard]] std::string modelName() const override { return "copy"; }
    [[nodiscard]] std::size_t stemCount() const noexcept override { return 4; }
    [[nodiscard]] const char* stemName(std::size_t index) const override {
        static const char* names[] = {"a", "b", "c", "d"};
        return index < 4 ? names[index] : nullptr;
    }

    bool warmUp(std::string&, const CancelCallback&) override { return true; }

    bool separate(const SeparationRequest& request, StemResult& result,
                  const ProgressCallback& onProgress, const CancelCallback&) override {
        result = {};
        if (!request.input.isValid()) {
            return false;
        }

        for (std::size_t i = 0; i < stemCount(); ++i) {
            AudioBuffer copy(request.input.numChannels, request.input.numSamples,
                             request.input.sampleRate);
            for (int c = 0; c < request.input.numChannels; ++c) {
                std::copy_n(request.input.channels[c],
                            static_cast<std::size_t>(request.input.numSamples),
                            copy.channelData(c));
            }
            result.names.emplace_back(stemName(i));
            result.stems.push_back(std::move(copy));
        }

        if (onProgress) {
            onProgress(1.0f);
        }
        return true;
    }
};

struct Harness {
    SnapshotExchange<PlaybackSnapshot> exchange;
    std::unique_ptr<StemEngine> engine;
    std::shared_ptr<AudioBuffer> clip;

    Harness(const std::string& name, std::int64_t availableBytes, double seconds = 2.0) {
        const auto root = fs::path(GET_STEMMED_TEST_TEMP_DIR) / "memory" / name;
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);

        const auto length = static_cast<std::int64_t>(44100.0 * seconds);
        clip = std::make_shared<AudioBuffer>(2, length, 44100.0);
        for (int c = 0; c < 2; ++c) {
            for (std::int64_t i = 0; i < length; ++i) {
                clip->channelData(c)[i] = 0.25f * static_cast<float>(i % 32) / 32.0f;
            }
        }

        StemEngine::Options options;
        options.decode = [source = clip](const fs::path&, AudioBuffer& out, std::string&) {
            AudioBuffer copy(source->numChannels(), source->numSamples(), source->sampleRate());
            for (int c = 0; c < source->numChannels(); ++c) {
                std::copy_n(source->channelData(c),
                            static_cast<std::size_t>(source->numSamples()), copy.channelData(c));
            }
            out = std::move(copy);
            return true;
        };
        options.createSeparator = [](std::string_view, std::string&)
            -> std::unique_ptr<IStemSeparator> { return std::make_unique<CopySeparator>(); };
        options.exportRoot = root / "exports";
        options.defaultModelId.clear();
        options.availableMemoryBytes = [availableBytes] { return availableBytes; };
        options.memoryHeadroomFraction = 0.5;

        engine = std::make_unique<StemEngine>(exchange, std::move(options));
    }

    void pump(int iterations = 40) {
        for (int i = 0; i < iterations; ++i) {
            if (!engine->runOnce(5)) {
                break;
            }
        }
    }
};

} // namespace

TEST_CASE("buffer sizes saturate rather than wrap", "[dsp][memory]") {
    CHECK(audioBufferBytes(0, 2) == 0);
    CHECK(audioBufferBytes(-5, 2) == 0);
    CHECK(audioBufferBytes(1000, 0) == 0);

    // A 13 minute stereo clip at 44.1 kHz: 34.4 M frames, 275 MB.
    const auto thirteenMinutes = audioBufferBytes(34'405'800, 2);
    CHECK(thirteenMinutes == 34'405'800LL * 2LL * static_cast<std::int64_t>(sizeof(float)));

    // Past the int64 byte range the helper saturates, so a budget check can never pass on a wrap.
    CHECK(audioBufferBytes(std::numeric_limits<std::int64_t>::max(), 2) ==
          std::numeric_limits<std::int64_t>::max());

    // Past 2^31 samples the figure is still exact, where a 32-bit index would overflow.
    CHECK(audioBufferBytes(3'000'000'000LL, 2) == 24'000'000'000LL);
}

TEST_CASE("the memory budget keeps host headroom", "[dsp][memory]") {
    CHECK(usableBytes(0) == 0);
    CHECK(usableBytes(8'000'000'000LL, 0.5) == 4'000'000'000LL);
    CHECK(usableBytes(8'000'000'000LL, 4.0) == 8'000'000'000LL); // clamped to 1.0
    CHECK(usableBytes(1'000'000LL, -1.0) == 50'000LL);          // clamped to 0.05

    CHECK(withinBudget(100, 0));      // unknown memory cannot fail the check
    CHECK(withinBudget(100, 1000));   // 100 <= 500
    CHECK_FALSE(withinBudget(600, 1000));

    CHECK(formatBytes(0) == "0 MB");
    CHECK(formatBytes(812LL * 1024 * 1024) == "812 MB");
    CHECK(formatBytes(1772LL * 1024 * 1024) == "1.7 GB");
}

TEST_CASE("sample indices stay exact past two billion samples", "[dsp][memory]") {
    TimelineMapping mapping;
    constexpr std::int64_t kTotal = 3'000'000'000LL;
    mapping.setContent(kTotal, 48000.0);
    mapping.setViewWidth(900.0);

    CHECK(mapping.totalSamples() == kTotal);

    const auto nearEnd = kTotal - 1234;
    CHECK(static_cast<std::int64_t>(std::llround(mapping.sampleForX(mapping.xForSample(
              static_cast<double>(nearEnd))))) == nearEnd);

    mapping.resetZoom();
    CHECK(mapping.isSampleVisible(static_cast<double>(kTotal - 1)));

    // A regional plan near the end of the clip keeps 64-bit start and end values.
    const SelectionRange late{kTotal - 60'000'000LL, kTotal - 1'000'000LL};
    const auto plan = planRegion(kTotal, late, 48000.0, 2.0, 0.02);
    REQUIRE(plan.isValid());
    CHECK(plan.selection.start == late.start);
    CHECK(plan.selection.end == late.end);
    CHECK(plan.padded.start == late.start - 2 * 48000);
    CHECK(plan.padded.end == late.end + 2 * 48000);
    CHECK(plan.splice.start == late.start - 960); // 20 ms fade, exactly, past sample 2^31
    CHECK(plan.splice.end == late.end + 960);
}

TEST_CASE("a clip that cannot fit the free memory is refused at load", "[inference][memory]") {
    // 2 s of stereo float is 705,600 bytes. Half of 512 KB is 256 KB, so the clip cannot fit.
    Harness harness("load", 512LL * 1024);

    harness.engine->requestLoadFile("clip.wav");
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Error);
    const auto error = harness.engine->lastError();
    CHECK(error.find("this clip needs about") != std::string::npos);
    CHECK(error.find("is free") != std::string::npos);

    // Nothing was published and nothing was shortened.
    CHECK(harness.engine->sourceLength() == 0);
    CHECK(harness.engine->mixBuffer() == nullptr);
    CHECK(harness.engine->failedJobs() == 1);
}

TEST_CASE("a separation that cannot fit the free memory is refused, not trimmed",
          "[inference][memory]") {
    // The mix fits (705,600 B <= 1 MB usable). Four stems plus scratch need 4.2 MB, so the job stops
    // before it allocates one buffer.
    Harness harness("separate", 2LL * 1024 * 1024);

    harness.engine->requestLoadFile("clip.wav");
    harness.pump();
    REQUIRE(harness.engine->state() == StemEngine::State::Idle);
    CHECK(harness.engine->sourceLength() == harness.clip->numSamples());

    harness.engine->requestSeparate("copy", SelectionRange{0, harness.clip->numSamples()});
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Error);
    const auto error = harness.engine->lastError();
    CHECK(error.find("4 stems of this clip need about") != std::string::npos);
    CHECK(error.find("is free") != std::string::npos);

    // The clip is still whole, and no stem exists.
    CHECK(harness.engine->sourceLength() == harness.clip->numSamples());
    CHECK(harness.engine->stemBuffers().empty());
    CHECK(harness.engine->mixBuffer()->numSamples() == harness.clip->numSamples());
}

TEST_CASE("a separation that fits the free memory runs to completion", "[inference][memory]") {
    Harness harness("fits", 8LL * 1024 * 1024 * 1024);

    harness.engine->requestLoadFile("clip.wav");
    harness.pump();
    harness.engine->requestSeparate("copy", SelectionRange{0, harness.clip->numSamples()});
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Idle);
    CHECK(harness.engine->stemBuffers().size() == 4);
    CHECK(harness.engine->failedJobs() == 0);
}
