#include "core/MacroFormat.hpp"
#include "core/JsonParser.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <optional>

#ifdef _WIN32
#include <windows.h>
#endif

namespace cadence::macro {

namespace {

constexpr std::string_view kFormatTag = "cadence-macros";

constexpr std::array<std::string_view, 5> kButtonNames{"left", "right", "middle", "x1", "x2"};
constexpr std::array<std::string_view, 3> kPressNames{"press", "down", "up"};
constexpr std::array<std::string_view, 3> kMoveNames{"none", "absolute", "relative"};
constexpr std::array<std::string_view, 4> kTriggerModeNames{"toggle", "hold", "press", "release"};
constexpr std::array<std::string_view, 9> kMouseInputNames{"left", "right", "middle", "x1", "x2",
                                                           "wheelUp", "wheelDown", "wheelLeft", "wheelRight"};
constexpr std::array<std::string_view, 2> kRetriggerNames{"ignore", "restart"};
constexpr std::array<std::string_view, 4> kModNames{"ctrl", "shift", "alt", "win"};
constexpr std::array<std::string_view, 4> kKnownSources{"", "tgm2", "tgm3", "amc"};

template <typename E, size_t N>
std::string_view EnumName(E value, const std::array<std::string_view, N>& names) noexcept {
    const auto i = static_cast<size_t>(value);
    return i < N ? names[i] : names[0];
}

template <typename E, size_t N>
std::optional<E> EnumFromName(std::string_view s, const std::array<std::string_view, N>& names) noexcept {
    for (size_t i = 0; i < N; ++i) {
        if (names[i] == s) return static_cast<E>(i);
    }
    return std::nullopt;
}

template <typename T>
T ClampTo(int64_t v, int64_t lo, int64_t hi) noexcept {
    return static_cast<T>(std::clamp(v, lo, hi));
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------
std::string ModsJson(uint8_t mods) {
    std::string out = "[";
    bool first = true;
    for (size_t i = 0; i < kModNames.size(); ++i) {
        if ((mods & (1u << i)) == 0) continue;
        if (!first) out += ",";
        out += JsonQuote(kModNames[i]);
        first = false;
    }
    out += "]";
    return out;
}

std::string TriggerJson(const Trigger& trigger) {
    if (const auto* k = std::get_if<KeyTrigger>(&trigger)) {
        return std::format(R"({{"type":"key","key":{},"mods":{},"mode":{},"suppress":{}}})",
                           k->vk, ModsJson(k->modifiers), JsonQuote(EnumName(k->mode, kTriggerModeNames)), k->suppress);
    }
    if (const auto* m = std::get_if<MouseTrigger>(&trigger)) {
        return std::format(R"({{"type":"mouse","input":{},"mods":{},"mode":{},"suppress":{}}})",
                           JsonQuote(EnumName(m->input, kMouseInputNames)), ModsJson(m->modifiers),
                           JsonQuote(EnumName(m->mode, kTriggerModeNames)), m->suppress);
    }
    if (const auto* c = std::get_if<ColorTrigger>(&trigger)) {
        const uint16_t hz = SanitizeColorPollHz(c->pollHz);
        std::string out = std::format(R"({{"type":"color","x":{},"y":{},"cursor":{})", c->x, c->y, c->useCursor);
        if (c->windowRelative) {
            double xp = std::isfinite(c->xPct) ? std::clamp(c->xPct, 0.0, 1.0) : 0.5;
            double yp = std::isfinite(c->yPct) ? std::clamp(c->yPct, 0.0, 1.0) : 0.5;
            if (xp == 0.0) xp = 0.0; // normalize IEEE-754 -0.0
            if (yp == 0.0) yp = 0.0;
            out += std::format(R"(,"windowRelative":true,"xPct":{:.4f},"yPct":{:.4f})", xp, yp);
        }
        out += std::format(R"(,"color":"#{:06X}","tolerance":{},"when":{},"once":{})",
                           c->rgb & 0xFFFFFFu, c->tolerance, JsonQuote(c->whenMatches ? "matches" : "differs"), c->once);
        if (hz != 30) {
            out += std::format(R"(,"pollHz":{})", hz);
        }
        out += "}";
        return out;
    }
    return R"({"type":"none"})";
}

void AppendActions(std::string& out, const std::vector<Action>& actions, int indent);

std::string ActionJson(const Action& action, int indent) {
    struct Visitor {
        int level;
        std::string operator()(const MouseMoveAction& a) const {
            if (a.mode == MoveMode::Absolute && a.windowRelative) {
                double xp = std::isfinite(a.xPct) ? std::clamp(a.xPct, 0.0, 1.0) : 0.5;
                double yp = std::isfinite(a.yPct) ? std::clamp(a.yPct, 0.0, 1.0) : 0.5;
                if (xp == 0.0) xp = 0.0;
                if (yp == 0.0) yp = 0.0;
                return std::format(R"({{"type":"move","mode":{},"x":{},"y":{},"duration":{},"windowRelative":true,"xPct":{:.4f},"yPct":{:.4f}}})",
                                   JsonQuote(EnumName(a.mode, kMoveNames)), a.x, a.y, a.durationMs, xp, yp);
            }
            return std::format(R"({{"type":"move","mode":{},"x":{},"y":{},"duration":{}}})",
                               JsonQuote(EnumName(a.mode, kMoveNames)), a.x, a.y, a.durationMs);
        }
        std::string operator()(const MouseButtonAction& a) const {
            if (a.move == MoveMode::Absolute && a.windowRelative) {
                double xp = std::isfinite(a.xPct) ? std::clamp(a.xPct, 0.0, 1.0) : 0.5;
                double yp = std::isfinite(a.yPct) ? std::clamp(a.yPct, 0.0, 1.0) : 0.5;
                if (xp == 0.0) xp = 0.0;
                if (yp == 0.0) yp = 0.0;
                return std::format(R"({{"type":"mouse","button":{},"mode":{},"move":{},"x":{},"y":{},"hold":{},"windowRelative":true,"xPct":{:.4f},"yPct":{:.4f}}})",
                                   JsonQuote(EnumName(a.button, kButtonNames)), JsonQuote(EnumName(a.mode, kPressNames)),
                                   JsonQuote(EnumName(a.move, kMoveNames)), a.x, a.y, a.holdMs, xp, yp);
            }
            return std::format(R"({{"type":"mouse","button":{},"mode":{},"move":{},"x":{},"y":{},"hold":{}}})",
                               JsonQuote(EnumName(a.button, kButtonNames)), JsonQuote(EnumName(a.mode, kPressNames)),
                               JsonQuote(EnumName(a.move, kMoveNames)), a.x, a.y, a.holdMs);
        }
        std::string operator()(const MouseWheelAction& a) const {
            return std::format(R"({{"type":"wheel","delta":{},"horizontal":{}}})", a.delta, a.horizontal);
        }
        std::string operator()(const KeyAction& a) const {
            return std::format(R"({{"type":"key","key":{},"mode":{},"mods":{},"hold":{},"scanCode":{}}})",
                               a.vk, JsonQuote(EnumName(a.mode, kPressNames)), ModsJson(a.modifiers), a.holdMs, a.scanCode);
        }
        std::string operator()(const TextAction& a) const {
            return std::format(R"({{"type":"text","text":{}}})", JsonQuote(a.text));
        }
        std::string operator()(const WaitAction& a) const {
            return std::format(R"({{"type":"wait","min":{},"max":{}}})", a.minMs, a.maxMs);
        }
        std::string operator()(const CommentAction& a) const {
            return std::format(R"({{"type":"comment","text":{}}})", JsonQuote(a.text));
        }
        std::string operator()(const GroupAction& a) const {
            std::string s = std::format(R"({{"type":"group","repeat":{},"actions":[)", a.repeat);
            AppendActions(s, a.actions, level + 1);
            s += "]}";
            return s;
        }
    };
    return std::visit(Visitor{indent}, action.data);
}

void AppendActions(std::string& out, const std::vector<Action>& actions, int indent) {
    if (actions.empty()) return;
    const std::string pad(static_cast<size_t>(indent) * 2, ' ');
    const std::string closePad(static_cast<size_t>(indent - 1) * 2, ' ');
    for (size_t i = 0; i < actions.size(); ++i) {
        out += "\n";
        out += pad;
        out += ActionJson(actions[i], indent);
        if (i + 1 < actions.size()) out += ",";
    }
    out += "\n";
    out += closePad;
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------
const JsonValue* Field(const JsonObject& o, const char* key) {
    const auto it = o.find(key);
    return it != o.end() ? &it->second : nullptr;
}

int64_t GetInt(const JsonObject& o, const char* key, int64_t fallback, int64_t lo, int64_t hi) {
    const JsonValue* v = Field(o, key);
    if (!v || !v->IsNumber()) return std::clamp(fallback, lo, hi);
    const double d = std::trunc(v->AsDouble());
    if (d <= static_cast<double>(lo)) return lo;
    if (d >= static_cast<double>(hi)) return hi;
    return static_cast<int64_t>(d);
}

bool GetBool(const JsonObject& o, const char* key, bool fallback) {
    const JsonValue* v = Field(o, key);
    return (v && v->IsBool()) ? v->AsBool() : fallback;
}

std::string GetString(const JsonObject& o, const char* key) {
    const JsonValue* v = Field(o, key);
    return (v && v->IsString()) ? v->AsString() : std::string{};
}

// Missing: keeps the default and succeeds. Present but unknown: fails.
template <typename E, size_t N>
bool GetEnum(const JsonObject& o, const char* key, const std::array<std::string_view, N>& names, E& out) {
    const JsonValue* v = Field(o, key);
    if (!v) return true;
    if (!v->IsString()) return false;
    const auto e = EnumFromName<E>(v->AsString(), names);
    if (!e) return false;
    out = *e;
    return true;
}

bool GetMods(const JsonObject& o, uint8_t& out) {
    const JsonValue* v = Field(o, "mods");
    out = 0;
    if (!v) return true;
    if (!v->IsArray()) return false;
    for (const auto& item : v->AsArray()) {
        if (!item.IsString()) return false;
        bool known = false;
        for (size_t i = 0; i < kModNames.size(); ++i) {
            if (item.AsString() == kModNames[i]) {
                out = static_cast<uint8_t>(out | (1u << i));
                known = true;
            }
        }
        if (!known) return false;
    }
    return true;
}

bool ValidVk(int64_t vk) noexcept {
    return vk >= 1 && vk <= 254;
}

std::optional<uint32_t> ParseHexColor(std::string_view s) noexcept {
    if (s.size() != 7 || s[0] != '#') return std::nullopt;
    uint32_t v = 0;
    for (size_t i = 1; i < 7; ++i) {
        const char c = s[i];
        uint32_t d = 0;
        if (c >= '0' && c <= '9')      d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else return std::nullopt;
        v = (v << 4) | d;
    }
    return v;
}

std::optional<MacroFileError> ParseTrigger(const JsonValue* v, Trigger& out) {
    out = NoTrigger{};
    if (!v) return std::nullopt;
    if (!v->IsObject()) return MacroFileError::ParseFailed;
    const auto& o = v->AsObject();
    const std::string type = GetString(o, "type");
    if (type == "none") return std::nullopt;
    if (type == "key") {
        KeyTrigger k;
        const int64_t vk = GetInt(o, "key", 0, 0, 65535);
        if (!ValidVk(vk)) return MacroFileError::ParseFailed;
        k.vk = static_cast<uint16_t>(vk);
        if (!GetMods(o, k.modifiers) || !GetEnum(o, "mode", kTriggerModeNames, k.mode)) return MacroFileError::ParseFailed;
        k.suppress = GetBool(o, "suppress", false);
        out = k;
        return std::nullopt;
    }
    if (type == "mouse") {
        MouseTrigger m;
        if (!Field(o, "input")) return MacroFileError::ParseFailed;
        if (!GetEnum(o, "input", kMouseInputNames, m.input) || !GetMods(o, m.modifiers) ||
            !GetEnum(o, "mode", kTriggerModeNames, m.mode)) {
            return MacroFileError::ParseFailed;
        }
        m.suppress = GetBool(o, "suppress", false);
        out = m;
        return std::nullopt;
    }
    if (type == "color") {
        ColorTrigger c;
        c.x              = ClampTo<int32_t>(GetInt(o, "x", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        c.y              = ClampTo<int32_t>(GetInt(o, "y", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        c.useCursor      = GetBool(o, "cursor", false);
        c.windowRelative = GetBool(o, "windowRelative", false);
        if (const JsonValue* xp = Field(o, "xPct"); xp && xp->IsNumber() && std::isfinite(xp->AsDouble())) {
            c.xPct = std::clamp(xp->AsDouble(), 0.0, 1.0);
        }
        if (const JsonValue* yp = Field(o, "yPct"); yp && yp->IsNumber() && std::isfinite(yp->AsDouble())) {
            c.yPct = std::clamp(yp->AsDouble(), 0.0, 1.0);
        }
        const auto rgb = ParseHexColor(GetString(o, "color"));
        if (!rgb) return MacroFileError::ParseFailed;
        c.rgb       = *rgb;
        c.tolerance = ClampTo<uint8_t>(GetInt(o, "tolerance", 0, 0, kMaxTolerance), 0, kMaxTolerance);
        const std::string when = GetString(o, "when");
        if (!when.empty() && when != "matches" && when != "differs") return MacroFileError::ParseFailed;
        c.whenMatches = (when != "differs");
        c.once        = GetBool(o, "once", false);
        c.pollHz      = SanitizeColorPollHz(ClampTo<uint16_t>(GetInt(o, "pollHz", 30, 1, 1000), 1, 1000));
        out = c;
        return std::nullopt;
    }
    return MacroFileError::ParseFailed;
}

std::optional<MacroFileError> ParseActions(const JsonValue* v, int depth, size_t& count, std::vector<Action>& out);

std::optional<MacroFileError> ParseAction(const JsonObject& o, int depth, size_t& count, Action& out) {
    const std::string type = GetString(o, "type");
    if (type == "move") {
        MouseMoveAction a;
        if (!GetEnum(o, "mode", kMoveNames, a.mode) || a.mode == MoveMode::None) return MacroFileError::ParseFailed;
        a.x              = ClampTo<int32_t>(GetInt(o, "x", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        a.y              = ClampTo<int32_t>(GetInt(o, "y", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        a.durationMs     = ClampTo<uint32_t>(GetInt(o, "duration", 0, 0, kMaxMoveDurationMs), 0, kMaxMoveDurationMs);
        a.windowRelative = (a.mode == MoveMode::Absolute) && GetBool(o, "windowRelative", false);
        if (const JsonValue* xp = Field(o, "xPct"); xp && xp->IsNumber() && std::isfinite(xp->AsDouble())) {
            a.xPct = std::clamp(xp->AsDouble(), 0.0, 1.0);
        }
        if (const JsonValue* yp = Field(o, "yPct"); yp && yp->IsNumber() && std::isfinite(yp->AsDouble())) {
            a.yPct = std::clamp(yp->AsDouble(), 0.0, 1.0);
        }
        out.data = a;
    } else if (type == "mouse") {
        MouseButtonAction a;
        if (!GetEnum(o, "button", kButtonNames, a.button) || !GetEnum(o, "mode", kPressNames, a.mode) ||
            !GetEnum(o, "move", kMoveNames, a.move)) {
            return MacroFileError::ParseFailed;
        }
        a.x              = ClampTo<int32_t>(GetInt(o, "x", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        a.y              = ClampTo<int32_t>(GetInt(o, "y", 0, -kMaxCoordinate, kMaxCoordinate), -kMaxCoordinate, kMaxCoordinate);
        a.holdMs         = ClampTo<uint32_t>(GetInt(o, "hold", 0, 0, kMaxHoldMs), 0, kMaxHoldMs);
        a.windowRelative = (a.move == MoveMode::Absolute) && GetBool(o, "windowRelative", false);
        if (const JsonValue* xp = Field(o, "xPct"); xp && xp->IsNumber() && std::isfinite(xp->AsDouble())) {
            a.xPct = std::clamp(xp->AsDouble(), 0.0, 1.0);
        }
        if (const JsonValue* yp = Field(o, "yPct"); yp && yp->IsNumber() && std::isfinite(yp->AsDouble())) {
            a.yPct = std::clamp(yp->AsDouble(), 0.0, 1.0);
        }
        out.data = a;
    } else if (type == "wheel") {
        MouseWheelAction a;
        a.delta      = ClampTo<int32_t>(GetInt(o, "delta", 120, -kMaxWheelDelta, kMaxWheelDelta), -kMaxWheelDelta, kMaxWheelDelta);
        a.horizontal = GetBool(o, "horizontal", false);
        out.data = a;
    } else if (type == "key") {
        KeyAction a;
        const int64_t vk = GetInt(o, "key", 0, 0, 65535);
        if (!ValidVk(vk)) return MacroFileError::ParseFailed;
        a.vk = static_cast<uint16_t>(vk);
        if (!GetEnum(o, "mode", kPressNames, a.mode) || !GetMods(o, a.modifiers)) return MacroFileError::ParseFailed;
        a.holdMs   = ClampTo<uint32_t>(GetInt(o, "hold", 0, 0, kMaxHoldMs), 0, kMaxHoldMs);
        a.scanCode = GetBool(o, "scanCode", true);
        out.data = a;
    } else if (type == "text") {
        out.data = TextAction{GetString(o, "text")};
    } else if (type == "wait") {
        WaitAction a;
        a.minMs = ClampTo<uint32_t>(GetInt(o, "min", 0, 0, kMaxWaitMs), 0, kMaxWaitMs);
        a.maxMs = ClampTo<uint32_t>(GetInt(o, "max", a.minMs, 0, kMaxWaitMs), 0, kMaxWaitMs);
        out.data = a;
    } else if (type == "comment") {
        out.data = CommentAction{GetString(o, "text")};
    } else if (type == "group") {
        if (depth + 1 > kMaxGroupDepth) return MacroFileError::LimitExceeded;
        GroupAction g;
        g.repeat = ClampTo<uint32_t>(GetInt(o, "repeat", 1, 0, kMaxRepeat), 0, kMaxRepeat);
        if (auto err = ParseActions(Field(o, "actions"), depth + 1, count, g.actions)) return err;
        out.data = std::move(g);
    } else {
        return MacroFileError::ParseFailed;
    }
    return std::nullopt;
}

std::optional<MacroFileError> ParseActions(const JsonValue* v, int depth, size_t& count, std::vector<Action>& out) {
    if (!v) return std::nullopt;
    if (!v->IsArray()) return MacroFileError::ParseFailed;
    const auto& arr = v->AsArray();
    const size_t remaining = count < kMaxActionsPerMacro ? (kMaxActionsPerMacro - count) : 0;
    out.reserve(std::min(arr.size(), remaining));
    for (const auto& item : arr) {
        if (++count > kMaxActionsPerMacro) return MacroFileError::LimitExceeded;
        if (!item.IsObject()) return MacroFileError::ParseFailed;
        Action a;
        if (auto err = ParseAction(item.AsObject(), depth, count, a)) return err;
        out.push_back(std::move(a));
    }
    return std::nullopt;
}

void NormalizeActions(std::vector<Action>& actions, int depth) {
    for (auto& action : actions) {
        if (auto* m = std::get_if<MouseMoveAction>(&action.data)) {
            if (m->mode == MoveMode::None) m->mode = MoveMode::Relative;
            m->x              = std::clamp(m->x, -kMaxCoordinate, kMaxCoordinate);
            m->y              = std::clamp(m->y, -kMaxCoordinate, kMaxCoordinate);
            m->durationMs     = std::min(m->durationMs, kMaxMoveDurationMs);
            m->windowRelative = m->windowRelative && (m->mode == MoveMode::Absolute);
            m->xPct           = std::isfinite(m->xPct) ? std::clamp(m->xPct, 0.0, 1.0) : 0.5;
            m->yPct           = std::isfinite(m->yPct) ? std::clamp(m->yPct, 0.0, 1.0) : 0.5;
            if (m->xPct == 0.0) m->xPct = 0.0;
            if (m->yPct == 0.0) m->yPct = 0.0;
        } else if (auto* b = std::get_if<MouseButtonAction>(&action.data)) {
            b->x              = std::clamp(b->x, -kMaxCoordinate, kMaxCoordinate);
            b->y              = std::clamp(b->y, -kMaxCoordinate, kMaxCoordinate);
            b->holdMs         = std::min(b->holdMs, kMaxHoldMs);
            b->windowRelative = b->windowRelative && (b->move == MoveMode::Absolute);
            b->xPct           = std::isfinite(b->xPct) ? std::clamp(b->xPct, 0.0, 1.0) : 0.5;
            b->yPct           = std::isfinite(b->yPct) ? std::clamp(b->yPct, 0.0, 1.0) : 0.5;
            if (b->xPct == 0.0) b->xPct = 0.0;
            if (b->yPct == 0.0) b->yPct = 0.0;
        } else if (auto* w = std::get_if<MouseWheelAction>(&action.data)) {
            w->delta = std::clamp(w->delta, -kMaxWheelDelta, kMaxWheelDelta);
        } else if (auto* k = std::get_if<KeyAction>(&action.data)) {
            k->modifiers = static_cast<uint8_t>(k->modifiers & kModAll);
            k->holdMs    = std::min(k->holdMs, kMaxHoldMs);
        } else if (auto* t = std::get_if<TextAction>(&action.data)) {
            t->text = SanitizeText(t->text, kMaxTextBytes, true);
        } else if (auto* wt = std::get_if<WaitAction>(&action.data)) {
            wt->minMs = std::min(wt->minMs, kMaxWaitMs);
            wt->maxMs = std::clamp(wt->maxMs, wt->minMs, kMaxWaitMs);
        } else if (auto* c = std::get_if<CommentAction>(&action.data)) {
            c->text = SanitizeText(c->text, kMaxCommentBytes, true);
        } else if (auto* g = std::get_if<GroupAction>(&action.data)) {
            g->repeat = std::min(g->repeat, kMaxRepeat);
            if (depth < kMaxGroupDepth) NormalizeActions(g->actions, depth + 1);
        }
    }
}

} // namespace

std::string_view DescribeMacroFileError(MacroFileError error) noexcept {
    switch (error) {
        case MacroFileError::NotFound:      return "Macro file not found";
        case MacroFileError::ReadFailed:    return "Macro file could not be read";
        case MacroFileError::TooLarge:      return "Macro file is too large";
        case MacroFileError::ParseFailed:   return "Not a valid Cadence macro file";
        case MacroFileError::NewerVersion:  return "Macro file is from a newer Cadence version";
        case MacroFileError::LimitExceeded: return "Too many macros, actions or nested groups";
        case MacroFileError::WriteFailed:   return "Macro file could not be saved";
    }
    return "Macro file error";
}

void NormalizeMacro(Macro& macro) {
    macro.name = SanitizeText(macro.name, kMaxNameBytes, false);
    if (macro.name.empty()) macro.name = "Macro";
    if (std::find(kKnownSources.begin(), kKnownSources.end(), macro.source) == kKnownSources.end()) {
        macro.source.clear();
    }

    auto& opt = macro.options;
    opt.speed           = std::isfinite(opt.speed) ? std::clamp(opt.speed, kMinSpeed, kMaxSpeed) : 1.0;
    opt.inputsPerSecond = std::min(opt.inputsPerSecond, kMaxInputsPerSecond);
    opt.maxRuns         = std::min(opt.maxRuns, kMaxRuns);

    if (auto* k = std::get_if<KeyTrigger>(&macro.trigger)) {
        k->modifiers = static_cast<uint8_t>(k->modifiers & kModAll);
    } else if (auto* m = std::get_if<MouseTrigger>(&macro.trigger)) {
        m->modifiers = static_cast<uint8_t>(m->modifiers & kModAll);
    } else if (auto* c = std::get_if<ColorTrigger>(&macro.trigger)) {
        c->x         = std::clamp(c->x, -kMaxCoordinate, kMaxCoordinate);
        c->y         = std::clamp(c->y, -kMaxCoordinate, kMaxCoordinate);
        c->xPct      = std::isfinite(c->xPct) ? std::clamp(c->xPct, 0.0, 1.0) : 0.5;
        c->yPct      = std::isfinite(c->yPct) ? std::clamp(c->yPct, 0.0, 1.0) : 0.5;
        if (c->xPct == 0.0) c->xPct = 0.0;
        if (c->yPct == 0.0) c->yPct = 0.0;
        c->rgb      &= 0xFFFFFFu;
        c->tolerance = std::min(c->tolerance, kMaxTolerance);
        c->pollHz    = SanitizeColorPollHz(c->pollHz);
    }
    NormalizeActions(macro.actions, 0);
}

bool WithinLimits(const Macro& macro) noexcept {
    return GroupDepth(macro.actions) <= kMaxGroupDepth && CountActions(macro.actions) <= kMaxActionsPerMacro;
}

std::string SerializeProject(const MacroProject& project) {
    std::string out = std::format("{{\n  \"format\": {},\n  \"version\": {},\n  \"macros\": [", JsonQuote(kFormatTag), kMacroFormatVersion);
    for (size_t i = 0; i < project.macros.size(); ++i) {
        const Macro& m = project.macros[i];
        const auto& o  = m.options;
        const double safeSpeed = std::isfinite(o.speed) ? std::clamp(o.speed, kMinSpeed, kMaxSpeed) : 1.0;
        out += std::format("\n    {{\n      \"id\": {},\n      \"name\": {},\n      \"enabled\": {},\n      \"source\": {},\n"
                           "      \"trigger\": {},\n"
                           "      \"options\": {{\"speed\":{},\"inputsPerSecond\":{},\"maxRuns\":{},\"retrigger\":{}}},\n"
                           "      \"actions\": [",
                           JsonQuote(m.id), JsonQuote(m.name), m.enabled, JsonQuote(m.source), TriggerJson(m.trigger),
                           safeSpeed, o.inputsPerSecond, o.maxRuns, JsonQuote(EnumName(o.retrigger, kRetriggerNames)));
        AppendActions(out, m.actions, 4);
        out += "]\n    }";
        if (i + 1 < project.macros.size()) out += ",";
    }
    out += project.macros.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return out;
}

std::expected<MacroProject, MacroFileError> DeserializeProject(std::string_view json) {
    if (json.size() > kMaxMacroFileBytes) return std::unexpected(MacroFileError::TooLarge);
    JsonValue root;
    JsonParser parser(json);
    if (!parser.Parse(root) || !root.IsObject()) return std::unexpected(MacroFileError::ParseFailed);
    const auto& r = root.AsObject();
    if (GetString(r, "format") != kFormatTag) return std::unexpected(MacroFileError::ParseFailed);
    const JsonValue* version = Field(r, "version");
    if (!version || !version->IsNumber() || version->AsDouble() < 1.0) return std::unexpected(MacroFileError::ParseFailed);
    if (version->AsDouble() > static_cast<double>(kMacroFormatVersion)) return std::unexpected(MacroFileError::NewerVersion);

    const JsonValue* macros = Field(r, "macros");
    if (!macros || !macros->IsArray()) return std::unexpected(MacroFileError::ParseFailed);
    if (macros->AsArray().size() > kMaxMacros) return std::unexpected(MacroFileError::LimitExceeded);

    MacroProject project;
    project.macros.reserve(macros->AsArray().size());
    for (const auto& item : macros->AsArray()) {
        if (!item.IsObject()) return std::unexpected(MacroFileError::ParseFailed);
        const auto& o = item.AsObject();
        Macro m;
        m.id      = GetString(o, "id");
        m.name    = GetString(o, "name");
        m.enabled = GetBool(o, "enabled", false);
        m.source  = GetString(o, "source");
        if (auto err = ParseTrigger(Field(o, "trigger"), m.trigger)) return std::unexpected(*err);

        if (const JsonValue* opt = Field(o, "options")) {
            if (!opt->IsObject()) return std::unexpected(MacroFileError::ParseFailed);
            const auto& oo = opt->AsObject();
            if (const JsonValue* sp = Field(oo, "speed"); sp && sp->IsNumber()) m.options.speed = sp->AsDouble();
            m.options.inputsPerSecond = ClampTo<uint32_t>(GetInt(oo, "inputsPerSecond", 0, 0, kMaxInputsPerSecond), 0, kMaxInputsPerSecond);
            m.options.maxRuns         = ClampTo<uint32_t>(GetInt(oo, "maxRuns", 0, 0, kMaxRuns), 0, kMaxRuns);
            if (!GetEnum(oo, "retrigger", kRetriggerNames, m.options.retrigger)) return std::unexpected(MacroFileError::ParseFailed);
        }

        size_t count = 0;
        if (auto err = ParseActions(Field(o, "actions"), 0, count, m.actions)) return std::unexpected(*err);
        NormalizeMacro(m);
        project.macros.push_back(std::move(m));
    }
    EnsureUniqueIds(project);
    return project;
}

std::expected<std::string, MacroFileError> ReadMacroTextFile(const std::filesystem::path& path, uintmax_t maxBytes) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return std::unexpected(ec ? MacroFileError::ReadFailed : MacroFileError::NotFound);
    }
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::unexpected(MacroFileError::ReadFailed);
    if (size > maxBytes) return std::unexpected(MacroFileError::TooLarge);

    std::ifstream in(path, std::ios::binary);
    if (!in) return std::unexpected(MacroFileError::ReadFailed);
    std::string text(static_cast<size_t>(size), '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!in && !in.eof()) return std::unexpected(MacroFileError::ReadFailed);
    text.resize(static_cast<size_t>(in.gcount()));
    // A UTF-8 byte order mark (Notepad) is not part of the JSON text
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    return text;
}

std::expected<MacroProject, MacroFileError> LoadProjectFile(const std::filesystem::path& path) {
    auto text = ReadMacroTextFile(path);
    if (!text) return std::unexpected(text.error());
    return DeserializeProject(*text);
}

std::expected<void, MacroFileError> SaveProjectFile(const std::filesystem::path& path, const MacroProject& project) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);

    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) return std::unexpected(MacroFileError::WriteFailed);
        const std::string payload = SerializeProject(project);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmpPath, ec);
            return std::unexpected(MacroFileError::WriteFailed);
        }
    }
#ifdef _WIN32
    const bool replaced = MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
#else
    std::filesystem::rename(tmpPath, path, ec);
    const bool replaced = !ec;
#endif
    if (!replaced) {
        std::filesystem::remove(tmpPath, ec);
        return std::unexpected(MacroFileError::WriteFailed);
    }
    return {};
}

} // namespace cadence::macro
