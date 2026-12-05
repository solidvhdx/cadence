#include "ui/MacroEditor.hpp"
#include "ui/MacroEditorLayout.hpp"
#include "ui/MacroText.hpp"
#include "ui/UiHelpers.hpp"

#include "core/MacroEngine.hpp"
#include "core/StringUtil.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

// Drawing the editor and placing its controls. Every control registers what a click on it does.

namespace cadence::ui {

using namespace editor;

namespace {

std::optional<int64_t> ParseInt(const std::wstring& s) {
    std::string a;
    for (wchar_t c : s) {
        if (c == L' ') continue;
        if (c > 127) return std::nullopt;
        a.push_back(static_cast<char>(c));
    }
    int64_t v = 0;
    const auto r = std::from_chars(a.data(), a.data() + a.size(), v);
    if (r.ec != std::errc{} || r.ptr != a.data() + a.size() || a.empty()) return std::nullopt;
    return v;
}

std::optional<double> ParseDecimal(const std::wstring& s) {
    std::string a;
    for (wchar_t c : s) {
        if (c == L' ') continue;
        if (c > 127) return std::nullopt;
        a.push_back(c == L',' ? '.' : static_cast<char>(c));
    }
    double v = 0.0;
    const auto r = std::from_chars(a.data(), a.data() + a.size(), v);
    if (r.ec != std::errc{} || r.ptr != a.data() + a.size() || a.empty() || !std::isfinite(v)) return std::nullopt;
    return v;
}

template <typename T>
T Clamp64(int64_t v, int64_t lo, int64_t hi) {
    return static_cast<T>(std::clamp(v, lo, hi));
}

std::wstring Trimmed(double v) {
    std::wstring s = std::format(L"{:.2f}", v);
    while (!s.empty() && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    return s;
}

std::wstring Ms(uint32_t ms) { return std::format(L"{} ms", ms); }

// New lines are edited as a visible return arrow
constexpr wchar_t kReturnArrow = L'↵';

std::wstring ToField(const std::string& utf8, bool keepTabs = false) {
    std::wstring s = Utf8ToWide(utf8);
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c == L'\r') continue;
        if (c == L'\n') out.push_back(kReturnArrow);
        else if (c == L'\t') out.push_back(keepTabs ? L'\t' : L' ');
        else out.push_back(c);
    }
    return out;
}

uint8_t ModifierBitForVk(uint16_t vk) noexcept {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return macro::kModCtrl;
        case VK_SHIFT:   case VK_LSHIFT:   case VK_RSHIFT:   return macro::kModShift;
        case VK_MENU:    case VK_LMENU:    case VK_RMENU:    return macro::kModAlt;
        case VK_LWIN:    case VK_RWIN:                       return macro::kModWin;
        default: return 0;
    }
}

std::string FromField(const std::wstring& s, size_t maxBytes, bool newlines) {
    std::wstring t = s;
    for (auto& c : t) {
        if (c == kReturnArrow) c = newlines ? L'\n' : L' ';
    }
    return macro::SanitizeText(WideToUtf8(t), maxBytes, newlines);
}

const wchar_t* ModeHint(macro::TriggerMode mode) {
    switch (mode) {
        case macro::TriggerMode::Toggle:    return L"Press to start, press again to stop";
        case macro::TriggerMode::Hold:      return L"Runs while you hold the trigger";
        case macro::TriggerMode::OnPress:   return L"Runs once each time you press it";
        case macro::TriggerMode::OnRelease: return L"Runs once each time you let go";
    }
    return L"";
}

} // namespace

// =============================================================================
// Frame
// =============================================================================
void MacroEditor::Render(HDC paintDc) {
    if (!m_renderer.BeginFrame()) return;
    m_hits.clear();
    m_tip.clear();
    const float w = m_wDip;
    const float h = m_hDip;
    m_renderer.Clear(ThemeTokens::kBgCanvas);

    const float bodyTop    = kTitleH;
    const float bodyBottom = h - kFooterH;
    const float inspTop    = bodyBottom - kInspectorH;
    RenderTitlebar(w);
    RenderMacroPanel(0.0f, kPanelW, bodyTop, bodyBottom);
    m_renderer.DrawLine(kPanelW, bodyTop, kPanelW, bodyBottom, ThemeTokens::kHairline);
    RenderToolbar(kPanelW, w, bodyTop);
    RenderActionList(kPanelW, w, bodyTop + kToolbarH, inspTop);
    m_renderer.FillRect({kPanelW + 1.0f, inspTop, w, bodyBottom}, ThemeTokens::kBgRecessed);
    m_renderer.DrawLine(kPanelW, inspTop, w, inspTop, ThemeTokens::kHairline);
    RenderInspector(kPanelW, w, inspTop, bodyBottom);
    RenderFooter(w, h);
    RenderToast(w, h);

    if (!m_tip.empty()) {
        const float tw = m_renderer.MeasureTextWidth(m_tip, TextStyle::Caption) + 16.0f;
        const float cx = (m_tipAnchor.left + m_tipAnchor.right) * 0.5f;
        const float left = std::clamp(cx - tw * 0.5f, 6.0f, std::max(6.0f, w - tw - 6.0f));
        const D2D1_RECT_F rc{left, m_tipAnchor.bottom + 6.0f, left + tw, m_tipAnchor.bottom + 28.0f};
        m_renderer.FillRoundedRect(rc, 5.0f, ThemeTokens::kBgHover);
        m_renderer.DrawRoundedRect(rc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(m_tip, rc, TextStyle::Caption, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    m_pendingFocus.clear(); // a field that was not drawn this frame does not grab focus later
    m_renderer.EndFrame(paintDc);
}

void MacroEditor::RenderTitlebar(float w) {
    constexpr float h = kTitleH;
    m_renderer.DrawLine(0.0f, h - 1.0f, w, h - 1.0f, ThemeTokens::kHairline);
    m_renderer.DrawCubeLogo(14.0f, 12.0f, 16.0f, ThemeTokens::kTextPrimary);
    const float brandW = std::ceil(m_renderer.MeasureTextWidth(L"Cadence", TextStyle::Title)) + 4.0f;
    const float slashX = 36.0f + brandW;
    m_renderer.DrawText(L"Cadence", {36.0f, 0.0f, slashX, h}, TextStyle::Title, ThemeTokens::kTextPrimary);
    m_renderer.DrawText(L"/", {slashX, 0.0f, slashX + 10.0f, h}, TextStyle::Body, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    const std::wstring what = m_isNew ? L"New macro" : L"Edit macro";
    const float ww = m_renderer.MeasureTextWidth(what, TextStyle::Body) + 2.0f;
    m_renderer.DrawText(what, {slashX + 18.0f, 0.0f, slashX + 18.0f + ww, h}, TextStyle::Body, ThemeTokens::kTextSecondary);
    if (m_dirty) m_renderer.FillCircle(slashX + 26.0f + ww, h * 0.5f, 3.0f, ThemeTokens::kAmber);

    const D2D1_RECT_F minRc{w - 82.0f, 8.0f, w - 58.0f, 32.0f};
    if (IsHovered("min")) m_renderer.FillRoundedRect(minRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
    m_renderer.DrawMinimizeIcon((minRc.left + minRc.right) * 0.5f, (minRc.top + minRc.bottom) * 0.5f,
                                IsHovered("min") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted);
    RegisterHit(minRc, "min", [this]() { ShowWindow(m_hwnd, SW_MINIMIZE); });

    const D2D1_RECT_F maxRc{w - 56.0f, 8.0f, w - 32.0f, 32.0f};
    if (IsHovered("max")) m_renderer.FillRoundedRect(maxRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
    {
        const float cx = (maxRc.left + maxRc.right) * 0.5f, cy = (maxRc.top + maxRc.bottom) * 0.5f;
        m_renderer.DrawRoundedRect({cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f}, 1.5f,
                                   IsHovered("max") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted, 1.2f);
    }
    RegisterHit(maxRc, "max", [this]() { ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE); });

    const D2D1_RECT_F closeRc{w - 28.0f, 8.0f, w - 6.0f, 32.0f};
    if (IsHovered("close")) m_renderer.FillRoundedRect(closeRc, 5.0f, HexColor(0xDC2626, 0.85f));
    m_renderer.DrawCloseIcon((closeRc.left + closeRc.right) * 0.5f, (closeRc.top + closeRc.bottom) * 0.5f,
                             IsHovered("close") ? ThemeTokens::kTextWhite : ThemeTokens::kTextMuted);
    RegisterHit(closeRc, "close", [this]() { PostMessageW(m_hwnd, WM_CLOSE, 0, 0); });
}

// =============================================================================
// Widgets
// =============================================================================
void MacroEditor::Caption(float x, float y, float w, std::wstring_view text, D2D1_COLOR_F color) {
    m_renderer.DrawText(text, {x, y, x + w, y + 14.0f}, TextStyle::Caption, color);
}

void MacroEditor::Button(D2D1_RECT_F rc, std::wstring_view label, const char* id, std::function<void()> onClick, bool enabled,
                         bool primary, bool danger) {
    const bool hov = enabled && IsHovered(id);
    D2D1_COLOR_F bg = hov ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed;
    if (primary) bg = hov ? ThemeTokens::kAccentMacroHover : ThemeTokens::kAccentMacro;
    if (danger) bg = hov ? ThemeTokens::kDangerHover : ThemeTokens::kDanger;
    if (!enabled) bg = ThemeTokens::kBgRecessed;
    m_renderer.FillRoundedRect(rc, 7.0f, bg);
    m_renderer.DrawRoundedRect(rc, 7.0f, (primary || danger) && enabled ? HexColor(0xFFFFFF, 0.14f) : ThemeTokens::kHairlineStrong);
    const D2D1_COLOR_F fg = !enabled ? ThemeTokens::kTextMuted
                          : (primary || danger) ? ThemeTokens::kTextWhite : ThemeTokens::kTextPrimary;
    m_renderer.DrawText(label, rc, TextStyle::BodyMedium, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (enabled) RegisterHit(rc, id, std::move(onClick));
}

void MacroEditor::IconButton(D2D1_RECT_F rc, const char* id, int icon, std::wstring_view tip, std::function<void()> onClick, bool enabled) {
    const bool hov = IsHovered(id);
    if (hov && enabled) m_renderer.FillRoundedRect(rc, 6.0f, HexColor(0xFFFFFF, 0.07f));
    DrawIcon(icon, (rc.left + rc.right) * 0.5f, (rc.top + rc.bottom) * 0.5f,
             !enabled ? HexColor(0xFFFFFF, 0.18f) : (hov ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary));
    // Disabled buttons still explain themselves on hover
    RegisterHit(rc, id, enabled ? std::move(onClick) : std::function<void()>{});
    if (hov) {
        m_tip       = std::wstring(tip);
        m_tipAnchor = rc;
    }
}

void MacroEditor::Segmented(D2D1_RECT_F rc, std::initializer_list<const wchar_t*> labels, int selected, std::string_view idPrefix,
                            std::function<void(int)> onPick, bool enabled) {
    m_renderer.FillRoundedRect(rc, 7.0f, ThemeTokens::kBgCanvas);
    m_renderer.DrawRoundedRect(rc, 7.0f, ThemeTokens::kHairline);
    const float n   = static_cast<float>(labels.size());
    const float seg = (rc.right - rc.left - 4.0f) / n;
    int i = 0;
    for (const wchar_t* label : labels) {
        const D2D1_RECT_F s{rc.left + 2.0f + seg * static_cast<float>(i), rc.top + 2.0f, rc.left + 2.0f + seg * static_cast<float>(i + 1),
                            rc.bottom - 2.0f};
        const std::string id = std::string(idPrefix) + std::to_string(i);
        const bool sel = (i == selected) && enabled;
        if (sel) {
            m_renderer.FillRoundedRect(s, 5.0f, HexColor(0x3F6FE8, 0.30f));
            m_renderer.DrawRoundedRect(s, 5.0f, HexColor(0x3F6FE8, 0.65f));
        } else if (enabled && IsHovered(id)) {
            m_renderer.FillRoundedRect(s, 5.0f, HexColor(0xFFFFFF, 0.05f));
        }
        m_renderer.DrawText(label, s, sel ? TextStyle::BodyMedium : TextStyle::Body,
                            !enabled ? ThemeTokens::kTextMuted : (sel ? ThemeTokens::kTextWhite : ThemeTokens::kTextSecondary),
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        if (enabled) RegisterHit(s, id, [onPick, i]() { onPick(i); });
        ++i;
    }
}

void MacroEditor::Chip(D2D1_RECT_F rc, std::wstring_view label, bool on, const char* id, std::function<void()> onClick) {
    const bool enabled = static_cast<bool>(onClick);
    const bool hov = enabled && IsHovered(id);
    m_renderer.FillRoundedRect(rc, 7.0f, on ? HexColor(0x3F6FE8, 0.30f) : (hov ? ThemeTokens::kBgElevated : ThemeTokens::kBgCanvas));
    m_renderer.DrawRoundedRect(rc, 7.0f, on ? HexColor(0x3F6FE8, 0.65f) : ThemeTokens::kHairline);
    const D2D1_COLOR_F fg = !enabled ? ThemeTokens::kTextMuted : (on ? ThemeTokens::kTextWhite : ThemeTokens::kTextSecondary);
    m_renderer.DrawText(label, rc, on ? TextStyle::BodyMedium : TextStyle::Body, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (enabled) RegisterHit(rc, id, std::move(onClick));
}

void MacroEditor::Field(D2D1_RECT_F rc, const char* id, const std::wstring& shown, const std::wstring& editText, FieldKind kind,
                        size_t maxChars, std::function<void(const std::wstring&)> commit, std::function<void(int)> onWheel,
                        bool newlines, const wchar_t* placeholder) {
    const bool busy = Busy();
    if (!busy && m_pendingFocus == id && !m_edit) {
        m_pendingFocus.clear();
        BeginEdit(id, editText, kind, maxChars, newlines, commit);
    }
    const bool editing = !busy && m_edit && m_edit->id == id;
    m_renderer.FillRoundedRect(rc, 7.0f, ThemeTokens::kBgCanvas);
    m_renderer.DrawRoundedRect(
        rc, 7.0f,
        editing ? ThemeTokens::kAccentMacro : (!busy && IsHovered(id) ? ThemeTokens::kHairlineHover : ThemeTokens::kHairline));
    const D2D1_RECT_F inner{rc.left + 9.0f, rc.top, rc.right - 9.0f, rc.bottom};
    const float innerW = inner.right - inner.left;

    if (editing) {
        const auto& e = *m_edit;
        const float caretX = m_renderer.MeasureTextWidth(std::wstring_view(e.text).substr(0, e.caret), TextStyle::Body, 100000.0f);
        const float textW  = m_renderer.MeasureTextWidth(e.text, TextStyle::Body, 100000.0f);
        // Scroll so the caret stays inside the field
        if (caretX - m_editScroll > innerW - 2.0f) m_editScroll = caretX - innerW + 2.0f;
        if (caretX - m_editScroll < 0.0f) m_editScroll = caretX;
        m_editScroll = std::clamp(m_editScroll, 0.0f, std::max(0.0f, textW - innerW + 2.0f));
        m_renderer.PushClip(inner);
        const float x0 = inner.left - m_editScroll;
        if (e.selectAll && !e.text.empty()) {
            m_renderer.FillRect({x0, rc.top + 7.0f, x0 + textW, rc.bottom - 7.0f}, HexColor(0x3F6FE8, 0.45f));
        }
        m_renderer.DrawText(e.text, {x0, rc.top, x0 + std::max(innerW, textW) + 4.0f, rc.bottom}, TextStyle::Body, ThemeTokens::kTextPrimary);
        if (!e.selectAll || e.text.empty()) {
            const float cx = std::floor(x0 + caretX);
            m_renderer.DrawLine(cx, rc.top + 7.0f, cx, rc.bottom - 7.0f, ThemeTokens::kTextPrimary, 1.0f);
        }
        m_renderer.PopClip();
    } else if (shown.empty() && placeholder) {
        m_renderer.DrawText(placeholder, inner, TextStyle::Body, ThemeTokens::kTextMuted);
    } else {
        m_renderer.DrawText(shown, inner, TextStyle::Body, busy ? ThemeTokens::kTextMuted : ThemeTokens::kTextPrimary);
    }
    if (!busy) {
        std::string fieldId(id);
        RegisterHit(
            rc, fieldId,
            [this, fieldId, editText, kind, maxChars, newlines, commit]() {
                if (m_edit && m_edit->id == fieldId) return;
                BeginEdit(fieldId.c_str(), editText, kind, maxChars, newlines, commit);
            },
            std::move(onWheel), true);
    }
}

void MacroEditor::DrawIcon(int icon, float cx, float cy, D2D1_COLOR_F c) {
    const float s = 1.35f;
    switch (icon) {
        case kIconUp:
            m_renderer.DrawChevron(cx, cy, 9.0f, true, c);
            break;
        case kIconDown:
            m_renderer.DrawChevron(cx, cy, 9.0f, false, c);
            break;
        case kIconGroup:
        case kIconUngroup: {
            const D2D1_COLOR_F b = icon == kIconGroup ? c : HexColor(0xFFFFFF, c.a * 0.35f);
            const D2D1_POINT_2F l[] = {{cx - 4.0f, cy - 6.0f}, {cx - 7.0f, cy - 6.0f}, {cx - 7.0f, cy + 6.0f}, {cx - 4.0f, cy + 6.0f}};
            const D2D1_POINT_2F r[] = {{cx + 4.0f, cy - 6.0f}, {cx + 7.0f, cy - 6.0f}, {cx + 7.0f, cy + 6.0f}, {cx + 4.0f, cy + 6.0f}};
            m_renderer.DrawPolyline(l, b, s);
            m_renderer.DrawPolyline(r, b, s);
            m_renderer.DrawLine(cx - 3.0f, cy - 2.0f, cx + 3.0f, cy - 2.0f, c, s);
            m_renderer.DrawLine(cx - 3.0f, cy + 2.0f, cx + 3.0f, cy + 2.0f, c, s);
            break;
        }
        case kIconDuplicate:
            m_renderer.DrawRoundedRect({cx - 6.0f, cy - 6.0f, cx + 2.0f, cy + 2.0f}, 1.5f, c, s);
            m_renderer.DrawRoundedRect({cx - 2.0f, cy - 2.0f, cx + 6.0f, cy + 6.0f}, 1.5f, c, s);
            break;
        case kIconDelete: {
            m_renderer.DrawLine(cx - 6.0f, cy - 4.5f, cx + 6.0f, cy - 4.5f, c, s);
            m_renderer.DrawLine(cx - 2.0f, cy - 6.5f, cx + 2.0f, cy - 6.5f, c, s);
            const D2D1_POINT_2F body[] = {{cx - 4.5f, cy - 4.5f}, {cx - 3.7f, cy + 6.0f}, {cx + 3.7f, cy + 6.0f}, {cx + 4.5f, cy - 4.5f}};
            m_renderer.DrawPolyline(body, c, s);
            m_renderer.DrawLine(cx - 1.3f, cy - 2.0f, cx - 1.1f, cy + 3.5f, c, 1.0f);
            m_renderer.DrawLine(cx + 1.3f, cy - 2.0f, cx + 1.1f, cy + 3.5f, c, 1.0f);
            break;
        }
        case kIconUndo:
        case kIconRedo: {
            // An arc over the top with the arrow head at its start pointing down; redo is the mirror image
            const float m = icon == kIconUndo ? 1.0f : -1.0f;
            D2D1_POINT_2F arc[12];
            for (int i = 0; i < 12; ++i) {
                const float a = (180.0f + 210.0f * static_cast<float>(i) / 11.0f) * 3.14159265f / 180.0f;
                arc[i] = {cx + m * 5.0f * std::cos(a), cy + 1.0f + 5.0f * std::sin(a)};
            }
            m_renderer.DrawPolyline(arc, c, s);
            const D2D1_POINT_2F t = arc[0];
            const D2D1_POINT_2F head[] = {{t.x - 2.8f, t.y - 2.6f}, t, {t.x + 2.8f, t.y - 2.6f}};
            m_renderer.DrawPolyline(head, c, s);
            break;
        }
        default:
            break;
    }
}

// =============================================================================
// Macro panel: name, trigger, mode, playback
// =============================================================================
void MacroEditor::RenderMacroPanel(float x0, float x1, float y0, float y1) {
    const float pad = kPad;
    const float cw  = x1 - x0 - 2.0f * pad;
    float y = y0 + 16.0f;
    const bool busy = Busy();

    Caption(x0 + pad, y, cw, L"NAME", ThemeTokens::kTextMuted);
    y += 18.0f;
    Field({x0 + pad, y, x1 - pad, y + 30.0f}, "f_name", Utf8ToWide(m_draft.name), Utf8ToWide(m_draft.name), FieldKind::Text, 40,
          [this](const std::wstring& t) {
              const std::string name = macro::SanitizeText(WideToUtf8(t), macro::kMaxNameBytes, false);
              ModifyMacro([&](macro::Macro& m) {
                  if (m.name == name) return false;
                  m.name = name;
                  return true;
              });
          },
          nullptr, false, L"Name your macro");
    y += 30.0f + 16.0f;

    // Trigger
    Caption(x0 + pad, y, cw, L"TRIGGER", ThemeTokens::kTextMuted);
    y += 18.0f;
    const bool capturing = m_capture == Capture::Trigger;
    const D2D1_RECT_F capRc{x0 + pad, y, x1 - pad - 36.0f, y + 30.0f};
    m_renderer.DrawKeycap(capRc, capturing ? L"Press a key or mouse button" : TriggerLabel(m_draft), capturing,
                          !busy && IsHovered("trig_cap"), ThemeTokens::kAccentMacro);
    if (!busy) {
        RegisterHit(capRc, "trig_cap", [this]() {
            if (m_capture == Capture::Trigger) CancelCapture();
            else BeginCapture(Capture::Trigger);
        });
    }
    const D2D1_RECT_F menuRc{x1 - pad - 30.0f, y, x1 - pad, y + 30.0f};
    m_renderer.FillRoundedRect(menuRc, 6.0f, (!busy && IsHovered("trig_menu")) ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
    m_renderer.DrawRoundedRect(menuRc, 6.0f, ThemeTokens::kHairlineStrong);
    m_renderer.DrawChevron((menuRc.left + menuRc.right) * 0.5f, (menuRc.top + menuRc.bottom) * 0.5f + 0.5f, 7.0f, false,
                           busy ? ThemeTokens::kTextMuted : ThemeTokens::kTextSecondary);
    if (!busy) RegisterHit(menuRc, "trig_menu", [this]() { ShowTriggerMenu(); });
    y += 30.0f + 5.0f;

    std::optional<HotkeyBinding> binding;
    if (const auto* k = std::get_if<macro::KeyTrigger>(&m_draft.trigger)) binding = HotkeyBinding{HotkeySource::Keyboard, k->vk};
    if (const auto* t = std::get_if<macro::MouseTrigger>(&m_draft.trigger)) {
        binding = HotkeyBinding{HotkeySource::Mouse, macro::MouseInputCode(t->input)};
    }
    const auto* ct = std::get_if<macro::ColorTrigger>(&m_draft.trigger);
    const wchar_t* reserved = (binding && m_host.reservedBy) ? m_host.reservedBy(*binding) : nullptr;
    if (capturing) {
        Caption(x0 + pad, y, cw, L"Esc cancels. Left and right click are in the menu", ThemeTokens::kTextSecondary);
    } else if (reserved) {
        Caption(x0 + pad, y, cw, std::wstring(L"Used by ") + reserved + L", the macro never sees it", ThemeTokens::kAmber);
    } else if (ct) {
        Caption(x0 + pad, y, cw, std::format(L"Watches pixel at {} Hz when macros are on", macro::SanitizeColorPollHz(ct->pollHz)),
                ThemeTokens::kTextSecondary);
    } else if (std::holds_alternative<macro::NoTrigger>(m_draft.trigger)) {
        Caption(x0 + pad, y, cw, L"Without a trigger it runs only from the list", ThemeTokens::kTextSecondary);
    }
    y += 18.0f;

    // Mode or Color Trigger configuration
    const auto mode = TriggerModeOf(m_draft);
    if (ct) {
        Caption(x0 + pad, y, cw, L"COLOR PIXEL", ThemeTokens::kTextMuted);
        y += 15.0f;

        const D2D1_RECT_F swatchBox{x0 + pad, y, x1 - pad - 56.0f, y + 26.0f};
        m_renderer.FillRoundedRect(swatchBox, 7.0f, ThemeTokens::kBgCanvas);
        m_renderer.DrawRoundedRect(swatchBox, 7.0f,
                                   (!busy && IsHovered("ct_swatch")) ? ThemeTokens::kHairlineHover : ThemeTokens::kHairline);
        const D2D1_RECT_F swRc{swatchBox.left + 6.0f, swatchBox.top + 6.0f, swatchBox.left + 20.0f, swatchBox.bottom - 6.0f};
        m_renderer.FillRoundedRect(swRc, 3.0f, HexColor(ct->rgb & 0xFFFFFFu));
        m_renderer.DrawRoundedRect(swRc, 3.0f, HexColor(0xFFFFFF, 0.28f));
        const std::wstring info = ct->windowRelative
            ? std::format(L"#{:06X} · {:.0f}%,{:.0f}%", ct->rgb & 0xFFFFFFu, ct->xPct * 100.0, ct->yPct * 100.0)
            : std::format(L"#{:06X} · {},{}", ct->rgb & 0xFFFFFFu, ct->x, ct->y);
        m_renderer.DrawText(info, {swRc.right + 7.0f, swatchBox.top, swatchBox.right - 6.0f, swatchBox.bottom},
                            TextStyle::MonoSmall, busy ? ThemeTokens::kTextMuted : ThemeTokens::kTextPrimary);
        if (!busy) RegisterHit(swatchBox, "ct_swatch", [this]() { PickColorTrigger(); });

        Button({x1 - pad - 50.0f, y, x1 - pad, y + 26.0f}, m_picking ? L"..." : L"Pick", "ct_pick",
               [this]() { PickColorTrigger(); }, !busy, m_picking);
        y += 30.0f;

        // Live pixel scanner strip: shows sampled live pixel, diff %, and MATCH / DIFF state
        const D2D1_RECT_F liveRc{x0 + pad, y, x1 - pad, y + 22.0f};
        m_renderer.FillRoundedRect(liveRc, 5.0f, ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(liveRc, 5.0f, ThemeTokens::kHairlineSoft);
        if (m_liveRgb) {
            const D2D1_RECT_F lsw{liveRc.left + 6.0f, liveRc.top + 5.0f, liveRc.left + 18.0f, liveRc.bottom - 5.0f};
            m_renderer.FillRoundedRect(lsw, 2.5f, HexColor(*m_liveRgb & 0xFFFFFFu));
            m_renderer.DrawRoundedRect(lsw, 2.5f, HexColor(0xFFFFFF, 0.25f));
            const std::wstring liveTxt = std::format(L"Now #{:06X} · {}% diff", *m_liveRgb & 0xFFFFFFu, m_liveDiffPct);
            m_renderer.DrawText(liveTxt, {lsw.right + 6.0f, liveRc.top, liveRc.right - 52.0f, liveRc.bottom},
                                TextStyle::MonoSmall, ThemeTokens::kTextSecondary);
            const bool condMet = ct->whenMatches ? m_liveMatched : !m_liveMatched;
            const D2D1_RECT_F badgeRc{liveRc.right - 50.0f, liveRc.top + 3.0f, liveRc.right - 4.0f, liveRc.bottom - 3.0f};
            m_renderer.FillRoundedRect(badgeRc, 3.0f, condMet ? HexColor(0x10B981, 0.18f) : ThemeTokens::kBgCanvas);
            m_renderer.DrawText(m_liveMatched ? L"MATCH" : L"DIFF", badgeRc, TextStyle::Caption,
                                condMet ? ThemeTokens::kEmerald : ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            m_renderer.DrawText(L"Live scanner ready (pick pixel)", {liveRc.left + 8.0f, liveRc.top, liveRc.right - 8.0f, liveRc.bottom},
                                TextStyle::Caption, ThemeTokens::kTextMuted);
        }
        y += 26.0f;

        const float halfW = (cw - 6.0f) * 0.5f;
        Segmented({x0 + pad, y, x0 + pad + halfW, y + 25.0f}, {L"Win %", L"Screen"}, ct->windowRelative ? 0 : 1, "ct_space_",
                  [this](int i) {
                      ModifyMacro([i](macro::Macro& m) {
                          if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger)) {
                              const bool rel = (i == 0);
                              if (c->windowRelative == rel) return false;
                              c->windowRelative = rel;
                              return true;
                          }
                          return false;
                      });
                  },
                  !busy);
        Segmented({x0 + pad + halfW + 6.0f, y, x1 - pad, y + 25.0f}, {L"Match", L"Differ"}, ct->whenMatches ? 0 : 1, "ct_cond_",
                  [this](int i) {
                      ModifyMacro([i](macro::Macro& m) {
                          if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger)) {
                              const bool match = (i == 0);
                              if (c->whenMatches == match) return false;
                              c->whenMatches = match;
                              return true;
                          }
                          return false;
                      });
                  },
                  !busy);
        y += 29.0f;

        m_renderer.DrawText(L"Tol", {x0 + pad, y, x0 + pad + 26.0f, y + 25.0f}, TextStyle::Caption, ThemeTokens::kTextSecondary);
        Field({x0 + pad + 28.0f, y, x0 + pad + 86.0f, y + 25.0f}, "f_ctol", std::format(L"{}%", ct->tolerance),
              std::to_wstring(ct->tolerance), FieldKind::Unsigned, 3,
              [this](const std::wstring& t) {
                  const auto v = t.empty() ? std::optional<int64_t>(0) : ParseInt(t);
                  if (!v) return;
                  const auto tol = Clamp64<uint8_t>(*v, 0, 100);
                  ModifyMacro([tol](macro::Macro& m) {
                      if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger); c && c->tolerance != tol) {
                          c->tolerance = tol;
                          return true;
                      }
                      return false;
                  });
              },
              [this](int n) {
                  ModifyMacro([n](macro::Macro& m) {
                      if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger)) {
                          const auto next = Clamp64<uint8_t>(static_cast<int64_t>(c->tolerance) + 2 * n, 0, 100);
                          if (next == c->tolerance) return false;
                          c->tolerance = next;
                          return true;
                      }
                      return false;
                  });
              });
        Chip({x0 + pad + 92.0f, y, x1 - pad, y + 25.0f}, L"Once per change", ct->once, "ct_once",
             busy ? std::function<void()>{} : [this]() {
                 ModifyMacro([](macro::Macro& m) {
                     if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger)) {
                         c->once = !c->once;
                         return true;
                     }
                     return false;
                 });
             });
        y += 29.0f;

        // Poll cadence: 30 / 60 / 120 Hz
        m_renderer.DrawText(L"Poll", {x0 + pad, y, x0 + pad + 30.0f, y + 25.0f}, TextStyle::Caption, ThemeTokens::kTextSecondary);
        const uint16_t curHz = macro::SanitizeColorPollHz(ct->pollHz);
        const int hzIdx = (curHz == 120) ? 2 : (curHz == 60 ? 1 : 0);
        Segmented({x0 + pad + 34.0f, y, x1 - pad, y + 25.0f}, {L"30 Hz", L"60 Hz", L"120 Hz"}, hzIdx, "ct_hz_",
                  [this](int i) {
                      static constexpr uint16_t kHz[3] = {30, 60, 120};
                      const uint16_t nextHz = kHz[std::clamp(i, 0, 2)];
                      ModifyMacro([nextHz](macro::Macro& m) {
                          if (auto* c = std::get_if<macro::ColorTrigger>(&m.trigger); c && c->pollHz != nextHz) {
                              c->pollHz = nextHz;
                              return true;
                          }
                          return false;
                      });
                  },
                  !busy);
        y += 31.0f;
        m_renderer.DrawLine(x0 + pad, y, x1 - pad, y, ThemeTokens::kHairlineSoft);
        y += 10.0f;
    } else {
        Caption(x0 + pad, y, cw, L"MODE", ThemeTokens::kTextMuted);
        y += 18.0f;
        Segmented({x0 + pad, y, x1 - pad, y + 28.0f}, {L"Toggle", L"Hold", L"Press", L"Release"}, mode ? static_cast<int>(*mode) : -1,
                  "mode_", [this](int i) {
                      ModifyMacro([i](macro::Macro& m) {
                          const auto next = static_cast<macro::TriggerMode>(i);
                          if (auto* k = std::get_if<macro::KeyTrigger>(&m.trigger); k && k->mode != next) {
                              k->mode = next;
                              return true;
                          }
                          if (auto* t = std::get_if<macro::MouseTrigger>(&m.trigger); t && t->mode != next) {
                              t->mode = next;
                              return true;
                          }
                          return false;
                      });
                  },
                  mode.has_value() && !busy);
        y += 28.0f + 6.0f;
        if (mode) Caption(x0 + pad, y, cw, ModeHint(*mode), ThemeTokens::kTextSecondary);
        y += 18.0f + 12.0f;
        m_renderer.DrawLine(x0 + pad, y, x1 - pad, y, ThemeTokens::kHairlineSoft);
        y += 14.0f;
    }

    // Playback
    Caption(x0 + pad, y, cw, L"PLAYBACK", ThemeTokens::kTextMuted);
    y += 20.0f;
    const float fieldL = x1 - pad - 96.0f;
    const auto row = [&](const wchar_t* label, float right = 0.0f) {
        const float r = right > 0.0f ? right : (fieldL - 6.0f);
        m_renderer.DrawText(label, {x0 + pad, y, r, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextPrimary);
    };
    auto& opt = m_draft.options;

    row(L"Speed");
    Field({fieldL, y, x1 - pad, y + 28.0f}, "f_speed", Trimmed(opt.speed) + L"×", Trimmed(opt.speed), FieldKind::Decimal, 6,
          [this](const std::wstring& t) {
              const auto v = ParseDecimal(t);
              if (!v) return;
              const double speed = std::clamp(std::round(*v * 100.0) / 100.0, macro::kMinSpeed, macro::kMaxSpeed);
              ModifyMacro([speed](macro::Macro& m) {
                  if (m.options.speed == speed) return false;
                  m.options.speed = speed;
                  return true;
              });
          },
          [this](int n) {
              ModifyMacro([n](macro::Macro& m) {
                  const double step = (m.options.speed < 1.0 || (m.options.speed == 1.0 && n < 0)) ? 0.1 : 0.25;
                  const double next = std::clamp(std::round((m.options.speed + step * n) * 100.0) / 100.0, macro::kMinSpeed, macro::kMaxSpeed);
                  if (next == m.options.speed) return false;
                  m.options.speed = next;
                  return true;
              });
          });
    y += 36.0f;

    row(L"Max inputs per second");
    Field({fieldL, y, x1 - pad, y + 28.0f}, "f_ips", opt.inputsPerSecond == 0 ? std::wstring(L"No limit") : std::to_wstring(opt.inputsPerSecond),
          opt.inputsPerSecond == 0 ? std::wstring() : std::to_wstring(opt.inputsPerSecond), FieldKind::Unsigned, 5,
          [this](const std::wstring& t) {
              const auto v = t.empty() ? std::optional<int64_t>(0) : ParseInt(t);
              if (!v) return;
              const auto ips = Clamp64<uint32_t>(*v, 0, macro::kMaxInputsPerSecond);
              ModifyMacro([ips](macro::Macro& m) {
                  if (m.options.inputsPerSecond == ips) return false;
                  m.options.inputsPerSecond = ips;
                  return true;
              });
          },
          [this](int n) {
              ModifyMacro([n](macro::Macro& m) {
                  const auto next = Clamp64<uint32_t>(static_cast<int64_t>(m.options.inputsPerSecond) + 10 * n, 0, macro::kMaxInputsPerSecond);
                  if (next == m.options.inputsPerSecond) return false;
                  m.options.inputsPerSecond = next;
                  return true;
              });
          });
    y += 36.0f;

    if (!ct && (!mode || *mode == macro::TriggerMode::Toggle || *mode == macro::TriggerMode::Hold)) {
        row(L"Stop after runs");
        Field({fieldL, y, x1 - pad, y + 28.0f}, "f_runs", opt.maxRuns == 0 ? std::wstring(L"Never") : std::to_wstring(opt.maxRuns),
              opt.maxRuns == 0 ? std::wstring() : std::to_wstring(opt.maxRuns), FieldKind::Unsigned, 7,
              [this](const std::wstring& t) {
                  const auto v = t.empty() ? std::optional<int64_t>(0) : ParseInt(t);
                  if (!v) return;
                  const auto runs = Clamp64<uint32_t>(*v, 0, macro::kMaxRuns);
                  ModifyMacro([runs](macro::Macro& m) {
                      if (m.options.maxRuns == runs) return false;
                      m.options.maxRuns = runs;
                      return true;
                  });
              },
              [this](int n) {
                  ModifyMacro([n](macro::Macro& m) {
                      const auto next = Clamp64<uint32_t>(static_cast<int64_t>(m.options.maxRuns) + n, 0, macro::kMaxRuns);
                      if (next == m.options.maxRuns) return false;
                      m.options.maxRuns = next;
                      return true;
                  });
              });
    } else if (!ct) {
        row(L"If pressed again", x1 - pad - 138.0f);
        Segmented({x1 - pad - 132.0f, y, x1 - pad, y + 28.0f}, {L"Ignore", L"Restart"}, static_cast<int>(opt.retrigger), "rt_",
                  [this](int i) {
                      ModifyMacro([i](macro::Macro& m) {
                          const auto next = static_cast<macro::RetriggerPolicy>(i);
                          if (m.options.retrigger == next) return false;
                          m.options.retrigger = next;
                          return true;
                      });
                  },
                  !busy);
    }

    // Length of one run, at the bottom of the panel
    const size_t count = macro::CountActions(m_draft.actions);
    const auto   ms    = macro::EstimateRunMs(m_draft);
    const std::wstring length = !ms ? std::wstring(L"Runs until it is stopped")
                              : count == 0 ? std::wstring(L"No actions yet")
                              : L"One run takes about " + DurationLabel(*ms);
    Caption(x0 + pad, y1 - 44.0f, cw, ActionCountLabel(count), ThemeTokens::kTextSecondary);
    Caption(x0 + pad, y1 - 26.0f, cw, length, ThemeTokens::kTextSecondary);
}

// =============================================================================
// Toolbar
// =============================================================================
void MacroEditor::RenderToolbar(float x0, float x1, float y0) {
    const float y    = y0 + 8.0f;
    float       x    = x0 + 12.0f;
    const bool  busy = Busy();

    const D2D1_RECT_F addRc{x, y, x + 104.0f, y + 28.0f};
    Button(addRc, L"     Add action", "t_add", [this]() { ShowAddMenu(); }, !busy);
    m_renderer.DrawPlusIcon(addRc.left + 17.0f, (addRc.top + addRc.bottom) * 0.5f, 9.0f, busy ? ThemeTokens::kTextMuted : ThemeTokens::kTextPrimary);
    x = addRc.right + 6.0f;

    const bool rec = m_recording;
    const D2D1_RECT_F recRc{x, y, x + (rec ? 126.0f : 92.0f), y + 28.0f};
    Button(recRc, rec ? L"     Stop recording" : L"     Record", "t_rec",
           [this]() {
               if (m_recording) StopRecording(true);
               else StartRecording();
           },
           rec || !busy, false, rec);
    m_renderer.FillCircle(recRc.left + 16.0f, (recRc.top + recRc.bottom) * 0.5f, 4.0f,
                          rec ? ThemeTokens::kTextWhite : (busy ? ThemeTokens::kTextMuted : ThemeTokens::kDangerHover));
    if (IsHovered("t_rec")) {
        m_tip       = rec ? L"Ctrl+F10 also stops, from anywhere" : L"Records what you do in your game. Ctrl+F10 starts and stops";
        m_tipAnchor = recRc;
    }
    const D2D1_RECT_F recOpt{recRc.right + 2.0f, y, recRc.right + 24.0f, y + 28.0f};
    if (!rec) {
        if (!busy && IsHovered("t_recopt")) m_renderer.FillRoundedRect(recOpt, 6.0f, HexColor(0xFFFFFF, 0.07f));
        m_renderer.DrawChevron((recOpt.left + recOpt.right) * 0.5f, (recOpt.top + recOpt.bottom) * 0.5f + 0.5f, 7.0f, false,
                               busy ? ThemeTokens::kTextMuted : ThemeTokens::kTextSecondary);
        if (!busy) RegisterHit(recOpt, "t_recopt", [this]() { ShowRecordMenu(); });
        if (!busy && IsHovered("t_recopt")) {
            m_tip       = L"What to record";
            m_tipAnchor = recOpt;
        }
    }
    x = (rec ? recRc.right : recOpt.right) + 8.0f;
    m_renderer.DrawLine(x, y + 6.0f, x, y + 22.0f, ThemeTokens::kHairline);
    x += 8.0f;

    const auto top     = macro::TopLevelSelection(m_draft.actions, m_selection);
    const bool any     = !top.empty() && !busy;
    const bool block   = macro::IsSiblingBlock(top) && !busy;
    const bool isGroup = any && top.size() == 1 && std::holds_alternative<macro::GroupAction>(macro::ActionAt(m_draft.actions, top[0])->data);
    const auto icon = [&](const char* id, int ic, const wchar_t* tip, bool enabled, std::function<void()> fn) {
        IconButton({x, y, x + 28.0f, y + 28.0f}, id, ic, tip, std::move(fn), enabled);
        x += 30.0f;
    };
    icon("t_up", kIconUp, L"Move up (Alt+Up)", block, [this]() { ApplyEdit([&](auto& a) { return macro::MoveActions(a, m_selection, true); }, nullptr); });
    icon("t_down", kIconDown, L"Move down (Alt+Down)", block, [this]() { ApplyEdit([&](auto& a) { return macro::MoveActions(a, m_selection, false); }, nullptr); });
    icon("t_group", kIconGroup, L"Group (Ctrl+G)", block,
         [this]() { ApplyEdit([&](auto& a) { return macro::GroupActions(a, m_selection); }, L"Groups can be nested 16 levels deep"); });
    icon("t_ungroup", kIconUngroup, L"Ungroup (Ctrl+Shift+G)", isGroup,
         [this]() { ApplyEdit([&](auto& a) { return macro::UngroupAction(a, m_selection); }, nullptr); });
    icon("t_dup", kIconDuplicate, L"Duplicate (Ctrl+D)", any,
         [this]() { ApplyEdit([&](auto& a) { return macro::DuplicateActions(a, m_selection); }, L"A macro holds at most 20000 actions"); });
    icon("t_del", kIconDelete, L"Delete (Del)", any, [this]() { ApplyEdit([&](auto& a) { return macro::DeleteActions(a, m_selection); }, nullptr); });

    x = x1 - 12.0f - 58.0f;
    icon("t_undo", kIconUndo, L"Undo (Ctrl+Z)", !m_undo.empty() && !busy, [this]() { Undo(); });
    icon("t_redo", kIconRedo, L"Redo (Ctrl+Y)", !m_redo.empty() && !busy, [this]() { Redo(); });

    m_renderer.DrawLine(x0 + 1.0f, y0 + kToolbarH - 1.0f, x1, y0 + kToolbarH - 1.0f, ThemeTokens::kHairlineSoft);
}

// =============================================================================
// Action list
// =============================================================================
void MacroEditor::RenderActionList(float x0, float x1, float y0, float y1) {
    m_listTop    = y0 + 4.0f;
    m_listBottom = y1;
    m_listRows   = std::max(1, static_cast<int>((y1 - 4.0f - m_listTop) / kRowH));
    RegisterHit({x0 + 1.0f, y0, x1, y1}, "list_bg", [this]() {
        if (Busy()) return;
        m_selection.clear();
        m_anchor.reset();
        m_cursor.reset();
        RequestRender();
    });

    if (m_recording) {
        const float cy = (y0 + y1) * 0.5f;
        m_renderer.FillCircle((x0 + x1) * 0.5f, cy - 40.0f, 7.0f, ThemeTokens::kDangerHover);
        m_renderer.DrawText(L"Recording", {x0, cy - 26.0f, x1, cy - 4.0f}, TextStyle::Title, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.DrawText(std::format(L"{} inputs so far", m_recorded.size()), {x0, cy, x1, cy + 20.0f}, TextStyle::Body,
                            ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.DrawText(L"Switch to your game and play. Ctrl+F10 or Stop recording ends it.", {x0, cy + 24.0f, x1, cy + 42.0f},
                            TextStyle::Caption, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.DrawText(L"Input while Cadence has focus is not recorded.", {x0, cy + 42.0f, x1, cy + 60.0f}, TextStyle::Caption,
                            ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }
    if (m_rows.empty()) {
        const float cy = (y0 + y1) * 0.5f;
        m_renderer.DrawText(L"No actions yet", {x0, cy - 22.0f, x1, cy}, TextStyle::BodyMedium, ThemeTokens::kTextPrimary,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.DrawText(L"Add them one by one, or press Record and play", {x0, cy + 2.0f, x1, cy + 22.0f}, TextStyle::Body,
                            ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    const int total     = static_cast<int>(m_rows.size());
    const int maxScroll = std::max(0, total - m_listRows);
    m_listScroll = std::clamp(m_listScroll, 0, maxScroll);
    const bool busy = Busy();

    m_renderer.PushClip({x0 + 1.0f, y0, x1, y1});
    for (int r = m_listScroll; r < std::min(total, m_listScroll + m_listRows + 1); ++r) {
        const auto& row = m_rows[static_cast<size_t>(r)];
        const macro::Action* action = macro::ActionAt(m_draft.actions, row.path);
        if (!action) continue;
        const float top = m_listTop + static_cast<float>(r - m_listScroll) * kRowH;
        const D2D1_RECT_F rc{x0 + 1.0f, top, x1, top + kRowH};
        const std::string id = "row_" + std::to_string(r);
        const bool selected = std::find(m_selection.begin(), m_selection.end(), row.path) != m_selection.end();
        if (selected) {
            m_renderer.FillRect(rc, HexColor(0x3F6FE8, 0.16f));
            m_renderer.FillRect({rc.left, rc.top, rc.left + 2.0f, rc.bottom}, ThemeTokens::kAccentMacro);
        } else if (IsHovered(id)) {
            m_renderer.FillRect(rc, HexColor(0xFFFFFF, 0.03f));
        }
        m_renderer.DrawText(std::to_wstring(r + 1), {x0 + 6.0f, top, x0 + 44.0f, top + kRowH}, TextStyle::MonoSmall, ThemeTokens::kTextMuted,
                            DWRITE_TEXT_ALIGNMENT_TRAILING);
        const float base = x0 + 56.0f;
        for (int d = 0; d < row.depth; ++d) {
            const float gx = base + static_cast<float>(d) * kIndent + 6.0f;
            m_renderer.DrawLine(gx, top, gx, top + kRowH, HexColor(0xFFFFFF, 0.09f));
        }
        const float bx = base + static_cast<float>(row.depth) * kIndent;
        const ActionBadge badge = BadgeFor(*action);
        const D2D1_RECT_F bRc{bx, top + 7.0f, bx + 46.0f, top + kRowH - 7.0f};
        m_renderer.FillRoundedRect(bRc, 4.0f, D2D1_COLOR_F{badge.color.r, badge.color.g, badge.color.b, 0.14f});
        m_renderer.DrawText(badge.tag, bRc, TextStyle::Caption, badge.color, DWRITE_TEXT_ALIGNMENT_CENTER);
        const bool note  = std::holds_alternative<macro::CommentAction>(action->data);
        const bool group = std::holds_alternative<macro::GroupAction>(action->data);
        m_renderer.DrawText(DescribeAction(*action), {bRc.right + 10.0f, top, x1 - 14.0f, top + kRowH},
                            group ? TextStyle::BodyMedium : TextStyle::Body, note ? ThemeTokens::kTextSecondary : ThemeTokens::kTextPrimary);
        if (!busy && top < y1) {
            const D2D1_RECT_F hitRc{rc.left, rc.top, rc.right, std::min(rc.bottom, y1)};
            RegisterHit(hitRc, id, [this, r]() {
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                SelectRow(static_cast<size_t>(r), shift, ctrl);
                if (m_dblClick && !shift && !ctrl) FocusInspector();
            });
        }
    }
    m_renderer.PopClip();

    if (maxScroll > 0) {
        const float trackH = y1 - y0 - 8.0f;
        const float thumbH = std::max(24.0f, trackH * static_cast<float>(m_listRows) / static_cast<float>(total));
        const float thumbY = y0 + 4.0f + (trackH - thumbH) * static_cast<float>(m_listScroll) / static_cast<float>(maxScroll);
        m_renderer.FillRoundedRect({x1 - 5.0f, thumbY, x1 - 2.0f, thumbY + thumbH}, 1.5f, HexColor(0xFFFFFF, 0.18f));
    }
}

// =============================================================================
// Inspector: the settings of the selected action
// =============================================================================
void MacroEditor::RenderInspector(float x0, float x1, float y0, float y1) {
    const float pad = kPad;
    const float x   = x0 + pad;
    float       y   = y0 + 12.0f;
    const float cw  = x1 - x - pad;
    (void)y1;

    if (m_selection.size() != 1) {
        const std::wstring msg = m_selection.empty() ? std::wstring(L"Select an action to edit it")
                                                     : std::format(L"{} actions selected", macro::TopLevelSelection(m_draft.actions, m_selection).size());
        m_renderer.DrawText(msg, {x0, y0, x1, y0 + kInspectorH * 0.5f + 8.0f}, TextStyle::BodyMedium, ThemeTokens::kTextSecondary,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        if (!m_selection.empty()) {
            m_renderer.DrawText(L"Move, group, copy or delete them together", {x0, y0 + kInspectorH * 0.5f + 6.0f, x1, y0 + kInspectorH * 0.5f + 26.0f},
                                TextStyle::Caption, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        return;
    }
    macro::Action* action = SelectedAction();
    if (!action) return;
    const bool busy = Busy();

    // Title: the action as it reads in the list
    const ActionBadge badge = BadgeFor(*action);
    const D2D1_RECT_F bRc{x, y, x + 46.0f, y + 16.0f};
    m_renderer.FillRoundedRect(bRc, 4.0f, D2D1_COLOR_F{badge.color.r, badge.color.g, badge.color.b, 0.14f});
    m_renderer.DrawText(badge.tag, bRc, TextStyle::Caption, badge.color, DWRITE_TEXT_ALIGNMENT_CENTER);
    m_renderer.DrawText(DescribeAction(*action), {bRc.right + 10.0f, y - 2.0f, x1 - pad, y + 18.0f}, TextStyle::BodyMedium,
                        ThemeTokens::kTextPrimary);
    y += 30.0f;

    const float row1 = y;          // labels
    const float c1   = y + 16.0f;  // controls
    const float row2 = c1 + 28.0f + 12.0f;
    const float c2   = row2 + 16.0f;
    const auto label = [&](float lx, float ly, const wchar_t* text) { Caption(lx, ly, 200.0f, text, ThemeTokens::kTextMuted); };

    // Small factories for the common fields
    const auto msField = [&](D2D1_RECT_F rc, const char* id, uint32_t value, uint32_t maxValue, const wchar_t* zeroText,
                             std::function<uint32_t(const macro::Action&)> get,
                             std::function<bool(macro::Action&, uint32_t)> set) {
        Field(rc, id, (value == 0 && zeroText) ? std::wstring(zeroText) : Ms(value), value == 0 && zeroText ? std::wstring() : std::to_wstring(value),
              FieldKind::Unsigned, 8,
              [this, set, maxValue](const std::wstring& t) {
                  const auto v = t.empty() ? std::optional<int64_t>(0) : ParseInt(t);
                  if (!v) return;
                  const auto ms = Clamp64<uint32_t>(*v, 0, maxValue);
                  ModifySelected([&](macro::Action& a) { return set(a, ms); });
              },
              [this, get, set, maxValue](int n) {
                  ModifySelected([&](macro::Action& a) {
                      const uint32_t cur  = get(a);
                      const int64_t  step = cur >= 1000 ? 100 : (cur >= 100 ? 10 : 1);
                      const auto     ms   = Clamp64<uint32_t>(static_cast<int64_t>(cur) + step * n, 0, maxValue);
                      return set(a, ms);
                  });
              });
    };
    const auto coordField = [&](D2D1_RECT_F rc, const char* id, int32_t value,
                                std::function<int32_t(const macro::Action&)> get,
                                std::function<bool(macro::Action&, int32_t)> set) {
        Field(rc, id, std::to_wstring(value), std::to_wstring(value), FieldKind::Signed, 7,
              [this, set](const std::wstring& t) {
                  const auto v = ParseInt(t);
                  if (!v) return;
                  const auto c = Clamp64<int32_t>(*v, -macro::kMaxCoordinate, macro::kMaxCoordinate);
                  ModifySelected([&](macro::Action& a) { return set(a, c); });
              },
              [this, get, set](int n) {
                  ModifySelected([&](macro::Action& a) {
                      const int32_t cur = get(a);
                      const auto    c   = Clamp64<int32_t>(static_cast<int64_t>(cur) + n, -macro::kMaxCoordinate, macro::kMaxCoordinate);
                      return set(a, c);
                  });
              });
    };
    const auto pctField = [&](D2D1_RECT_F rc, const char* id, double value,
                              std::function<double(const macro::Action&)> get,
                              std::function<bool(macro::Action&, double)> set) {
        const double pct100 = std::clamp(value * 100.0, 0.0, 100.0);
        const std::wstring editStr = Trimmed(pct100);
        Field(rc, id, editStr + L"%", editStr, FieldKind::Decimal, 6,
              [this, set](const std::wstring& t) {
                  const auto v = ParseDecimal(t);
                  if (!v) return;
                  const double next = std::clamp(std::round(*v * 100.0) / 10000.0, 0.0, 1.0);
                  ModifySelected([&](macro::Action& a) { return set(a, next); });
              },
              [this, get, set](int n) {
                  ModifySelected([&](macro::Action& a) {
                      const double cur  = get(a);
                      const double next = std::clamp(std::round((cur * 100.0 + static_cast<double>(n)) * 10.0) / 1000.0, 0.0, 1.0);
                      return set(a, next);
                  });
              });
    };
    const auto pressMode = [&](float px, float width, macro::PressMode mode, std::function<bool(macro::Action&, macro::PressMode)> set,
                               const wchar_t* first) {
        label(px, row1, L"Action");
        Segmented({px, c1, px + width, c1 + 28.0f}, {first, L"Down", L"Up"}, static_cast<int>(mode), "i_pm_",
                  [this, set](int i) {
                      ModifySelected([&](macro::Action& a) { return set(a, static_cast<macro::PressMode>(i)); });
                  },
                  !busy);
    };
    const auto pickButton = [&](D2D1_RECT_F rc) {
        Button(rc, m_picking ? L"Click..." : L"Pick", "i_pick", [this]() { PickPosition(); }, !busy && !m_picking);
        if (IsHovered("i_pick")) {
            m_tip       = L"Click anywhere on the screen to use that spot";
            m_tipAnchor = rc;
        }
    };

    if (auto* k = std::get_if<macro::KeyAction>(&action->data)) {
        label(x, row1, L"Key");
        const bool capturing = m_capture == Capture::ActionKey;
        const D2D1_RECT_F keyRc{x, c1, x + 140.0f, c1 + 28.0f};
        m_renderer.DrawKeycap(keyRc, capturing ? L"Press a key" : FormatVkName(k->vk), capturing, !busy && IsHovered("i_key"),
                              ThemeTokens::kAccentMacro);
        if (!busy) {
            RegisterHit(keyRc, "i_key", [this]() {
                if (m_capture == Capture::ActionKey) CancelCapture();
                else BeginCapture(Capture::ActionKey);
            });
        }
        pressMode(
            x + 152.0f, 180.0f, k->mode,
            [](macro::Action& a, macro::PressMode m) {
                auto* key = std::get_if<macro::KeyAction>(&a.data);
                if (!key || key->mode == m) return false;
                key->mode = m;
                return true;
            },
            L"Press");
        if (k->mode == macro::PressMode::Press) {
            label(x + 344.0f, row1, L"Hold");
            msField(
                {x + 344.0f, c1, x + 444.0f, c1 + 28.0f}, "i_hold", k->holdMs, macro::kMaxHoldMs, L"No hold",
                [](const macro::Action& a) {
                    const auto* key = std::get_if<macro::KeyAction>(&a.data);
                    return key ? key->holdMs : 0u;
                },
                [](macro::Action& a, uint32_t v) {
                    auto* key = std::get_if<macro::KeyAction>(&a.data);
                    if (!key || key->holdMs == v) return false;
                    key->holdMs = v;
                    return true;
                });
        }
        label(x, row2, L"Together with");
        const wchar_t* mods[] = {L"Ctrl", L"Shift", L"Alt", L"Win"};
        const uint8_t selfMod = ModifierBitForVk(k->vk);
        for (int i = 0; i < 4; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            const bool isSelf = (bit == selfMod);
            const std::string id = "i_mod_" + std::to_string(i);
            const bool on = !isSelf && (k->modifiers & bit) != 0;
            Chip({x + static_cast<float>(i) * 58.0f, c2, x + static_cast<float>(i) * 58.0f + 52.0f, c2 + 28.0f}, mods[i], on, id.c_str(),
                 (busy || isSelf) ? std::function<void()>{} : std::function<void()>{[this, bit]() {
                     if (Busy()) return;
                     ModifySelected([bit](macro::Action& a) {
                         auto* key = std::get_if<macro::KeyAction>(&a.data);
                         if (!key || bit == ModifierBitForVk(key->vk)) return false;
                         key->modifiers = static_cast<uint8_t>(key->modifiers ^ bit);
                         return true;
                     });
                 }});
        }
        const D2D1_RECT_F sw{x + 250.0f, c2 + 5.0f, x + 282.0f, c2 + 23.0f};
        m_renderer.DrawSwitch(sw, k->scanCode ? 1.0f : 0.0f, ThemeTokens::kAccentMacro, !busy && IsHovered("i_scan"));
        if (!busy) {
            RegisterHit({sw.left, c2, x + 520.0f, c2 + 28.0f}, "i_scan", [this]() {
                if (Busy()) return;
                ModifySelected([](macro::Action& a) {
                    auto* key = std::get_if<macro::KeyAction>(&a.data);
                    if (!key) return false;
                    key->scanCode = !key->scanCode;
                    return true;
                });
            });
        }
        m_renderer.DrawText(L"Send as scan code, reaches most games", {sw.right + 10.0f, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body,
                            ThemeTokens::kTextSecondary);
    } else if (auto* b = std::get_if<macro::MouseButtonAction>(&action->data)) {
        label(x, row1, L"Button");
        Segmented({x, c1, x + 220.0f, c1 + 28.0f}, {L"Left", L"Right", L"Mid", L"M4", L"M5"}, static_cast<int>(b->button), "i_btn_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                          const auto next = static_cast<macro::MouseButtonId>(i);
                          if (!btn || btn->button == next) return false;
                          btn->button = next;
                          return true;
                      });
                  },
                  !busy);
        pressMode(
            x + 232.0f, 150.0f, b->mode,
            [](macro::Action& a, macro::PressMode m) {
                auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                if (!btn || btn->mode == m) return false;
                btn->mode = m;
                return true;
            },
            L"Click");
        if (b->mode == macro::PressMode::Press) {
            label(x + 394.0f, row1, L"Hold");
            msField(
                {x + 394.0f, c1, x + 484.0f, c1 + 28.0f}, "i_hold", b->holdMs, macro::kMaxHoldMs, L"No hold",
                [](const macro::Action& a) {
                    const auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                    return btn ? btn->holdMs : 0u;
                },
                [](macro::Action& a, uint32_t v) {
                    auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                    if (!btn || btn->holdMs == v) return false;
                    btn->holdMs = v;
                    return true;
                });
        }
        label(x, row2, L"Where");
        const int btnWhereSel = (b->move == macro::MoveMode::None) ? 0
                              : (b->move == macro::MoveMode::Relative ? 3 : (b->windowRelative ? 2 : 1));
        Segmented({x, c2, x + 244.0f, c2 + 28.0f}, {L"Cursor", L"Screen", L"Win %", L"Offset"}, btnWhereSel, "i_mv_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                          if (!btn) return false;
                          const macro::MoveMode nextMove = (i == 0) ? macro::MoveMode::None
                                                         : (i == 3 ? macro::MoveMode::Relative : macro::MoveMode::Absolute);
                          const bool nextRel = (i == 2);
                          if (btn->move == nextMove && btn->windowRelative == nextRel) return false;
                          if (nextMove == macro::MoveMode::Absolute && btn->move != macro::MoveMode::Absolute) {
                              POINT pt{};
                              GetCursorPos(&pt);
                              btn->x = pt.x;
                              btn->y = pt.y;
                          } else if (nextMove == macro::MoveMode::Relative) {
                              btn->x = 0;
                              btn->y = 0;
                          }
                          btn->move           = nextMove;
                          btn->windowRelative = nextRel;
                          return true;
                      });
                  },
                  !busy);
        if (b->move != macro::MoveMode::None) {
            if (b->move == macro::MoveMode::Absolute && b->windowRelative) {
                label(x + 254.0f, row2, L"X %");
                pctField(
                    {x + 254.0f, c2, x + 324.0f, c2 + 28.0f}, "i_x", b->xPct,
                    [](const macro::Action& a) {
                        const auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        return btn ? btn->xPct : 0.5;
                    },
                    [](macro::Action& a, double v) {
                        auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        if (!btn || btn->xPct == v) return false;
                        btn->xPct = v;
                        return true;
                    });
                label(x + 332.0f, row2, L"Y %");
                pctField(
                    {x + 332.0f, c2, x + 402.0f, c2 + 28.0f}, "i_y", b->yPct,
                    [](const macro::Action& a) {
                        const auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        return btn ? btn->yPct : 0.5;
                    },
                    [](macro::Action& a, double v) {
                        auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        if (!btn || btn->yPct == v) return false;
                        btn->yPct = v;
                        return true;
                    });
            } else {
                label(x + 254.0f, row2, L"X");
                coordField(
                    {x + 254.0f, c2, x + 324.0f, c2 + 28.0f}, "i_x", b->x,
                    [](const macro::Action& a) {
                        const auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        return btn ? btn->x : 0;
                    },
                    [](macro::Action& a, int32_t v) {
                        auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        if (!btn || btn->x == v) return false;
                        btn->x = v;
                        return true;
                    });
                label(x + 332.0f, row2, L"Y");
                coordField(
                    {x + 332.0f, c2, x + 402.0f, c2 + 28.0f}, "i_y", b->y,
                    [](const macro::Action& a) {
                        const auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        return btn ? btn->y : 0;
                    },
                    [](macro::Action& a, int32_t v) {
                        auto* btn = std::get_if<macro::MouseButtonAction>(&a.data);
                        if (!btn || btn->y == v) return false;
                        btn->y = v;
                        return true;
                    });
            }
            if (b->move == macro::MoveMode::Absolute) pickButton({x + 410.0f, c2, x + 484.0f, c2 + 28.0f});
        } else {
            m_renderer.DrawText(L"Clicks wherever the cursor is", {x + 254.0f, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
        }
    } else if (auto* mv = std::get_if<macro::MouseMoveAction>(&action->data)) {
        label(x, row1, L"Where");
        const int sel = (mv->mode == macro::MoveMode::Relative) ? 2 : (mv->windowRelative ? 1 : 0);
        Segmented({x, c1, x + 210.0f, c1 + 28.0f}, {L"Screen", L"Win %", L"Offset"}, sel, "i_mv2_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                          if (!m) return false;
                          const auto next    = (i == 2) ? macro::MoveMode::Relative : macro::MoveMode::Absolute;
                          const bool nextRel = (i == 1);
                          if (next == m->mode && nextRel == m->windowRelative) return false;
                          if (next == macro::MoveMode::Relative) {
                              m->x = 0;
                              m->y = 0;
                          } else if (m->mode != macro::MoveMode::Absolute) {
                              POINT pt{};
                              GetCursorPos(&pt);
                              m->x = pt.x;
                              m->y = pt.y;
                          }
                          m->mode           = next;
                          m->windowRelative = nextRel;
                          return true;
                      });
                  },
                  !busy);
        if (mv->mode == macro::MoveMode::Absolute && mv->windowRelative) {
            label(x + 220.0f, row1, L"X %");
            pctField(
                {x + 220.0f, c1, x + 294.0f, c1 + 28.0f}, "i_x", mv->xPct,
                [](const macro::Action& a) {
                    const auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    return m ? m->xPct : 0.5;
                },
                [](macro::Action& a, double v) {
                    auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    if (!m || m->xPct == v) return false;
                    m->xPct = v;
                    return true;
                });
            label(x + 302.0f, row1, L"Y %");
            pctField(
                {x + 302.0f, c1, x + 376.0f, c1 + 28.0f}, "i_y", mv->yPct,
                [](const macro::Action& a) {
                    const auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    return m ? m->yPct : 0.5;
                },
                [](macro::Action& a, double v) {
                    auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    if (!m || m->yPct == v) return false;
                    m->yPct = v;
                    return true;
                });
        } else {
            label(x + 220.0f, row1, mv->mode == macro::MoveMode::Relative ? L"X by" : L"X");
            coordField(
                {x + 220.0f, c1, x + 294.0f, c1 + 28.0f}, "i_x", mv->x,
                [](const macro::Action& a) {
                    const auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    return m ? m->x : 0;
                },
                [](macro::Action& a, int32_t v) {
                    auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    if (!m || m->x == v) return false;
                    m->x = v;
                    return true;
                });
            label(x + 302.0f, row1, mv->mode == macro::MoveMode::Relative ? L"Y by" : L"Y");
            coordField(
                {x + 302.0f, c1, x + 376.0f, c1 + 28.0f}, "i_y", mv->y,
                [](const macro::Action& a) {
                    const auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    return m ? m->y : 0;
                },
                [](macro::Action& a, int32_t v) {
                    auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                    if (!m || m->y == v) return false;
                    m->y = v;
                    return true;
                });
        }
        if (mv->mode != macro::MoveMode::Relative) pickButton({x + 384.0f, c1, x + 458.0f, c1 + 28.0f});
        label(x, row2, L"Glide");
        msField(
            {x, c2, x + 110.0f, c2 + 28.0f}, "i_glide", mv->durationMs, macro::kMaxMoveDurationMs, L"Jump",
            [](const macro::Action& a) {
                const auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                return m ? m->durationMs : 0u;
            },
            [](macro::Action& a, uint32_t v) {
                auto* m = std::get_if<macro::MouseMoveAction>(&a.data);
                if (!m || m->durationMs == v) return false;
                m->durationMs = v;
                return true;
            });
        m_renderer.DrawText(L"Glide moves in small steps over this time instead of jumping", {x + 122.0f, c2, x1 - pad, c2 + 28.0f},
                            TextStyle::Body, ThemeTokens::kTextSecondary);
    } else if (auto* wh = std::get_if<macro::MouseWheelAction>(&action->data)) {
        label(x, row1, L"Direction");
        const int dir = wh->horizontal ? (wh->delta >= 0 ? 3 : 2) : (wh->delta >= 0 ? 0 : 1);
        Segmented({x, c1, x + 230.0f, c1 + 28.0f}, {L"Up", L"Down", L"Left", L"Right"}, dir, "i_wd_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* w = std::get_if<macro::MouseWheelAction>(&a.data);
                          if (!w) return false;
                          const int32_t mag       = std::max<int32_t>(120, std::abs(w->delta));
                          const bool    nextHoriz = i >= 2;
                          const int32_t nextDelta = (i == 0 || i == 3) ? mag : -mag;
                          if (w->horizontal == nextHoriz && w->delta == nextDelta) return false;
                          w->horizontal = nextHoriz;
                          w->delta      = nextDelta;
                          return true;
                      });
                  },
                  !busy);
        label(x + 242.0f, row1, L"Notches");
        const int32_t notches = std::max<int32_t>(1, std::abs(wh->delta) / 120);
        const auto setNotches = [this](int64_t n) {
            const int32_t v = static_cast<int32_t>(std::clamp<int64_t>(n, 1, macro::kMaxWheelDelta / 120));
            ModifySelected([v](macro::Action& a) {
                auto* w = std::get_if<macro::MouseWheelAction>(&a.data);
                if (!w) return false;
                const int32_t next = (w->delta >= 0 ? 1 : -1) * v * 120;
                if (next == w->delta) return false;
                w->delta = next;
                return true;
            });
        };
        Field({x + 242.0f, c1, x + 322.0f, c1 + 28.0f}, "i_notches", std::to_wstring(notches), std::to_wstring(notches), FieldKind::Unsigned, 3,
              [setNotches](const std::wstring& t) {
                  if (const auto v = ParseInt(t)) setNotches(*v);
              },
              [this](int n) {
                  ModifySelected([n](macro::Action& a) {
                      auto* w = std::get_if<macro::MouseWheelAction>(&a.data);
                      if (!w) return false;
                      const int64_t cur         = std::max<int32_t>(1, std::abs(w->delta) / 120);
                      const int32_t nextNotches = static_cast<int32_t>(std::clamp<int64_t>(cur + n, 1, macro::kMaxWheelDelta / 120));
                      const int32_t next        = (w->delta >= 0 ? 1 : -1) * nextNotches * 120;
                      if (next == w->delta) return false;
                      w->delta = next;
                      return true;
                  });
              });
        m_renderer.DrawText(L"One notch is one click of the wheel", {x, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
    } else if (auto* t = std::get_if<macro::TextAction>(&action->data)) {
        label(x, row1, L"Text");
        const std::wstring text = ToField(t->text, true);
        Field({x, c1, x + cw, c1 + 28.0f}, "i_text", text, text, FieldKind::Text, macro::kMaxTextBytes,
              [this](const std::wstring& s) {
                  const std::string v = FromField(s, macro::kMaxTextBytes, true);
                  ModifySelected([&](macro::Action& a) {
                      auto* ta = std::get_if<macro::TextAction>(&a.data);
                      if (!ta || ta->text == v) return false;
                      ta->text = v;
                      return true;
                  });
              },
              nullptr, true, L"Click to enter the text to type");
        m_renderer.DrawText(L"Typed as characters, so the keyboard layout does not matter. Shift+Enter starts a new line.",
                            {x, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
    } else if (auto* w = std::get_if<macro::WaitAction>(&action->data)) {
        const bool random = w->maxMs > w->minMs;
        label(x, row1, L"Wait");
        Segmented({x, c1, x + 160.0f, c1 + 28.0f}, {L"Fixed", L"Random"}, random ? 1 : 0, "i_wm_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* wa = std::get_if<macro::WaitAction>(&a.data);
                          if (!wa) return false;
                          if (i == 0) {
                              if (wa->maxMs == wa->minMs) return false;
                              wa->maxMs = wa->minMs;
                          } else {
                              if (wa->maxMs > wa->minMs) return false;
                              wa->maxMs = std::min(macro::kMaxWaitMs, std::max(wa->minMs * 2, wa->minMs + 50));
                              if (wa->maxMs <= wa->minMs && wa->minMs > 0) wa->minMs = wa->maxMs - 1;
                          }
                          return true;
                      });
                  },
                  !busy);
        label(x + 172.0f, row1, random ? L"From" : L"Time");
        msField(
            {x + 172.0f, c1, x + 282.0f, c1 + 28.0f}, "i_wait", w->minMs, macro::kMaxWaitMs, nullptr,
            [](const macro::Action& a) {
                const auto* wa = std::get_if<macro::WaitAction>(&a.data);
                return wa ? wa->minMs : 0u;
            },
            [](macro::Action& a, uint32_t v) {
                auto* wa = std::get_if<macro::WaitAction>(&a.data);
                if (!wa) return false;
                const bool isRand = wa->maxMs > wa->minMs;
                const uint32_t nextMin = isRand ? std::min(v, macro::kMaxWaitMs - 1) : v;
                const uint32_t nextMax = !isRand ? nextMin : std::max(wa->maxMs, nextMin + 1);
                if (wa->minMs == nextMin && wa->maxMs == nextMax) return false;
                wa->minMs = nextMin;
                wa->maxMs = nextMax;
                return true;
            });
        if (random) {
            label(x + 294.0f, row1, L"To");
            msField(
                {x + 294.0f, c1, x + 404.0f, c1 + 28.0f}, "i_wait2", w->maxMs, macro::kMaxWaitMs, nullptr,
                [](const macro::Action& a) {
                    const auto* wa = std::get_if<macro::WaitAction>(&a.data);
                    return wa ? wa->maxMs : 0u;
                },
                [](macro::Action& a, uint32_t v) {
                    auto* wa = std::get_if<macro::WaitAction>(&a.data);
                    if (!wa) return false;
                    const uint32_t nextMax = std::max(v, std::min(macro::kMaxWaitMs, wa->minMs + 1));
                    if (wa->maxMs == nextMax) return false;
                    wa->maxMs = nextMax;
                    return true;
                });
        }
        m_renderer.DrawText(random ? L"Each run waits a different time in this range, which looks more human"
                                   : L"1000 ms is one second. Speed in the macro settings scales every wait",
                            {x, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
    } else if (auto* c = std::get_if<macro::CommentAction>(&action->data)) {
        label(x, row1, L"Note");
        const std::wstring text = ToField(c->text, false);
        Field({x, c1, x + cw, c1 + 28.0f}, "i_text", text, text, FieldKind::Text, macro::kMaxCommentBytes,
              [this](const std::wstring& s) {
                  const std::string v = FromField(s, macro::kMaxCommentBytes, false);
                  ModifySelected([&](macro::Action& a) {
                      auto* ca = std::get_if<macro::CommentAction>(&a.data);
                      if (!ca || ca->text == v) return false;
                      ca->text = v;
                      return true;
                  });
              },
              nullptr, false, L"Click to write a note");
        m_renderer.DrawText(L"Notes do nothing when the macro runs, they keep long macros readable", {x, c2, x1 - pad, c2 + 28.0f},
                            TextStyle::Body, ThemeTokens::kTextSecondary);
    } else if (auto* g = std::get_if<macro::GroupAction>(&action->data)) {
        label(x, row1, L"Repeat");
        Segmented({x, c1, x + 210.0f, c1 + 28.0f}, {L"Times", L"Until stopped"}, g->repeat == 0 ? 1 : 0, "i_gm_",
                  [this](int i) {
                      ModifySelected([i](macro::Action& a) {
                          auto* ga = std::get_if<macro::GroupAction>(&a.data);
                          if (!ga) return false;
                          if (i == 1) {
                              if (ga->repeat == 0) return false;
                              ga->repeat = 0;
                          } else {
                              if (ga->repeat > 0) return false;
                              ga->repeat = 2;
                          }
                          return true;
                      });
                  },
                  !busy);
        if (g->repeat > 0) {
            label(x + 222.0f, row1, L"Times");
            const uint32_t rep = g->repeat;
            Field({x + 222.0f, c1, x + 312.0f, c1 + 28.0f}, "i_repeat", std::to_wstring(rep), std::to_wstring(rep), FieldKind::Unsigned, 7,
                  [this](const std::wstring& s) {
                      const auto v = ParseInt(s);
                      if (!v) return;
                      const auto n = Clamp64<uint32_t>(*v, 1, macro::kMaxRepeat);
                      ModifySelected([n](macro::Action& a) {
                          auto* ga = std::get_if<macro::GroupAction>(&a.data);
                          if (!ga || ga->repeat == n) return false;
                          ga->repeat = n;
                          return true;
                      });
                  },
                  [this](int n) {
                      ModifySelected([n](macro::Action& a) {
                          auto* ga = std::get_if<macro::GroupAction>(&a.data);
                          if (!ga) return false;
                          const auto next = Clamp64<uint32_t>(static_cast<int64_t>(ga->repeat) + n, 1, macro::kMaxRepeat);
                          if (ga->repeat == next) return false;
                          ga->repeat = next;
                          return true;
                      });
                  });
        }
        m_renderer.DrawText(g->repeat == 0 ? L"Repeats the actions inside until the macro is stopped"
                                           : L"Runs the actions inside this many times. Add actions to it with the group selected",
                            {x, c2, x1 - pad, c2 + 28.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
    }
}

// =============================================================================
// Footer and toast
// =============================================================================
void MacroEditor::RenderFooter(float w, float h) {
    const float top = h - kFooterH;
    m_renderer.FillRect({0.0f, top, w, h}, ThemeTokens::kBgFooter);
    m_renderer.DrawLine(0.0f, top, w, top, ThemeTokens::kHairline);
    const float pad = kPad;
    const bool  running = m_testRunning.load();

    std::wstring status;
    D2D1_COLOR_F color = ThemeTokens::kTextSecondary;
    if (m_countdown > 0) {
        status = std::format(L"Test starts in {} s. Switch to your game, Esc cancels", m_countdown);
        color  = ThemeTokens::kAccentMacroText;
    } else if (running) {
        status = L"Test run playing. Esc stops it";
        color  = ThemeTokens::kEmerald;
    } else if (m_recording) {
        status = std::format(L"Recording, {} inputs. Ctrl+F10 stops", m_recorded.size());
        color  = ThemeTokens::kDangerHover;
    } else if (m_dirty) {
        status = L"Unsaved changes";
        color  = ThemeTokens::kAmber;
    } else {
        status = m_isNew ? L"New macro, not saved yet" : L"All changes saved";
    }
    m_renderer.DrawText(status, {pad, top, w - 340.0f, h}, TextStyle::Body, color);

    const float by = top + 12.0f;
    const D2D1_RECT_F saveRc{w - pad - 96.0f, by, w - pad, by + 32.0f};
    const D2D1_RECT_F cancelRc{saveRc.left - 8.0f - 84.0f, by, saveRc.left - 8.0f, by + 32.0f};
    const D2D1_RECT_F testRc{cancelRc.left - 8.0f - 120.0f, by, cancelRc.left - 8.0f, by + 32.0f};
    const bool busy = Busy();
    const std::wstring testLabel = running ? L"Stop test" : (m_countdown > 0 ? L"Cancel test" : L"Test run");
    Button(testRc, testLabel, "test_btn", [this]() { ToggleTest(); }, !m_recording && !m_picking, false, running || m_countdown > 0);
    if (IsHovered("test_btn") && !running && m_countdown == 0) {
        m_tip       = L"Plays the macro once after 3 seconds. Esc stops it";
        m_tipAnchor = {testRc.left, testRc.top - 64.0f, testRc.right, testRc.top - 34.0f};
    }
    Button(cancelRc, L"Close", "cancel_btn", [this]() { PostMessageW(m_hwnd, WM_CLOSE, 0, 0); }, !busy);
    Button(saveRc, L"Save", "save_btn", [this]() { Save(true); }, !busy, true);
}

void MacroEditor::RenderToast(float w, float h) {
    if (m_toast.empty()) return;
    const float tw   = std::min(w - kPanelW - 24.0f, m_renderer.MeasureTextWidth(m_toast, TextStyle::Body) + 32.0f);
    const float y    = h - kFooterH - kInspectorH - 44.0f; // over the bottom of the list, clear of the inspector
    const float cx   = (kPanelW + w) * 0.5f;
    const D2D1_RECT_F fit{cx - tw * 0.5f, y, cx + tw * 0.5f, y + 32.0f};
    m_renderer.FillRoundedRect(fit, 8.0f, ThemeTokens::kBgHover);
    m_renderer.DrawRoundedRect(fit, 8.0f, m_toastWarn ? HexColor(0xF59E0B, 0.6f) : ThemeTokens::kHairlineStrong);
    m_renderer.DrawText(m_toast, fit, TextStyle::Body, m_toastWarn ? HexColor(0xF5B342) : ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
}

} // namespace cadence::ui
