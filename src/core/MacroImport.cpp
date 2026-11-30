#include "core/MacroImport.hpp"
#include "core/JsonParser.hpp"
#include "core/MacroFormat.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <initializer_list>
#include <utility>

namespace cadence::macro {

namespace {

// FileType values written by TGM. 1.x/2.x projects nest the trigger in "Trigger"; 3.x writes it flat.
constexpr std::string_view kTgm2FileType = "TGMacro Project";
constexpr std::string_view kTgm3FileType = "TGM Gaming Macro Project (TGMacro)";

// TGM 3 applies this limit (inputs per second) unless a macro sets its own
constexpr uint32_t kTgmDefaultInputLimit = 120;

// TGM sends 60 wheel units per event: one event for Down or Up, two for Press
constexpr int64_t kTgmDefaultScroll = 60;

constexpr size_t kMaxNotes = 200;

class Notes {
public:
    void Add(ImportNoteKind kind, std::string_view macro, std::string text) {
        for (auto& n : m_notes) {
            if (n.kind == kind && n.macro == macro && n.text == text) {
                ++n.count;
                return;
            }
        }
        if (m_notes.size() < kMaxNotes) {
            m_notes.push_back({kind, std::string(macro), std::move(text), 1});
        }
    }
    std::vector<ImportNote> Take() { return std::move(m_notes); }

private:
    std::vector<ImportNote> m_notes;
};

// ---------------------------------------------------------------------------
// JSON helpers (TGM writes plain numbers and strings; everything else is treated as missing)
// ---------------------------------------------------------------------------
const JsonValue* Field(const JsonObject& o, const char* key) {
    const auto it = o.find(key);
    return it != o.end() ? &it->second : nullptr;
}

std::optional<int64_t> Int(const JsonObject& o, const char* key) {
    const JsonValue* v = Field(o, key);
    if (!v) return std::nullopt;
    double d = 0.0;
    if (v->IsNumber()) {
        d = v->AsDouble();
    } else if (v->IsBool()) {
        d = v->AsBool() ? 1.0 : 0.0;
    } else {
        return std::nullopt;
    }
    if (!std::isfinite(d) || std::fabs(d) > 9.0e15) return std::nullopt;
    return static_cast<int64_t>(std::trunc(d));
}

bool Bool(const JsonObject& o, const char* key, bool fallback) {
    const JsonValue* v = Field(o, key);
    if (!v) return fallback;
    if (v->IsBool()) return v->AsBool();
    if (v->IsNumber()) return v->AsDouble() != 0.0;
    return fallback;
}

std::string Str(const JsonObject& o, const char* key) {
    const JsonValue* v = Field(o, key);
    return (v && v->IsString()) ? v->AsString() : std::string{};
}

int32_t ClampCoord(int64_t v) noexcept {
    return static_cast<int32_t>(std::clamp<int64_t>(v, -kMaxCoordinate, kMaxCoordinate));
}

struct Point {
    int32_t x = 0;
    int32_t y = 0;
};

// 1.x/2.x: {"x":1512,"y":576}
std::optional<Point> PointFromObject(const JsonValue* v) {
    if (!v || !v->IsObject()) return std::nullopt;
    const auto x = Int(v->AsObject(), "x");
    const auto y = Int(v->AsObject(), "y");
    if (!x || !y) return std::nullopt;
    return Point{ClampCoord(*x), ClampCoord(*y)};
}

std::optional<int64_t> ParseIntToken(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    if (s.empty()) return std::nullopt;
    int64_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size()) return std::nullopt;
    return v;
}

// 3.x: "778;737" (the object form is accepted as well)
std::optional<Point> PointFromAny(const JsonValue* v) {
    if (!v) return std::nullopt;
    if (v->IsObject()) return PointFromObject(v);
    if (!v->IsString()) return std::nullopt;
    const std::string_view s = v->AsString();
    const size_t sep = s.find_first_of(";,");
    if (sep == std::string_view::npos) return std::nullopt;
    const auto x = ParseIntToken(s.substr(0, sep));
    const auto y = ParseIntToken(s.substr(sep + 1));
    if (!x || !y) return std::nullopt;
    return Point{ClampCoord(*x), ClampCoord(*y)};
}

void NoteUnknownFields(Notes& notes, std::string_view macro, const JsonObject& o,
                       std::initializer_list<std::string_view> known, std::string_view where) {
    std::string unknown;
    size_t listed = 0;
    size_t total  = 0;
    for (const auto& entry : o) {
        if (std::find(known.begin(), known.end(), std::string_view(entry.first)) != known.end()) continue;
        ++total;
        if (listed < 6) {
            if (!unknown.empty()) unknown += ", ";
            unknown += SanitizeText(entry.first, 40, false);
            ++listed;
        }
    }
    if (total == 0) return;
    if (total > listed) unknown += std::format(" and {} more", total - listed);
    notes.Add(ImportNoteKind::Info, macro, std::format("Ignored TGM {} fields: {}", where, unknown));
}

// ---------------------------------------------------------------------------
// TGM codes
// ---------------------------------------------------------------------------
bool ValidVk(int64_t vk) noexcept {
    return vk >= 1 && vk <= 254;
}

std::optional<uint8_t> ModifierFromVk(int64_t vk) noexcept {
    switch (vk) {
        case 16: case 160: case 161: return kModShift;
        case 17: case 162: case 163: return kModCtrl;
        case 18: case 164: case 165: return kModAlt;
        case 91: case 92:            return kModWin;
        default:                     return std::nullopt;
    }
}

// Mouse codes of TGM's input library (CSInputs MouseKeys)
std::optional<MouseInput> MouseInputFromTgm(int64_t code) noexcept {
    switch (code) {
        case 1:    return MouseInput::Left;
        case 4:    return MouseInput::Right;
        case 16:   return MouseInput::Middle;
        case 64:   return MouseInput::X1;
        case 256:  return MouseInput::X2;
        case 3931: return MouseInput::WheelUp;
        case 3932: return MouseInput::WheelDown;
        case 3921: return MouseInput::WheelLeft;
        case 3922: return MouseInput::WheelRight;
        default:   return std::nullopt;
    }
}

// Windows mouse virtual-key codes, used by TGM 3 where mouse and keyboard triggers share one key field
std::optional<MouseInput> MouseInputFromVk(int64_t vk) noexcept {
    switch (vk) {
        case 1:  return MouseInput::Left;
        case 2:  return MouseInput::Right;
        case 4:  return MouseInput::Middle;
        case 5:  return MouseInput::X1;
        case 6:  return MouseInput::X2;
        default: return std::nullopt;
    }
}

std::optional<TriggerMode> TriggerModeFromTgm(int64_t method) noexcept {
    switch (method) {
        case 0:  return TriggerMode::OnPress;
        case 1:  return TriggerMode::Hold;
        case 2:  return TriggerMode::Toggle;
        case 3:  return TriggerMode::OnRelease;
        default: return std::nullopt;
    }
}

std::optional<PressMode> PressFromTgm(int64_t method) noexcept {
    switch (method) {
        case 0:  return PressMode::Press;
        case 1:  return PressMode::Down;
        case 2:  return PressMode::Up;
        default: return std::nullopt;
    }
}

bool IsWheel(MouseInput in) noexcept {
    return in == MouseInput::WheelUp || in == MouseInput::WheelDown || in == MouseInput::WheelLeft || in == MouseInput::WheelRight;
}

MouseButtonId ButtonOf(MouseInput in) noexcept {
    switch (in) {
        case MouseInput::Right:  return MouseButtonId::Right;
        case MouseInput::Middle: return MouseButtonId::Middle;
        case MouseInput::X1:     return MouseButtonId::X1;
        case MouseInput::X2:     return MouseButtonId::X2;
        default:                 return MouseButtonId::Left;
    }
}

TriggerMode TriggerModeOr(std::optional<int64_t> method, std::string_view macro, Notes& notes) {
    if (const auto mode = TriggerModeFromTgm(method.value_or(0))) return *mode;
    notes.Add(ImportNoteKind::Approximated, macro, std::format("Unknown trigger method {}: set to Toggle", *method));
    return TriggerMode::Toggle;
}

uint8_t ModifiersFrom(std::initializer_list<int64_t> vks, std::string_view macro, Notes& notes) {
    uint8_t mods = 0;
    for (const int64_t vk : vks) {
        if (vk == 0) continue;
        if (const auto bit = ModifierFromVk(vk)) {
            mods = static_cast<uint8_t>(mods | *bit);
        } else {
            notes.Add(ImportNoteKind::Dropped, macro, std::format("Modifier key {} is not supported and was left out", vk));
        }
    }
    return mods;
}

uint8_t ModifiersFromArray(const JsonValue* v, std::string_view macro, Notes& notes) {
    uint8_t mods = 0;
    if (!v || !v->IsArray()) return mods;
    for (const auto& item : v->AsArray()) {
        if (!item.IsNumber() || !std::isfinite(item.AsDouble())) continue;
        const auto vk = static_cast<int64_t>(std::clamp(item.AsDouble(), -1.0e9, 1.0e9));
        mods = static_cast<uint8_t>(mods | ModifiersFrom({vk}, macro, notes));
    }
    return mods;
}

// Turns a TGM mouse action into a Cadence button, or a move plus a wheel scroll
void AddMouseAction(std::vector<Action>& out, MouseInput input, PressMode mode, MoveMode move, Point pos, int64_t scrollAmount) {
    if (!IsWheel(input)) {
        MouseButtonAction b;
        b.button = ButtonOf(input);
        b.mode   = mode;
        b.move   = move;
        b.x      = pos.x;
        b.y      = pos.y;
        out.push_back(Action{b});
        return;
    }
    if (move != MoveMode::None) {
        out.push_back(Action{MouseMoveAction{move, pos.x, pos.y, 0}});
    }
    const int64_t notch  = std::clamp<int64_t>(scrollAmount <= 0 ? kTgmDefaultScroll : scrollAmount, 1, 1200);
    const int64_t amount = (mode == PressMode::Press) ? notch * 2 : notch;
    const bool negative  = (input == MouseInput::WheelDown || input == MouseInput::WheelLeft);
    MouseWheelAction w;
    w.delta      = static_cast<int32_t>(negative ? -amount : amount);
    w.horizontal = (input == MouseInput::WheelLeft || input == MouseInput::WheelRight);
    out.push_back(Action{w});
}

MoveMode MoveFor(std::optional<Point> pos, int64_t positioning) noexcept {
    if (!pos) return MoveMode::None;
    if (positioning == 1) return (pos->x == 0 && pos->y == 0) ? MoveMode::None : MoveMode::Relative;
    return MoveMode::Absolute;
}

std::string MacroName(std::string_view raw, std::string_view fallback, size_t index) {
    std::string name = SanitizeText(raw, kMaxNameBytes, false);
    if (!name.empty()) return name;
    const std::string base = SanitizeText(fallback, kMaxNameBytes - 4, false);
    if (base.empty()) return std::format("Imported macro {}", index + 1);
    return index == 0 ? base : std::format("{} {}", base, index + 1);
}

// ---------------------------------------------------------------------------
// TGM 1.x / 2.x
// ---------------------------------------------------------------------------
Trigger ConvertTgm2Trigger(const JsonObject& t, const std::string& macro, Notes& notes) {
    NoteUnknownFields(notes, macro, t, {"TriggerType", "MasterKey", "KeyboardKey", "MouseKey", "PixelPosition",
                                        "PixelColor", "IfMatches", "KeyPressMethod"}, "trigger");
    const int64_t type = Int(t, "TriggerType").value_or(-1);

    if (type == 2) {
        const auto pos = PointFromObject(Field(t, "PixelPosition"));
        const JsonValue* color = Field(t, "PixelColor");
        if (!pos || !color || !color->IsObject()) {
            notes.Add(ImportNoteKind::Dropped, macro, "Color trigger without position or color: set a trigger in the editor");
            return NoTrigger{};
        }
        const auto channel = [&](const char* key) {
            return static_cast<uint32_t>(std::clamp<int64_t>(Int(color->AsObject(), key).value_or(0), 0, 255));
        };
        ColorTrigger c;
        c.x           = pos->x;
        c.y           = pos->y;
        c.rgb         = (channel("R") << 16) | (channel("G") << 8) | channel("B");
        c.tolerance   = 0; // TGM before 2.9 compared colors exactly
        c.whenMatches = Int(t, "IfMatches").value_or(0) == 0;
        return c;
    }

    const TriggerMode mode = TriggerModeOr(Int(t, "KeyPressMethod"), macro, notes);
    const uint8_t mods     = ModifiersFrom({Int(t, "MasterKey").value_or(0)}, macro, notes);

    if (type == 0) {
        const auto code  = Int(t, "MouseKey");
        const auto input = code ? MouseInputFromTgm(*code) : std::nullopt;
        if (!input) {
            notes.Add(ImportNoteKind::Dropped, macro, "Unknown mouse trigger: set a trigger in the editor");
            return NoTrigger{};
        }
        return MouseTrigger{*input, mods, mode, false};
    }
    if (type == 1) {
        const auto vk = Int(t, "KeyboardKey");
        if (!vk || !ValidVk(*vk)) {
            notes.Add(ImportNoteKind::Dropped, macro, "Unknown trigger key: set a trigger in the editor");
            return NoTrigger{};
        }
        return KeyTrigger{static_cast<uint16_t>(*vk), mods, mode, false};
    }
    notes.Add(ImportNoteKind::Dropped, macro, std::format("Unknown trigger type {}: set a trigger in the editor", type));
    return NoTrigger{};
}

void ConvertTgm2Action(const JsonObject& a, const std::string& macro, Notes& notes, std::vector<Action>& out) {
    NoteUnknownFields(notes, macro, a, {"ActionType", "KeyPressMethod", "KeyboardKeyCode", "MouseKeyCode",
                                        "MousePositioning", "PixelPosition", "WaitFor", "Text"}, "action");
    const int64_t type        = Int(a, "ActionType").value_or(-1);
    const int64_t positioning = Int(a, "MousePositioning").value_or(0);

    switch (type) {
        case 0: { // Move mouse (TGM moves to 0,0 when no position is stored)
            const Point pos = PointFromObject(Field(a, "PixelPosition")).value_or(Point{});
            out.push_back(Action{MouseMoveAction{positioning == 1 ? MoveMode::Relative : MoveMode::Absolute, pos.x, pos.y, 0}});
            return;
        }
        case 1: { // Mouse button or wheel
            const auto code  = Int(a, "MouseKeyCode");
            const auto input = code ? MouseInputFromTgm(*code) : std::nullopt;
            const auto press = PressFromTgm(Int(a, "KeyPressMethod").value_or(0));
            if (!input || !press) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped a mouse action with an unknown button");
                return;
            }
            const auto pos = PointFromObject(Field(a, "PixelPosition"));
            AddMouseAction(out, *input, *press, MoveFor(pos, positioning), pos.value_or(Point{}), kTgmDefaultScroll);
            return;
        }
        case 2: { // Keyboard key (TGM holds a pressed key for 1 ms)
            const auto vk    = Int(a, "KeyboardKeyCode");
            const auto press = PressFromTgm(Int(a, "KeyPressMethod").value_or(0));
            if (!vk || !ValidVk(*vk) || !press) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped a key action with an unknown key");
                return;
            }
            out.push_back(Action{KeyAction{static_cast<uint16_t>(*vk), *press, 0, *press == PressMode::Press ? 1u : 0u, true}});
            return;
        }
        case 3: { // Wait
            const auto ms = static_cast<uint32_t>(std::clamp<int64_t>(Int(a, "WaitFor").value_or(0), 0, kMaxWaitMs));
            out.push_back(Action{WaitAction{ms, ms}});
            return;
        }
        case 4: { // Text
            std::string text = Str(a, "Text");
            if (text.empty()) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped an empty text action");
                return;
            }
            out.push_back(Action{TextAction{std::move(text)}});
            return;
        }
        default:
            notes.Add(ImportNoteKind::Dropped, macro, std::format("Skipped an unsupported TGM action (type {})", type));
            return;
    }
}

Macro ConvertTgm2Macro(const JsonObject& o, size_t index, std::string_view fallbackName, Notes& notes) {
    Macro m;
    m.source = "tgm2";
    m.name   = MacroName(Str(o, "Name"), fallbackName, index);
    NoteUnknownFields(notes, m.name, o, {"Name", "Trigger", "Actions"}, "macro");

    const JsonValue* trigger = Field(o, "Trigger");
    if (trigger && trigger->IsObject()) {
        m.trigger = ConvertTgm2Trigger(trigger->AsObject(), m.name, notes);
    } else {
        notes.Add(ImportNoteKind::Dropped, m.name, "Macro has no trigger: set one in the editor");
    }
    if (const JsonValue* actions = Field(o, "Actions"); actions && actions->IsArray()) {
        for (const auto& item : actions->AsArray()) {
            if (m.actions.size() >= kMaxActionsPerMacro) {
                notes.Add(ImportNoteKind::Dropped, m.name, std::format("Only the first {} actions were imported", kMaxActionsPerMacro));
                break;
            }
            if (item.IsObject()) ConvertTgm2Action(item.AsObject(), m.name, notes, m.actions);
        }
    }
    return m;
}

// ---------------------------------------------------------------------------
// TGM 3.x
// ---------------------------------------------------------------------------
Trigger ConvertTgm3Trigger(const JsonObject& o, const std::string& macro, Notes& notes) {
    const int64_t type     = Int(o, "TriggerType").value_or(-1);
    const auto    key      = Int(o, "TriggerKey");
    if (type == 2) {
        notes.Add(ImportNoteKind::Dropped, macro, "Color triggers from TGM 3 are not supported yet: set a trigger in the editor");
        return NoTrigger{};
    }
    const TriggerMode mode = TriggerModeOr(Int(o, "TriggerMethod"), macro, notes);
    const uint8_t mods     = ModifiersFromArray(Field(o, "TriggerKeyModifiers"), macro, notes);

    if (!key) {
        notes.Add(ImportNoteKind::Dropped, macro, "Macro has no trigger key: set one in the editor");
        return NoTrigger{};
    }
    if (type == 0) {
        auto input = MouseInputFromTgm(*key);
        if (!input) input = MouseInputFromVk(*key);
        if (input) return MouseTrigger{*input, mods, mode, false};
    } else if (type == 1) {
        if (const auto input = MouseInputFromVk(*key)) return MouseTrigger{*input, mods, mode, false};
        if (ValidVk(*key)) return KeyTrigger{static_cast<uint16_t>(*key), mods, mode, false};
    }
    notes.Add(ImportNoteKind::Dropped, macro,
              std::format("Trigger input {} (type {}) is not supported yet: set a trigger in the editor", *key, type));
    return NoTrigger{};
}

void ConvertTgm3Action(const JsonObject& a, const std::string& macro, Notes& notes, std::vector<Action>& out) {
    NoteUnknownFields(notes, macro, a, {"ActionType", "Key", "ScrollAmount", "Pos", "WaitFor", "WaitFor2", "Text",
                                        "KeyPressMethod", "MousePositioning", "KeyModifiers", "Modifiers"}, "action");
    const int64_t type        = Int(a, "ActionType").value_or(-1);
    const int64_t positioning = Int(a, "MousePositioning").value_or(0);

    switch (type) {
        case 1: { // Mouse button or wheel: "Key" is a TGM mouse code, "Pos" is "x;y"
            const auto code = Int(a, "Key");
            std::optional<MouseInput> input = code ? MouseInputFromTgm(*code) : std::nullopt;
            if (!input && code && *code != 1 && *code != 4) input = MouseInputFromVk(*code);
            const auto press = PressFromTgm(Int(a, "KeyPressMethod").value_or(0));
            if (!input || !press) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped a mouse action with an unknown button");
                return;
            }
            const auto pos = PointFromAny(Field(a, "Pos"));
            AddMouseAction(out, *input, *press, MoveFor(pos, positioning), pos.value_or(Point{}),
                           Int(a, "ScrollAmount").value_or(kTgmDefaultScroll));
            return;
        }
        case 3: { // Wait: TGM writes WaitFor2 with every wait, but shows and uses WaitFor alone (checked in TGM 3.051)
            const auto ms = static_cast<uint32_t>(std::clamp<int64_t>(Int(a, "WaitFor").value_or(0), 0, kMaxWaitMs));
            out.push_back(Action{WaitAction{ms, ms}});
            return;
        }
        case 0: {
            const Point pos = PointFromAny(Field(a, "Pos")).value_or(Point{});
            out.push_back(Action{MouseMoveAction{positioning == 1 ? MoveMode::Relative : MoveMode::Absolute, pos.x, pos.y, 0}});
            notes.Add(ImportNoteKind::Approximated, macro, "TGM 3 mouse moves were converted without a sample file: please check them");
            return;
        }
        case 2: {
            const auto vk    = Int(a, "Key");
            const auto press = PressFromTgm(Int(a, "KeyPressMethod").value_or(0));
            if (!vk || !ValidVk(*vk) || !press) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped a key action with an unknown key");
                return;
            }
            uint8_t mods = ModifiersFromArray(Field(a, "KeyModifiers"), macro, notes);
            mods = static_cast<uint8_t>(mods | ModifiersFromArray(Field(a, "Modifiers"), macro, notes));
            out.push_back(Action{KeyAction{static_cast<uint16_t>(*vk), *press, mods, *press == PressMode::Press ? 1u : 0u, true}});
            notes.Add(ImportNoteKind::Approximated, macro, "TGM 3 key actions were converted without a sample file: please check them");
            return;
        }
        case 4: {
            std::string text = Str(a, "Text");
            if (text.empty()) {
                notes.Add(ImportNoteKind::Dropped, macro, "Skipped an empty text action");
                return;
            }
            out.push_back(Action{TextAction{std::move(text)}});
            return;
        }
        default:
            notes.Add(ImportNoteKind::Dropped, macro, std::format("Skipped an unsupported TGM 3 action (type {})", type));
            return;
    }
}

Macro ConvertTgm3Macro(const JsonObject& o, size_t index, std::string_view fallbackName, Notes& notes) {
    Macro m;
    m.source = "tgm3";
    m.name   = MacroName(Str(o, "MacroName"), fallbackName, index);
    NoteUnknownFields(notes, m.name, o, {"MacroSettings", "TriggerType", "TriggerMethod", "MacroName", "Enable",
                                         "TriggerKey", "TriggerKeyModifiers", "Actions"}, "macro");
    m.trigger = ConvertTgm3Trigger(o, m.name, notes);

    m.options.inputsPerSecond = kTgmDefaultInputLimit;
    bool ownLimit = false;
    if (const JsonValue* settings = Field(o, "MacroSettings"); settings && settings->IsObject()) {
        const auto& s = settings->AsObject();
        NoteUnknownFields(notes, m.name, s, {"Enable", "LegacyMode", "InputLimit"}, "macro settings");
        if (Bool(s, "Enable", false)) {
            if (const auto limit = Int(s, "InputLimit")) {
                m.options.inputsPerSecond = static_cast<uint32_t>(std::clamp<int64_t>(*limit, 0, kMaxInputsPerSecond));
                ownLimit = true;
            }
        }
        if (Bool(s, "LegacyMode", false)) {
            notes.Add(ImportNoteKind::Info, m.name, "TGM legacy mode has no counterpart in Cadence and was ignored");
        }
    }
    if (!ownLimit) {
        notes.Add(ImportNoteKind::Info, m.name, std::format("Uses TGM's default limit of {} inputs per second", kTgmDefaultInputLimit));
    }

    if (const JsonValue* actions = Field(o, "Actions"); actions && actions->IsArray()) {
        for (const auto& item : actions->AsArray()) {
            if (m.actions.size() >= kMaxActionsPerMacro) {
                notes.Add(ImportNoteKind::Dropped, m.name, std::format("Only the first {} actions were imported", kMaxActionsPerMacro));
                break;
            }
            if (item.IsObject()) ConvertTgm3Action(item.AsObject(), m.name, notes, m.actions);
        }
    }
    return m;
}

// ---------------------------------------------------------------------------
// AMC scripts (the commands TGM reads: mover, leftdown, leftup, delay)
// ---------------------------------------------------------------------------
std::string StripTagsLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t noTagCloseBefore = 0; // avoids O(N^2) rescans on runs of '<' with no '>' or '\n'
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '<' && i >= noTagCloseBefore) {
            const size_t close = text.find_first_of(">\n", i + 1);
            if (close != std::string_view::npos && text[close] == '>') {
                i = close;
                continue;
            }
            noTagCloseBefore = (close == std::string_view::npos) ? text.size() : close + 1;
        }
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
    }
    return out;
}

std::vector<std::string_view> Tokens(std::string_view line) {
    std::vector<std::string_view> tokens;
    size_t pos = 0;
    while (pos < line.size()) {
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r')) ++pos;
        const size_t start = pos;
        while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t' && line[pos] != '\r') ++pos;
        if (pos > start) tokens.push_back(line.substr(start, pos - start));
    }
    return tokens;
}

struct AmcParse {
    std::vector<Action> actions;
    size_t              recognized = 0;
    size_t              unknown    = 0;
    bool                truncated  = false;
    std::string         firstUnknown;
};

AmcParse ParseAmc(std::string_view text) {
    AmcParse result;
    const std::string clean = StripTagsLower(text);
    std::string_view rest = clean;
    while (!rest.empty()) {
        const size_t nl = rest.find('\n');
        const std::string_view line = rest.substr(0, nl);
        rest = (nl == std::string_view::npos) ? std::string_view{} : rest.substr(nl + 1);

        const auto t = Tokens(line);
        if (t.empty()) continue;
        bool ok = false;
        if (t[0] == "mover" && t.size() == 3) {
            const auto dx = ParseIntToken(t[1]);
            const auto dy = ParseIntToken(t[2]);
            if (dx && dy) {
                result.actions.push_back(Action{MouseMoveAction{MoveMode::Relative, ClampCoord(*dx), ClampCoord(*dy), 0}});
                ok = true;
            }
        } else if ((t[0] == "leftdown" || t[0] == "leftup") && t.size() == 2) {
            MouseButtonAction b;
            b.mode = (t[0] == "leftdown") ? PressMode::Down : PressMode::Up;
            result.actions.push_back(Action{b});
            ok = true;
        } else if (t[0] == "delay" && (t.size() == 2 || t.size() == 3)) {
            if (const auto ms = ParseIntToken(t[1])) {
                const auto w = static_cast<uint32_t>(std::clamp<int64_t>(*ms, 0, kMaxWaitMs));
                result.actions.push_back(Action{WaitAction{w, w}});
                ok = true;
            }
        }
        if (ok) {
            ++result.recognized;
        } else {
            ++result.unknown;
            if (result.firstUnknown.empty()) result.firstUnknown = SanitizeText(line, 40, false);
        }
        if (result.actions.size() >= kMaxActionsPerMacro) {
            result.truncated = !rest.empty();
            break;
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Detection
// ---------------------------------------------------------------------------
std::string_view TrimStart(std::string_view text) noexcept {
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    return text;
}

std::optional<ImportFormat> DetectJson(const JsonValue& root) {
    if (!root.IsObject()) return std::nullopt;
    const auto& r = root.AsObject();
    if (Str(r, "format") == "cadence-macros") return ImportFormat::Cadence;
    const std::string fileType = Str(r, "FileType");
    if (fileType == kTgm2FileType) return ImportFormat::Tgm2;
    if (fileType == kTgm3FileType) return ImportFormat::Tgm3;
    if (fileType.find("TGM") == std::string::npos) return std::nullopt;
    // Another TGM FileType: tell the two layouts apart by the first macro
    if (const JsonValue* macros = Field(r, "Macros"); macros && macros->IsArray() && !macros->AsArray().empty() &&
                                                    macros->AsArray().front().IsObject()) {
        const auto& first = macros->AsArray().front().AsObject();
        if (Field(first, "MacroName") || Field(first, "TriggerType")) return ImportFormat::Tgm3;
        if (Field(first, "Trigger") || Field(first, "Name")) return ImportFormat::Tgm2;
    }
    return std::nullopt;
}

ImportError FromFileError(MacroFileError e) noexcept {
    switch (e) {
        case MacroFileError::NotFound:
        case MacroFileError::ReadFailed:    return ImportError::ReadFailed;
        case MacroFileError::TooLarge:
        case MacroFileError::LimitExceeded: return ImportError::TooLarge;
        case MacroFileError::NewerVersion:  return ImportError::NewerVersion;
        default:                            return ImportError::ParseFailed;
    }
}

void FinishMacro(Macro& m, Notes& notes) {
    if (m.actions.size() > kMaxActionsPerMacro) m.actions.resize(kMaxActionsPerMacro); // a wheel action can add a move
    if (m.actions.empty()) {
        notes.Add(ImportNoteKind::Info, m.name, "Macro has no actions");
    }
    m.enabled = false;
    NormalizeMacro(m);
}

std::expected<ImportResult, ImportError> ImportTgm(const JsonObject& r, ImportFormat format, std::string_view fallbackName) {
    ImportResult result;
    result.format        = format;
    result.sourceVersion = SanitizeText(Str(r, "Version"), 32, false);
    Notes notes;

    const JsonValue* macros = Field(r, "Macros");
    if (!macros || !macros->IsArray()) return std::unexpected(ImportError::ParseFailed);
    const auto& list = macros->AsArray();
    if (list.size() > kMaxMacros) {
        notes.Add(ImportNoteKind::Dropped, {}, std::format("Only the first {} macros were imported", kMaxMacros));
    }
    if (format == ImportFormat::Tgm3) {
        int major = 0;
        const std::string& v = result.sourceVersion;
        const auto parsed = std::from_chars(v.data(), v.data() + v.size(), major);
        (void)parsed;
        if (major > 3) notes.Add(ImportNoteKind::Info, {}, std::format("File is from TGM {}: newer features may be missing", v));
    }

    for (size_t i = 0; i < list.size() && i < kMaxMacros; ++i) {
        if (!list[i].IsObject()) continue;
        Macro m = (format == ImportFormat::Tgm2) ? ConvertTgm2Macro(list[i].AsObject(), i, fallbackName, notes)
                                                 : ConvertTgm3Macro(list[i].AsObject(), i, fallbackName, notes);
        FinishMacro(m, notes);
        result.project.macros.push_back(std::move(m));
    }
    if (result.project.macros.empty()) return std::unexpected(ImportError::Empty);
    EnsureUniqueIds(result.project);
    result.notes = notes.Take();
    return result;
}

} // namespace

std::string_view DescribeImportError(ImportError error) noexcept {
    switch (error) {
        case ImportError::ReadFailed:    return "The file could not be read";
        case ImportError::TooLarge:      return "The file is too large";
        case ImportError::NotRecognized: return "Not a Cadence, TGM or AMC macro file";
        case ImportError::ParseFailed:   return "The macro file is damaged";
        case ImportError::NewerVersion:  return "The macro file is from a newer Cadence version";
        case ImportError::Empty:         return "The file contains no macros";
    }
    return "Import failed";
}

std::string_view DescribeImportFormat(ImportFormat format) noexcept {
    switch (format) {
        case ImportFormat::Cadence: return "Cadence macro file";
        case ImportFormat::Tgm2:    return "TGM project (1.x/2.x)";
        case ImportFormat::Tgm3:    return "TGM project (3.x)";
        case ImportFormat::Amc:     return "AMC script";
    }
    return "Macro file";
}

std::optional<ImportFormat> DetectImportFormat(std::string_view text) {
    if (text.size() > kMaxMacroFileBytes) return std::nullopt;
    const std::string_view body = TrimStart(text);
    if (!body.empty() && body.front() == '{') {
        JsonValue root;
        JsonParser parser(body);
        if (!parser.Parse(root)) return std::nullopt;
        return DetectJson(root);
    }
    const AmcParse amc = ParseAmc(body);
    if (amc.recognized > 0) return ImportFormat::Amc;
    return std::nullopt;
}

std::expected<ImportResult, ImportError> ImportMacros(std::string_view text, std::string_view fallbackName) {
    if (text.size() > kMaxMacroFileBytes) return std::unexpected(ImportError::TooLarge);
    const std::string_view body = TrimStart(text);

    if (!body.empty() && body.front() == '{') {
        JsonValue root;
        JsonParser parser(body);
        if (!parser.Parse(root)) return std::unexpected(ImportError::NotRecognized);
        const auto format = DetectJson(root);
        if (!format) return std::unexpected(ImportError::NotRecognized);

        if (*format == ImportFormat::Cadence) {
            auto project = DeserializeProject(body);
            if (!project) return std::unexpected(FromFileError(project.error()));
            if (project->macros.empty()) return std::unexpected(ImportError::Empty);
            ImportResult result;
            result.format = ImportFormat::Cadence;
            for (auto& m : project->macros) m.enabled = false;
            result.project = std::move(*project);
            return result;
        }
        return ImportTgm(root.AsObject(), *format, fallbackName);
    }

    AmcParse amc = ParseAmc(body);
    if (amc.recognized == 0) return std::unexpected(ImportError::NotRecognized);

    ImportResult result;
    result.format = ImportFormat::Amc;
    Notes notes;
    Macro m;
    m.source  = "amc";
    m.name    = MacroName({}, fallbackName.empty() ? std::string_view("AMC script") : fallbackName, 0);
    m.actions = std::move(amc.actions);
    if (amc.unknown > 0) {
        notes.Add(ImportNoteKind::Dropped, m.name,
                  std::format("Skipped {} AMC line(s) Cadence does not understand, e.g. \"{}\"", amc.unknown, amc.firstUnknown));
    }
    if (amc.truncated) {
        notes.Add(ImportNoteKind::Dropped, m.name, std::format("Only the first {} actions were imported", kMaxActionsPerMacro));
    }
    notes.Add(ImportNoteKind::Info, m.name, "AMC scripts have no trigger: set one in the editor");
    FinishMacro(m, notes);
    result.project.macros.push_back(std::move(m));
    EnsureUniqueIds(result.project);
    result.notes = notes.Take();
    return result;
}

std::expected<ImportResult, ImportError> ImportMacroFile(const std::filesystem::path& path) {
    auto text = ReadMacroTextFile(path, kMaxMacroFileBytes);
    if (!text) return std::unexpected(FromFileError(text.error()));
    // u8string: file names are not limited to the ANSI code page
    const std::u8string stem8 = path.stem().u8string();
    const std::string   stem(stem8.begin(), stem8.end());
    return ImportMacros(*text, stem);
}

} // namespace cadence::macro
