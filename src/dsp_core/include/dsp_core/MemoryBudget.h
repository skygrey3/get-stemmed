#pragma once

#include <cstdint>
#include <string>

namespace stem_editor {

struct SystemMemory {
    std::int64_t totalBytes = 0;
    std::int64_t availableBytes = 0; // 0 = the platform cannot report it
};

// Physical memory as the operating system reports it. Call this off the audio thread.
[[nodiscard]] SystemMemory querySystemMemory() noexcept;

// The bytes that one planar float buffer of this shape holds. It saturates at the int64 maximum,
// so a nonsense frame count never wraps to a small number that passes a budget check.
[[nodiscard]] std::int64_t audioBufferBytes(std::int64_t frames, int channels) noexcept;

// The part of the free memory this tool may take. The rest stays free for the host DAW.
[[nodiscard]] std::int64_t usableBytes(std::int64_t availableBytes,
                                       double headroomFraction = 0.5) noexcept;

// True when `requiredBytes` fits in `usableBytes(availableBytes)`. An unknown figure (0) counts as
// a pass: the platform cannot judge, so the allocation attempt decides.
[[nodiscard]] bool withinBudget(std::int64_t requiredBytes, std::int64_t availableBytes,
                                double headroomFraction = 0.5) noexcept;

// "812 MB" or "1.7 GB". Whole megabytes below one gigabyte, one decimal above.
[[nodiscard]] std::string formatBytes(std::int64_t bytes);

} // namespace stem_editor
