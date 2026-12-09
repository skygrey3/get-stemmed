#include <inference/StemEngine.h>

#include <dsp_core/Crossfade.h>
#include <dsp_core/MemoryBudget.h>
#include <dsp_core/Resampler.h>
#include <inference/ModelCatalog.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace get_stemmed {
namespace {

AudioBuffer copyOf(const AudioBuffer& source) {
    AudioBuffer copy(source.numChannels(), source.numSamples(), source.sampleRate());
    for (int c = 0; c < source.numChannels(); ++c) {
        std::copy_n(source.channelData(c), static_cast<std::size_t>(source.numSamples()),
                    copy.channelData(c));
    }
    return copy;
}

std::shared_ptr<AudioBuffer> resampled(const AudioBuffer& source, double targetRate) {
    auto buffer = std::make_shared<AudioBuffer>();
    if (!resample(source.view(), targetRate, *buffer, ResampleQuality::Good)) {
        return nullptr;
    }
    return buffer;
}

// Worker-thread helper: the envelope of one buffer, ready for the view to read.
std::shared_ptr<const PeakCache> peaksFor(const AudioBuffer& audio) {
    auto peaks = std::make_shared<PeakCache>();
    if (audio.numSamples() <= 0 || audio.numChannels() <= 0) {
        return peaks;
    }
    peaks->build(audio.view(), PeakCache::recommendedBucketSize(audio.numSamples()));
    return peaks;
}

} // namespace

StemEngine::StemEngine(SnapshotExchange<PlaybackSnapshot>& exchange, Options options)
    : exchange_(exchange),
      options_(std::move(options)),
      exporter_(options_.exportRoot, options_.sessionLabel, options_.exportFormat,
                options_.encode) {
    // Startup-only, on whichever thread creates the plugin: remove sessions from earlier runs that
    // no DAW can still be pointing at.
    if (!options_.exportRoot.empty()) {
        StemExporter::cleanupStaleSessions(options_.exportRoot, options_.staleSessionAge);
    }
}

StemEngine::~StemEngine() {
    requestShutdown();
    releaseModel();
}

void StemEngine::setHostSampleRate(double sampleRate) {
    if (!(sampleRate > 0.0)) {
        return;
    }

    const auto previous = hostSampleRate_.exchange(sampleRate, std::memory_order_acq_rel);
    if (std::abs(previous - sampleRate) < 1e-6) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        renderPending_ = true;
    }
    queueCv_.notify_all();
}

void StemEngine::requestLoadFile(const std::filesystem::path& path) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shutdown_.load(std::memory_order_acquire)) {
            return;
        }
        // A new file invalidates every queued job, including a pending separation.
        queue_.clear();
        Job job;
        job.kind = Job::Kind::Load;
        job.path = path;
        queue_.push_front(std::move(job));
    }
    cancelCurrent_.store(true, std::memory_order_release);
    queueCv_.notify_all();
}

void StemEngine::requestSeparate(const std::string& modelId, SelectionRange selection) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shutdown_.load(std::memory_order_acquire)) {
            return;
        }
        // Only the newest separation is interesting. A queued one would be stale before it ran.
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const Job& job) {
                                        return job.kind == Job::Kind::Separate;
                                    }),
                     queue_.end());

        Job job;
        job.kind = Job::Kind::Separate;
        job.modelId = modelId.empty() ? options_.defaultModelId : modelId;
        job.selection = selection;
        queue_.push_back(std::move(job));
    }
    cancelCurrent_.store(true, std::memory_order_release);
    queueCv_.notify_all();
}

void StemEngine::requestWarmUp(const std::string& modelId) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shutdown_.load(std::memory_order_acquire)) {
            return;
        }
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const Job& job) {
                                        return job.kind == Job::Kind::WarmUp;
                                    }),
                     queue_.end());

        Job job;
        job.kind = Job::Kind::WarmUp;
        job.modelId = modelId.empty() ? options_.defaultModelId : modelId;
        queue_.push_back(std::move(job));
    }
    queueCv_.notify_all();
}

void StemEngine::requestShutdown() {
    shutdown_.store(true, std::memory_order_release);
    cancelCurrent_.store(true, std::memory_order_release);
    queueCv_.notify_all();
}

void StemEngine::requestCancel() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        // A queued separation that has not started yet is pointless once the user cancels.
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const Job& job) {
                                        return job.kind == Job::Kind::Separate;
                                    }),
                     queue_.end());
    }
    cancelCurrent_.store(true, std::memory_order_release);
    queueCv_.notify_all();
}

std::shared_ptr<const AudioBuffer> StemEngine::mixBuffer() const {
    std::lock_guard<std::mutex> lock(documentMutex_);
    return hasDocument_ ? document_.mix : nullptr;
}

std::vector<std::shared_ptr<const AudioBuffer>> StemEngine::stemBuffers() const {
    std::lock_guard<std::mutex> lock(documentMutex_);
    return document_.stems;
}

std::shared_ptr<const PeakCache> StemEngine::mixPeaks() const {
    std::lock_guard<std::mutex> lock(documentMutex_);
    return hasDocument_ ? document_.mixPeaks : nullptr;
}

std::vector<std::shared_ptr<const PeakCache>> StemEngine::stemPeaks() const {
    std::lock_guard<std::mutex> lock(documentMutex_);
    return document_.stemPeaks;
}

std::vector<std::filesystem::path> StemEngine::stemExports() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return stemExports_;
}

std::string StemEngine::activeBackend() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return activeBackend_;
}

std::string StemEngine::lastError() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return errorText_;
}

std::string StemEngine::loadedFile() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return loadedFile_;
}

std::string StemEngine::activeModel() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return activeModel_;
}

std::vector<std::string> StemEngine::stemNames() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return publishedStemNames_;
}

std::vector<std::filesystem::path> StemEngine::exportedFiles() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return exportedFiles_;
}

bool StemEngine::runOnce(int waitMilliseconds) {
    Job job;
    bool haveJob = false;

    {
        std::unique_lock<std::mutex> lock(queueMutex_);
        if (shutdown_.load(std::memory_order_acquire)) {
            return false;
        }

        if (queue_.empty() && !renderPending_) {
            queueCv_.wait_for(lock, std::chrono::milliseconds(std::max(0, waitMilliseconds)),
                              [this] {
                                  return shutdown_.load(std::memory_order_acquire) ||
                                         !queue_.empty() || renderPending_;
                              });
        }

        if (shutdown_.load(std::memory_order_acquire)) {
            return false;
        }

        if (!queue_.empty()) {
            job = std::move(queue_.front());
            queue_.pop_front();
            haveJob = true;
        }
    }

    if (haveJob) {
        execute(job);
    }

    // Prompt reclamation: retired snapshots are freed on every pass, including the idle wakeup, so a
    // buffer the audio thread swapped out lives at most one wakeup period longer than it must.
    exchange_.collect();

    handlePendingRender();

    return !shutdown_.load(std::memory_order_acquire);
}

void StemEngine::releaseModel() noexcept {
    separator_.reset();
    separatorModelId_.clear();
    separatorWarmed_ = false;
}

void StemEngine::fail(const std::string& message) {
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        errorText_ = message;
    }
    state_.store(State::Error, std::memory_order_release);
    progress_.store(0.0f, std::memory_order_relaxed);
    failed_.fetch_add(1, std::memory_order_relaxed);
}

std::int64_t StemEngine::freeMemoryBytes() const {
    if (!options_.availableMemoryBytes) {
        return querySystemMemory().availableBytes;
    }
    return options_.availableMemoryBytes();
}

bool StemEngine::ensureSeparator(const std::string& modelId, std::string& error) {
    if (separator_ != nullptr && separatorModelId_ == modelId) {
        return true;
    }

    separator_.reset();
    separatorModelId_.clear();
    separatorWarmed_ = false;

    if (!options_.createSeparator) {
        error = "no separator factory configured";
        return false;
    }

    auto created = options_.createSeparator(modelId, error);
    if (created == nullptr) {
        return false;
    }

    separator_ = std::move(created);
    separatorModelId_ = modelId;

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        activeBackend_ = separator_->backendName();
    }

    return true;
}

void StemEngine::execute(const Job& job) {
    cancelCurrent_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        errorText_.clear();
    }

    switch (job.kind) {
    case Job::Kind::Load:
        runLoad(job);
        break;
    case Job::Kind::WarmUp:
        runWarmUp(job);
        break;
    case Job::Kind::Separate:
        runSeparate(job);
        break;
    case Job::Kind::Reexport:
        runReexport(job);
        break;
    }
}

void StemEngine::runLoad(const Job& job) {
    setState(State::Loading);
    progress_.store(0.0f, std::memory_order_relaxed);

    if (!options_.decode) {
        fail("no audio decoder configured");
        return;
    }

    AudioBuffer audio;
    std::string error;
    if (!options_.decode(job.path, audio, error)) {
        fail("could not load " + job.path.filename().string() + ": " + error);
        return;
    }

    if (cancelCurrent_.load(std::memory_order_acquire) ||
        shutdown_.load(std::memory_order_acquire)) {
        setState(State::Idle);
        return;
    }

    if (audio.numSamples() <= 0 || audio.numChannels() <= 0) {
        fail("the file decodes to no audio");
        return;
    }

    // A decoded clip that cannot fit in the free RAM is an error, never a shorter clip.
    const auto mixBytes = audioBufferBytes(audio.numSamples(), audio.numChannels());
    if (!withinBudget(mixBytes, freeMemoryBytes(), options_.memoryHeadroomFraction)) {
        fail("this clip needs about " + formatBytes(mixBytes) + ", and " +
             formatBytes(freeMemoryBytes()) + " is free");
        return;
    }

    Document document;
    document.id = documentId_.load(std::memory_order_acquire) + 1;
    document.path = job.path;
    document.label = job.path.stem().string();
    document.sourceRate = audio.sampleRate();
    document.length = audio.numSamples();
    document.mix = std::make_shared<AudioBuffer>(std::move(audio));

    // Build the envelope here. An editor open then binds it without a scan of the samples.
    document.mixPeaks = peaksFor(*document.mix);

    const auto newId = document.id;
    const auto newSourceRate = document.sourceRate;
    const auto newLength = document.length;

    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        document_ = std::move(document);
        hasDocument_ = true;
    }

    documentId_.store(newId, std::memory_order_release);
    sourceRate_.store(newSourceRate, std::memory_order_release);
    sourceLength_.store(newLength, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        loadedFile_ = job.path.string();
        publishedStemNames_.clear();
        exportedFiles_.clear();
        stemExports_.clear();
        exportDirectory_.clear();
    }

    exporter_.setFormat(exportFormat());
    if (!exporter_.beginSession(job.path.stem().string(), error)) {
        std::lock_guard<std::mutex> lock(statusMutex_);
        errorText_ = error;
    } else {
        std::lock_guard<std::mutex> lock(statusMutex_);
        exportDirectory_ = exporter_.directory();
    }

    publishSnapshot();

    progress_.store(1.0f, std::memory_order_relaxed);
    setState(State::Idle);
    succeeded_.fetch_add(1, std::memory_order_relaxed);

    // Warm the model lazily: the GPU must not spin up just because a project was opened, but the
    // first real separation should not pay the ~6 s Vulkan cold start either.
    if (!options_.defaultModelId.empty()) {
        requestWarmUp(options_.defaultModelId);
    }
}

void StemEngine::runWarmUp(const Job& job) {
    const auto modelId = job.modelId.empty() ? options_.defaultModelId : job.modelId;
    if (modelId.empty()) {
        setState(State::Idle);
        return;
    }

    setState(State::WarmingUp);
    progress_.store(0.0f, std::memory_order_relaxed);

    std::string error;
    if (!ensureSeparator(modelId, error)) {
        fail(error);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        activeModel_ = modelId;
    }

    if (!separatorWarmed_) {
        const CancelCallback shouldCancel = [this] {
            return shutdown_.load(std::memory_order_acquire) ||
                   cancelCurrent_.load(std::memory_order_acquire);
        };
        if (!separator_->warmUp(error, shouldCancel)) {
            if (cancelCurrent_.load(std::memory_order_acquire) ||
                shutdown_.load(std::memory_order_acquire)) {
                setState(State::Idle);
                return;
            }
            fail(modelId + ": warm-up failed: " + error);
            return;
        }
        separatorWarmed_ = true;
    }

    progress_.store(1.0f, std::memory_order_relaxed);
    setState(State::Idle);
    succeeded_.fetch_add(1, std::memory_order_relaxed);
}

void StemEngine::runSeparate(const Job& job) {
    const auto modelId = job.modelId.empty() ? options_.defaultModelId : job.modelId;

    Document document;
    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        if (!hasDocument_ || document_.mix == nullptr) {
            document = {};
        } else {
            document = document_;
        }
    }

    if (document.mix == nullptr) {
        fail("load an audio file before separating");
        return;
    }

    if (job.selection.length() <= 0) {
        fail("select a region to separate");
        return;
    }

    setState(State::Separating);
    progress_.store(0.0f, std::memory_order_relaxed);

    std::string error;
    if (!ensureSeparator(modelId, error)) {
        fail(error);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        activeModel_ = modelId;
    }

    const CancelCallback shouldCancel = [this] {
        return shutdown_.load(std::memory_order_acquire) ||
               cancelCurrent_.load(std::memory_order_acquire);
    };

    if (!separatorWarmed_) {
        // The warm-up job normally runs first. This covers a model change between them.
        if (!separator_->warmUp(error, shouldCancel)) {
            if (cancelCurrent_.load(std::memory_order_acquire) ||
                shutdown_.load(std::memory_order_acquire)) {
                setState(State::Idle);
                return;
            }
            fail(modelId + ": warm-up failed: " + error);
            return;
        }
        separatorWarmed_ = true;
    }

    const auto* entry = findModel(modelId);
    const double padSeconds = entry != nullptr ? entry->contextPadSeconds : 1.0;

    const auto stemCount = static_cast<std::size_t>(separator_->stemCount());
    if (stemCount == 0) {
        fail(modelId + " reports no stems");
        return;
    }

    std::vector<std::string> names;
    for (std::size_t i = 0; i < stemCount; ++i) {
        const char* name = separator_->stemName(i);
        names.emplace_back(name != nullptr ? name : "stem " + std::to_string(i + 1));
    }

    std::vector<AudioBuffer> targets;
    if (document.stems.empty()) {
        // Peak use: the mix, one full-length buffer per stem, one export slice, and one resampled
        // copy of each buffer when the host rate differs from the file rate.
        const auto clipBytes = audioBufferBytes(document.length, document.mix->numChannels());
        const auto hostRate = hostSampleRate_.load(std::memory_order_acquire);
        const auto resamples = std::abs(hostRate - document.sourceRate) > 1e-6;
        const auto copies = 2 + static_cast<std::int64_t>(stemCount) +
                            (resamples ? 1 + static_cast<std::int64_t>(stemCount) : 0);
        const auto required = clipBytes * copies;

        if (!withinBudget(required, freeMemoryBytes(), options_.memoryHeadroomFraction)) {
            fail(std::to_string(stemCount) + " stems of this clip need about " +
                 formatBytes(required) + ", and " + formatBytes(freeMemoryBytes()) +
                 " is free");
            return;
        }

        for (std::size_t i = 0; i < stemCount; ++i) {
            targets.emplace_back(document.mix->numChannels(), document.length,
                                 document.sourceRate);
        }
    } else if (document.stems.size() != stemCount) {
        fail("this clip already has " + std::to_string(document.stems.size()) +
             " stems. " + modelId + " produces " + std::to_string(stemCount) +
             " (load the file again to switch models)");
        return;
    } else {
        targets.reserve(document.stems.size());
        for (const auto& stem : document.stems) {
            targets.push_back(copyOf(*stem));
        }
    }

    RegionalSeparator pipeline(*separator_, padSeconds, 0.02);

    const auto onProgress = [this](float fraction) {
        progress_.store(0.15f + 0.70f * fraction, std::memory_order_relaxed);
    };

    if (!pipeline.separateRegionStems(document.mix->view(), job.selection, FadeCurve::EqualPower,
                                      targets, onProgress, shouldCancel)) {
        if (cancelCurrent_.load(std::memory_order_acquire) ||
            shutdown_.load(std::memory_order_acquire)) {
            setState(State::Idle);
            return;
        }
        fail(pipeline.lastError().empty() ? "separation failed" : pipeline.lastError());
        return;
    }

    progress_.store(0.90f, std::memory_order_relaxed);

    // Export what was just produced so the drag handle only has to hand over paths. Unchecked stems
    // are skipped entirely rather than written and hidden, so "export selected" really means N files.
    const auto mask = exportMask_.load(std::memory_order_acquire);
    exporter_.resetExportList();
    std::string exportError;
    std::vector<std::filesystem::path> exports(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (((mask >> i) & 1u) == 0u) {
            continue;
        }
        if (!exporter_.exportSlice(targets[i].view(), job.selection, document.label, names[i],
                                   exports[i], exportError)) {
            break; // reported below. The stems themselves are still usable.
        }
    }
    lastExportRange_ = job.selection;
    exportsReady_ = true;

    std::vector<std::shared_ptr<const AudioBuffer>> stems;
    stems.reserve(targets.size());
    for (auto& target : targets) {
        stems.push_back(std::make_shared<AudioBuffer>(std::move(target)));
    }

    // Build one envelope per stem on this worker thread, before the document takes them.
    std::vector<std::shared_ptr<const PeakCache>> stemPeaks;
    stemPeaks.reserve(stems.size());
    for (const auto& stem : stems) {
        stemPeaks.push_back(peaksFor(*stem));
    }

    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        // A load that arrived while the model was running wins. This result belongs to a dead file.
        if (document_.id != document.id) {
            setState(State::Idle);
            return;
        }
        document_.stems = std::move(stems);
        document_.stemPeaks = std::move(stemPeaks);
        document_.stemNames = names;
    }

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        publishedStemNames_ = names;
        exportedFiles_ = exporter_.exportedFiles();
        stemExports_ = std::move(exports);
        if (!exportError.empty()) {
            errorText_ = "separated, but export failed: " + exportError;
        }
    }

    publishSnapshot();

    progress_.store(1.0f, std::memory_order_relaxed);
    setState(State::Idle);
    succeeded_.fetch_add(1, std::memory_order_relaxed);
}

void StemEngine::publishSnapshot() {
    std::shared_ptr<const AudioBuffer> mix;
    std::vector<std::shared_ptr<const AudioBuffer>> stems;
    std::vector<std::string> names;
    std::uint64_t id = 0;
    double sourceRate = 0.0;

    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        if (!hasDocument_ || document_.mix == nullptr) {
            return;
        }
        mix = document_.mix;
        stems = document_.stems;
        names = document_.stemNames;
        id = document_.id;
        sourceRate = document_.sourceRate;
    }

    const auto hostRate = hostSampleRate_.load(std::memory_order_acquire);
    const auto renderRate = hostRate > 0.0 ? hostRate : sourceRate;
    if (!(renderRate > 0.0)) {
        return;
    }

    auto snapshot = std::make_unique<PlaybackSnapshot>();
    snapshot->documentId = id;
    snapshot->sourceRate = sourceRate;
    snapshot->sampleRate = renderRate;
    snapshot->revision = nextRevision();
    snapshot->stemNames = names;

    const bool sameRate = std::abs(renderRate - sourceRate) < 1e-6;
    if (sameRate) {
        snapshot->mix = mix;
        snapshot->stems = stems;
    } else {
        auto rateMix = resampled(*mix, renderRate);
        if (rateMix == nullptr) {
            fail("could not resample the clip to the host rate");
            return;
        }
        snapshot->mix = std::move(rateMix);
        snapshot->stems.reserve(stems.size());
        for (const auto& stem : stems) {
            auto rateStem = resampled(*stem, renderRate);
            if (rateStem == nullptr) {
                fail("could not resample a stem to the host rate");
                return;
            }
            snapshot->stems.push_back(std::move(rateStem));
        }
    }

    snapshot->length = snapshot->mix != nullptr
                           ? snapshot->mix->numSamples()
                           : (snapshot->stems.empty() ? 0 : snapshot->stems.front()->numSamples());

    renderedRate_.store(renderRate, std::memory_order_release);
    publishedRevision_.store(snapshot->revision, std::memory_order_release);
    exchange_.publish(std::move(snapshot));
}

void StemEngine::handlePendingRender() {
    bool pending = false;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        pending = renderPending_;
        renderPending_ = false;
    }

    if (!pending) {
        return;
    }

    const auto hostRate = hostSampleRate_.load(std::memory_order_acquire);
    const auto rendered = renderedRate_.load(std::memory_order_acquire);
    if (std::abs(hostRate - rendered) < 1e-6) {
        return; // already rendered at this rate
    }

    publishSnapshot();
}

std::filesystem::path StemEngine::exportDirectory() const {
    std::lock_guard<std::mutex> lock(statusMutex_);
    return exportDirectory_;
}

void StemEngine::runReexport(const Job&) {
    Document document;
    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        document = document_;
    }

    if (document.stems.empty()) {
        return; // nothing separated yet: a format change just waits for the next separation
    }

    setState(State::Exporting);
    progress_.store(0.05f, std::memory_order_relaxed);

    exporter_.setFormat(exportFormat());

    if (exporter_.directory().empty()) {
        std::string error;
        if (!exporter_.beginSession(document.label, error)) {
            fail(error);
            return;
        }
    }

    auto range = lastExportRange_;
    if (range.length() <= 0) {
        range = SelectionRange{0, document.length};
    }

    const auto mask = exportMask_.load(std::memory_order_acquire);
    const auto stemCount = document.stems.size();

    exporter_.resetExportList();
    std::string exportError;
    std::vector<std::filesystem::path> exports(stemCount);
    for (std::size_t i = 0; i < stemCount; ++i) {
        if (((mask >> i) & 1u) == 0u) {
            continue;
        }

        const auto& name = i < document.stemNames.size() ? document.stemNames[i]
                                                         : "stem" + std::to_string(i + 1);
        if (!exporter_.exportSlice(document.stems[i]->view(), range, document.label, name,
                                   exports[i], exportError)) {
            break;
        }

        progress_.store(0.05f + 0.90f * static_cast<float>(i + 1) /
                                    static_cast<float>(stemCount),
                        std::memory_order_relaxed);
    }

    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        exportedFiles_ = exporter_.exportedFiles();
        stemExports_ = std::move(exports);
        if (!exportError.empty()) {
            errorText_ = "export failed: " + exportError;
        }
    }

    lastExportRange_ = range;
    exportsReady_ = true;

    progress_.store(1.0f, std::memory_order_relaxed);
    setState(State::Idle);
    succeeded_.fetch_add(1, std::memory_order_relaxed);
}

void StemEngine::setExportFormat(ExportFormat format) {
    const auto previous = exportFormat_.exchange(static_cast<int>(format),
                                                 std::memory_order_acq_rel);
    if (previous != static_cast<int>(format)) {
        requestReexport();
    }
}

void StemEngine::setExportMask(unsigned mask) {
    const auto previous = exportMask_.exchange(mask, std::memory_order_acq_rel);
    if (previous != mask) {
        requestReexport();
    }
}

void StemEngine::requestReexport() {
    bool hasStems = false;
    {
        std::lock_guard<std::mutex> lock(documentMutex_);
        hasStems = !document_.stems.empty();
    }

    if (!hasStems || shutdown_.load(std::memory_order_acquire)) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shutdown_.load(std::memory_order_acquire)) {
            return;
        }

        // Coalesce: ten format clicks while the worker is busy should cost one re-export.
        queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                    [](const Job& job) {
                                        return job.kind == Job::Kind::Reexport;
                                    }),
                     queue_.end());

        Job job;
        job.kind = Job::Kind::Reexport;
        queue_.push_back(std::move(job));
    }

    queueCv_.notify_all();
}

} // namespace get_stemmed
