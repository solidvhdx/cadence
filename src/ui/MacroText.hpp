#pragma once

// How macros, triggers and actions are named on screen (the macro list and the macro editor share it)

#include "core/Macro.hpp"
#include "ui/Theme.hpp"

#include <optional>
#include <string>

namespace cadence::ui {

[[nodiscard]] std::wstring ModifierPrefix(uint8_t mods);              // "Ctrl+Shift+"
[[nodiscard]] std::wstring MouseInputLabel(macro::MouseInput input);  // "Mouse 4"
[[nodiscard]] std::wstring MouseButtonLabel(macro::MouseButtonId button);
[[nodiscard]] std::wstring TriggerLabel(const macro::Macro& m);       // keycap text
[[nodiscard]] std::wstring TriggerModeLabel(macro::TriggerMode mode);
[[nodiscard]] std::optional<macro::TriggerMode> TriggerModeOf(const macro::Macro& m);
[[nodiscard]] std::wstring ActionCountLabel(size_t n);
[[nodiscard]] std::wstring DurationLabel(double ms);                  // "350 ms", "1.5 s", "2 min 5 s"

// One line describing an action, like "Left click at 512, 300" or "Wait 50 ms"
[[nodiscard]] std::wstring DescribeAction(const macro::Action& action);

// Short type tag and colour shown in front of each action in the editor
struct ActionBadge {
    const wchar_t* tag;
    D2D1_COLOR_F   color;
};
[[nodiscard]] ActionBadge BadgeFor(const macro::Action& action);

} // namespace cadence::ui
