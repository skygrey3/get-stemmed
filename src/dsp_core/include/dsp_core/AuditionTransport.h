#pragma once

#include <dsp_core/LinearSmoother.h>
#include <dsp_core/PlaybackSnapshot.h>
#include <dsp_core/SnapshotExchange.h>
#include <dsp_core/SpscQueue.h>

#include <atomic>
#include <cstdint>
#include <mutex>

namespace get_stemmed {

enum class TransportCommandType : std::uint8_t {
    Play,
    Stop,
    Seek,
    SetLoop,
};

// Plain data: copied into a preallocated SPSC queue, no allocation anywhere.
struct TransportCommand {
    TransportCommandType type = TransportCommandType::Stop;
    std::int64_t first = 0;  // source samples (-1 = "from here")
    std::int64_t second = 0; // source samples
    bool flag = false;       // loop enabled
};

// Real-time audition transport: plays the immutable buffers handed over by the SnapshotExchange.
//
// Audio thread rules honoured here: no allocation, no locks, no file IO, no shared_ptr copies. The
// exchange keeps every snapshot alive until this object hands it back with retire(), and a snapshot
// is only retired once its 10 ms declick fade has finished, so at most two snapshots are visible to
// the audio thread at any time.
class AuditionTransport {
public:
    static constexpr int kCommandCapacity = 64;
    static constexpr std::size_t kMaxStems = StemMixControls::kMaxStems;
    static constexpr double kDeclickSeconds = 0.010;

    explicit AuditionTransport(SnapshotExchange<PlaybackSnapshot>& exchange) noexcept;
    ~AuditionTransport() = default;

    AuditionTransport(const AuditionTransport&) = delete;
    AuditionTransport& operator=(const AuditionTransport&) = delete;

    // Audio-thread setup (prepareToPlay). Not called from processBlock.
    void prepare(double hostSampleRate) noexcept;

    // The controls outlive the transport (APVTS atomics in the plugin, test-owned atomics here).
    void setMixControls(const StemMixControls* controls) noexcept { controls_ = controls; }

    // Non-real-time API. Safe from any thread: a producer mutex guards the command queue and only
    // the audio thread touches the queue's consumer side.
    void play(std::int64_t fromSourceSample = -1) noexcept;
    void stop() noexcept;
    void seekTo(std::int64_t sourceSample) noexcept;
    void setLoop(bool enabled, std::int64_t startSourceSample,
                 std::int64_t endSourceSample) noexcept;

    // Audio thread.
    void process(const float* const* input, int numInputChannels, float* const* output,
                 int numOutputChannels, int numSamples) noexcept;

    // Polled by the message thread. Every value is a published atomic.
    [[nodiscard]] bool isPlaying() const noexcept {
        return playingPublished_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool isLooping() const noexcept {
        return loopEnabledPublished_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool hasSnapshot() const noexcept {
        return publishedLength_.load(std::memory_order_acquire) > 0;
    }
    [[nodiscard]] double activeRate() const noexcept {
        return publishedRate_.load(std::memory_order_acquire);
    }
    [[nodiscard]] double playheadSeconds() const noexcept;
    [[nodiscard]] std::int64_t playheadSourceSamples() const noexcept;
    [[nodiscard]] std::uint64_t documentId() const noexcept {
        return publishedDocument_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return publishedRevision_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::int64_t loopStartSource() const noexcept {
        return loopStartSource_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::int64_t loopEndSource() const noexcept {
        return loopEndSource_.load(std::memory_order_relaxed);
    }

private:
    void drainCommands() noexcept;
    void applyCommand(const TransportCommand& command) noexcept;
    void acquireSnapshotIfReady() noexcept;
    void updateStemTargets(const PlaybackSnapshot& snapshot) noexcept;
    void recomputeLoopFrames(const PlaybackSnapshot& snapshot) noexcept;
    void copyPassthrough(const float* const* input, int numInputChannels, float* const* output,
                         int numOutputChannels, int numSamples) noexcept;
    void publishState(const PlaybackSnapshot* snapshot) noexcept;
    [[nodiscard]] std::int64_t sourceToFrames(std::int64_t sourceSamples,
                                              const PlaybackSnapshot& snapshot) const noexcept;
    [[nodiscard]] std::int64_t wrapIndex(std::int64_t frame, const PlaybackSnapshot& snapshot) const
        noexcept;
    void advancePlayhead(const PlaybackSnapshot& snapshot) noexcept;

    SnapshotExchange<PlaybackSnapshot>& exchange_;
    const StemMixControls* controls_ = nullptr;

    std::mutex commandMutex_;
    SpscQueue<TransportCommand, kCommandCapacity> commands_{};

    // Audio-thread state.
    // Both pointers are owned by the exchange. Only this object hands them back via retire().
    PlaybackSnapshot* outgoing_ = nullptr; // kept alive while the declick fade runs
    int fadeRemaining_ = 0;
    int fadeTotal_ = 0;
    bool playing_ = false;
    std::int64_t playhead_ = 0; // frames of the current snapshot

    bool loopEnabled_ = false;
    std::int64_t loopStartFrame_ = 0;
    std::int64_t loopEndFrame_ = 0;

    int rampSamples_ = 1;
    LinearSmoother master_{};
    LinearSmoother stemGain_[kMaxStems]{};
    int stemCount_ = 1;
    bool useStems_ = false;

    // Producer-side / published state.
    std::atomic<bool> playingPublished_{false};
    std::atomic<bool> loopEnabledPublished_{false};
    std::atomic<std::int64_t> loopStartSource_{0};
    std::atomic<std::int64_t> loopEndSource_{0};
    std::atomic<std::int64_t> publishedPlayhead_{0};
    std::atomic<std::int64_t> publishedLength_{0};
    std::atomic<double> publishedRate_{0.0};
    std::atomic<double> publishedSourceRate_{0.0};
    std::atomic<std::uint64_t> publishedDocument_{0};
    std::atomic<std::uint64_t> publishedRevision_{0};
};

} // namespace get_stemmed
