#pragma once

#include <dsp_core/AudioBlock.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace get_stemmed {

struct WavFormat {
    int sampleRate = 0;
    int numChannels = 0;
    std::int64_t numSamples = 0;
    int bitsPerSample = 0;
    bool floatingPoint = false;
};

// The formats a stem export can use. 24-bit PCM is the DAW-friendly default. Every DAW imports it,
// and it is a third smaller than float. A test that needs bit exactness uses 32-bit float.
enum class WavSampleFormat {
    Float32,
    Pcm24,
    Pcm16,
};

// Decodes any WAV dr_wav understands (PCM 8/16/24/32 and IEEE float) into planar float audio at the
// file's own sample rate. Never touches the file from the audio thread.
bool readWavFile(const std::filesystem::path& path, AudioBuffer& audio, WavFormat& format,
                 std::string& error);

// Writes a 32-bit float WAV. The two-argument form below is the same format.
bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, std::string& error);

// Writes `audio` in the requested format. The two-argument overload above is Float32.
bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, WavSampleFormat format,
                  std::string& error);

} // namespace get_stemmed
