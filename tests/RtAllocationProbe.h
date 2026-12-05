#pragma once

#include <cstdint>

// Counts heap traffic from a scope marked "real-time" by overriding the global operator new/delete
// in the test binary. Only the test executable links this, so the production binaries are untouched.
namespace rtprobe {

struct Scope {
    Scope() noexcept;
    ~Scope() noexcept;

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// Allocations (and deallocations) attempted on a thread inside a Scope.
[[nodiscard]] std::uint64_t violations() noexcept;
[[nodiscard]] bool inRealTimeScope() noexcept;
void reset() noexcept;

// Called by the replacements; public so the counters can be inspected from a test.
void record() noexcept;

} // namespace rtprobe
