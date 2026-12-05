#include "RtAllocationProbe.h"

#include <atomic>
#include <cstdlib>
#include <new>

namespace rtprobe {
namespace {

thread_local int gRtDepth = 0;
std::atomic<std::uint64_t> gViolations{0};

void* allocate(std::size_t size) {
    if (gRtDepth > 0) {
        record();
    }
    void* memory = std::malloc(size != 0 ? size : 1);
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}

void release(void* pointer) noexcept {
    if (gRtDepth > 0 && pointer != nullptr) {
        record();
    }
    std::free(pointer);
}

} // namespace

void record() noexcept {
    gViolations.fetch_add(1, std::memory_order_relaxed);
}

Scope::Scope() noexcept { ++gRtDepth; }
Scope::~Scope() noexcept { --gRtDepth; }

std::uint64_t violations() noexcept { return gViolations.load(std::memory_order_relaxed); }
bool inRealTimeScope() noexcept { return gRtDepth > 0; }
void reset() noexcept { gViolations.store(0, std::memory_order_relaxed); }

} // namespace rtprobe

// ---------------------------------------------------------------------------------------------
// Global replacements. Every form has to be provided, or some translation unit links against the
// CRT's version and the probe silently misses that path.
// ---------------------------------------------------------------------------------------------
void* operator new(std::size_t size) { return rtprobe::allocate(size); }
void* operator new[](std::size_t size) { return rtprobe::allocate(size); }

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return rtprobe::allocate(size);
    } catch (...) {
        return nullptr;
    }
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return rtprobe::allocate(size);
    } catch (...) {
        return nullptr;
    }
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    if (rtprobe::inRealTimeScope()) {
        rtprobe::record();
    }
    void* memory = _aligned_malloc(size != 0 ? size : 1, static_cast<std::size_t>(alignment));
    if (memory == nullptr) {
        throw std::bad_alloc();
    }
    return memory;
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    return ::operator new(size, alignment);
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    try {
        return ::operator new(size, alignment);
    } catch (...) {
        return nullptr;
    }
}

void operator delete(void* pointer) noexcept { rtprobe::release(pointer); }
void operator delete[](void* pointer) noexcept { rtprobe::release(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { rtprobe::release(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { rtprobe::release(pointer); }
void operator delete(void* pointer, const std::nothrow_t&) noexcept { rtprobe::release(pointer); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { rtprobe::release(pointer); }
void operator delete(void* pointer, std::align_val_t) noexcept {
    if (rtprobe::inRealTimeScope() && pointer != nullptr) {
        rtprobe::record();
    }
    _aligned_free(pointer);
}
void operator delete[](void* pointer, std::align_val_t alignment) noexcept {
    ::operator delete(pointer, alignment);
}
void operator delete(void* pointer, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(pointer, alignment);
}
void operator delete[](void* pointer, std::size_t, std::align_val_t alignment) noexcept {
    ::operator delete(pointer, alignment);
}
