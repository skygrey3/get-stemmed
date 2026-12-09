#include <inference/StemExporter.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace get_stemmed {
namespace {

constexpr const char* kSessionPrefix = "session-";
constexpr const char* kKeepMarker = ".keep";

std::string timestampNow() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &time);
#else
    localtime_r(&time, &tm);
#endif
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &tm);
    return buffer;
}

unsigned long processId() {
#if defined(_WIN32)
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

std::string makeSessionName(const std::string& label) {
    static std::atomic<unsigned> counter{0};
    const auto instance = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    return std::string(kSessionPrefix) + timestampNow() + "-" + label + "-" +
           std::to_string(processId()) + "-" + std::to_string(instance);
}

// Parses "yyyymmdd-hhmmss" from a session name. False when the directory is not ours.
bool sessionTimestamp(const std::string& name, std::time_t& out) {
    if (name.rfind(kSessionPrefix, 0) != 0 || name.size() < 24) {
        return false;
    }
    const auto stamp = name.substr(8, 16); // yyyymmdd-hhmmss
    std::tm tm{};
    std::istringstream stream(stamp);
    stream >> std::get_time(&tm, "%Y%m%d-%H%M%S");
    if (stream.fail()) {
        return false;
    }
    tm.tm_isdst = -1;
    out = std::mktime(&tm);
    return out != static_cast<std::time_t>(-1);
}

std::string rangeSuffix(std::int64_t start, std::int64_t end, double sampleRate,
                        std::int64_t numSamples) {
    const auto rate = sampleRate > 0.0 ? sampleRate : 1.0;
    const auto toMs = [rate](std::int64_t samples) {
        return static_cast<std::int64_t>(
            std::llround(static_cast<double>(samples) * 1000.0 / rate));
    };
    return std::to_string(toMs(std::max<std::int64_t>(0, start))) + "-" +
           std::to_string(toMs(std::min<std::int64_t>(numSamples, end))) + "ms";
}

} // namespace

StemExporter::StemExporter(std::filesystem::path rootDirectory, std::string label,
                           ExportFormat format, EncodeFn encoder)
    : root_(std::move(rootDirectory)),
      label_(std::move(label)),
      format_(format),
      encoder_(std::move(encoder)) {}

const char* exportFormatExtension(ExportFormat format) noexcept {
    switch (format) {
    case ExportFormat::Wav24:
    case ExportFormat::Wav32Float:
    case ExportFormat::Wav16:
        return ".wav";
    case ExportFormat::Flac24:
    case ExportFormat::Flac16:
        return ".flac";
    case ExportFormat::OggVorbis:
        return ".ogg";
    }
    return ".wav";
}

const char* exportFormatLabel(ExportFormat format) noexcept {
    switch (format) {
    case ExportFormat::Wav24:
        return "WAV 24-bit PCM";
    case ExportFormat::Wav32Float:
        return "WAV 32-bit Float";
    case ExportFormat::Wav16:
        return "WAV 16-bit PCM";
    case ExportFormat::Flac24:
        return "FLAC 24-bit";
    case ExportFormat::Flac16:
        return "FLAC 16-bit";
    case ExportFormat::OggVorbis:
        return "OGG Vorbis";
    }
    return "WAV 24-bit PCM";
}

bool isWavExportFormat(ExportFormat format) noexcept {
    return format == ExportFormat::Wav24 || format == ExportFormat::Wav32Float ||
           format == ExportFormat::Wav16;
}

WavSampleFormat wavSampleFormatFor(ExportFormat format) noexcept {
    switch (format) {
    case ExportFormat::Wav32Float:
        return WavSampleFormat::Float32;
    case ExportFormat::Wav16:
        return WavSampleFormat::Pcm16;
    case ExportFormat::Wav24:
    case ExportFormat::Flac24:
    case ExportFormat::Flac16:
    case ExportFormat::OggVorbis:
    default:
        return WavSampleFormat::Pcm24;
    }
}

bool StemExporter::isInsideSessionDirectory(const std::filesystem::path& file,
                                           const std::filesystem::path& sessionDirectory) {
    if (file.empty() || sessionDirectory.empty()) {
        return false;
    }

    std::error_code error;
    const auto candidate = std::filesystem::weakly_canonical(file, error);
    if (error) {
        return false;
    }

    const auto session = std::filesystem::weakly_canonical(sessionDirectory, error);
    if (error) {
        return false;
    }

    auto sessionPart = session.begin();
    for (auto candidatePart = candidate.begin(); candidatePart != candidate.end();
         ++candidatePart, ++sessionPart) {
        if (sessionPart == session.end()) {
            return true; // the file sits deeper than the session folder
        }
        if (*candidatePart != *sessionPart) {
            return false;
        }
    }

    return sessionPart == session.end(); // the folder itself, not a parent of it
}

std::string StemExporter::sanitizeLabel(const std::string& label) {
    std::string out;
    out.reserve(std::min<std::size_t>(label.size(), 64));

    bool lastWasUnderscore = false;
    for (const char c : label) {
        const auto uc = static_cast<unsigned char>(c);
        const bool keep = std::isalnum(uc) != 0 || c == '-' || c == '.' || c == '_';
        char replacement = keep ? c : '_';
        if (replacement == '_') {
            if (lastWasUnderscore || out.empty()) {
                continue;
            }
            lastWasUnderscore = true;
        } else {
            lastWasUnderscore = false;
        }
        out.push_back(replacement);
        if (out.size() >= 64) {
            break;
        }
    }

    while (!out.empty() && (out.back() == '_' || out.back() == '.')) {
        out.pop_back();
    }
    return out.empty() ? "stem" : out;
}

std::size_t StemExporter::cleanupStaleSessions(const std::filesystem::path& rootDirectory,
                                               std::chrono::hours maxAge) {
    std::error_code ec;
    if (!std::filesystem::exists(rootDirectory, ec)) {
        return 0;
    }

    const auto now = std::chrono::system_clock::now();
    const auto limit = now - maxAge;
    std::size_t removed = 0;

    for (const auto& entry : std::filesystem::directory_iterator(rootDirectory, ec)) {
        if (ec || !entry.is_directory(ec)) {
            continue;
        }

        const auto name = entry.path().filename().string();
        std::time_t stamp = 0;
        if (!sessionTimestamp(name, stamp)) {
            continue;
        }

        if (std::filesystem::exists(entry.path() / kKeepMarker, ec)) {
            continue;
        }

        const auto created = std::chrono::system_clock::from_time_t(stamp);
        if (created > limit) {
            continue;
        }

        std::error_code removeError;
        std::filesystem::remove_all(entry.path(), removeError);
        if (!removeError) {
            ++removed;
        }
    }

    return removed;
}

bool StemExporter::beginSession(const std::string& clipLabel, std::string& error) {
    error.clear();
    closeSession();

    if (root_.empty()) {
        error = "no export directory configured";
        return false;
    }

    const auto clip = sanitizeLabel(clipLabel);
    session_ = root_ / makeSessionName(clip);

    std::error_code ec;
    std::filesystem::create_directories(session_, ec);
    if (ec) {
        error = "could not create " + session_.string() + ": " + ec.message();
        session_.clear();
        return false;
    }

    return true;
}

void StemExporter::closeSession() noexcept {
    session_.clear();
    exported_.clear();
}

bool StemExporter::markSessionKeep(const std::filesystem::path& file) {
    const auto parent = file.parent_path();
    if (parent.empty() || parent.filename().string().rfind(kSessionPrefix, 0) != 0) {
        return false;
    }

    std::error_code ec;
    std::ofstream stream(parent / kKeepMarker, std::ios::app);
    return stream.good();
}

bool StemExporter::exportSlice(const AudioView& source, SelectionRange range,
                               const std::string& clipLabel, const std::string& stemLabel,
                               std::filesystem::path& written, std::string& error) {
    error.clear();
    written.clear();

    if (session_.empty()) {
        // A separation can finish before beginSession() (a document restored from state, a test):
        // create the session lazily rather than dropping the export.
        if (!beginSession(clipLabel, error)) {
            return false;
        }
    }

    if (!source.isValid() || range.length() <= 0) {
        error = "nothing to export";
        return false;
    }

    const auto start = std::max<std::int64_t>(0, range.start);
    const auto end = std::min<std::int64_t>(source.numSamples, range.end);
    if (end <= start) {
        error = "export range is outside the audio";
        return false;
    }

    AudioBuffer slice(source.numChannels, end - start, source.sampleRate);
    for (int c = 0; c < source.numChannels; ++c) {
        std::copy_n(source.channels[c] + start, static_cast<std::size_t>(end - start),
                    slice.channelData(c));
    }

    const auto clip = sanitizeLabel(clipLabel);
    const auto stem = sanitizeLabel(stemLabel);
    const auto name = clip + "_" + stem + "_" +
                      rangeSuffix(start, end, source.sampleRate, source.numSamples) +
                      exportFormatExtension(format_);

    auto path = session_ / name;

    bool ok = false;
    if (encoder_) {
        ok = encoder_(path, slice.view(), format_, error);
    } else if (isWavExportFormat(format_)) {
        ok = writeWavFile(path, slice.view(), wavSampleFormatFor(format_), error);
    } else {
        error = std::string("no encoder is configured for ") + exportFormatLabel(format_);
        return false;
    }

    if (!ok) {
        if (error.empty()) {
            error = "could not write " + path.string();
        }
        return false;
    }

    written = path;
    exported_.push_back(path);
    return true;
}

} // namespace get_stemmed
