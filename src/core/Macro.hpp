#pragma once

// Macro data model: a project holds macros, a macro holds one trigger and a list of actions.
// Portable C++ (no Windows headers): the format, the importers and the runner are tested on any platform.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace cadence::macro {

// Hard limits. Files beyond them are rejected, values beyond them are clamped.
inline constexpr size_t   kMaxMacros          = 256;
inline constexpr size_t   kMaxActionsPerMacro = 20'000;      // counted through all groups
inline constexpr int      kMaxGroupDepth      = 16;
inline constexpr size_t   kMaxNameBytes       = 64;
inline constexpr size_t   kMaxTextBytes       = 4096;
inline constexpr size_t   kMaxCommentBytes    = 1024;
inline constexpr int32_t  kMaxCoordinate      = 100'000;     // |x| and |y|, absolute and relative
inline constexpr uint32_t kMaxWaitMs          = 86'400'000;  // 24 h
inline constexpr uint32_t kMaxHoldMs          = 60'000;
inline constexpr uint32_t kMaxMoveDurationMs  = 60'000;
inline constexpr uint32_t kMaxRepeat          = 1'000'000;
inline constexpr int32_t  kMaxWheelDelta      = 120 * 100;
inline constexpr uint32_t kMaxInputsPerSecond = 10'000;
inline constexpr uint32_t kMaxRuns            = 1'000'000;
inline constexpr double   kMinSpeed           = 0.1;
inline constexpr double   kMaxSpeed           = 10.0;
inline constexpr uint8_t  kMaxTolerance       = 100;          // percent

// Modifier bit mask shared by triggers and key actions
inline constexpr uint8_t kModCtrl  = 1u << 0;
inline constexpr uint8_t kModShift = 1u << 1;
inline constexpr uint8_t kModAlt   = 1u << 2;
inline constexpr uint8_t kModWin   = 1u << 3;
inline constexpr uint8_t kModAll   = kModCtrl | kModShift | kModAlt | kModWin;

enum class MouseButtonId : uint8_t { Left, Right, Middle, X1, X2 };

// Press = down, hold, up. Down and Up send only that half (pair them, or the runner releases on stop).
enum class PressMode : uint8_t { Press, Down, Up };

// None = leave the cursor where it is
enum class MoveMode : uint8_t { None, Absolute, Relative };

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------
struct MouseMoveAction {
    MoveMode mode           = MoveMode::Absolute; // None is not stored for moves
    int32_t  x              = 0;
    int32_t  y              = 0;
    uint32_t durationMs     = 0;                  // > 0: glide there in small steps
    bool     windowRelative = false;              // true: Absolute resolves (xPct, yPct) inside foreground client rect
    double   xPct           = 0.5;
    double   yPct           = 0.5;
};

struct MouseButtonAction {
    MouseButtonId button         = MouseButtonId::Left;
    PressMode     mode           = PressMode::Press;
    MoveMode      move           = MoveMode::None;    // where the click happens
    int32_t       x              = 0;
    int32_t       y              = 0;
    uint32_t      holdMs         = 0;                 // Press only
    bool          windowRelative = false;             // true: MoveMode::Absolute resolves (xPct, yPct) in foreground window
    double        xPct           = 0.5;
    double        yPct           = 0.5;
};

struct MouseWheelAction {
    int32_t delta      = 120;                 // one notch = 120, positive = forward / right
    bool    horizontal = false;
};

struct KeyAction {
    uint16_t  vk        = 0;                  // Windows virtual-key code 1..254
    PressMode mode      = PressMode::Press;
    uint8_t   modifiers = 0;                  // kMod* bits, pressed around the key
    uint32_t  holdMs    = 0;                  // Press only
    bool      scanCode  = true;               // scan codes reach DirectInput games
};

struct TextAction {
    std::string text;                         // UTF-8, typed as Unicode characters
};

struct WaitAction {
    uint32_t minMs = 0;
    uint32_t maxMs = 0;                       // == minMs: fixed, > minMs: random in [minMs, maxMs]
};

struct CommentAction {
    std::string text;
};

struct Action;

struct GroupAction {
    uint32_t            repeat = 1;           // 0 = until the macro is stopped
    std::vector<Action> actions;
};

struct Action {
    std::variant<MouseMoveAction, MouseButtonAction, MouseWheelAction, KeyAction,
                 TextAction, WaitAction, CommentAction, GroupAction> data;
};

// ---------------------------------------------------------------------------
// Triggers
// ---------------------------------------------------------------------------
enum class TriggerMode : uint8_t {
    Toggle,    // runs until the trigger is pressed again
    Hold,      // runs while the trigger is held
    OnPress,   // runs once per press
    OnRelease  // runs once per release
};

enum class MouseInput : uint8_t { Left, Right, Middle, X1, X2, WheelUp, WheelDown, WheelLeft, WheelRight };

struct NoTrigger {};

struct KeyTrigger {
    uint16_t    vk        = 0;                // keyboard key 1..254
    uint8_t     modifiers = 0;
    TriggerMode mode      = TriggerMode::Toggle;
    bool        suppress  = false;            // keep the trigger key from reaching the focused app
};

struct MouseTrigger {
    MouseInput  input     = MouseInput::X1;
    uint8_t     modifiers = 0;
    TriggerMode mode      = TriggerMode::Toggle;
    bool        suppress  = false;
};

[[nodiscard]] constexpr uint16_t SanitizeColorPollHz(uint16_t hz) noexcept {
    if (hz == 30 || hz == 60 || hz == 120) return hz;
    return 30;
}

struct ColorTrigger {
    int32_t  x              = 0;
    int32_t  y              = 0;
    bool     useCursor      = false;             // read the pixel under the mouse instead of (x, y)
    uint32_t rgb            = 0;                 // 0xRRGGBB
    uint8_t  tolerance      = 0;                 // percent
    bool     whenMatches    = true;              // false: fires while the color does not match
    bool     once           = false;             // once per change instead of repeating
    bool     windowRelative = false;             // true: sample at (xPct, yPct) of the foreground client area
    double   xPct           = 0.5;               // 0.0..1.0 relative X inside foreground window client rect
    double   yPct           = 0.5;               // 0.0..1.0 relative Y inside foreground window client rect
    uint16_t pollHz         = 30;                // 30, 60, or 120 Hz sampling cadence
};

using Trigger = std::variant<NoTrigger, KeyTrigger, MouseTrigger, ColorTrigger>;

// ---------------------------------------------------------------------------
// Macros
// ---------------------------------------------------------------------------
enum class RetriggerPolicy : uint8_t { Ignore, Restart };

struct MacroOptions {
    double          speed           = 1.0;    // 2.0 = all waits and holds take half as long
    uint32_t        inputsPerSecond = 0;      // 0 = unlimited
    uint32_t        maxRuns         = 0;      // 0 = unlimited loops while the trigger keeps it running
    RetriggerPolicy retrigger       = RetriggerPolicy::Ignore;
};

struct Macro {
    std::string         id;
    std::string         name;
    bool                enabled = false;
    std::string         source;               // "", "tgm2", "tgm3" or "amc": where it was imported from
    Trigger             trigger;
    MacroOptions        options;
    std::vector<Action> actions;
};

struct MacroProject {
    std::vector<Macro> macros;
};

// Number of actions including everything inside groups (a group counts as one action itself)
[[nodiscard]] size_t CountActions(const std::vector<Action>& actions) noexcept;

// Deepest group nesting (0 = no groups)
[[nodiscard]] int GroupDepth(const std::vector<Action>& actions) noexcept;

// Valid UTF-8 without control characters (newlines and tabs kept only when allowNewlines),
// at most maxBytes long and never cut inside a character. Invalid bytes become U+FFFD.
[[nodiscard]] std::string SanitizeText(std::string_view text, size_t maxBytes, bool allowNewlines);

// Gives every macro a non-empty, unique id (keeping the existing ones where possible)
void EnsureUniqueIds(MacroProject& project);

} // namespace cadence::macro
