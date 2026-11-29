#pragma once

// .cadmacro: Cadence's own macro file (JSON, versioned). Portable C++ (no Windows headers).

#include "core/Macro.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace cadence::macro {

inline constexpr int       kMacroFormatVersion = 1;
inline constexpr uintmax_t kMaxMacroFileBytes  = 8 * 1024 * 1024;
inline constexpr std::string_view kMacroFileExtension = ".cadmacro";

enum class MacroFileError : uint8_t {
    NotFound,
    ReadFailed,
    TooLarge,       // file bigger than kMaxMacroFileBytes
    ParseFailed,    // not a valid .cadmacro document
    NewerVersion,   // written by a newer Cadence
    LimitExceeded,  // too many macros, actions or nested groups
    WriteFailed
};

[[nodiscard]] std::string_view DescribeMacroFileError(MacroFileError error) noexcept;

// Clamps every number to its limit and cleans every string (used after parsing and after importing,
// so whatever Cadence keeps always serializes and parses again)
void NormalizeMacro(Macro& macro);

// True when the macro stays within kMaxActionsPerMacro and kMaxGroupDepth
[[nodiscard]] bool WithinLimits(const Macro& macro) noexcept;

[[nodiscard]] std::string SerializeProject(const MacroProject& project);
[[nodiscard]] std::expected<MacroProject, MacroFileError> DeserializeProject(std::string_view json);

// Reads a whole file of at most maxBytes (shared with the importers)
[[nodiscard]] std::expected<std::string, MacroFileError> ReadMacroTextFile(const std::filesystem::path& path,
                                                                           uintmax_t maxBytes = kMaxMacroFileBytes);

[[nodiscard]] std::expected<MacroProject, MacroFileError> LoadProjectFile(const std::filesystem::path& path);

// Writes atomically: a temporary file next to the target, then a replace
[[nodiscard]] std::expected<void, MacroFileError> SaveProjectFile(const std::filesystem::path& path, const MacroProject& project);

} // namespace cadence::macro
