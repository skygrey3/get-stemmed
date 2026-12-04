#pragma once

#include <juce_core/juce_core.h>

#include <inference/StemEngine.h>

// Thin juce::Thread shell around the JUCE-free engine: the engine owns the queue, the model and the
// cancellation flags, so the same code is exercised by the headless tests.
class StemWorkerThread final : public juce::Thread {
public:
    explicit StemWorkerThread(stem_editor::StemEngine& engine) noexcept;
    ~StemWorkerThread() override;

    void run() override;

private:
    stem_editor::StemEngine& engine_;
};
