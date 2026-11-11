#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace stem_editor {

// Minimal SHA-256 (FIPS 180-4), dependency free so the model pins can be verified on every platform
// without pulling in OpenSSL or a Windows-only crypto API.
class Sha256 {
public:
    Sha256();

    void update(const void* data, std::size_t size) noexcept;
    [[nodiscard]] std::array<std::uint8_t, 32> finish() noexcept;

    [[nodiscard]] std::string finishHex() noexcept;

    [[nodiscard]] static std::string hexOf(const std::array<std::uint8_t, 32>& digest);

private:
    void processBlock(const std::uint8_t* block) noexcept;

    std::uint32_t state_[8];
    std::uint64_t bitCount_ = 0;
    std::uint8_t buffer_[64] = {};
    std::size_t bufferSize_ = 0;
};

// Lowercase hex SHA-256 of a whole file; empty when the file cannot be read.
[[nodiscard]] std::string sha256FileHex(const std::filesystem::path& path);

} // namespace stem_editor
