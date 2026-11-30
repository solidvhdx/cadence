#pragma once

// Editing a macro's action list: addressing actions inside groups, the edits the editor offers
// (insert, delete, move, group, ungroup, duplicate) and turning recorded input into actions.
// Portable C++ like the rest of the macro core, so every edit is tested on any platform.

#include "core/Macro.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace cadence::macro {

// Index at each nesting level: {2} is the third action, {2, 0} the first action inside it
using ActionPath = std::vector<size_t>;

struct ActionRow {
    ActionPath path;
    int        depth = 0;
};

// Every action in display order, the actions of a group right after the group itself
[[nodiscard]] std::vector<ActionRow> FlattenActions(const std::vector<Action>& actions);

[[nodiscard]] Action*       ActionAt(std::vector<Action>& actions, std::span<const size_t> path) noexcept;
[[nodiscard]] const Action* ActionAt(const std::vector<Action>& actions, std::span<const size_t> path) noexcept;

// The selected actions that exist and whose group is not selected as well, in display order
[[nodiscard]] std::vector<ActionPath> TopLevelSelection(const std::vector<Action>& actions, std::vector<ActionPath> selection);

// True when the selection is one run of neighbours in the same list: they can be moved or grouped
[[nodiscard]] bool IsSiblingBlock(const std::vector<ActionPath>& topLevel) noexcept;

// Each edit works on the list it is given and returns the selection that should follow it.
// An edit that is not possible (or would break a limit) leaves the list as it was and returns nullopt.

// After the last selected action; into a selected empty group; at the end when nothing is selected
std::optional<std::vector<ActionPath>> InsertActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection,
                                                     std::vector<Action> items);
std::optional<std::vector<ActionPath>> DeleteActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection);
// Up past the previous action, or out of the group when already first (down likewise)
std::optional<std::vector<ActionPath>> MoveActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection, bool up);
std::optional<std::vector<ActionPath>> GroupActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection);
std::optional<std::vector<ActionPath>> UngroupAction(std::vector<Action>& actions, const std::vector<ActionPath>& selection);
std::optional<std::vector<ActionPath>> DuplicateActions(std::vector<Action>& actions, const std::vector<ActionPath>& selection);
[[nodiscard]] std::vector<Action> CopyActions(const std::vector<Action>& actions, const std::vector<ActionPath>& selection);

// Rough length of one run in ms at the macro's speed; nullopt when a group repeats until stopped
[[nodiscard]] std::optional<double> EstimateRunMs(const Macro& macro);

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------
enum class RecordedKind : uint8_t { Key, Button, Wheel, Move };

struct RecordedEvent {
    RecordedKind kind   = RecordedKind::Key;
    uint16_t     code   = 0;     // Key: virtual key. Button: kMouseLeft..kMouseX2. Wheel: kWheelUp..kWheelRight
    bool         down   = true;  // Wheel and Move: always true
    int32_t      x      = 0;     // cursor position in screen pixels
    int32_t      y      = 0;
    uint32_t     timeMs = 0;     // milliseconds from any fixed start, may wrap around
};

struct RecordOptions {
    bool waits          = true;  // keep the pauses between inputs
    bool clickPositions = true;  // clicks and scrolls happen where they were recorded
    bool mouseMoves     = false; // Move events become move actions
};

// A key or button pressed and released with nothing in between becomes one press with its hold time;
// otherwise down and up stay separate. Releases of keys held before the start and presses never
// released (like the Ctrl of the stop hotkey) are left out.
[[nodiscard]] std::vector<Action> BuildRecording(std::span<const RecordedEvent> events, const RecordOptions& options);

} // namespace cadence::macro
