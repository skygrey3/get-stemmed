#include <catch2/catch_test_macros.hpp>

#include <dsp_core/Resampler.h>
#include <dsp_core/SnapshotExchange.h>
#include <inference/StemEngine.h>
#include <inference/StemSeparator.h>
#include <inference/WavFile.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace stem_editor;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path testRoot(const std::string& name) {
    const auto root = fs::path(STEM_EDITOR_TEST_TEMP_DIR) / "engine" / name;
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    return root;
}

// One stem "mix" that takes a few short "segments", so a cancel is observable in bounded time.
class SlowSeparator final : public IStemSeparator {
public:
    SlowSeparator(int segments, std::chrono::milliseconds perSegment)
        : segments_(segments), perSegment_(perSegment) {
        liveCount().fetch_add(1);
    }

    ~SlowSeparator() override { liveCount().fetch_sub(1); }

    [[nodiscard]] std::string modelName() const override { return "slow"; }
    [[nodiscard]] std::size_t stemCount() const noexcept override { return 1; }
    [[nodiscard]] const char* stemName(std::size_t index) const override {
        return index == 0 ? "mix" : nullptr;
    }

    bool separate(const SeparationRequest& request, StemResult& result,
                  const ProgressCallback& onProgress,
                  const CancelCallback& shouldCancel) override {
        result = {};
        if (!request.input.isValid()) {
            return false;
        }

        for (int segment = 0; segment < segments_; ++segment) {
            std::this_thread::sleep_for(perSegment_);
            if (shouldCancel && shouldCancel()) {
                return false;
            }
            if (onProgress) {
                onProgress(static_cast<float>(segment + 1) / static_cast<float>(segments_));
            }
        }

        AudioBuffer stem(request.input.numChannels, request.input.numSamples,
                         request.input.sampleRate);
        for (int c = 0; c < request.input.numChannels; ++c) {
            std::copy_n(request.input.channels[c],
                        static_cast<std::size_t>(request.input.numSamples),
                        stem.channelData(c));
        }
        result.names = {"mix"};
        result.stems.push_back(std::move(stem));
        return true;
    }

    static std::atomic<int>& liveCount() {
        static std::atomic<int> live{0};
        return live;
    }

private:
    int segments_ = 1;
    std::chrono::milliseconds perSegment_{1};
};

struct Harness {
    SnapshotExchange<PlaybackSnapshot> exchange;
    std::unique_ptr<StemEngine> engine;
    std::shared_ptr<AudioBuffer> clip;
    fs::path root;

    explicit Harness(const std::string& name, double rate = 44100.0, double seconds = 2.0) {
        root = testRoot(name);

        const auto length = static_cast<std::int64_t>(rate * seconds);
        clip = std::make_shared<AudioBuffer>(2, length, rate);
        for (int c = 0; c < 2; ++c) {
            for (std::int64_t i = 0; i < length; ++i) {
                clip->channelData(c)[i] =
                    0.4f * static_cast<float>(std::sin(static_cast<double>(i) * 0.013));
            }
        }

        StemEngine::Options options;
        options.decode = [source = clip](const fs::path& path, AudioBuffer& out,
                                         std::string& error) {
            if (path.filename().string().find("missing") != std::string::npos) {
                error = "no such file";
                return false;
            }
            AudioBuffer copy(source->numChannels(), source->numSamples(), source->sampleRate());
            for (int c = 0; c < source->numChannels(); ++c) {
                std::copy_n(source->channelData(c),
                            static_cast<std::size_t>(source->numSamples()), copy.channelData(c));
            }
            out = std::move(copy);
            return true;
        };
        options.createSeparator = [](std::string_view modelId,
                                     std::string& error) -> std::unique_ptr<IStemSeparator> {
            if (modelId == "slow") {
                return std::make_unique<SlowSeparator>(10, 40ms);
            }
            if (modelId == "broken") {
                error = "the fake model cannot load";
                return nullptr;
            }
            return std::make_unique<IdentitySeparator>();
        };
        options.exportRoot = root / "exports";
        options.defaultModelId.clear(); // no lazy warm-up in these tests
        options.staleSessionAge = 24h;

        engine = std::make_unique<StemEngine>(exchange, std::move(options));
    }

    // Runs the queue dry. Each call is one job (or one idle wakeup).
    void pump(int iterations = 25) {
        for (int i = 0; i < iterations; ++i) {
            if (!engine->runOnce(5)) {
                break;
            }
        }
    }

    // Simulates the audio thread picking up the newest published snapshot.
    const PlaybackSnapshot* acquire() {
        PlaybackSnapshot* previous = nullptr;
        if (!exchange.tryAcquire(previous)) {
            return nullptr;
        }
        if (previous != nullptr) {
            exchange.retire(previous);
        }
        return exchange.current();
    }
};

} // namespace

TEST_CASE("StemEngine loads a file and publishes it without a model", "[inference][engine]") {
    Harness harness("load");
    harness.engine->requestLoadFile("clip.wav");
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Idle);
    CHECK(harness.engine->failedJobs() == 0);

    const auto* snapshot = harness.acquire();
    REQUIRE(snapshot != nullptr);
    CHECK(snapshot->documentId == 1);
    CHECK(snapshot->length == harness.clip->numSamples());
    CHECK(snapshot->sampleRate == 44100.0);
    CHECK(snapshot->stems.empty());
    REQUIRE(snapshot->mix != nullptr);
    CHECK(snapshot->mix->numSamples() == harness.clip->numSamples());

    CHECK(harness.engine->documentId() == 1);
    CHECK(harness.engine->sourceLength() == harness.clip->numSamples());

    // The worker builds the envelope with the document, so the view can bind it without a scan.
    const auto peaks = harness.engine->mixPeaks();
    REQUIRE(peaks != nullptr);
    CHECK(peaks->totalSamples() == harness.clip->numSamples());
    CHECK(peaks->numChannels() == harness.clip->numChannels());
    CHECK(peaks->samplesPerBucket() ==
          PeakCache::recommendedBucketSize(harness.clip->numSamples()));
}

TEST_CASE("StemEngine separates a region, publishes stems and exports them",
          "[inference][engine]") {
    Harness harness("separate");
    harness.engine->requestLoadFile("clip.wav");
    harness.pump();

    const SelectionRange selection{44100, 66150}; // 0.5 s into a 2 s clip
    harness.engine->requestSeparate("identity", selection);
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Idle);
    CHECK(harness.engine->failedJobs() == 0);
    CHECK(harness.engine->lastError().empty());

    const auto names = harness.engine->stemNames();
    REQUIRE(names.size() == 1);
    CHECK(names[0] == "mix");

    const auto* snapshot = harness.acquire();
    REQUIRE(snapshot != nullptr);
    REQUIRE(snapshot->stems.size() == 1);
    CHECK(snapshot->stems[0]->numSamples() == harness.clip->numSamples());
    CHECK(snapshot->length == harness.clip->numSamples());

    // Each stem carries its own precomputed envelope, in the same order as the buffers.
    const auto stemPeaks = harness.engine->stemPeaks();
    REQUIRE(stemPeaks.size() == 1);
    REQUIRE(stemPeaks[0] != nullptr);
    CHECK(stemPeaks[0]->totalSamples() == snapshot->stems[0]->numSamples());
    CHECK(stemPeaks[0]->numChannels() == snapshot->stems[0]->numChannels());

    const auto exported = harness.engine->exportedFiles();
    REQUIRE(exported.size() == 1);
    CHECK(exported[0].extension() == ".wav");
    CHECK(fs::exists(exported[0]));

    AudioBuffer decoded;
    WavFormat format;
    std::string error;
    REQUIRE(readWavFile(exported[0], decoded, format, error));
    CHECK(decoded.numSamples() == selection.length());
    CHECK(format.bitsPerSample == 24);
    CHECK_FALSE(format.floatingPoint);
}

TEST_CASE("StemEngine cancellation lands within one segment", "[inference][engine]") {
    Harness harness("cancel");
    harness.engine->requestLoadFile("clip.wav");
    harness.pump(); // the separation needs a document to work on

    harness.engine->requestSeparate("slow", SelectionRange{0, 44100});

    std::thread worker([&harness] {
        while (harness.engine->runOnce(10)) {
        }
    });

    std::this_thread::sleep_for(120ms); // a few 40 ms segments in

    const auto start = std::chrono::steady_clock::now();
    harness.engine->requestShutdown();
    worker.join();
    const auto elapsed = std::chrono::steady_clock::now() - start;

    CHECK(elapsed < 500ms);
    CHECK(harness.engine->state() == StemEngine::State::Idle);
    CHECK(harness.engine->failedJobs() == 0);
}

TEST_CASE("StemEngine teardown mid-inference releases the model on the worker thread",
          "[inference][engine]") {
    const auto before = SlowSeparator::liveCount().load();

    {
        Harness harness("teardown");
        harness.engine->requestLoadFile("clip.wav");
        harness.pump();

        harness.engine->requestSeparate("slow", SelectionRange{0, 44100});

        std::thread worker([&harness] {
            while (harness.engine->runOnce(10)) {
            }
        });

        std::this_thread::sleep_for(100ms);

        harness.engine->requestShutdown();
        worker.join();
        CHECK(SlowSeparator::liveCount().load() == before + 1);
    }

    // The engine's destructor released the separator, and nothing is still running.
    CHECK(SlowSeparator::liveCount().load() == before);
}

TEST_CASE("StemEngine supersedes a running separation with a new load", "[inference][engine]") {
    Harness harness("supersede");

    std::thread worker([&harness] {
        while (harness.engine->runOnce(10)) {
        }
    });

    harness.engine->requestLoadFile("clip.wav");
    std::this_thread::sleep_for(80ms);
    harness.engine->requestSeparate("slow", SelectionRange{0, 44100});
    std::this_thread::sleep_for(80ms);

    harness.engine->requestLoadFile("clip2.wav");
    std::this_thread::sleep_for(150ms);

    harness.engine->requestShutdown();
    worker.join();

    const auto* snapshot = harness.acquire();
    REQUIRE(snapshot != nullptr);
    CHECK(snapshot->documentId >= 2);
    CHECK(snapshot->stems.empty());
}

TEST_CASE("StemEngine re-renders the snapshot when the host rate changes", "[inference][engine]") {
    Harness harness("rate");
    harness.engine->setHostSampleRate(44100.0);
    harness.engine->requestLoadFile("clip.wav");
    harness.pump();

    const auto* first = harness.acquire();
    REQUIRE(first != nullptr);
    CHECK(first->sampleRate == 44100.0);

    harness.engine->setHostSampleRate(48000.0);
    harness.pump(3);

    const auto* second = harness.acquire();
    REQUIRE(second != nullptr);
    CHECK(second->sampleRate == 48000.0);
    CHECK(second->length == resampledLength(harness.clip->numSamples(), 44100.0, 48000.0));
    CHECK(second->sourceRate == 44100.0);
}

TEST_CASE("StemEngine reports a failed decode and keeps the old document", "[inference][engine]") {
    Harness harness("failure");
    harness.engine->requestLoadFile("clip.wav");
    harness.pump();
    REQUIRE(harness.acquire() != nullptr);

    harness.engine->requestLoadFile("missing.wav");
    harness.pump();

    CHECK(harness.engine->state() == StemEngine::State::Error);
    CHECK(harness.engine->failedJobs() == 1);
    CHECK(harness.engine->lastError().find("could not load") != std::string::npos);

    // The previous document is still what the audio thread plays.
    const auto* snapshot = harness.exchange.current();
    REQUIRE(snapshot != nullptr);
    CHECK(snapshot->documentId == 1);
}

TEST_CASE("StemExporter cleans up only sessions old enough to be abandoned", "[inference][engine]") {
    const auto root = testRoot("cleanup");
    fs::create_directories(root / "session-20200101-120000-StemEditor-1-1");
    fs::create_directories(root / "session-20990101-120000-StemEditor-1-2");
    fs::create_directories(root / "not-a-session");

    const auto removed = StemExporter::cleanupStaleSessions(root, 24h);
    CHECK(removed == 1);
    CHECK_FALSE(fs::exists(root / "session-20200101-120000-StemEditor-1-1"));
    CHECK(fs::exists(root / "session-20990101-120000-StemEditor-1-2"));
    CHECK(fs::exists(root / "not-a-session"));
}

TEST_CASE("StemExporter sanitises labels and writes 24-bit slices", "[inference][engine]") {
    CHECK(StemExporter::sanitizeLabel("a/b:c") == "a_b_c");
    CHECK(StemExporter::sanitizeLabel("") == "stem");
    CHECK(StemExporter::sanitizeLabel("  spaced  ") == "spaced");

    const auto root = testRoot("exporter");
    StemExporter exporter(root, "StemEditor");

    std::string error;
    REQUIRE(exporter.beginSession("my clip", error));

    AudioBuffer audio(1, 1000, 44100.0);
    for (std::int64_t i = 0; i < 1000; ++i) {
        audio.channelData(0)[i] = 0.5f;
    }

    fs::path written;
    REQUIRE(exporter.exportSlice(audio.view(), SelectionRange{100, 600}, "my clip", "vocals",
                                 written, error));
    CHECK(fs::exists(written));
    CHECK(exporter.exportedFiles().size() == 1);

    AudioBuffer decoded;
    WavFormat format;
    REQUIRE(readWavFile(written, decoded, format, error));
    CHECK(decoded.numSamples() == 500);
    CHECK(format.bitsPerSample == 24);
}

TEST_CASE("a dragged stem keeps its session alive past the cleanup age", "[inference][engine]") {
    const auto root = testRoot("keep");
    const auto session = root / "session-20200101-120000-StemEditor-9-9";
    std::filesystem::create_directories(session);
    const auto file = session / "clip_vocals_0-1000ms.wav";
    {
        std::ofstream stream(file);
        stream << "written";
    }

    CHECK(StemExporter::markSessionKeep(file));
    CHECK(fs::exists(session / ".keep"));
    CHECK(StemExporter::cleanupStaleSessions(root, 24h) == 0);
    CHECK(fs::exists(session));

    // Without the marker the same abandoned session is swept.
    fs::remove(session / ".keep");
    CHECK(StemExporter::cleanupStaleSessions(root, 24h) == 1);
    CHECK_FALSE(fs::exists(session));

    // Only a session file can be marked.
    CHECK_FALSE(StemExporter::markSessionKeep(root / "loose.wav"));
}

TEST_CASE("StemExporter names the slice with its millisecond range", "[inference][engine]") {
    const auto root = testRoot("names");
    StemExporter exporter(root, "StemEditor");

    std::string error;
    REQUIRE(exporter.beginSession("clip", error));

    AudioBuffer audio(1, 48000, 48000.0);
    fs::path written;
    REQUIRE(exporter.exportSlice(audio.view(), SelectionRange{4800, 9600}, "clip", "drums",
                                 written, error));
    CHECK(written.filename().string().find("100-200ms") != std::string::npos);
    CHECK(written.filename().string().rfind("clip_drums_", 0) == 0);
    CHECK(written.parent_path().filename().string().rfind("session-", 0) == 0);
}

TEST_CASE("the self-drop filter rejects files from the active session", "[inference][export]") {
    const auto root = fs::path(STEM_EDITOR_TEST_TEMP_DIR) / "self-drop";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    StemExporter exporter(root, "SelfDrop");
    std::string error;
    REQUIRE(exporter.beginSession("song", error));

    AudioBuffer source(2, 1000, 48000.0);
    for (std::int64_t i = 0; i < 1000; ++i) {
        source.channelData(0)[i] = 0.25f;
        source.channelData(1)[i] = -0.25f;
    }

    std::filesystem::path written;
    REQUIRE(exporter.exportSlice(source.view(), SelectionRange{0, 1000}, "song", "vocals", written,
                                 error));
    REQUIRE(fs::exists(written));

    INFO("file=" << written.string() << " session=" << exporter.directory().string());
    CHECK(StemExporter::isInsideSessionDirectory(written, exporter.directory()));

    // A relative path must resolve to the same place.
    const auto relative = fs::relative(written, fs::current_path(), ec);
    if (!ec) {
        CHECK(StemExporter::isInsideSessionDirectory(relative, exporter.directory()));
    }

    // A new song that the user drops from Explorer is not part of this session.
    const auto outside = root / "new-song.wav";
    {
        std::ofstream out(outside, std::ios::binary);
        out << "RIFF";
    }
    CHECK_FALSE(StemExporter::isInsideSessionDirectory(outside, exporter.directory()));

    // A different session directory is a different session.
    CHECK_FALSE(StemExporter::isInsideSessionDirectory(written, root / "session-other"));

    // Missing inputs never match.
    CHECK_FALSE(StemExporter::isInsideSessionDirectory({}, exporter.directory()));
    CHECK_FALSE(StemExporter::isInsideSessionDirectory(written, {}));
}
