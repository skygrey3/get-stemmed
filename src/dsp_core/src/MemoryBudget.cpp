#include <dsp_core/MemoryBudget.h>

#include <algorithm>
#include <cstdio>
#include <limits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX // the Windows headers define min and max macros that break std::numeric_limits
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace stem_editor {
namespace {

constexpr auto kMaxBytes = std::numeric_limits<std::int64_t>::max();

} // namespace

SystemMemory querySystemMemory() noexcept {
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);

    if (::GlobalMemoryStatusEx(&status) == 0) {
        return {};
    }

    return {static_cast<std::int64_t>(status.ullTotalPhys),
            static_cast<std::int64_t>(status.ullAvailPhys)};
#else
    // sysconf reports pages, so the figure is a close lower bound on every Unix.
    const auto pageSize = ::sysconf(_SC_PAGESIZE);
#if defined(_SC_AVPHYS_PAGES)
    const auto freePages = ::sysconf(_SC_AVPHYS_PAGES);
#else
    const auto freePages = -1;
#endif
    const auto totalPages = ::sysconf(_SC_PHYS_PAGES);

    if (pageSize <= 0 || freePages <= 0) {
        return {};
    }

    return {totalPages > 0 ? static_cast<std::int64_t>(totalPages) * pageSize : 0,
            static_cast<std::int64_t>(freePages) * pageSize};
#endif
}

std::int64_t audioBufferBytes(std::int64_t frames, int channels) noexcept {
    if (frames <= 0 || channels <= 0) {
        return 0;
    }

    const auto perFrame = static_cast<std::int64_t>(channels) * static_cast<std::int64_t>(sizeof(float));
    if (frames > kMaxBytes / perFrame) {
        return kMaxBytes;
    }
    return frames * perFrame;
}

std::int64_t usableBytes(std::int64_t availableBytes, double headroomFraction) noexcept {
    if (availableBytes <= 0) {
        return 0;
    }

    const auto fraction = std::clamp(headroomFraction, 0.05, 1.0);
    return static_cast<std::int64_t>(static_cast<double>(availableBytes) * fraction);
}

bool withinBudget(std::int64_t requiredBytes, std::int64_t availableBytes,
                  double headroomFraction) noexcept {
    if (availableBytes <= 0) {
        return true; // unknown: nothing to compare against
    }
    return requiredBytes <= usableBytes(availableBytes, headroomFraction);
}

std::string formatBytes(std::int64_t bytes) {
    if (bytes <= 0) {
        return "0 MB";
    }

    constexpr double megabyte = 1024.0 * 1024.0;
    const auto value = static_cast<double>(bytes);

    char text[32] = {};
    if (value >= 1024.0 * megabyte) {
        std::snprintf(text, sizeof(text), "%.1f GB", value / (1024.0 * megabyte));
    } else {
        std::snprintf(text, sizeof(text), "%.0f MB", value / megabyte);
    }
    return text;
}

} // namespace stem_editor
