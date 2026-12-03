#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/RegionSlicer.h>
#include <inference/WavFile.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace stem_editor {

// Worker-thread export of separated stems into the plugin-owned temp directory, so Milestone 4 only
// has to hand the resulting paths to a JUCE drag handle.
//
// Layout:  <root>/session-<yyyymmdd-hhmmss>-<label>-<pid>-<n>/<clip>_<stem>_<startMs>-<endMs>.wav
//
// Cleanup never touches a session it does not own: only sessions whose timestamp is older than
// `maxAge` are removed, because a DAW project may keep pointing at a file that was dragged out days
// ago. A directory containing a `.keep` marker is never removed.
class StemExporter {
public:
    StemExporter(std::filesystem::path rootDirectory, std::string label,
                 WavSampleFormat format = WavSampleFormat::Pcm24);

    // Removes stale session directories. Returns how many were deleted.
    static std::size_t cleanupStaleSessions(const std::filesystem::path& rootDirectory,
                                            std::chrono::hours maxAge);

    [[nodiscard]] const std::filesystem::path& directory() const noexcept { return session_; }
    [[nodiscard]] const std::vector<std::filesystem::path>& exportedFiles() const noexcept {
        return exported_;
    }

    // Creates a fresh session directory for a newly loaded clip and forgets the previous one's list.
    bool beginSession(const std::string& clipLabel, std::string& error);
    void closeSession() noexcept;

    // Writes `range` of `source` as one WAV. Allocates and touches the disk: worker thread only.
    bool exportSlice(const AudioView& source, SelectionRange range, const std::string& clipLabel,
                     const std::string& stemLabel, std::filesystem::path& written,
                     std::string& error);

    [[nodiscard]] static std::string sanitizeLabel(const std::string& label);

private:
    std::filesystem::path root_;
    std::string label_;
    WavSampleFormat format_;
    std::filesystem::path session_;
    std::vector<std::filesystem::path> exported_;
};

} // namespace stem_editor
