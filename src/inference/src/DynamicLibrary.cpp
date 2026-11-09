#include <inference/DynamicLibrary.h>

#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace stem_editor {

DynamicLibrary::~DynamicLibrary() {
    close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept
    : handle_(other.handle_), path_(std::move(other.path_)) {
    other.handle_ = nullptr;
    other.path_.clear();
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = other.handle_;
        path_ = std::move(other.path_);
        other.handle_ = nullptr;
        other.path_.clear();
    }
    return *this;
}

bool DynamicLibrary::open(const std::filesystem::path& path, std::string& error) {
    close();
    error.clear();

    if (path.empty()) {
        error = "empty library path";
        return false;
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        error = "not found: " + path.string();
        return false;
    }

#if defined(_WIN32)
    HMODULE module = ::LoadLibraryExW(path.wstring().c_str(), nullptr,
                                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                          LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (module == nullptr) {
        error = "could not load " + path.filename().string() + " (Windows error " +
                std::to_string(static_cast<long long>(::GetLastError())) + ")";
        return false;
    }
    handle_ = module;
#else
    void* module = ::dlopen(path.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (module == nullptr) {
        const char* reason = ::dlerror();
        error = "could not load " + path.filename().string() +
                (reason != nullptr ? std::string(": ") + reason : std::string());
        return false;
    }
    handle_ = module;
#endif

    path_ = path;
    return true;
}

void DynamicLibrary::close() noexcept {
    if (handle_ == nullptr) {
        return;
    }

#if defined(_WIN32)
    ::FreeLibrary(static_cast<HMODULE>(handle_));
#else
    ::dlclose(handle_);
#endif

    handle_ = nullptr;
    path_.clear();
}

void* DynamicLibrary::symbol(const char* name) const noexcept {
    if (handle_ == nullptr || name == nullptr) {
        return nullptr;
    }

#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    return ::dlsym(handle_, name);
#endif
}

} // namespace stem_editor
