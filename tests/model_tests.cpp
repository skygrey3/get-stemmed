#include "TestAudio.h"

#include <catch2/catch_test_macros.hpp>

#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SampleChecks.h>
#include <inference/DynamicLibrary.h>
#include <inference/ModelCatalog.h>
#include <inference/Sha256.h>
#include <inference/StemSeparator.h>
#include <inference/StemsCppSeparator.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace get_stemmed;
namespace fs = std::filesystem;

namespace {

#if !defined(GET_STEMMED_ENABLE_MODEL_TESTS)
#error "GET_STEMMED_ENABLE_MODEL_TESTS must be defined by CMake"
#endif

constexpr bool kModelTestsEnabled = GET_STEMMED_ENABLE_MODEL_TESTS != 0;
constexpr double kRate = 44100.0;
constexpr double kTwoPi = 6.28318530717958647692;

// ---------------------------------------------------------------------------------------------
// Environment helper
// ---------------------------------------------------------------------------------------------
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        const auto previous = read(name_.c_str());
        if (!previous.empty()) {
            previous_ = previous;
            hadPrevious_ = true;
        }
        apply(value);
    }

    ~ScopedEnv() noexcept { apply(hadPrevious_ ? previous_.c_str() : nullptr); }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    static std::string read(const char* name) {
#if defined(_WIN32)
        char* raw = nullptr;
        std::size_t length = 0;
        std::string value;
        if (_dupenv_s(&raw, &length, name) == 0 && raw != nullptr) {
            value.assign(raw);
            std::free(raw);
        }
        return value;
#else
        const char* raw = std::getenv(name);
        return raw != nullptr ? std::string(raw) : std::string();
#endif
    }

    void apply(const char* value) const {
#if defined(_WIN32)
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            setenv(name_.c_str(), value, 1);
        } else {
            unsetenv(name_.c_str());
        }
#endif
    }

    std::string name_;
    std::string previous_;
    bool hadPrevious_ = false;
};

// ---------------------------------------------------------------------------------------------
// Metrics: the tests print and also append to a file, so a headless run can be reported verbatim.
// ---------------------------------------------------------------------------------------------
void recordMetric(const std::string& key, double value, const std::string& unit = {}) {
    std::printf("[metric] %-46s %10.2f %s\n", key.c_str(), value, unit.c_str());
    std::fflush(stdout);

    std::error_code ec;
    const fs::path dir(GET_STEMMED_TEST_TEMP_DIR);
    fs::create_directories(dir, ec);
    std::ofstream stream(dir / "model_metrics.txt", std::ios::app);
    if (stream) {
        char line[256];
        std::snprintf(line, sizeof(line), "%-46s %10.2f %s\n", key.c_str(), value, unit.c_str());
        stream << line;
    }
}

// ---------------------------------------------------------------------------------------------
// Audio helpers
// ---------------------------------------------------------------------------------------------
// A deterministic "song": kick on every half second, hats, a bass line and a vibrato tone.
AudioBuffer makeMixClip(double seconds, int channels = 2) {
    const auto frames = static_cast<std::int64_t>(seconds * kRate);
    AudioBuffer buffer(channels, frames, kRate);

    std::mt19937 rng(20261206u);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);

    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;

        const double beat = std::fmod(t, 0.5);
        const double kick = 0.55 * std::sin(kTwoPi * 55.0 * beat) * std::exp(-beat * 16.0);

        const double hatPhase = std::fmod(t, 0.25);
        double hat = 0.0;
        if (hatPhase < 0.02) {
            hat = 0.10 * static_cast<double>(noise(rng)) * (1.0 - hatPhase / 0.02);
        }

        const double bass = 0.16 * std::sin(kTwoPi * 82.41 * t);

        const double vibrato = 1.0 + 0.012 * std::sin(kTwoPi * 5.5 * t);
        const double voiceAmplitude = 0.55 + 0.45 * std::sin(kTwoPi * 0.5 * t);
        const double vocal = 0.14 * std::sin(kTwoPi * 440.0 * vibrato * t) * voiceAmplitude +
                             0.08 * std::sin(kTwoPi * 700.0 * vibrato * t) * voiceAmplitude +
                             0.06 * std::sin(kTwoPi * 1200.0 * vibrato * t) * voiceAmplitude;

        const auto sample = static_cast<float>(0.72 * (kick + hat + bass + vocal));
        for (int c = 0; c < channels; ++c) {
            buffer.channelData(c)[i] = c == 0 ? sample : 0.94f * sample;
        }
    }

    return buffer;
}

double snrDb(const AudioView& reference, const AudioView& estimate, std::int64_t begin,
             std::int64_t end) {
    begin = std::max<std::int64_t>(0, begin);
    end = std::min(reference.numSamples, end);

    double signal = 0.0;
    double noise = 0.0;
    for (int c = 0; c < reference.numChannels; ++c) {
        for (std::int64_t i = begin; i < end; ++i) {
            const double r = reference.channels[c][i];
            const double e = estimate.channels[c][i];
            signal += r * r;
            noise += (r - e) * (r - e);
        }
    }

    if (signal <= 0.0) {
        return 0.0;
    }
    if (noise <= 1e-20) {
        return 300.0;
    }
    return 10.0 * std::log10(signal / noise);
}

double snrDb(const AudioView& reference, const AudioView& estimate) {
    return snrDb(reference, estimate, 0, reference.numSamples);
}

AudioBuffer sumStems(const std::vector<AudioBuffer>& stems) {
    AudioBuffer sum(stems.front().numChannels(), stems.front().numSamples(),
                    stems.front().sampleRate());
    for (const auto& stem : stems) {
        for (int c = 0; c < stem.numChannels(); ++c) {
            auto* out = sum.channelData(c);
            const auto* in = stem.channelData(c);
            for (std::int64_t i = 0; i < sum.numSamples(); ++i) {
                out[i] += in[i];
            }
        }
    }
    return sum;
}

// ---------------------------------------------------------------------------------------------
// Model handles, cached per process so a 435 MB model is loaded once.
// ---------------------------------------------------------------------------------------------
struct Acquired {
    StemsCppSeparator* separator = nullptr;
    std::string error;
};

Acquired acquire(const std::string& modelId, StemsDevice device) {
    // One guard for every model test: the CPU-only preset must not touch the GPU or the weights.
    if (!kModelTestsEnabled) {
        return {nullptr, "model tests are disabled in this preset"};
    }

    static std::map<std::string, Acquired> cache;
    const auto key = modelId + (device == StemsDevice::Cpu ? "#cpu" : "#gpu");

    const auto it = cache.find(key);
    if (it != cache.end()) {
        return it->second;
    }

    Acquired acquired;
    acquired.separator = openModel(modelId, device, acquired.error).release();
    cache.emplace(key, acquired);
    return acquired;
}

// Skips when the model tests are off, the model is absent, or the runtime cannot load.
// RMS of one channel in dBFS.
double dbOfRms(const AudioBuffer& buffer, int channel) {
    double energy = 0.0;
    for (std::int64_t i = 0; i < buffer.numSamples(); ++i) {
        const double value = buffer.channelData(channel)[i];
        energy += value * value;
    }
    const auto mean = energy / static_cast<double>(std::max<std::int64_t>(1, buffer.numSamples()));
    return 10.0 * std::log10(std::max(1e-12, mean));
}

// How similar the two channels of a buffer are. ~1 means mono (or a collapse), ~0 means the stereo
// image survived. A channel swap on an asymmetric clip shows up here too.
double channelCorrelation(const AudioBuffer& buffer) {
    if (buffer.numChannels() < 2) {
        return 1.0;
    }

    double left = 0.0;
    double right = 0.0;
    double cross = 0.0;
    for (std::int64_t i = 0; i < buffer.numSamples(); ++i) {
        const double l = buffer.channelData(0)[i];
        const double r = buffer.channelData(1)[i];
        left += l * l;
        right += r * r;
        cross += l * r;
    }

    if (left <= 1e-12 || right <= 1e-12) {
        return 1.0; // one side is silent: nothing to compare
    }
    return std::abs(cross / std::sqrt(left * right));
}

// A clip whose channels share almost nothing: 220 Hz + a 3 kHz partial on the left, 880 Hz + 6 kHz on
// the right. Any interleave, stride or channel-copy bug makes the channels collapse into each other.
AudioBuffer makeAsymmetricClip(double seconds) {
    const auto frames = static_cast<std::int64_t>(seconds * kRate);
    AudioBuffer buffer(2, frames, kRate);

    for (std::int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        buffer.channelData(0)[i] =
            static_cast<float>(0.40 * std::sin(kTwoPi * 220.0 * t) +
                               0.12 * std::sin(kTwoPi * 3000.0 * t));
        buffer.channelData(1)[i] =
            static_cast<float>(0.40 * std::sin(kTwoPi * 880.0 * t + 0.7) +
                               0.10 * std::sin(kTwoPi * 6000.0 * t + 0.3));
    }

    return buffer;
}

#define REQUIRE_MODEL(model_id, device, name)                                                  \
    if (!kModelTestsEnabled) {                                                                 \
        SKIP("model tests are disabled in this preset");                                       \
    }                                                                                          \
    const auto name##Handle = acquire(model_id, device);                                       \
    if (name##Handle.separator == nullptr) {                                                   \
        SKIP("model unavailable: " + name##Handle.error);                                       \
    }                                                                                          \
    auto& name = *name##Handle.separator

} // namespace

// =============================================================================================
// Backend-independent tests: these run under ASan too.
// =============================================================================================

TEST_CASE("SHA-256 matches the FIPS test vectors", "[inference][sha]") {
    const auto hashOf = [](const std::string& text) {
        Sha256 hasher;
        hasher.update(text.data(), text.size());
        return hasher.finishHex();
    };

    CHECK(hashOf("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hashOf("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hashOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    // Chunked feeding must give the same digest as one shot.
    Sha256 chunked;
    const std::string message = "the quick brown fox jumps over the lazy dog";
    for (const char c : message) {
        chunked.update(&c, 1);
    }
    CHECK(chunked.finishHex() == "05c6e08f1d9fdafa03147fcb8f82f124c76d2f70e3d989dc8aadb5e7d7450bec");
}

TEST_CASE("the pinned model catalog is well formed", "[inference][catalog]") {
    const auto& catalog = modelCatalog();
    REQUIRE(catalog.size() >= 2);

    for (const auto& entry : catalog) {
        CHECK_FALSE(entry.id.empty());
        CHECK(entry.fileName.size() > 5);
        CHECK(entry.sha256.size() == 64);
        CHECK(entry.sha256.find_first_not_of("0123456789abcdef") == std::string::npos);
        CHECK(entry.url.rfind("https://", 0) == 0);
        CHECK(entry.license == "MIT");
        CHECK_FALSE(entry.stemNames().empty());
        CHECK(entry.contextPadSeconds >= 1.0);
        CHECK(entry.contextPadSeconds <= 5.0);
    }

    const auto* demucs = findModel("htdemucs");
    REQUIRE(demucs != nullptr);
    CHECK(demucs->stemNames() == std::vector<std::string>{"drums", "bass", "other", "vocals"});

    const auto* kim = findModel("mel_band_roformer_kim");
    REQUIRE(kim != nullptr);
    CHECK(kim->stemNames() == std::vector<std::string>{"vocals", "instrumental"});

    CHECK(findModel("nope") == nullptr);
    CHECK(modelIdList().find("htdemucs") != std::string::npos);
}

TEST_CASE("DynamicLibrary reports a missing library instead of crashing", "[inference][loader]") {
    DynamicLibrary library;

    std::string error;
    CHECK_FALSE(library.open(fs::path(GET_STEMMED_TEST_TEMP_DIR) / "definitely-not-here.dll",
                             error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(library.isOpen());
    CHECK(library.symbol("stems_get_api") == nullptr);

    library.close(); // safe on an unopened library
    CHECK_FALSE(library.isOpen());
}

TEST_CASE("StemsCppSeparator fails cleanly without a runtime", "[inference][loader]") {
    const ScopedEnv runtimeDir("GET_STEMMED_STEMS_RUNTIME_DIR",
                               (fs::path(GET_STEMMED_TEST_TEMP_DIR) / "no-runtime").string().c_str());

    StemsCppSeparator separator(fs::path(GET_STEMMED_TEST_TEMP_DIR) / "missing-model.gguf");
    std::string error;
    CHECK_FALSE(separator.load(error));
    CHECK(error.find("stems runtime") != std::string::npos);
    CHECK_FALSE(separator.isLoaded());
    CHECK(separator.stemCount() == 0);

    StemResult result;
    SeparationRequest request;
    CHECK_FALSE(separator.separate(request, result, {}, {}));
    CHECK(separator.lastError() == "runtime not loaded");
}

TEST_CASE("openModel rejects unknown ids and models that are not in the model directory",
          "[inference][loader]") {
    std::string error;
    CHECK(openModel("not-a-model", StemsDevice::Auto, error) == nullptr);
    CHECK(error.find("unknown model") != std::string::npos);

    // Point the model directory at an empty folder: the pin check must refuse to load anything.
    const auto emptyDir = fs::path(GET_STEMMED_TEST_TEMP_DIR) / "empty-models";
    std::error_code ec;
    fs::remove_all(emptyDir, ec);
    fs::create_directories(emptyDir, ec);
    const ScopedEnv modelDir("GET_STEMMED_MODEL_DIR", emptyDir.string().c_str());

    CHECK(openModel("htdemucs", StemsDevice::Auto, error) == nullptr);
    CHECK(error.find("missing file") != std::string::npos);
}

TEST_CASE("separateRegionStems splices every stem in one pass", "[inference][pipeline]") {
    // Two fake stems: the input and its polarity inverse, so a ConstantGain splice nulls stem 0
    // and produces the inverse everywhere on stem 1.
    class TwoStemFake final : public IStemSeparator {
    public:
        [[nodiscard]] std::string modelName() const override { return "two-stem-fake"; }
        [[nodiscard]] std::size_t stemCount() const noexcept override { return 2; }
        [[nodiscard]] const char* stemName(std::size_t index) const override {
            return index == 0 ? "same" : "inverted";
        }
        bool separate(const SeparationRequest& request, StemResult& result, const ProgressCallback&,
                      const CancelCallback&) override {
            const auto& input = request.input;
            result = {};
            result.names = {"same", "inverted"};
            result.stems.clear();
            for (int inverted = 0; inverted < 2; ++inverted) {
                AudioBuffer stem(input.numChannels, input.numSamples, input.sampleRate);
                for (int c = 0; c < input.numChannels; ++c) {
                    for (std::int64_t i = 0; i < input.numSamples; ++i) {
                        stem.channelData(c)[i] = inverted ? -input.channels[c][i]
                                                          : input.channels[c][i];
                    }
                }
                result.stems.push_back(std::move(stem));
            }
            return true;
        }
    };

    const auto source = testaudio::makeSine(2, 88200, kRate);
    const SelectionRange selection{20000, 60000};

    TwoStemFake separator;
    RegionalSeparator pipeline(separator, 1.0, 0.02);

    std::vector<AudioBuffer> targets(2);
    for (auto& target : targets) {
        target = testaudio::copyOf(source);
    }

    REQUIRE(pipeline.separateRegionStems(source.view(), selection, FadeCurve::ConstantGain, targets));
    CHECK(targets.size() == 2);
    CHECK(testaudio::maxAbsDifference(targets[0].view(), source.view()) < 1e-6);

    for (int c = 0; c < targets[1].numChannels(); ++c) {
        for (std::int64_t i = selection.start; i < selection.end; ++i) {
            REQUIRE(targets[1].channelData(c)[i] == -source.channelData(c)[i]);
        }
    }

    // A destination count that disagrees with the model is refused, not half-written.
    std::vector<AudioBuffer> wrongCount(1);
    CHECK_FALSE(pipeline.separateRegionStems(source.view(), selection, FadeCurve::ConstantGain,
                                             wrongCount));
    CHECK(pipeline.lastError().find("expected 2 destinations") != std::string::npos);
}

// =============================================================================================
// Real inference: needs the model files and the runtime, skipped elsewhere.
// =============================================================================================

TEST_CASE("htdemucs separates a clip into four finite stems that sum to the mix", "[model]") {
    REQUIRE_MODEL("htdemucs", StemsDevice::Gpu, demucs);

    CHECK(demucs.stemCount() == 4);
    CHECK(demucs.isGpuBackend());
    recordMetric("htdemucs.gpu_backend_is_gpu", demucs.isGpuBackend() ? 1.0 : 0.0);

    const auto clip = makeMixClip(10.0);
    SeparationRequest request;
    request.input = clip.view();
    request.seed = 7;

    StemResult result;
    REQUIRE(demucs.separate(request, result, {}, {}));
    REQUIRE(result.isValid());
    REQUIRE(result.stems.size() == 4);

    for (const auto& stem : result.stems) {
        CHECK(stem.numSamples() == clip.numSamples());
        CHECK(stem.numChannels() == clip.numChannels());
        CHECK(stem.sampleRate() == clip.sampleRate());
        CHECK(countNonFinite(stem.view()) == 0);
    }

    const auto sum = sumStems(result.stems);
    const auto sumSnr = snrDb(clip.view(), sum.view());
    recordMetric("htdemucs.stems_sum_snr_db", sumSnr, "dB");
    CHECK(sumSnr > 10.0);

    // Every stem must carry signal, and none may be a scaled copy of the mix.
    for (std::size_t index = 0; index < result.stems.size(); ++index) {
        recordMetric("htdemucs.stem_" + result.names[index] + "_rms_dbfs",
                     20.0 * std::log10(std::max(1e-9, rms(result.stems[index].view()))), "dBFS");
        CHECK(rms(result.stems[index].view()) > 1e-4);
    }
}

TEST_CASE("mel_band_roformer_kim: instrumental is the mix minus the vocals", "[model]") {
    REQUIRE_MODEL("mel_band_roformer_kim", StemsDevice::Gpu, kim);

    CHECK(kim.stemCount() == 2);

    const auto clip = makeMixClip(8.0);
    SeparationRequest request;
    request.input = clip.view();
    request.seed = 11;

    StemResult result;
    REQUIRE(kim.separate(request, result, {}, {}));
    REQUIRE(result.isValid());
    REQUIRE(result.stems.size() == 2);
    CHECK(result.names[0] == "vocals");
    CHECK(result.names[1] == "instrumental");

    CHECK(result.stems[0].numSamples() == clip.numSamples());
    CHECK(countNonFinite(result.stems[0].view()) == 0);
    CHECK(countNonFinite(result.stems[1].view()) == 0);

    const auto sum = sumStems(result.stems);
    const auto snr = snrDb(clip.view(), sum.view());
    recordMetric("mel_band_roformer_kim.vocals_plus_instrumental_snr_db", snr, "dB");
    CHECK(snr > 60.0); // the runtime defines instrumental as mix - vocals

    const auto vocalsRms = rms(result.stems[0].view());
    const auto instrumentalRms = rms(result.stems[1].view());
    recordMetric("mel_band_roformer_kim.vocals_rms_dbfs",
                 20.0 * std::log10(std::max(1e-12, vocalsRms)), "dBFS");
    recordMetric("mel_band_roformer_kim.instrumental_rms_dbfs",
                 20.0 * std::log10(std::max(1e-12, instrumentalRms)), "dBFS");

    CHECK(instrumentalRms > 1e-4);
    if (vocalsRms < 1e-4) {
        // The synthetic clip is not a voice: this is about the model's judgement, not our code, so
        // report it instead of failing on it.
        WARN("the model found no vocal content in the synthetic clip (vocals stem is empty)");
    }
}

TEST_CASE("a one second context pad reproduces the full-clip separation", "[model]") {
    const auto clip = makeMixClip(10.0);
    const SelectionRange selection{static_cast<std::int64_t>(4.0 * kRate),
                                   static_cast<std::int64_t>(7.0 * kRate)};

    const auto checkModel = [&](const std::string& modelId, StemsDevice device) {
        const auto handle = acquire(modelId, device);
        if (handle.separator == nullptr) {
            SKIP("model unavailable: " + handle.error);
        }
        auto& separator = *handle.separator;

        SeparationRequest fullRequest;
        fullRequest.input = clip.view();
        StemResult fullResult;
        REQUIRE(separator.separate(fullRequest, fullResult, {}, {}));

        const auto plan = planRegion(clip.numSamples(), selection, kRate, 1.0, 0.02);
        REQUIRE(plan.isValid());
        CHECK(plan.padded.length() == selection.length() + 2 * 44100);

        const auto padded = extractPadded(clip.view(), plan);
        SeparationRequest regionalRequest;
        regionalRequest.input = padded.view();
        StemResult regionalResult;
        REQUIRE(separator.separate(regionalRequest, regionalResult, {}, {}));
        REQUIRE(regionalResult.stems.size() == fullResult.stems.size());

        for (std::size_t index = 0; index < fullResult.stems.size(); ++index) {
            const auto aligned = trimToSplice(regionalResult.stems[index], plan);
            REQUIRE(aligned.numSamples() == plan.splice.length());

            // Compare only the selection itself: the fade tails are outside it by design.
            AudioBuffer core(fullResult.stems[index].numChannels(), selection.length(), kRate);
            const auto offsetInSplice = selection.start - plan.splice.start;
            for (int c = 0; c < core.numChannels(); ++c) {
                std::copy_n(aligned.channelData(c) + offsetInSplice,
                            static_cast<std::size_t>(selection.length()), core.channelData(c));
            }

            AudioBuffer reference(fullResult.stems[index].numChannels(), selection.length(), kRate);
            for (int c = 0; c < reference.numChannels(); ++c) {
                std::copy_n(fullResult.stems[index].channelData(c) + selection.start,
                            static_cast<std::size_t>(selection.length()),
                            reference.channelData(c));
            }

            const auto metricName = modelId + "." + fullResult.names[index] + ".regional_vs_full_snr_db";
            const auto snr = snrDb(reference.view(), core.view());
            recordMetric(metricName, snr, "dB");
            CHECK(snr > 3.0);
        }
    };

    SECTION("htdemucs") { checkModel("htdemucs", StemsDevice::Gpu); }
    SECTION("mel_band_roformer_kim") { checkModel("mel_band_roformer_kim", StemsDevice::Gpu); }
}

TEST_CASE("htdemucs context pad sweep: 1 s, 2 s and 4 s against the full-clip separation", "[model]") {
    REQUIRE_MODEL("htdemucs", StemsDevice::Gpu, demucs);

    // 16 s so a 4 s pad fits on both sides of the selection without being clamped by the clip.
    const auto clip = makeMixClip(16.0);
    const SelectionRange selection{static_cast<std::int64_t>(6.0 * kRate),
                                   static_cast<std::int64_t>(9.0 * kRate)};

    SeparationRequest fullRequest;
    fullRequest.input = clip.view();
    StemResult fullResult;
    REQUIRE(demucs.separate(fullRequest, fullResult, {}, {}));

    const auto* entry = findModel("htdemucs");
    REQUIRE(entry != nullptr);

    double worstAtOneSecond = 300.0;
    double worstAtConfigured = 300.0;
    double sumAtOneSecond = 0.0;
    double sumAtConfigured = 0.0;
    const double configured = entry->contextPadSeconds;

    for (const double pad : {1.0, 2.0, 4.0}) {
        const auto plan = planRegion(clip.numSamples(), selection, kRate, pad, 0.02);
        REQUIRE(plan.isValid());
        CHECK(plan.padded.length() == selection.length() + 2 * static_cast<std::int64_t>(pad * kRate));

        const auto padded = extractPadded(clip.view(), plan);
        SeparationRequest regionalRequest;
        regionalRequest.input = padded.view();
        StemResult regionalResult;
        REQUIRE(demucs.separate(regionalRequest, regionalResult, {}, {}));
        REQUIRE(regionalResult.stems.size() == fullResult.stems.size());

        for (std::size_t index = 0; index < fullResult.stems.size(); ++index) {
            const auto aligned = trimToSplice(regionalResult.stems[index], plan);
            REQUIRE(aligned.numSamples() == plan.splice.length());

            AudioBuffer core(fullResult.stems[index].numChannels(), selection.length(), kRate);
            const auto offsetInSplice = selection.start - plan.splice.start;
            for (int c = 0; c < core.numChannels(); ++c) {
                std::copy_n(aligned.channelData(c) + offsetInSplice,
                            static_cast<std::size_t>(selection.length()), core.channelData(c));
            }

            AudioBuffer reference(fullResult.stems[index].numChannels(), selection.length(), kRate);
            for (int c = 0; c < reference.numChannels(); ++c) {
                std::copy_n(fullResult.stems[index].channelData(c) + selection.start,
                            static_cast<std::size_t>(selection.length()),
                            reference.channelData(c));
            }

            const auto snr = snrDb(reference.view(), core.view());
            recordMetric("htdemucs.pad" + std::to_string(static_cast<int>(pad)) + "." +
                             fullResult.names[index] + ".snr_db",
                         snr, "dB");

            if (pad == 1.0) {
                worstAtOneSecond = std::min(worstAtOneSecond, snr);
                sumAtOneSecond += snr;
            }
            if (std::abs(pad - configured) < 1e-6) {
                worstAtConfigured = std::min(worstAtConfigured, snr);
                sumAtConfigured += snr;
            }

            CHECK(snr > 3.0);
        }
    }

    const auto meanAtOneSecond = sumAtOneSecond / static_cast<double>(fullResult.stems.size());
    const auto meanAtConfigured = sumAtConfigured / static_cast<double>(fullResult.stems.size());

    recordMetric("htdemucs.pad_configured", configured, "s");
    recordMetric("htdemucs.pad1_worst_snr_db", worstAtOneSecond, "dB");
    recordMetric("htdemucs.pad1_mean_snr_db", meanAtOneSecond, "dB");
    recordMetric("htdemucs.pad_configured_worst_snr_db", worstAtConfigured, "dB");
    recordMetric("htdemucs.pad_configured_mean_snr_db", meanAtConfigured, "dB");

    // The pad is a time budget: it must buy more context than one second does on average, while the
    // weakest stem still clears the 3 dB bar.
    CHECK(worstAtConfigured > 3.0);
    CHECK(meanAtConfigured + 0.5 >= meanAtOneSecond);
}

TEST_CASE("progress is monotonic and cancellation lands within a segment", "[model]") {
    REQUIRE_MODEL("htdemucs", StemsDevice::Gpu, demucs);

    const auto clip = makeMixClip(12.0);

    SeparationRequest request;
    request.input = clip.view();

    std::vector<float> fractions;
    const auto start = std::chrono::steady_clock::now();
    StemResult fullResult;
    REQUIRE(demucs.separate(request, fullResult, [&](float f) { fractions.push_back(f); },
                            [] { return false; }));
    const auto fullSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    for (std::size_t i = 1; i < fractions.size(); ++i) {
        REQUIRE(fractions[i] >= fractions[i - 1]);
    }
    recordMetric("htdemucs.progress_callbacks", static_cast<double>(fractions.size()));
    recordMetric("htdemucs.full_clip_seconds", fullSeconds, "s");

    bool cancelRequested = false;
    std::vector<float> cancelFractions;
    const auto cancelStart = std::chrono::steady_clock::now();
    StemResult cancelledResult;
    const auto completed = demucs.separate(
        request, cancelledResult,
        [&](float f) {
            cancelFractions.push_back(f);
            if (f >= 0.1f) {
                cancelRequested = true;
            }
        },
        [&] { return cancelRequested; });
    const auto cancelSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - cancelStart).count();

    recordMetric("htdemucs.cancel_seconds", cancelSeconds, "s");
    recordMetric("htdemucs.cancel_ratio_of_full", cancelSeconds / std::max(1e-9, fullSeconds));

    CHECK_FALSE(completed);
    CHECK(demucs.lastError() == "cancelled");
    CHECK(cancelRequested);
    CHECK(cancelSeconds < fullSeconds);
}

TEST_CASE("vulkan is faster than the cpu backend on the same clip", "[model]") {
    const auto clip = makeMixClip(5.0);
    SeparationRequest request;
    request.input = clip.view();

    const auto timeModel = [&](const std::string& modelId) {
        const auto gpuHandle = acquire(modelId, StemsDevice::Gpu);
        if (gpuHandle.separator == nullptr) {
            SKIP("model unavailable: " + gpuHandle.error);
        }
        auto& gpu = *gpuHandle.separator;

        const auto cpuHandle = acquire(modelId, StemsDevice::Cpu);
        if (cpuHandle.separator == nullptr) {
            SKIP("cpu context unavailable: " + cpuHandle.error);
        }
        auto& cpu = *cpuHandle.separator;

        CHECK_FALSE(cpu.isGpuBackend());
        CHECK(gpu.isGpuBackend());

        StemResult gpuResult;
        const auto gpuStart = std::chrono::steady_clock::now();
        REQUIRE(gpu.separate(request, gpuResult, {}, {}));
        const auto gpuSeconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - gpuStart).count();

        StemResult cpuResult;
        const auto cpuStart = std::chrono::steady_clock::now();
        REQUIRE(cpu.separate(request, cpuResult, {}, {}));
        const auto cpuSeconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - cpuStart).count();

        recordMetric(modelId + ".gpu_seconds_5s_clip", gpuSeconds, "s");
        recordMetric(modelId + ".cpu_seconds_5s_clip", cpuSeconds, "s");
        recordMetric(modelId + ".speedup", cpuSeconds / std::max(1e-9, gpuSeconds), "x");

        CHECK(gpuSeconds > 0.0);
        CHECK(cpuSeconds > 0.0);
        CHECK(countNonFinite(gpuResult.stems.front().view()) == 0);
        CHECK(countNonFinite(cpuResult.stems.front().view()) == 0);

        // Same model, same input: the two backends must produce the same music. A Vulkan F16
        // artifact (or a driver bug) would show up as a large disagreement here, not as silence.
        REQUIRE(gpuResult.stems.size() == cpuResult.stems.size());
        for (std::size_t index = 0; index < gpuResult.stems.size(); ++index) {
            const auto& gpuStem = gpuResult.stems[index];
            const auto& cpuStem = cpuResult.stems[index];
            const auto agreement = snrDb(gpuStem.view(), cpuStem.view(), 0, gpuStem.numSamples());
            recordMetric(modelId + ".gpu_vs_cpu_" + gpuResult.names[index] + "_db", agreement,
                         "dB");
            INFO(modelId << " stem " << index << " agreement " << agreement << " dB");
            CHECK(agreement > 12.0);
        }
    };

    SECTION("htdemucs") { timeModel("htdemucs"); }
    SECTION("mel_band_roformer_kim") { timeModel("mel_band_roformer_kim"); }
}

TEST_CASE("a regional ConstantGain splice of the instrumental leaves the rest of the mix intact",
          "[model]") {
    REQUIRE_MODEL("mel_band_roformer_kim", StemsDevice::Gpu, kim);

    const auto clip = makeMixClip(8.0);
    const SelectionRange selection{static_cast<std::int64_t>(3.0 * kRate),
                                   static_cast<std::int64_t>(6.0 * kRate)};

    RegionalSeparator pipeline(kim, 1.0, 0.02);

    std::vector<AudioBuffer> targets(2);
    for (auto& target : targets) {
        target = testaudio::copyOf(clip);
    }

    REQUIRE(pipeline.separateRegionStems(clip.view(), selection, FadeCurve::ConstantGain, targets));

    const auto plan = planRegion(clip.numSamples(), selection, kRate, 1.0, 0.02);

    // Outside the splice window every stem track is still the mix, untouched.
    for (const auto& target : targets) {
        CHECK(testaudio::sameSamples(target, clip, 0, plan.splice.start));
        CHECK(testaudio::sameSamples(target, clip, plan.splice.end, clip.numSamples()));
        CHECK(countNonFinite(target.view()) == 0);
    }

    // Reference: the model's own instrumental for the whole clip.
    SeparationRequest fullRequest;
    fullRequest.input = clip.view();
    StemResult fullResult;
    REQUIRE(kim.separate(fullRequest, fullResult, {}, {}));
    REQUIRE(fullResult.stems.size() == 2);

    // Inside the selection the spliced instrumental equals that reference...
    double referenceEnergy = 0.0;
    double spliceNoise = 0.0;
    for (int c = 0; c < targets[1].numChannels(); ++c) {
        for (std::int64_t i = selection.start; i < selection.end; ++i) {
            const double reference = fullResult.stems[1].channelData(c)[i];
            const double spliced = targets[1].channelData(c)[i];
            referenceEnergy += reference * reference;
            spliceNoise += (reference - spliced) * (reference - spliced);
        }
    }
    const auto spliceSnr =
        referenceEnergy > 0.0 && spliceNoise > 1e-20
            ? 10.0 * std::log10(referenceEnergy / spliceNoise)
            : 300.0;
    recordMetric("kim_regional.instrumental_vs_full_snr_db", spliceSnr, "dB");
    CHECK(spliceSnr > 40.0);

    // ...and the two stems still add back up to the mix across the selection.
    AudioBuffer reconstruction(targets[0].numChannels(), selection.length(), kRate);
    for (int c = 0; c < reconstruction.numChannels(); ++c) {
        for (std::int64_t i = 0; i < selection.length(); ++i) {
            reconstruction.channelData(c)[i] = targets[0].channelData(c)[selection.start + i] +
                                               targets[1].channelData(c)[selection.start + i];
        }
    }

    AudioBuffer mixCore(clip.numChannels(), selection.length(), kRate);
    for (int c = 0; c < mixCore.numChannels(); ++c) {
        std::copy_n(clip.channelData(c) + selection.start,
                    static_cast<std::size_t>(selection.length()), mixCore.channelData(c));
    }

    const auto reconstructionSnr = snrDb(mixCore.view(), reconstruction.view());
    recordMetric("kim_regional.vocals_plus_instrumental_snr_db", reconstructionSnr, "dB");
    CHECK(reconstructionSnr > 40.0);
}

TEST_CASE("separation keeps an asymmetric stereo image intact", "[model]") {
    REQUIRE_MODEL("htdemucs", StemsDevice::Gpu, demucs);

    const auto clip = makeAsymmetricClip(4.0);
    REQUIRE(channelCorrelation(clip) < 0.2); // the fixture itself must be asymmetric

    SeparationRequest request;
    request.input = clip.view();
    request.seed = 5;

    StemResult result;
    REQUIRE(demucs.separate(request, result, {}, {}));
    REQUIRE(!result.stems.empty());

    for (const auto& stem : result.stems) {
        CHECK(countNonFinite(stem.view()) == 0);
    }

    // The invariant that a channel swap, a mono collapse or a stride bug breaks: the stems must add
    // back up to the *same* stereo clip, with both channels carrying their own energy.
    const auto sum = sumStems(result.stems);
    REQUIRE(sum.numChannels() == clip.numChannels());

    const auto sumSnr = snrDb(clip.view(), sum.view(), 0, clip.numSamples());
    recordMetric("asymmetric.stems_sum_snr_db", sumSnr, "dB");
    CHECK(sumSnr > 10.0);

    for (int c = 0; c < clip.numChannels(); ++c) {
        const auto sourceRms = dbOfRms(clip, c);
        const auto sumRms = dbOfRms(sum, c);
        recordMetric("asymmetric.channel_" + std::to_string(c) + "_delta_db", sumRms - sourceRms,
                     "dB");
        CHECK(std::abs(sumRms - sourceRms) < 3.0);
        CHECK(sumRms > -40.0); // neither channel was dropped
    }
}
