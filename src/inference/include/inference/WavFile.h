#pragma once

#include <dsp_core/AudioBlock.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace stem_editor {

struct WavFormat {
    int sampleRate = 0;
    int numChannels = 0;
    std::int64_t numSamples = 0;
    int bitsPerSample = 0;
    bool floatingPoint = false;
};

// What the drag-out / stem export writes. 24-bit PCM is the DAW-friendly default (everything imports
// it, and it is a third smaller than float); 32-bit float is used where a test needs bit exactness.
enum class WavSampleFormat {
    Float32,
    Pcm24,
};

// Decodes any WAV dr_wav understands (PCM 8/16/24/32 and IEEE float) into planar float audio at the
// file's own sample rate. Never touches the file from the audio thread.
bool readWavFile(const std::filesystem::path& path, AudioBuffer& audio, WavFormat& format,
                 std::string& error);

// Writes 32-bit float WAV (what the plugin drags out and what the stems are compared in).
bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, std::string& error);

// Writes `audio` in the requested format; the two-argument overload above is Float32.
bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, WavSampleFormat format,
                  std::string& error);

} // namespace stem_editor
