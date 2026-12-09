#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/PlaybackSnapshot.h>
#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SnapshotExchange.h>
#include <dsp_core/WaveformPeaks.h>
#include <inference/StemExporter.h>
#include <inference/StemSeparator.h>
#include <inference/WavFile.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace stem_editor {

// The JUCE-free half of the background worker: one serialized job queue (decode, model warm-up,
// regional separation, re-render at the host rate) that the plugin drives from a juce::Thread.
//
// Everything here runs on the worker thread except the request* functions and the getters, which are
// safe from the message thread. The audio thread never touches this class: it only reads the
// snapshots published through the exchange.
class StemEngine {
public:
    using DecodeFn =
        std::function<bool(const std::filesystem::path&, AudioBuffer&, std::string&)>;
    using SeparatorFactory =
        std::function<std::unique_ptr<IStemSeparator>(std::string_view, std::string&)>;

    enum class State {
        Idle,
        Loading,
        WarmingUp,
        Separating,
        Exporting,
        Error,
    };

    struct Options {
        DecodeFn decode;
        SeparatorFactory createSeparator;
        std::filesystem::path exportRoot;
        std::string sessionLabel = "StemEditor";
        std::string defaultModelId;
        ExportFormat exportFormat = ExportFormat::Wav24;
        EncodeFn encode; // optional: FLAC/OGG need the plugin's JUCE encoder
        unsigned exportMask = 0xFFFFu; // bit i set = stem i is written
        // Free RAM in bytes, as the OS reports it. Tests inject a fixed figure.
        std::function<std::int64_t()> availableMemoryBytes;
        double memoryHeadroomFraction = 0.5;
        std::chrono::hours staleSessionAge{24 * 7};
    };

    StemEngine(SnapshotExchange<PlaybackSnapshot>& exchange, Options options);
    ~StemEngine();

    StemEngine(const StemEngine&) = delete;
    StemEngine& operator=(const StemEngine&) = delete;

    // ---- message thread -------------------------------------------------------------------
    void setHostSampleRate(double sampleRate);
    void requestLoadFile(const std::filesystem::path& path);
    void requestSeparate(const std::string& modelId, SelectionRange selection);
    void requestWarmUp(const std::string& modelId);

    void requestShutdown();
    void requestCancel();

    // Re-exports the in-memory stems in a new format / with a new stem subset, without re-running
    // inference. Only queues a job once a separation exists.
    void setExportFormat(ExportFormat format);
    void setExportMask(unsigned mask);
    [[nodiscard]] ExportFormat exportFormat() const noexcept {
        return static_cast<ExportFormat>(exportFormat_.load(std::memory_order_acquire));
    }
    [[nodiscard]] unsigned exportMask() const noexcept {
        return exportMask_.load(std::memory_order_acquire);
    }
    void requestReexport();

    [[nodiscard]] bool isShuttingDown() const noexcept {
        return shutdown_.load(std::memory_order_acquire);
    }

    [[nodiscard]] State state() const noexcept {
        return state_.load(std::memory_order_acquire);
    }
    [[nodiscard]] float progress() const noexcept {
        return progress_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::string lastError() const;
    [[nodiscard]] std::string loadedFile() const;
    [[nodiscard]] std::string activeModel() const;
    [[nodiscard]] std::vector<std::string> stemNames() const;
    [[nodiscard]] std::vector<std::filesystem::path> exportedFiles() const;
    [[nodiscard]] std::uint64_t documentId() const noexcept {
        return documentId_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return publishedRevision_.load(std::memory_order_acquire);
    }
    [[nodiscard]] double sourceRate() const noexcept {
        return sourceRate_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::int64_t sourceLength() const noexcept {
        return sourceLength_.load(std::memory_order_acquire);
    }

    // Immutable document buffers for the waveform view. The worker thread builds the peak caches
    // with the buffers, so an editor open only binds the shared pointers. The buffers are shared
    // with the audio snapshot and never change after publication.
    [[nodiscard]] std::shared_ptr<const AudioBuffer> mixBuffer() const;
    [[nodiscard]] std::vector<std::shared_ptr<const AudioBuffer>> stemBuffers() const;

    // Peak envelopes that match mixBuffer() and stemBuffers(). The worker thread builds them right
    // after a decode and right after a separation.
    [[nodiscard]] std::shared_ptr<const PeakCache> mixPeaks() const;
    [[nodiscard]] std::vector<std::shared_ptr<const PeakCache>> stemPeaks() const;

    // The newest exported file per stem of the last separation, in model order.
    [[nodiscard]] std::vector<std::filesystem::path> stemExports() const;

    // Folder that holds this session's exports. Empty until a clip loads.
    [[nodiscard]] std::filesystem::path exportDirectory() const;
    [[nodiscard]] std::string activeBackend() const;
    [[nodiscard]] std::uint64_t succeededJobs() const noexcept {
        return succeeded_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t failedJobs() const noexcept {
        return failed_.load(std::memory_order_relaxed);
    }

    // ---- worker thread ---------------------------------------------------------------------
    // Runs at most one job. It waits up to `waitMilliseconds` when the queue is empty. It collects
    // retired snapshots on every call (including idle wakeups), so buffers the audio thread handed
    // back are freed promptly. Returns false after a shutdown request.
    bool runOnce(int waitMilliseconds);

    // Releases the model on the worker thread (ggml contexts are not portable between threads).
    void releaseModel() noexcept;

private:
    struct Job {
        enum class Kind { Load, WarmUp, Separate, Reexport };

        Kind kind = Kind::Load;
        std::filesystem::path path;
        std::string modelId;
        SelectionRange selection;
    };

    struct Document {
        std::uint64_t id = 0;
        std::filesystem::path path;
        std::string label;
        std::shared_ptr<const AudioBuffer> mix;
        std::vector<std::shared_ptr<const AudioBuffer>> stems;
        std::shared_ptr<const PeakCache> mixPeaks;
        std::vector<std::shared_ptr<const PeakCache>> stemPeaks;
        std::vector<std::string> stemNames;
        double sourceRate = 0.0;
        std::int64_t length = 0;
    };

    void execute(const Job& job);
    void runLoad(const Job& job);
    void runWarmUp(const Job& job);
    void runSeparate(const Job& job);
    void runReexport(const Job& job);

    bool ensureSeparator(const std::string& modelId, std::string& error);
    void publishSnapshot();
    void handlePendingRender();
    void fail(const std::string& message);
    void setState(State state) noexcept { state_.store(state, std::memory_order_release); }

    [[nodiscard]] std::int64_t freeMemoryBytes() const;

    [[nodiscard]] std::uint64_t nextRevision() noexcept {
        return ++revisionCounter_;
    }

    SnapshotExchange<PlaybackSnapshot>& exchange_;
    Options options_;

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<Job> queue_;
    bool renderPending_ = false;

    std::atomic<bool> shutdown_{false};
    std::atomic<bool> cancelCurrent_{false};

    mutable std::mutex documentMutex_;
    Document document_;
    bool hasDocument_ = false;

    mutable std::mutex statusMutex_;
    std::string errorText_;
    std::string loadedFile_;
    std::string activeModel_;
    std::string activeBackend_;
    std::vector<std::string> publishedStemNames_;
    std::vector<std::filesystem::path> exportedFiles_;
    std::vector<std::filesystem::path> stemExports_;
    std::filesystem::path exportDirectory_;

    std::atomic<State> state_{State::Idle};
    std::atomic<float> progress_{0.0f};
    std::atomic<std::uint64_t> documentId_{0};
    std::atomic<std::uint64_t> publishedRevision_{0};
    std::atomic<double> sourceRate_{0.0};
    std::atomic<std::int64_t> sourceLength_{0};
    std::atomic<double> hostSampleRate_{44100.0};
    std::atomic<double> renderedRate_{0.0};
    std::atomic<std::uint64_t> succeeded_{0};
    std::atomic<std::uint64_t> failed_{0};
    std::atomic<int> exportFormat_{static_cast<int>(ExportFormat::Wav24)};
    std::atomic<unsigned> exportMask_{0xFFFFu};

    std::uint64_t revisionCounter_ = 0; // worker thread only
    SelectionRange lastExportRange_{};   // worker thread only: what the current files cover
    bool exportsReady_ = false;          // worker thread only: stems have files on disk

    std::unique_ptr<IStemSeparator> separator_;
    std::string separatorModelId_;
    bool separatorWarmed_ = false;

    StemExporter exporter_;
};

} // namespace stem_editor
