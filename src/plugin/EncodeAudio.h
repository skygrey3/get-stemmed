#pragma once

#include <dsp_core/AudioBlock.h>
#include <inference/StemExporter.h>
#include <inference/WavFile.h>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>

namespace stem_editor::plugin {

// Writes one stem view in the chosen format. WAV uses the dr_wav writer, which the round-trip tests
// cover. FLAC and Ogg go to JUCE, so inference/ never has to link JUCE.
//
// Call it on the worker thread only. It allocates and touches the disk, so processBlock must never
// call it.
inline bool encodeAudioFile(const std::filesystem::path& path, const AudioView& audio,
                            ExportFormat format, std::string& error) {
    error.clear();

    if (isWavExportFormat(format)) {
        return writeWavFile(path, audio, wavSampleFormatFor(format), error);
    }

    std::unique_ptr<juce::AudioFormat> encoder;
    int bitsPerSample = 24;
    int quality = 0;

    switch (format) {
    case ExportFormat::Flac24:
        encoder = std::make_unique<juce::FlacAudioFormat>();
        bitsPerSample = 24;
        break;
    case ExportFormat::Flac16:
        encoder = std::make_unique<juce::FlacAudioFormat>();
        bitsPerSample = 16;
        break;
    case ExportFormat::OggVorbis:
        encoder = std::make_unique<juce::OggVorbisAudioFormat>();
        bitsPerSample = 16;
        quality = 6;
        break;
    default:
        error = "unsupported export format";
        return false;
    }

    if (audio.numSamples <= 0 || audio.numChannels <= 0) {
        error = "nothing to write";
        return false;
    }

    const juce::File file(juce::String(path.wstring().c_str()));
    file.deleteFile();

    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr) {
        error = "could not open " + path.string() + " for writing";
        return false;
    }

    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(audio.sampleRate)
                             .withNumChannels(audio.numChannels)
                             .withBitsPerSample(bitsPerSample)
                             .withQualityOptionIndex(quality);

    // On success the writer takes the stream and sets this pointer to null.
    auto writer = encoder->createWriterFor(stream, options);
    if (writer == nullptr) {
        error = std::string("no writer is available for ") + exportFormatLabel(format);
        return false;
    }

    juce::AudioBuffer<float> planar(audio.numChannels, static_cast<int>(audio.numSamples));
    for (int channel = 0; channel < audio.numChannels; ++channel) {
        std::copy_n(audio.channels[channel], static_cast<std::size_t>(audio.numSamples),
                    planar.getWritePointer(channel));
    }

    if (!writer->writeFromAudioSampleBuffer(planar, 0, static_cast<int>(audio.numSamples))) {
        error = "could not write " + path.string();
        return false;
    }

    return true;
}

} // namespace stem_editor::plugin
