#include "StemWorkerThread.h"

StemWorkerThread::StemWorkerThread(stem_editor::StemEngine& engine) noexcept
    : juce::Thread("StemEditor worker"), engine_(engine) {}

StemWorkerThread::~StemWorkerThread() {
    // The owner calls stopThread() first; this is only a belt-and-braces wait, never a kill.
    stopThread(-1);
}

void StemWorkerThread::run() {
    while (!threadShouldExit()) {
        // runOnce collects retired snapshots on every pass, including idle wakeups, so a buffer the
        // audio thread swapped out is freed promptly.
        if (!engine_.runOnce(100)) {
            break;
        }
    }

    // The ggml context is released on the thread that created it.
    engine_.releaseModel();
}
