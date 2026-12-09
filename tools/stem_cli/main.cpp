// stem_cli: headless regional stem separation, the exact path the plugin will drive.
//
//   stem_cli --model htdemucs --in song.wav --out stems
//   stem_cli --model htdemucs --in song.wav --start 30 --end 45 --out region --backend cpu
//
// Every run goes through RegionalSeparator, so the CLI exercises the same 1 s context padding and
// 20 ms crossfade splice the plugin uses, whether the selection is the whole file or a range.

#include <dsp_core/RegionSlicer.h>
#include <dsp_core/SampleChecks.h>
#include <inference/ModelCatalog.h>
#include <inference/StemSeparator.h>
#include <inference/StemsCppSeparator.h>
#include <inference/WavFile.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string modelId;
    std::filesystem::path inputPath;
    std::filesystem::path outputDir;
    double startSeconds = -1.0;
    double endSeconds = -1.0;
    std::string backend = "auto";
    std::string fade = "constant";
    double padSeconds = 1.0;
    int shifts = 0;
    float overlap = -1.0f;
    bool regionOnly = false;
    bool listModels = false;
    bool help = false;
};

void printUsage() {
    std::printf(
        "stem_cli - regional stem separation (stems.cpp / ggml)\n"
        "\n"
        "Usage:\n"
        "  stem_cli --model <id> --in <file.wav> --out <dir> [options]\n"
        "  stem_cli --list-models\n"
        "\n"
        "Options:\n"
        "  --start <sec>      selection start (default: 0)\n"
        "  --end <sec>        selection end (default: end of file)\n"
        "  --backend <auto|cpu|gpu>   default auto: best GPU, CPU fallback\n"
        "  --fade <constant|equal>    splice curve, default constant (correlated stems)\n"
        "  --pad <sec>        context padding around the selection, default 1.0\n"
        "  --shifts <n>       random time shifts averaged, default 0\n"
        "  --overlap <0-1>    segment overlap, default: the model's own\n"
        "  --region-only      write only the splice window, not full-length tracks\n"
        "  --list-models      print the pinned catalog and exit\n");
}

bool nextValue(int argc, char** argv, int& index, std::string& out) {
    if (index + 1 >= argc) {
        std::fprintf(stderr, "stem_cli: %s needs a value\n", argv[index]);
        return false;
    }
    out = argv[++index];
    return true;
}

bool parseOptions(int argc, char** argv, Options& options, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        std::string value;

        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--list-models") {
            options.listModels = true;
        } else if (argument == "--region-only") {
            options.regionOnly = true;
        } else if (argument == "--model") {
            if (!nextValue(argc, argv, i, options.modelId)) return false;
        } else if (argument == "--in") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.inputPath = value;
        } else if (argument == "--out") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.outputDir = value;
        } else if (argument == "--start") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.startSeconds = std::atof(value.c_str());
        } else if (argument == "--end") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.endSeconds = std::atof(value.c_str());
        } else if (argument == "--backend") {
            if (!nextValue(argc, argv, i, options.backend)) return false;
        } else if (argument == "--fade") {
            if (!nextValue(argc, argv, i, options.fade)) return false;
        } else if (argument == "--pad") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.padSeconds = std::atof(value.c_str());
        } else if (argument == "--shifts") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.shifts = std::atoi(value.c_str());
        } else if (argument == "--overlap") {
            if (!nextValue(argc, argv, i, value)) return false;
            options.overlap = static_cast<float>(std::atof(value.c_str()));
        } else {
            error = "unknown argument: " + argument;
            return false;
        }
    }

    if (options.backend != "auto" && options.backend != "cpu" && options.backend != "gpu") {
        error = "--backend must be auto, cpu or gpu";
        return false;
    }

    if (options.fade != "constant" && options.fade != "equal") {
        error = "--fade must be constant or equal";
        return false;
    }

    return true;
}

std::string describeBackend(const get_stemmed::StemsCppSeparator& separator) {
    return separator.isGpuBackend() ? separator.backendName() + " (GPU)"
                                    : separator.backendName() + " (CPU)";
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    std::string error;

    if (!parseOptions(argc, argv, options, error)) {
        std::fprintf(stderr, "stem_cli: %s\n\n", error.c_str());
        printUsage();
        return 2;
    }

    if (options.help) {
        printUsage();
        return 0;
    }

    if (options.listModels) {
        for (const auto& entry : get_stemmed::modelCatalog()) {
            std::string availability;
            std::string modelError;
            availability = get_stemmed::isModelAvailable(entry, modelError) ? "installed" : "missing";
            std::printf("%-24s %-40s %-9s %s\n", entry.id.c_str(), entry.fileName.c_str(),
                        availability.c_str(), entry.license.c_str());
        }
        return 0;
    }

    if (options.modelId.empty() || options.inputPath.empty() || options.outputDir.empty()) {
        std::fprintf(stderr, "stem_cli: --model, --in and --out are required\n\n");
        printUsage();
        return 2;
    }

    using namespace get_stemmed;
    using Clock = std::chrono::steady_clock;

    AudioBuffer audio;
    WavFormat format;
    if (!readWavFile(options.inputPath, audio, format, error)) {
        std::fprintf(stderr, "stem_cli: %s\n", error.c_str());
        return 1;
    }

    std::printf("input   : %s\n", options.inputPath.filename().string().c_str());
    std::printf("format  : %d Hz, %d ch, %lld frames, %d-bit %s\n", format.sampleRate,
                format.numChannels, static_cast<long long>(format.numSamples), format.bitsPerSample,
                format.floatingPoint ? "float" : "pcm");

    const auto totalSamples = audio.numSamples();
    const auto startSample = options.startSeconds > 0.0
                                 ? static_cast<std::int64_t>(options.startSeconds * format.sampleRate)
                                 : 0;
    const auto endSample = options.endSeconds > 0.0
                               ? static_cast<std::int64_t>(options.endSeconds * format.sampleRate)
                               : totalSamples;

    const SelectionRange selection{std::min(startSample, totalSamples),
                                   std::min(endSample, totalSamples)};
    if (selection.length() <= 0) {
        std::fprintf(stderr, "stem_cli: empty selection\n");
        return 1;
    }

    const auto device = options.backend == "cpu"    ? StemsDevice::Cpu
                        : options.backend == "gpu"  ? StemsDevice::Gpu
                                                    : StemsDevice::Auto;

    const auto loadStart = Clock::now();
    auto separator = openModel(options.modelId, device, error);
    if (separator == nullptr) {
        std::fprintf(stderr, "stem_cli: %s\n", error.c_str());
        return 1;
    }
    const auto loadMs =
        std::chrono::duration<double, std::milli>(Clock::now() - loadStart).count();

    std::printf("model   : %s (%s backend, %zu stems, loaded in %.0f ms)\n",
                separator->modelName().c_str(), describeBackend(*separator).c_str(),
                separator->stemCount(), loadMs);

    const auto curve = options.fade == "equal" ? FadeCurve::EqualPower : FadeCurve::ConstantGain;
    const auto plan = planRegion(totalSamples, selection, static_cast<double>(format.sampleRate),
                                 options.padSeconds, 0.02);
    if (!plan.isValid()) {
        std::fprintf(stderr, "stem_cli: could not plan the region\n");
        return 1;
    }

    std::printf("region  : select [%.3f..%.3f] s, pad [%.3f..%.3f] s, splice %.0f ms fades\n",
                static_cast<double>(plan.selection.start) / format.sampleRate,
                static_cast<double>(plan.selection.end) / format.sampleRate,
                static_cast<double>(plan.padded.start) / format.sampleRate,
                static_cast<double>(plan.padded.end) / format.sampleRate,
                static_cast<double>(plan.fadeIn) / format.sampleRate * 1000.0);

    std::vector<AudioBuffer> targets(separator->stemCount());
    for (auto& target : targets) {
        target.resize(format.numChannels, totalSamples, static_cast<double>(format.sampleRate));
    }

    RegionalSeparator pipeline(*separator, options.padSeconds, 0.02);

    const auto separationStart = Clock::now();
    const auto separated = pipeline.separateRegionStems(audio.view(), selection, curve, targets, {},
                                                        {});
    const auto separationSeconds =
        std::chrono::duration<double>(Clock::now() - separationStart).count();

    if (!separated) {
        std::fprintf(stderr, "stem_cli: %s\n", pipeline.lastError().c_str());
        return 1;
    }

    std::printf("padded  : %lld samples (%.2f s), separation %.3f s (%.2fx realtime)\n",
                static_cast<long long>(pipeline.lastPaddedSamples()),
                static_cast<double>(pipeline.lastPaddedSamples()) / format.sampleRate,
                separationSeconds,
                separationSeconds > 0.0
                    ? (static_cast<double>(pipeline.lastPaddedSamples()) / format.sampleRate) /
                          separationSeconds
                    : 0.0);

    std::error_code ec;
    std::filesystem::create_directories(options.outputDir, ec);

    const auto baseName = options.inputPath.stem().string();
    std::size_t written = 0;

    for (std::size_t index = 0; index < targets.size(); ++index) {
        const auto stemLabel = separator->stemName(index) != nullptr ? separator->stemName(index)
                                                                    : "stem";
        std::printf("stem %zu   : %-12s peak %.3f dBFS, rms %.1f dBFS, finite %s\n", index, stemLabel,
                    20.0 * std::log10(std::max(1e-9, static_cast<double>(peak(targets[index].view())))),
                    20.0 * std::log10(std::max(1e-9, rms(targets[index].view()))),
                    countNonFinite(targets[index].view()) == 0 ? "yes" : "NO");

        auto outputAudio = targets[index];
        if (options.regionOnly) {
            AudioBuffer cropped(outputAudio.numChannels(), plan.splice.length(),
                                outputAudio.sampleRate());
            for (int channel = 0; channel < outputAudio.numChannels(); ++channel) {
                std::copy_n(outputAudio.channelData(channel) + plan.splice.start,
                            static_cast<std::size_t>(plan.splice.length()),
                            cropped.channelData(channel));
            }
            outputAudio = std::move(cropped);
        }

        const auto outputPath =
            options.outputDir / (baseName + "_" + stemLabel + ".wav");
        if (!writeWavFile(outputPath, outputAudio.view(), error)) {
            std::fprintf(stderr, "stem_cli: %s\n", error.c_str());
            return 1;
        }
        std::printf("          -> %s\n", outputPath.string().c_str());
        ++written;
    }

    std::printf("done    : %zu file(s) in %s\n", written, options.outputDir.string().c_str());
    return 0;
}
