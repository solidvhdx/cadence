#pragma once

// Imports macros from other tools into Cadence's model. Portable C++ (no Windows headers).
//   - Cadence .cadmacro files
//   - TGM Gaming Macro (TGMacro) projects: the 1.x/2.x format (.tmacroproj) and the 3.x format (.tmacroproj / .tgm)
//   - AMC scripts (.amc), with the commands TGM itself understands
// The format is recognised from the content, never from the file extension. Imported macros are always
// switched off, and the result lists everything that was approximated or skipped.

#include "core/Macro.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cadence::macro {

enum class ImportFormat : uint8_t { Cadence, Tgm2, Tgm3, Amc };

enum class ImportNoteKind : uint8_t {
    Approximated, // converted, but not exactly like the original
    Dropped,      // left out
    Info
};

struct ImportNote {
    ImportNoteKind kind = ImportNoteKind::Info;
    std::string    macro;  // macro name, empty for the whole file
    std::string    text;
    uint32_t       count = 1;
};

struct ImportResult {
    ImportFormat            format = ImportFormat::Cadence;
    std::string             sourceVersion; // as written in the file, e.g. "3.051"
    MacroProject            project;
    std::vector<ImportNote> notes;
};

enum class ImportError : uint8_t {
    ReadFailed,
    TooLarge,
    NotRecognized, // neither a Cadence, TGM nor AMC file
    ParseFailed,   // recognised, but damaged
    NewerVersion,
    Empty          // recognised, but holds no usable macro
};

[[nodiscard]] std::string_view DescribeImportError(ImportError error) noexcept;
[[nodiscard]] std::string_view DescribeImportFormat(ImportFormat format) noexcept;

[[nodiscard]] std::optional<ImportFormat> DetectImportFormat(std::string_view text);

// fallbackName names macros that have none in the file (AMC scripts never do), usually the file name
[[nodiscard]] std::expected<ImportResult, ImportError> ImportMacros(std::string_view text, std::string_view fallbackName = {});

[[nodiscard]] std::expected<ImportResult, ImportError> ImportMacroFile(const std::filesystem::path& path);

} // namespace cadence::macro
