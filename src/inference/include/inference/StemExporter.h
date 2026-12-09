#pragma once

#include <dsp_core/AudioBlock.h>
#include <dsp_core/RegionSlicer.h>
#include <inference/WavFile.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace get_stemmed {

// What a stem is written as. dr_wav writes WAV in this module. FLAC and Ogg need an encoder, and the
// plugin injects one (JUCE). That keeps this module free of JUCE.
enum class ExportFormat {
    Wav24,
    Wav32Float,
    Wav16,
    Flac24,
    Flac16,
    OggVorbis,
};

[[nodiscard]] const char* exportFormatExtension(ExportFormat format) noexcept; // ".wav", ".flac", ".ogg"
[[nodiscard]] const char* exportFormatLabel(ExportFormat format) noexcept;
[[nodiscard]] bool isWavExportFormat(ExportFormat format) noexcept;
[[nodiscard]] WavSampleFormat wavSampleFormatFor(ExportFormat format) noexcept;

// Writes one audio view to `path` in `format`. The plugin supplies this function and uses
// WavAudioFormat, FlacAudioFormat and OggVorbisAudioFormat. When the function is empty and the format
// is WAV, the exporter falls back to its own writer.
using EncodeFn = std::function<bool(const std::filesystem::path& path, const AudioView& audio,
                                    ExportFormat format, std::string& error)>;

// Worker-thread export of separated stems into the plugin-owned temp directory, so the editor only
// has to hand the resulting paths to a drag handle or a save dialog.
//
// Layout:  <root>/session-<yyyymmdd-hhmmss>-<label>-<pid>-<n>/<clip>_<stem>_<startMs>-<endMs>.<ext>
//
// Cleanup never touches a session it does not own: only sessions whose timestamp is older than
// `maxAge` are removed, because a DAW project may keep pointing at a file that was dragged out days
// ago. A directory containing a `.keep` marker is never removed.
class StemExporter {
public:
    StemExporter(std::filesystem::path rootDirectory, std::string label,
                 ExportFormat format = ExportFormat::Wav24, EncodeFn encoder = {});

    // Removes stale session directories. Returns how many were deleted.
    static std::size_t cleanupStaleSessions(const std::filesystem::path& rootDirectory,
                                            std::chrono::hours maxAge);

    [[nodiscard]] const std::filesystem::path& directory() const noexcept { return session_; }
    [[nodiscard]] const std::vector<std::filesystem::path>& exportedFiles() const noexcept {
        return exported_;
    }
    [[nodiscard]] ExportFormat format() const noexcept { return format_; }
    void setFormat(ExportFormat format) noexcept { format_ = format; }

    // Starts a new export pass: the list describes what the current format/mask wrote, not every file
    // this session has ever produced (switching formats rewrites the same names).
    void resetExportList() noexcept { exported_.clear(); }

    // Creates a fresh session directory for a newly loaded clip and forgets the previous one's list.
    bool beginSession(const std::string& clipLabel, std::string& error);
    void closeSession() noexcept;

    // Protects a session from age-based cleanup after a drag of one of its files into a DAW. The DAW
    // project keeps that path, so the file must survive the 7 day sweep.
    static bool markSessionKeep(const std::filesystem::path& file);

    // Writes `range` of `source` as one file. Allocates and touches the disk: worker thread only.
    bool exportSlice(const AudioView& source, SelectionRange range, const std::string& clipLabel,
                     const std::string& stemLabel, std::filesystem::path& written,
                     std::string& error);

    [[nodiscard]] static std::string sanitizeLabel(const std::string& label);

    // True when `file` sits inside `sessionDirectory`. The editor uses this to refuse a drop of the
    // plugin's own stem files, which would otherwise reload the song it just separated.
    [[nodiscard]] static bool isInsideSessionDirectory(const std::filesystem::path& file,
                                                       const std::filesystem::path& sessionDirectory);

private:
    std::filesystem::path root_;
    std::string label_;
    ExportFormat format_;
    EncodeFn encoder_;
    std::filesystem::path session_;
    std::vector<std::filesystem::path> exported_;
};

} // namespace get_stemmed
