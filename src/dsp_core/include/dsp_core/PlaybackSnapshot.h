#pragma once

#include <dsp_core/AudioBlock.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace get_stemmed {

// One immutable version of what the transport may play. The audio thread resolves channel pointers
// from these buffers once per block. It never copies them and never frees them. The owning
// SnapshotExchange destroys the object on the worker thread.
struct PlaybackSnapshot {
    std::shared_ptr<const AudioBuffer> mix;                             // the loaded clip
    std::vector<std::shared_ptr<const AudioBuffer>> stems;              // empty until separated
    std::vector<std::string> stemNames;                                 // stem order of `stems`

    double sampleRate = 0.0;   // rate of the buffers above (the host's rate)
    double sourceRate = 0.0;   // rate of the file the buffers came from
    std::int64_t length = 0;   // frames at `sampleRate`
    std::uint64_t documentId = 0; // increments when a different file is loaded
    std::uint64_t revision = 0;   // increments on every publish of the same document

    [[nodiscard]] bool hasStems() const noexcept { return !stems.empty(); }

    [[nodiscard]] bool isPlayable() const noexcept {
        return length > 0 && sampleRate > 0.0 && (mix != nullptr || !stems.empty());
    }
};

} // namespace get_stemmed
