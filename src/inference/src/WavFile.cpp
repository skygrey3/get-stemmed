#include <inference/WavFile.h>

#include <algorithm>
#include <cstddef>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif

#define DR_WAV_IMPLEMENTATION
#include "../third_party/dr_wav.h"

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace stem_editor {
namespace {

constexpr std::size_t kBlockFrames = 65536;

bool initRead(drwav& wav, const std::filesystem::path& path) {
#if defined(_WIN32)
    return drwav_init_file_w(&wav, path.wstring().c_str(), nullptr) == DRWAV_TRUE;
#else
    return drwav_init_file(&wav, path.string().c_str(), nullptr) == DRWAV_TRUE;
#endif
}

} // namespace

bool readWavFile(const std::filesystem::path& path, AudioBuffer& audio, WavFormat& format,
                 std::string& error) {
    error.clear();
    audio = {};

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        error = "not found: " + path.string();
        return false;
    }

    drwav wav;
    if (!initRead(wav, path)) {
        error = "not a readable WAV file: " + path.string();
        return false;
    }

    const auto channels = static_cast<int>(wav.channels);
    const auto frames = static_cast<std::int64_t>(wav.totalPCMFrameCount);
    const auto rate = static_cast<double>(wav.sampleRate);

    if (channels <= 0 || frames <= 0 || rate <= 0.0) {
        drwav_uninit(&wav);
        error = "empty or malformed WAV file: " + path.string();
        return false;
    }

    format.sampleRate = static_cast<int>(wav.sampleRate);
    format.numChannels = channels;
    format.numSamples = frames;
    format.bitsPerSample = static_cast<int>(wav.bitsPerSample);
    format.floatingPoint = wav.translatedFormatTag == DR_WAVE_FORMAT_IEEE_FLOAT;

    audio.resize(channels, frames, rate);

    std::vector<float> interleaved(kBlockFrames * static_cast<std::size_t>(channels));
    std::int64_t written = 0;
    while (written < frames) {
        const auto remaining = static_cast<drwav_uint64>(frames - written);
        const auto requested = std::min<drwav_uint64>(remaining, kBlockFrames);
        const auto got = drwav_read_pcm_frames_f32(&wav, requested, interleaved.data());
        if (got == 0) {
            break;
        }

        for (drwav_uint64 frame = 0; frame < got; ++frame) {
            for (int channel = 0; channel < channels; ++channel) {
                audio.channelData(channel)[written + static_cast<std::int64_t>(frame)] =
                    interleaved[frame * static_cast<std::size_t>(channels) +
                                static_cast<std::size_t>(channel)];
            }
        }
        written += static_cast<std::int64_t>(got);
    }

    drwav_uninit(&wav);

    if (written != frames) {
        audio = {};
        error = "could not decode all frames of " + path.string();
        return false;
    }

    return true;
}

bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, std::string& error) {
    return writeWavFile(path, audio, WavSampleFormat::Float32, error);
}

bool writeWavFile(const std::filesystem::path& path, const AudioView& audio, WavSampleFormat format,
                  std::string& error) {
    error.clear();

    if (!audio.isValid() || audio.numSamples <= 0) {
        error = "nothing to write";
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    const bool useFloat = format == WavSampleFormat::Float32;

    drwav_data_format outputFormat{};
    outputFormat.container = drwav_container_riff;
    outputFormat.format = useFloat ? DR_WAVE_FORMAT_IEEE_FLOAT : DR_WAVE_FORMAT_PCM;
    outputFormat.channels = static_cast<drwav_uint32>(audio.numChannels);
    outputFormat.sampleRate = static_cast<drwav_uint32>(audio.sampleRate);
    outputFormat.bitsPerSample = useFloat ? 32 : 24;

    drwav wav;
#if defined(_WIN32)
    const auto opened = drwav_init_file_write_sequential_pcm_frames_w(
        &wav, path.wstring().c_str(), &outputFormat,
        static_cast<drwav_uint64>(audio.numSamples), nullptr);
#else
    const auto opened = drwav_init_file_write_sequential_pcm_frames(
        &wav, path.string().c_str(), &outputFormat,
        static_cast<drwav_uint64>(audio.numSamples), nullptr);
#endif
    if (opened != DRWAV_TRUE) {
        error = "could not open for writing: " + path.string();
        return false;
    }

    std::vector<float> interleaved(static_cast<std::size_t>(audio.numSamples) *
                                   static_cast<std::size_t>(audio.numChannels));
    for (std::int64_t frame = 0; frame < audio.numSamples; ++frame) {
        for (int channel = 0; channel < audio.numChannels; ++channel) {
            interleaved[static_cast<std::size_t>(frame) *
                            static_cast<std::size_t>(audio.numChannels) +
                        static_cast<std::size_t>(channel)] = audio.channels[channel][frame];
        }
    }

    const auto written = drwav_write_pcm_frames(&wav, static_cast<drwav_uint64>(audio.numSamples),
                                                interleaved.data());
    drwav_uninit(&wav);

    if (written != static_cast<drwav_uint64>(audio.numSamples)) {
        error = "short write to " + path.string();
        return false;
    }

    return true;
}

} // namespace stem_editor
