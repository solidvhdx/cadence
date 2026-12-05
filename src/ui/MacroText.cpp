#include "ui/MacroText.hpp"

#include "core/StringUtil.hpp"
#include "core/Types.hpp"

#include <cmath>
#include <format>

namespace cadence::ui {

namespace {

std::wstring KeyName(uint16_t vk, uint8_t mods) {
    return ModifierPrefix(mods) + FormatVkName(vk);
}

std::wstring Position(macro::MoveMode mode, int32_t x, int32_t y, bool windowRelative = false, double xPct = 0.5, double yPct = 0.5) {
    if (mode == macro::MoveMode::Absolute) {
        if (windowRelative) return std::format(L" at Win {:.0f}%, {:.0f}%", xPct * 100.0, yPct * 100.0);
        return std::format(L" at {}, {}", x, y);
    }
    if (mode == macro::MoveMode::Relative) return std::format(L" moved by {:+}, {:+}", x, y);
    return {};
}

std::wstring Quoted(const std::string& utf8, size_t maxChars) {
    std::wstring s = Utf8ToWide(utf8);
    for (auto& c : s) {
        if (c == L'\n' || c == L'\r' || c == L'\t') c = L' ';
    }
    if (s.size() > maxChars) {
        s.resize(maxChars);
        if (!s.empty() && IS_HIGH_SURROGATE(s.back())) s.pop_back();
        s += L"…";
    }
    return L"\"" + s + L"\"";
}

} // namespace

std::wstring ModifierPrefix(uint8_t mods) {
    std::wstring s;
    if (mods & macro::kModCtrl)  s += L"Ctrl+";
    if (mods & macro::kModShift) s += L"Shift+";
    if (mods & macro::kModAlt)   s += L"Alt+";
    if (mods & macro::kModWin)   s += L"Win+";
    return s;
}

std::wstring MouseInputLabel(macro::MouseInput input) {
    switch (input) {
        case macro::MouseInput::Left:       return L"Left click";
        case macro::MouseInput::Right:      return L"Right click";
        case macro::MouseInput::Middle:     return L"Middle";
        case macro::MouseInput::X1:         return L"Mouse 4";
        case macro::MouseInput::X2:         return L"Mouse 5";
        case macro::MouseInput::WheelUp:    return L"Wheel up";
        case macro::MouseInput::WheelDown:  return L"Wheel down";
        case macro::MouseInput::WheelLeft:  return L"Wheel left";
        case macro::MouseInput::WheelRight: return L"Wheel right";
    }
    return L"Mouse";
}

std::wstring MouseButtonLabel(macro::MouseButtonId button) {
    switch (button) {
        case macro::MouseButtonId::Left:   return L"Left";
        case macro::MouseButtonId::Right:  return L"Right";
        case macro::MouseButtonId::Middle: return L"Middle";
        case macro::MouseButtonId::X1:     return L"Mouse 4";
        case macro::MouseButtonId::X2:     return L"Mouse 5";
    }
    return L"Left";
}

std::wstring TriggerLabel(const macro::Macro& m) {
    if (const auto* k = std::get_if<macro::KeyTrigger>(&m.trigger)) return KeyName(k->vk, k->modifiers);
    if (const auto* t = std::get_if<macro::MouseTrigger>(&m.trigger)) return ModifierPrefix(t->modifiers) + MouseInputLabel(t->input);
    if (const auto* c = std::get_if<macro::ColorTrigger>(&m.trigger)) {
        return std::format(L"Color #{:06X}", c->rgb & 0xFFFFFFu);
    }
    return L"No trigger";
}

std::wstring TriggerModeLabel(macro::TriggerMode mode) {
    switch (mode) {
        case macro::TriggerMode::Toggle:    return L"Toggle";
        case macro::TriggerMode::Hold:      return L"Hold";
        case macro::TriggerMode::OnPress:   return L"On press";
        case macro::TriggerMode::OnRelease: return L"On release";
    }
    return L"Toggle";
}

std::optional<macro::TriggerMode> TriggerModeOf(const macro::Macro& m) {
    if (const auto* k = std::get_if<macro::KeyTrigger>(&m.trigger)) return k->mode;
    if (const auto* t = std::get_if<macro::MouseTrigger>(&m.trigger)) return t->mode;
    return std::nullopt;
}

std::wstring ActionCountLabel(size_t n) {
    return n == 1 ? L"1 action" : std::format(L"{} actions", n);
}

std::wstring DurationLabel(double ms) {
    if (!std::isfinite(ms) || ms < 0.0) ms = 0.0;
    if (ms >= 3.1536e12) return L"> 100 years"; // avoids llround overflow on deeply nested repeat groups
    const auto roundedMs = static_cast<uint64_t>(std::llround(ms));
    if (roundedMs < 1000) return std::format(L"{} ms", roundedMs);
    if (ms < 59'950.0) {
        const double s = ms / 1000.0;
        return s < 10.0 ? std::format(L"{:.2f} s", s) : std::format(L"{:.1f} s", s);
    }
    const auto totalS = static_cast<uint64_t>(std::llround(ms / 1000.0));
    if (totalS < 3600) return std::format(L"{} min {} s", totalS / 60, totalS % 60);
    return std::format(L"{} h {} min", totalS / 3600, (totalS / 60) % 60);
}

std::wstring DescribeAction(const macro::Action& action) {
    using namespace macro;
    if (const auto* k = std::get_if<KeyAction>(&action.data)) {
        const std::wstring key = KeyName(k->vk, k->modifiers);
        if (k->mode == PressMode::Down) return key + L" down";
        if (k->mode == PressMode::Up) return key + L" up";
        return k->holdMs > 0 ? std::format(L"Press {} (hold {})", key, DurationLabel(k->holdMs)) : L"Press " + key;
    }
    if (const auto* b = std::get_if<MouseButtonAction>(&action.data)) {
        std::wstring s = MouseButtonLabel(b->button);
        if (b->mode == PressMode::Down) s += L" down";
        else if (b->mode == PressMode::Up) s += L" up";
        else s += L" click";
        s += Position(b->move, b->x, b->y, b->windowRelative, b->xPct, b->yPct);
        if (b->mode == PressMode::Press && b->holdMs > 0) s += std::format(L" (hold {})", DurationLabel(b->holdMs));
        return s;
    }
    if (const auto* m = std::get_if<MouseMoveAction>(&action.data)) {
        std::wstring s = (m->mode == MoveMode::Relative)
            ? std::format(L"Move by {:+}, {:+}", m->x, m->y)
            : (m->windowRelative ? std::format(L"Move to Win {:.0f}%, {:.0f}%", m->xPct * 100.0, m->yPct * 100.0)
                                 : std::format(L"Move to {}, {}", m->x, m->y));
        if (m->durationMs > 0) s += std::format(L" in {}", DurationLabel(m->durationMs));
        return s;
    }
    if (const auto* w = std::get_if<MouseWheelAction>(&action.data)) {
        const int32_t notches = std::max<int32_t>(1, std::abs(w->delta) / 120);
        const wchar_t* dir = w->horizontal ? (w->delta >= 0 ? L"right" : L"left") : (w->delta >= 0 ? L"up" : L"down");
        if (std::abs(w->delta) % 120 != 0) return std::format(L"Scroll {} by {}", dir, std::abs(w->delta));
        return std::format(L"Scroll {} {}", dir, notches);
    }
    if (const auto* t = std::get_if<TextAction>(&action.data)) {
        return L"Type " + Quoted(t->text, 48);
    }
    if (const auto* w = std::get_if<WaitAction>(&action.data)) {
        if (w->maxMs > w->minMs) return std::format(L"Wait {} to {}", DurationLabel(w->minMs), DurationLabel(w->maxMs));
        return L"Wait " + DurationLabel(w->minMs);
    }
    if (const auto* c = std::get_if<CommentAction>(&action.data)) {
        return c->text.empty() ? std::wstring(L"Note") : Utf8ToWide(c->text);
    }
    if (const auto* g = std::get_if<GroupAction>(&action.data)) {
        const std::wstring inner = ActionCountLabel(CountActions(g->actions));
        if (g->repeat == 0) return L"Repeat until stopped (" + inner + L")";
        if (g->repeat == 1) return L"Group (" + inner + L")";
        return std::format(L"Repeat {} times ({})", g->repeat, inner);
    }
    return L"Action";
}

ActionBadge BadgeFor(const macro::Action& action) {
    using namespace macro;
    switch (action.data.index()) {
        case 0: return {L"MOVE", HexColor(0x7FA0F7)};
        case 1: return {L"CLICK", HexColor(0x7FA0F7)};
        case 2: return {L"WHEEL", HexColor(0x7FA0F7)};
        case 3: return {L"KEY", HexColor(0xB79CFF)};
        case 4: return {L"TEXT", HexColor(0x34D399)};
        case 5: return {L"WAIT", HexColor(0xF5B342)};
        case 6: return {L"NOTE", HexColor(0x8A8A99)};
        case 7: return {L"GROUP", HexColor(0xE5E5EA)};
        default: break;
    }
    return {L"", HexColor(0x8A8A99)};
}

} // namespace cadence::ui
