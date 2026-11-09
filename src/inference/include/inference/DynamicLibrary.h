#pragma once

#include <filesystem>
#include <string>

namespace stem_editor {

// RAII wrapper around a runtime-loaded shared library.
//
// On Windows the library is opened with
//     LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
// so its sibling ggml backends resolve from the library's own folder while nothing is taken from the
// host's PATH or, worse, from another plugin's already-loaded DLL of the same name. The runtime
// therefore never has to sit beside StemEditor.vst3.
class DynamicLibrary {
public:
    DynamicLibrary() = default;
    ~DynamicLibrary();

    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;

    DynamicLibrary(DynamicLibrary&& other) noexcept;
    DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;

    // Opens (or re-opens) `path`. On failure returns false and fills `error` with the OS message.
    bool open(const std::filesystem::path& path, std::string& error);
    void close() noexcept;

    [[nodiscard]] bool isOpen() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    // Resolves an exported symbol, or nullptr. Cast the result to the exact function-pointer type.
    [[nodiscard]] void* symbol(const char* name) const noexcept;

private:
    void* handle_ = nullptr;
    std::filesystem::path path_;
};

} // namespace stem_editor
