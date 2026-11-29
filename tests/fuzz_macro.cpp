// libFuzzer target for everything that reads macro files: .cadmacro, TGM projects and AMC scripts.
// Run: fuzz_macro.exe -max_total_time=60

#include "core/MacroFormat.hpp"
#include "core/MacroImport.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

// Whatever Cadence keeps must serialize, parse again and serialize to the same text
void RequireStableRoundTrip(const cadence::macro::MacroProject& project) {
    const std::string once  = cadence::macro::SerializeProject(project);
    const auto        again = cadence::macro::DeserializeProject(once);
    if (!again || cadence::macro::SerializeProject(*again) != once) {
        std::abort(); // Reported by libFuzzer as a crash with the offending input
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    if (const auto project = cadence::macro::DeserializeProject(text)) {
        RequireStableRoundTrip(*project);
    }

    (void)cadence::macro::DetectImportFormat(text);
    if (const auto imported = cadence::macro::ImportMacros(text, "fuzz")) {
        for (const auto& m : imported->project.macros) {
            if (m.enabled || !cadence::macro::WithinLimits(m)) std::abort(); // imports start off and within limits
        }
        RequireStableRoundTrip(imported->project);
    }
    return 0;
}
