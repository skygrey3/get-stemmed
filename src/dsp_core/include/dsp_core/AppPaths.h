#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>

namespace stem_editor {

// Resolves a runtime environment variable first, then falls back to the CMake-configured
// default. Both the headless inference module and the JUCE plugin use this so model weights and
// dragged-out WAVs never end up on the Windows partition (C:\Users\...\AppData).
inline std::filesystem::path resolveEnvOrDefault(const char* envVar, const char* fallbackPath) {
#if defined(_WIN32)
    char* raw = nullptr;
    size_t len = 0;
    std::string value;
    if (_dupenv_s(&raw, &len, envVar) == 0 && raw != nullptr) {
        value.assign(raw);
        std::free(raw);
    }
    if (!value.empty()) {
        return std::filesystem::path(value);
    }
#else
    if (const char* raw = std::getenv(envVar); raw != nullptr && *raw != '\0') {
        return std::filesystem::path(raw);
    }
#endif
    return std::filesystem::path(fallbackPath);
}

inline std::filesystem::path getModelDirectory() {
    auto dir = resolveEnvOrDefault("STEM_EDITOR_MODEL_DIR", STEM_EDITOR_DEFAULT_MODEL_DIR);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

inline std::filesystem::path getTempExportDirectory() {
    auto dir = resolveEnvOrDefault("STEM_EDITOR_TEMP_DIR", STEM_EDITOR_DEFAULT_TEMP_DIR);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

} // namespace stem_editor
