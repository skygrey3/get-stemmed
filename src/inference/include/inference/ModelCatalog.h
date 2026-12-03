#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace stem_editor {

// One pinned model. The list itself is generated from cmake/StemModels.cmake, so the downloader and
// the runtime can never disagree about a file name or a hash.
struct ModelEntry {
    std::string id;         // "htdemucs"
    std::string fileName;   // "htdemucs-42M-v1.0-F16.gguf"
    std::string sha256;     // lowercase hex, from the upstream SHA256SUMS
    std::string url;
    std::string stemList;   // "drums,bass,other,vocals"
    std::string license;    // "MIT"
    std::string repo;       // "thepatch/htdemucs-GGUF"
    double contextPadSeconds = 1.0; // minimum audio kept around a regional selection

    [[nodiscard]] std::vector<std::string> stemNames() const;
};

[[nodiscard]] const std::vector<ModelEntry>& modelCatalog();
[[nodiscard]] const ModelEntry* findModel(std::string_view id);

// <workspace>/models/<file name>, honouring STEM_EDITOR_MODEL_DIR through getModelDirectory().
[[nodiscard]] std::filesystem::path modelPath(const ModelEntry& entry);

// Lowercase hex SHA-256 of a file, or an empty string when it cannot be read.
[[nodiscard]] std::string sha256Hex(const std::filesystem::path& path);

// True when the file exists and its SHA-256 matches the pin. Fills `error` otherwise; a mismatch
// (a truncated or swapped model) is reported with both hashes so it is obvious what happened.
bool verifyFileSha256(const std::filesystem::path& path, std::string_view expectedHex,
                      std::string& error);

// True when the model is downloaded into the model directory and matches its pin.
bool isModelAvailable(const ModelEntry& entry, std::string& error);

// Labels the models that a regional/whole-clip run can use, for --help output and error messages.
[[nodiscard]] std::string modelIdList();

} // namespace stem_editor
