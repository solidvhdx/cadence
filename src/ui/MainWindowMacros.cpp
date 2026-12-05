#include "ui/MainWindow.hpp"
#include "ui/MacroText.hpp"
#include "ui/UiHelpers.hpp"

#include "core/MacroFormat.hpp"
#include "core/MacroImport.hpp"
#include "core/MacroWin32.hpp"
#include "core/StringUtil.hpp"

#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <format>

// The macro side of the window: flipping, the macro list, macro settings, import / export and the engine hookup.

namespace cadence::ui {

namespace {

constexpr float kMacroRowH      = 48.0f;
constexpr float kMacroFooterH   = 84.0f;
constexpr float kMacroDropH     = 40.0f;   // import drop zone, 10 px apart from the list and the footer

std::wstring ShortName(const std::string& utf8, size_t maxChars) {
    std::wstring name = Utf8ToWide(utf8);
    if (name.size() > maxChars) {
        name.resize(maxChars);
        if (!name.empty() && IS_HIGH_SURROGATE(name.back())) name.pop_back();
        name += L"…";
    }
    return name;
}

std::wstring LowerCase(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// Keys that let a macro from someone else leave the game: Start / context menu
bool UsesRiskyKeys(const std::vector<macro::Action>& actions, int depth = 0) {
    if (depth > macro::kMaxGroupDepth) return false;
    for (const auto& a : actions) {
        if (const auto* k = std::get_if<macro::KeyAction>(&a.data)) {
            if (k->vk == VK_LWIN || k->vk == VK_RWIN || k->vk == VK_APPS || (k->modifiers & macro::kModWin)) return true;
        } else if (const auto* g = std::get_if<macro::GroupAction>(&a.data)) {
            if (UsesRiskyKeys(g->actions, depth + 1)) return true;
        }
    }
    return false;
}

bool TypesText(const std::vector<macro::Action>& actions, int depth = 0) {
    if (depth > macro::kMaxGroupDepth) return false;
    for (const auto& a : actions) {
        if (std::holds_alternative<macro::TextAction>(a.data)) return true;
        if (const auto* g = std::get_if<macro::GroupAction>(&a.data)) {
            if (TypesText(g->actions, depth + 1)) return true;
        }
    }
    return false;
}

std::wstring SafeFileName(const std::string& utf8) {
    std::wstring name = Utf8ToWide(utf8);
    for (auto& c : name) {
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
    }
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    if (name.empty()) name = L"macro";
    if (name.size() > 60) name.resize(60);
    return name;
}

} // namespace

// =============================================================================
// Storage and engine
// =============================================================================
std::filesystem::path MainWindow::MacroFilePath() {
    return ConfigManager::DefaultConfigPath().parent_path() / L"macros.cadmacro";
}

void MainWindow::LoadMacros() {
    const auto path   = MacroFilePath();
    auto       loaded = macro::LoadProjectFile(path);
    if (loaded) {
        m_macroProject = std::move(*loaded);
        return;
    }
    if (loaded.error() == macro::MacroFileError::NotFound) return;

    // Keep the unreadable file: saving the empty list would otherwise overwrite the user's macros
    std::filesystem::path backup = path;
    backup += L".bak";
    std::error_code ec;
    std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing, ec);
    std::wstring notice = Utf8ToWide(std::string(macro::DescribeMacroFileError(loaded.error())));
    notice += ec ? L" - macros not loaded" : L" - backup saved as macros.cadmacro.bak";
    m_startupNotice = m_startupNotice.empty() ? notice : m_startupNotice + L" · " + notice;
}

void MainWindow::SaveMacros() {
    if (macro::SaveProjectFile(MacroFilePath(), m_macroProject)) {
        m_macroSaveErrorShown = false;
        return;
    }
    if (!m_macroSaveErrorShown && m_hwnd) {
        m_macroSaveErrorShown = true;
        ShowToast(L"Could not save macros (%APPDATA%\\Cadence)", true);
    }
}

void MainWindow::ApplyMacroChange() {
    if (m_macroEngine) m_macroEngine->SetMacros(m_macroProject.macros);
    SaveMacros();
    UpdateTrayIconState();
    RequestRender();
}

void MainWindow::UpdatePanicFallback() {
    // Hold the global kill-key registration only while something can actually be stopped
    const bool macrosLive = m_macrosEnabled || (m_macroEngine && m_macroEngine->RunningCount() > 0);
    m_hotkeys.SetPanicFallbackEnabled(m_engine.State() != EngineState::Idle || macrosLive);
}

void MainWindow::PanicStopAll() {
    m_engine.PanicStop();
    m_keepAliveKeyboard.ReleaseAll();
    m_keepAliveKeyDown = false;
    if (m_hwnd) KillTimer(m_hwnd, kTimerKeepAliveUp);
    m_pendingRunId.clear();
    if (m_editor) m_editor->StopActivity(); // test run and recording
    if (m_macroEngine) {
        m_macrosEnabled = false;
        m_macroEngine->SetEnabled(false); // stops every macro, held keys and buttons are released by each run
        m_macroEngine->StopAll();         // manual runs as well
    }
    if (m_config.settings.audioTickEnabled) {
        m_audioCue.Play(SoundCue::Kill);
    }
    m_wasAnyActive = false;
    UpdatePanicFallback();
    UpdateTrayIconState();
    UpdateMiniHud();
    ShowToast(L"Halted - all inputs released", true);
    RequestRender();
}

void MainWindow::SetMacrosEnabled(bool enabled) {
    m_macrosEnabled = enabled;
    if (m_macroEngine) m_macroEngine->SetEnabled(enabled);
    UpdatePanicFallback();
    UpdateTrayIconState();
    UpdateMiniHud();
    ShowToast(enabled ? L"Macros on - triggers are armed" : L"Macros off", !enabled);
    RequestRender();
}

bool MainWindow::OnMacroRawInput(bool isMouse, uint16_t code, bool isDown) {
    if (!m_macroEngine) return false;
    // The editor's recorder / key-capture consumes raw input so clicker and macro triggers never fire during it
    if (m_editor && m_editor->HandleRawInput(isMouse, code, isDown)) return true;

    // Quick profile switching via Ctrl+1..9 (works in-game unless typing/capturing)
    if (!isMouse && isDown && code >= '1' && code <= '9') {
        const bool ctrlHeld = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0;
        const bool typing   = m_editingRate || m_namingProfile || m_searchFocused;
        if (ctrlHeld && !typing && !m_updateModalOpen && !m_systemDialogOpen && m_captureKind == CaptureKind::None) {
            if (TryQuickSwitchProfile(code)) return false;
        }
    }
    const HotkeyBinding binding{isMouse ? HotkeySource::Mouse : HotkeySource::Keyboard, code};
    if (binding == m_config.settings.macroToggleHotkey) {
        const bool typing = m_editingRate || m_namingProfile || m_searchFocused;
        if (isDown && !typing && !m_updateModalOpen && !m_systemDialogOpen && m_captureKind == CaptureKind::None) {
            SetMacrosEnabled(!m_macrosEnabled);
        }
        return false;
    }
    // Keys of the autoclicker and the kill switch are never macro triggers
    if (binding == m_config.cps.hotkey || binding == m_config.kps.hotkey || binding == m_config.settings.panicHotkey) return false;
    // The click that brings any Cadence window (main window, editor, dialog) to the front arrives before WM_ACTIVATEAPP
    if (isMouse && isDown) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            if (const HWND under = WindowFromPoint(pt)) {
                DWORD pid = 0;
                GetWindowThreadProcessId(under, &pid);
                if (pid == GetCurrentProcessId()) return false;
            }
        }
    }
    if (isDown) {
        uint8_t actualMods = 0;
        if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) actualMods |= macro::kModCtrl;
        if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   actualMods |= macro::kModShift;
        if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    actualMods |= macro::kModAlt;
        if ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0) {
            actualMods |= macro::kModWin;
        }
        m_macroEngine->SyncHeldModifiers(actualMods);
    }
    m_macroEngine->OnInput(macro::InputEvent{isMouse ? macro::InputDevice::Mouse : macro::InputDevice::Keyboard, code, isDown});
    return false;
}

void MainWindow::OnMacroStateChanged() {
    UpdatePanicFallback();
    UpdateTrayIconState();
    if (m_macroEngine && !m_inputBlockedShown) {
        for (const auto& m : m_macroProject.macros) {
            if (!m_macroEngine->IsRunning(m.id) && m_macroEngine->FailedInputs(m.id) > 0) {
                m_inputBlockedShown = true;
                ShowToast(m_isElevated ? L"Windows blocked some macro input"
                                       : L"Windows blocked macro input - the game may need Cadence as admin", true);
                break;
            }
        }
    }
    RequestRender();
}

void MainWindow::RunMacroOnceWhenAway(const std::string& id) {
    if (!m_macroEngine) return;
    if (!ForegroundIsCadence()) {
        m_macroEngine->Start(id, 1);
        return;
    }
    // Started now, the macro would click and type into Cadence itself
    m_pendingRunId      = id;
    m_pendingRunSinceMs = GetTickCount64();
    ShowToast(L"Switch to your game within 30 s - the macro runs when Cadence loses focus", false);
}

// =============================================================================
// Flip
// =============================================================================
void MainWindow::FlipSide() {
    if (m_flipping || m_updateModalOpen) return;
    if (m_editingRate) CommitRateEdit();
    if (m_captureKind != CaptureKind::None) m_hotkeys.CancelCapture();
    m_profileOpen        = false;
    m_namingProfile      = false;
    m_searchFocused      = false;
    m_hoverId.clear();
    CaptureFlipFaces();
    m_flipping           = true;
    m_flipSwapped        = false;
    m_flipToMacros       = !m_macroSide;
    m_flipT              = 0.0f;
    m_swapIconStartAngle = m_swapIconAngle;
    m_flipStart          = std::chrono::steady_clock::now(); // after the capture, so the first frame is not skipped
    StartAnimTimer();
    RequestRender();
}

void MainWindow::CaptureFlipFaces() {
    // Draw both sides once, without hover effects. The side being turned to comes first, so the titlebar
    // positions that the drag area uses are those of the current side when this returns.
    m_flipSnapshots = false;
    const bool  current      = m_macroSide;
    const float currentAngle = m_swapIconAngle;
    bool ok = true;
    for (const size_t slot : {size_t{1}, size_t{0}}) {
        m_macroSide     = (slot == 0) ? current : !current;
        m_swapIconAngle = (slot == 0) ? currentAngle : currentAngle - 180.0f;
        if (!m_renderer.BeginFrame()) {
            ok = false;
            break;
        }
        m_hits.clear();
        m_renderer.Clear(ThemeTokens::kBgCanvas);
        RenderFace(m_widthDip, m_heightDip);
        ok = m_renderer.EndFrame(nullptr, false) && m_renderer.CaptureSnapshot(slot) && ok;
    }
    m_macroSide     = current;
    m_swapIconAngle = currentAngle;
    m_hits.clear();
    m_flipSnapshots = ok;
    if (!ok) m_renderer.ReleaseSnapshots();
}

void MainWindow::AdvanceFlip() {
    if (!m_flipping) return;
    const auto elapsed = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - m_flipStart).count();
    m_flipT = std::clamp(elapsed / kFlipDurationMs, 0.0f, 1.0f);
    m_swapIconAngle = m_swapIconStartAngle - 180.0f * EaseInOutCubic(m_flipT);
    if (!m_flipSwapped && m_flipT >= 0.5f) {
        // Edge-on: the other side takes over (input, hit areas) while nothing of either side is visible
        m_flipSwapped = true;
        m_macroSide   = m_flipToMacros;
        m_config.settings.showMacros = m_macroSide;
        SaveConfigNow();
    }
    if (m_flipT >= 1.0f) {
        m_flipping      = false;
        m_flipSnapshots = false;
        m_swapIconAngle = std::fmod(m_swapIconStartAngle - 180.0f, 360.0f);
        m_renderer.ReleaseSnapshots();
    }
}

void MainWindow::RenderFlipFrame(float w, float h) {
    // The face narrows to an edge and opens out again as the other side, darkening towards the edge
    // like a card seen side-on
    const float e      = EaseInOutCubic(m_flipT);
    const float scale  = std::max(0.015f, std::abs(std::cos(e * 3.14159265f)));
    const float halfW  = w * 0.5f * scale;
    const D2D1_RECT_F face{w * 0.5f - halfW, 0.0f, w * 0.5f + halfW, h};
    const bool  second = m_flipT >= 0.5f;

    m_renderer.Clear(ThemeTokens::kFlipBackdrop);
    if (!m_flipSnapshots || !m_renderer.DrawSnapshot(second ? 1 : 0, face)) {
        // No snapshot (out of memory): draw the face live, which is slower but correct
        m_renderer.SetTransform(D2D1::Matrix3x2F::Scale(scale, 1.0f, D2D1::Point2F(w * 0.5f, h * 0.5f)));
        m_renderer.FillRect({0.0f, 0.0f, w, h}, ThemeTokens::kBgCanvas);
        RenderFace(w, h);
        m_renderer.SetTransform(D2D1::Matrix3x2F::Identity());
    }
    m_renderer.FillRect(face, HexColor(0x000000, (1.0f - scale) * 0.6f));
}

// =============================================================================
// Rendering
// =============================================================================
void MainWindow::RenderMacroHeader(float w, float& y) {
    const float pad = ThemeTokens::kPadX;
    y += 14.0f;

    // Search field
    const D2D1_RECT_F sRc{pad, y, w - pad - 108.0f, y + 32.0f};
    m_renderer.FillRoundedRect(sRc, 8.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(sRc, 8.0f, m_searchFocused ? ThemeTokens::kAccentMacro
                                          : (IsHovered("m_search") ? ThemeTokens::kHairlineHover : ThemeTokens::kHairline));
    m_renderer.DrawSearchIcon(sRc.left + 15.0f, (sRc.top + sRc.bottom) * 0.5f, ThemeTokens::kTextSecondary);
    const bool showPlaceholder = m_macroSearch.empty() && !m_searchFocused;
    m_renderer.DrawText(showPlaceholder ? std::wstring(L"Search macros") : m_macroSearch + (m_searchFocused ? L"|" : L""),
                        {sRc.left + 28.0f, sRc.top, sRc.right - 8.0f, sRc.bottom}, TextStyle::Body,
                        showPlaceholder ? ThemeTokens::kTextSecondary : ThemeTokens::kTextPrimary);
    RegisterHit(sRc, "m_search", [this]() {
        m_searchFocused = true;
        RequestRender();
    });

    // New macro, made in the editor
    const D2D1_RECT_F nRc{w - pad - 100.0f, y, w - pad, y + 32.0f};
    m_renderer.FillRoundedRect(nRc, 8.0f, IsHovered("m_new") ? ThemeTokens::kBgHover : ThemeTokens::kBgElevated);
    m_renderer.DrawRoundedRect(nRc, 8.0f, ThemeTokens::kHairlineStrong);
    m_renderer.DrawPlusIcon(nRc.left + 16.0f, (nRc.top + nRc.bottom) * 0.5f, 9.0f, ThemeTokens::kTextPrimary);
    m_renderer.DrawText(L"New macro", {nRc.left + 26.0f, nRc.top, nRc.right - 6.0f, nRc.bottom}, TextStyle::BodyMedium,
                        ThemeTokens::kTextPrimary);
    RegisterHit(nRc, "m_new", [this]() { OpenMacroEditor(std::nullopt); });
    y += 42.0f;

    // Tabs + status
    struct TabDef { MacroTab t; const wchar_t* label; float x1; float x2; const char* id; };
    const TabDef tabs[] = {
        {MacroTab::List,     L"Macros",   pad,         pad + 52.0f,  "mtab_list"},
        {MacroTab::Settings, L"Settings", pad + 64.0f, pad + 118.0f, "mtab_set"},
    };
    for (const auto& tb : tabs) {
        const D2D1_RECT_F tr{tb.x1, y, tb.x2, y + 22.0f};
        const bool active = (m_macroTab == tb.t);
        m_renderer.DrawText(tb.label, tr, active ? TextStyle::BodyMedium : TextStyle::Body,
                            active ? ThemeTokens::kTextPrimary : (IsHovered(tb.id) ? ThemeTokens::kTextSecondary : ThemeTokens::kTextMuted));
        RegisterHit(tr, tb.id, [this, t = tb.t]() {
            m_macroTab      = t;
            m_searchFocused = false;
            RequestRender();
        });
    }

    const size_t running = m_macroEngine ? m_macroEngine->RunningCount() : 0;
    D2D1_COLOR_F dot = ThemeTokens::kTextMuted;
    D2D1_COLOR_F txt = ThemeTokens::kTextSecondary;
    std::wstring label = L"Off";
    if (running > 0) {
        dot = txt = ThemeTokens::kEmerald;
        label = std::format(L"{} running", running);
    } else if (m_macrosEnabled) {
        dot = txt = ThemeTokens::kAccentMacroText;
        label = L"Armed";
    }
    const float lw = m_renderer.MeasureTextWidth(label, TextStyle::Body);
    m_renderer.DrawText(label, {w - pad - lw - 4.0f, y, w - pad, y + 22.0f}, TextStyle::Body, txt, DWRITE_TEXT_ALIGNMENT_TRAILING);
    m_renderer.FillCircle(w - pad - lw - 9.0f, y + 11.5f, 3.0f, dot);

    y += 28.0f;
    m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
}

void MainWindow::RenderMacroList(float w, float& y) {
    const float pad = ThemeTokens::kPadX;
    const auto& macros = m_macroProject.macros;

    // A trigger on a key Cadence itself listens to never reaches the macros
    const auto reservedBy = [this](const macro::Macro& m) -> const wchar_t* {
        if (const auto* k = std::get_if<macro::KeyTrigger>(&m.trigger)) return ReservedBy(HotkeyBinding{HotkeySource::Keyboard, k->vk});
        if (const auto* t = std::get_if<macro::MouseTrigger>(&m.trigger)) {
            return ReservedBy(HotkeyBinding{HotkeySource::Mouse, macro::MouseInputCode(t->input)});
        }
        return nullptr;
    };

    // The window keeps the height of the autoclicker side: the list fills what is left between the header
    // and the import zone, which sits right above the footer, and scrolls when it does not fit
    const float dropTop    = m_heightDip - kMacroFooterH - 10.0f - kMacroDropH;
    const float listBottom = dropTop - 10.0f;
    const int   rowsSpace  = std::max(1, static_cast<int>((listBottom - y) / kMacroRowH));

    if (macros.empty()) {
        const float mid = std::max(y + 40.0f, (y + listBottom) * 0.5f);
        m_renderer.DrawText(L"No macros yet", {pad, mid - 22.0f, w - pad, mid}, TextStyle::BodyMedium,
                            ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.DrawText(L"Import a TGM project or an AMC script below", {pad, mid + 2.0f, w - pad, mid + 22.0f},
                            TextStyle::Body, ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        const auto visible   = VisibleMacroIndices();
        const int  maxScroll = std::max(0, static_cast<int>(visible.size()) - rowsSpace);
        m_macroScroll = std::clamp(m_macroScroll, 0, maxScroll);
        const float listTop = y;

        if (visible.empty()) {
            m_renderer.DrawText(L"No macro matches the search", {pad, y, w - pad, y + kMacroRowH}, TextStyle::Body,
                                ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        for (int row = 0; row < rowsSpace && m_macroScroll + row < static_cast<int>(visible.size()); ++row) {
            const size_t i = visible[static_cast<size_t>(m_macroScroll + row)];
            const auto&  m = macros[i];
            const float  top = listTop + static_cast<float>(row) * kMacroRowH;
            const std::string rowId  = std::format("mrow_{}", i);
            const std::string swId   = std::format("msw_{}", i);
            const std::string moreId = std::format("mmore_{}", i);
            const bool running = m_macroEngine && m_macroEngine->IsRunning(m.id);
            const bool usable  = macro::HasUsableTrigger(m);

            if (IsHovered(rowId) || IsHovered(moreId)) {
                m_renderer.FillRect({0.0f, top, w, top + kMacroRowH}, HexColor(0xFFFFFF, 0.025f));
            }
            RegisterHit({0.0f, top, w, top + kMacroRowH}, rowId, [this, i]() { OpenMacroEditor(i); });

            // On / off switch
            const D2D1_RECT_F swRc{pad, top + 15.0f, pad + 32.0f, top + 33.0f};
            m_renderer.DrawSwitch(swRc, m.enabled ? 1.0f : 0.0f, ThemeTokens::kAccentMacro, IsHovered(swId));
            RegisterHit(swRc, swId, [this, i]() {
                auto& mm = m_macroProject.macros[i];
                if (!mm.enabled && !macro::HasUsableTrigger(mm)) {
                    ShowToast(std::holds_alternative<macro::ColorTrigger>(mm.trigger)
                                  ? L"Color triggers arrive in a later update"
                                  : L"This macro has no trigger yet. Click it to set one in the editor", true);
                    return;
                }
                mm.enabled = !mm.enabled;
                ApplyMacroChange();
            });

            // More menu
            const D2D1_RECT_F moreRc{w - pad - 26.0f, top + 11.0f, w - pad, top + 37.0f};
            if (IsHovered(moreId)) m_renderer.FillRoundedRect(moreRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
            m_renderer.DrawMoreIcon((moreRc.left + moreRc.right) * 0.5f, (moreRc.top + moreRc.bottom) * 0.5f,
                                    IsHovered(moreId) ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
            RegisterHit(moreRc, moreId, [this, i]() { ShowMacroMenu(i); });

            // Trigger keycap
            const std::wstring trig = TriggerLabel(m);
            const float kw = std::clamp(m_renderer.MeasureTextWidth(trig, TextStyle::MonoSmall) + 18.0f, 44.0f, 132.0f);
            const D2D1_RECT_F keyRc{moreRc.left - 8.0f - kw, top + 12.0f, moreRc.left - 8.0f, top + 36.0f};
            m_renderer.DrawKeycap(keyRc, trig, running, false, ThemeTokens::kAccentMacro);

            // Name, badge and status line
            const float x0 = pad + 44.0f;
            const std::wstring name = ShortName(m.name, 28);
            const float badgeReserve = (!m.source.empty() ? 46.0f : 16.0f) + (running ? 14.0f : 0.0f);
            const float nameW = std::min(m_renderer.MeasureTextWidth(name, TextStyle::BodyMedium),
                                         std::max(16.0f, keyRc.left - x0 - badgeReserve));
            m_renderer.DrawText(name, {x0, top + 7.0f, x0 + nameW + 2.0f, top + 25.0f}, TextStyle::BodyMedium,
                                m.enabled ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
            float bx = x0 + nameW + 8.0f;
            if (!m.source.empty()) {
                const std::wstring badge = (m.source == "amc") ? L"AMC" : L"TGM";
                const D2D1_RECT_F bRc{bx, top + 9.0f, bx + 30.0f, top + 23.0f};
                m_renderer.DrawRoundedRect(bRc, 4.0f, HexColor(0xF59E0B, 0.45f));
                m_renderer.DrawText(badge, bRc, TextStyle::Caption, HexColor(0xF5B342), DWRITE_TEXT_ALIGNMENT_CENTER);
                bx = bRc.right + 6.0f;
            }
            if (running) m_renderer.FillCircle(bx + 3.0f, top + 16.0f, 3.0f, ThemeTokens::kEmerald);

            std::wstring meta;
            D2D1_COLOR_F metaColor = ThemeTokens::kTextSecondary;
            if (reservedBy(m)) {
                meta = std::wstring(L"Key used by ") + reservedBy(m) + L" · ignored";
                metaColor = ThemeTokens::kAmber;
            } else if (std::holds_alternative<macro::ColorTrigger>(m.trigger)) {
                meta = L"Color trigger arrives in a later update";
                metaColor = ThemeTokens::kAmber;
            } else if (!usable) {
                meta = L"No trigger yet · " + ActionCountLabel(macro::CountActions(m.actions));
                metaColor = ThemeTokens::kAmber;
            } else {
                meta = TriggerModeLabel(*TriggerModeOf(m)) + L" · " + ActionCountLabel(macro::CountActions(m.actions));
                if (running) {
                    meta = L"Running · " + meta;
                    metaColor = ThemeTokens::kEmerald;
                }
            }
            m_renderer.DrawText(meta, {x0, top + 25.0f, keyRc.left - 8.0f, top + 41.0f}, TextStyle::Caption, metaColor);

            m_renderer.DrawLine(pad, top + kMacroRowH - 1.0f, w - pad, top + kMacroRowH - 1.0f, ThemeTokens::kHairlineSoft);
        }

        // Scroll position
        if (maxScroll > 0) {
            const float trackH = static_cast<float>(rowsSpace) * kMacroRowH - 8.0f;
            const float thumbH = std::max(18.0f, trackH * static_cast<float>(rowsSpace) / static_cast<float>(visible.size()));
            const float thumbY = listTop + 4.0f + (trackH - thumbH) * static_cast<float>(m_macroScroll) / static_cast<float>(maxScroll);
            m_renderer.FillRoundedRect({w - 4.0f, thumbY, w - 2.0f, thumbY + thumbH}, 1.0f, HexColor(0xFFFFFF, 0.18f));
        }
    }

    // Import drop zone
    y = std::max(dropTop, y + static_cast<float>(rowsSpace) * kMacroRowH + 10.0f);
    const D2D1_RECT_F dz{pad, y, w - pad, y + kMacroDropH};
    const bool hov = IsHovered("m_import");
    if (hov) m_renderer.FillRoundedRect(dz, 8.0f, HexColor(0x3F6FE8, 0.08f));
    m_renderer.DrawDashedRoundedRect(dz, 8.0f, hov ? ThemeTokens::kAccentMacroText : HexColor(0xFFFFFF, 0.18f));
    const std::wstring dzText = L"Drop .tmacroproj, .tgm or .amc here - or click to import";
    const float tw = m_renderer.MeasureTextWidth(dzText, TextStyle::Body);
    const float cx = (dz.left + dz.right) * 0.5f;
    m_renderer.DrawImportIcon(cx - tw * 0.5f - 6.0f, (dz.top + dz.bottom) * 0.5f, hov ? ThemeTokens::kAccentMacroText : ThemeTokens::kTextSecondary);
    m_renderer.DrawText(dzText, {cx - tw * 0.5f + 8.0f, dz.top, cx + tw * 0.5f + 12.0f, dz.bottom}, TextStyle::Body,
                        hov ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
    RegisterHit(dz, "m_import", [this]() { ImportMacroDialog(); });
    y = dz.bottom + 10.0f;
}

void MainWindow::RenderMacroSettings(float w, float& y) {
    const float pad = ThemeTokens::kPadX;
    DrawSettingToggle(w, y, L"Turn macros on at start", L"Arms your macros as soon as Cadence opens",
                      &m_config.settings.macrosOnStart, "mset_start");

    const float rh = 42.0f;
    m_renderer.DrawText(L"Macros on / off hotkey", {pad, y, w - pad - 90.0f, y + rh}, TextStyle::Body, ThemeTokens::kTextPrimary);
    const D2D1_RECT_F hkRc{w - pad - 64.0f, y + 8.0f, w - pad, y + 34.0f};
    const bool rec = (m_captureKind == CaptureKind::MacroToggleHotkey);
    m_renderer.DrawKeycap(hkRc, rec ? L"Press…" : FormatHotkey(m_config.settings.macroToggleHotkey), rec, IsHovered("mset_hk"),
                          ThemeTokens::kAccentMacro);
    RegisterHit(hkRc, "mset_hk", [this]() { BeginKeyCapture(CaptureKind::MacroToggleHotkey); });
    y += rh;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    m_renderer.DrawText(L"Triggers are ignored while a Cadence window has focus", {pad, y + 4.0f, w - pad, y + 26.0f},
                        TextStyle::Caption, ThemeTokens::kTextSecondary);
    y += 30.0f;

    y += 10.0f;
    const D2D1_RECT_F impRc{pad, y, pad + 96.0f, y + 26.0f};
    const D2D1_RECT_F expRc{pad + 102.0f, y, pad + 212.0f, y + 26.0f};
    const D2D1_RECT_F dirRc{pad + 218.0f, y, w - pad, y + 26.0f};
    const auto button = [&](D2D1_RECT_F rc, const wchar_t* text, const char* id, std::function<void()> fn) {
        m_renderer.FillRoundedRect(rc, 6.0f, IsHovered(id) ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(rc, 6.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(text, rc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(rc, id, std::move(fn));
    };
    button(impRc, L"Import…", "mset_imp", [this]() { ImportMacroDialog(); });
    button(expRc, L"Export all…", "mset_exp", [this]() {
        if (m_macroProject.macros.empty()) {
            ShowToast(L"No macros to export", true);
            return;
        }
        ExportMacrosDialog(std::nullopt);
    });
    button(dirRc, L"Open macro folder", "mset_dir", [this]() {
        const auto dir = MacroFilePath().parent_path();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        ShellExecuteW(m_hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    });
    y += 36.0f;
}

void MainWindow::RenderMacroFooter(float w, float h) {
    const float pad     = ThemeTokens::kPadX;
    const float footerH = 84.0f;
    const float top     = h - footerH;

    m_renderer.FillRect({0.0f, top, w, h}, ThemeTokens::kBgFooter);
    m_renderer.DrawLine(0.0f, top, w, top, ThemeTokens::kHairline);

    const D2D1_RECT_F ctaRc{pad, top + 14.0f, w - pad, top + 50.0f};
    const bool hov = IsHovered("m_cta");
    const D2D1_COLOR_F bg = m_macrosEnabled ? (hov ? ThemeTokens::kDangerHover : ThemeTokens::kDanger)
                                            : (hov ? ThemeTokens::kAccentMacroHover : ThemeTokens::kAccentMacro);
    m_renderer.FillRoundedRect(ctaRc, ThemeTokens::kRadiusButton, bg);
    m_renderer.DrawRoundedRect(ctaRc, ThemeTokens::kRadiusButton, HexColor(0xFFFFFF, 0.14f));
    m_renderer.DrawLine(ctaRc.left + 8.0f, ctaRc.top + 1.0f, ctaRc.right - 8.0f, ctaRc.top + 1.0f, HexColor(0xFFFFFF, 0.15f));
    m_renderer.DrawText(std::format(L"{}   [{}]", m_macrosEnabled ? L"Disable Macros" : L"Enable Macros",
                                    FormatHotkey(m_config.settings.macroToggleHotkey)),
                        ctaRc, TextStyle::BodyMedium, ThemeTokens::kTextWhite, DWRITE_TEXT_ALIGNMENT_CENTER);
    RegisterHit(ctaRc, "m_cta", [this]() { SetMacrosEnabled(!m_macrosEnabled); });

    const float metaY   = top + 58.0f;
    const float centerX = w * 0.5f;
    m_renderer.DrawText(std::format(L"{:.2f}% CPU · {:.1f} MB", m_telemetry.cpuPercent, m_telemetry.memoryMb),
                        {pad, metaY, centerX - 32.0f, metaY + 18.0f}, TextStyle::MonoSmall, ThemeTokens::kTextMuted);
    static const std::wstring kVersionLabel = L"v" + Utf8ToWide(CADENCE_VERSION_STR);
    m_renderer.DrawText(kVersionLabel, {centerX - 30.0f, metaY, centerX + 30.0f, metaY + 18.0f},
                        TextStyle::MonoSmall, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    const D2D1_RECT_F killRc{w - pad - 90.0f, metaY, w - pad, metaY + 18.0f};
    m_renderer.DrawText(std::format(L"Kill {}", FormatHotkey(m_config.settings.panicHotkey)), killRc, TextStyle::MonoSmall,
                        IsHovered("kill_btn") ? ThemeTokens::kDangerHover : ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    RegisterHit(killRc, "kill_btn", [this]() { PanicStopAll(); });
}

// =============================================================================
// Editor
// =============================================================================
const wchar_t* MainWindow::ReservedBy(const HotkeyBinding& binding) const noexcept {
    if (binding == m_config.settings.panicHotkey) return L"Emergency Kill";
    if (binding == m_config.settings.macroToggleHotkey) return L"macros on/off";
    if (binding == m_config.cps.hotkey || binding == m_config.kps.hotkey) return L"the autoclicker";
    return nullptr;
}

void MainWindow::OpenMacroEditor(std::optional<size_t> index) {
    macro::Macro m;
    const bool isNew = !index.has_value();
    if (index) {
        if (*index >= m_macroProject.macros.size()) return;
        m = m_macroProject.macros[*index];
    } else {
        if (m_macroProject.macros.size() >= macro::kMaxMacros) {
            ShowToast(L"Cadence holds at most 256 macros", true);
            return;
        }
        m.name = std::format("Macro {}", m_macroProject.macros.size() + 1);
    }

    // One editor at a time: a second macro opens in it only when nothing there would be lost
    if (m_editor && m_editor->Hwnd()) {
        if (!isNew && m_editor->MacroId() == m.id) {
            m_editor->BringToFront();
            return;
        }
        if (m_editor->IsDirty() || m_editor->Busy()) {
            m_editor->BringToFront();
            ShowToast(L"Save or close the macro that is open in the editor first", true);
            return;
        }
        m_editor->Load(m, isNew);
        m_editor->BringToFront();
        return;
    }

    MacroEditorHost host;
    host.onSave     = [this](const macro::Macro& edited) { return StoreEditedMacro(edited); };
    host.onClosed   = [hwnd = m_hwnd, gen = ++m_editorGeneration]() { PostMessageW(hwnd, WM_APP_EDITOR_CLOSED, gen, 0); };
    host.reservedBy = [this](const HotkeyBinding& b) { return ReservedBy(b); };
    auto computeWinPct = [](POINT pt, HWND targetHwnd) {
        double xPct = 0.5;
        double yPct = 0.5;
        if (targetHwnd) {
            RECT cr{};
            POINT origin{0, 0};
            if (GetClientRect(targetHwnd, &cr) && ClientToScreen(targetHwnd, &origin)) {
                const int cw = cr.right - cr.left;
                const int ch = cr.bottom - cr.top;
                if (cw > 0 && ch > 0) {
                    xPct = std::clamp(static_cast<double>(pt.x - origin.x) / static_cast<double>(cw), 0.0, 1.0);
                    yPct = std::clamp(static_cast<double>(pt.y - origin.y) / static_cast<double>(ch), 0.0, 1.0);
                }
            }
        }
        return std::pair{xPct, yPct};
    };
    host.pickPoint  = [this, computeWinPct](std::function<void(POINT, double, double)> picked, std::function<void()> cancelled) {
        m_hotkeys.BeginGlobalLeftClickCapture([picked, computeWinPct](POINT pt, HWND targetHwnd) {
            const auto [xPct, yPct] = computeWinPct(pt, targetHwnd);
            picked(pt, xPct, yPct);
        }, std::move(cancelled));
    };
    host.pickColor  = [this, computeWinPct](std::function<void(POINT, HWND, uint32_t, double, double)> picked, std::function<void()> cancelled) {
        m_hotkeys.BeginGlobalLeftClickCapture([picked, computeWinPct](POINT pt, HWND targetHwnd) {
            const uint32_t rgb = macro::Win32ScreenSampler::SampleScreenPixel(pt.x, pt.y).value_or(0);
            const auto [xPct, yPct] = computeWinPct(pt, targetHwnd);
            picked(pt, targetHwnd, rgb, xPct, yPct);
        }, std::move(cancelled));
    };
    host.cancelPick = [this]() { m_hotkeys.CancelLeftClickCapture(); };
    m_editor = std::make_unique<MacroEditor>(std::move(host));
    if (!m_editor->Open(m_hInstance, m_iconBig, m_iconSmallIdle, m, isNew, m_config.settings.alwaysOnTop)) {
        m_editor.reset();
        ShowToast(L"Could not open the macro editor", true);
    }
}

std::optional<std::string> MainWindow::StoreEditedMacro(const macro::Macro& edited) {
    macro::Macro copy = edited;
    const bool usable = macro::HasUsableTrigger(copy);
    const auto it = copy.id.empty() ? m_macroProject.macros.end()
                                    : std::find_if(m_macroProject.macros.begin(), m_macroProject.macros.end(),
                                                   [&](const macro::Macro& m) { return m.id == copy.id; });
    if (it != m_macroProject.macros.end()) {
        copy.enabled = it->enabled && usable; // switched on or off in the list meanwhile: that stays
        *it = std::move(copy);
        const std::string id = it->id;
        ApplyMacroChange();
        return id;
    }
    // New, or deleted from the list while it was open in the editor
    if (m_macroProject.macros.size() >= macro::kMaxMacros) return std::nullopt;
    copy.enabled = usable; // made here, so it works as soon as macros are on
    m_macroProject.macros.push_back(std::move(copy));
    macro::EnsureUniqueIds(m_macroProject);
    const std::string id = m_macroProject.macros.back().id;
    m_macroTab = MacroTab::List;
    m_macroScroll = static_cast<int>(m_macroProject.macros.size()); // shows the new macro at the end
    ApplyMacroChange();
    return id;
}

std::vector<size_t> MainWindow::VisibleMacroIndices() const {
    std::vector<size_t> out;
    const std::wstring needle = LowerCase(m_macroSearch);
    for (size_t i = 0; i < m_macroProject.macros.size(); ++i) {
        if (needle.empty() || LowerCase(Utf8ToWide(m_macroProject.macros[i].name)).find(needle) != std::wstring::npos) {
            out.push_back(i);
        }
    }
    return out;
}

// =============================================================================
// Menus, import and export
// =============================================================================
void MainWindow::HandleRButtonUp(float dipX, float dipY) {
    // Allow right-clicking the Dual-Input alt key chip on CPS Controls to rebind the key directly
    if (!m_macroSide && !m_flipping && !m_updateModalOpen && m_tab == ViewTab::Controls &&
        m_config.activeMode == OperatingMode::CPS) {
        for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
            if (PtInRectF(it->rect, dipX, dipY) && it->id == "alt_key") {
                BeginKeyCapture(CaptureKind::CpsAltKey);
                return;
            }
        }
        return;
    }
    if (!m_macroSide || m_flipping || m_updateModalOpen || m_macroTab != MacroTab::List) return;
    for (auto it = m_hits.rbegin(); it != m_hits.rend(); ++it) {
        if (!PtInRectF(it->rect, dipX, dipY)) continue;
        if (it->id.starts_with("mrow_") || it->id.starts_with("mmore_") || it->id.starts_with("msw_")) {
            const size_t sep = it->id.find('_');
            ShowMacroMenu(static_cast<size_t>(std::stoul(it->id.substr(sep + 1))));
        }
        return;
    }
}

void MainWindow::ShowMacroMenu(size_t index) {
    if (index >= m_macroProject.macros.size()) return;
    const std::string id      = m_macroProject.macros[index].id;
    const bool        running = m_macroEngine && m_macroEngine->IsRunning(id);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    enum : UINT { kRun = 1, kDuplicate, kExport, kDelete, kEdit };
    AppendMenuW(menu, MF_STRING, kEdit, L"Edit...");
    AppendMenuW(menu, MF_STRING, kRun, running ? L"Stop" : L"Run once");
    AppendMenuW(menu, MF_STRING, kDuplicate, L"Duplicate");
    AppendMenuW(menu, MF_STRING, kExport, L"Export…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kDelete, L"Delete");

    POINT pt{};
    GetCursorPos(&pt);
    m_systemDialogOpen = true;
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr));
    m_systemDialogOpen = false;
    DestroyMenu(menu);

    // The list may have changed while the menu was open (e.g. a macro was imported by drag & drop)
    const auto it = std::find_if(m_macroProject.macros.begin(), m_macroProject.macros.end(),
                                 [&](const macro::Macro& m) { return m.id == id; });
    if (it == m_macroProject.macros.end()) return;
    const size_t i = static_cast<size_t>(it - m_macroProject.macros.begin());

    switch (cmd) {
        case kEdit:
            OpenMacroEditor(i);
            break;
        case kRun:
            if (running) {
                m_macroEngine->Stop(id);
            } else {
                RunMacroOnceWhenAway(id);
            }
            break;
        case kDuplicate: {
            if (m_macroProject.macros.size() >= macro::kMaxMacros) {
                ShowToast(L"Macro limit reached", true);
                break;
            }
            macro::Macro copy = m_macroProject.macros[i];
            copy.id.clear();
            copy.enabled = false;
            copy.name    = macro::SanitizeText(copy.name + " copy", macro::kMaxNameBytes, false);
            m_macroProject.macros.insert(m_macroProject.macros.begin() + static_cast<std::ptrdiff_t>(i) + 1, std::move(copy));
            macro::EnsureUniqueIds(m_macroProject);
            ApplyMacroChange();
            break;
        }
        case kExport:
            ExportMacrosDialog(i);
            break;
        case kDelete: {
            const std::wstring question = std::format(L"Delete the macro “{}”?", ShortName(m_macroProject.macros[i].name, 48));
            m_systemDialogOpen = true;
            const int answer = MessageBoxW(m_hwnd, question.c_str(), L"Delete macro", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION);
            m_systemDialogOpen = false;
            if (answer != IDYES) break;
            // Re-resolve by id: the list may have changed during the nested MessageBoxW loop
            const auto delIt = std::find_if(m_macroProject.macros.begin(), m_macroProject.macros.end(),
                                            [&](const macro::Macro& m) { return m.id == id; });
            if (delIt == m_macroProject.macros.end()) break;
            m_macroProject.macros.erase(delIt);
            ApplyMacroChange();
            break;
        }
        default:
            break;
    }
}

void MainWindow::ImportMacroDialog() {
    std::vector<wchar_t> buf(32 * 1024, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = m_hwnd;
    ofn.lpstrFilter = L"Macro files (*.tmacroproj;*.tgm;*.amc;*.cadmacro)\0*.tmacroproj;*.tgm;*.amc;*.cadmacro\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = buf.data();
    ofn.nMaxFile    = static_cast<DWORD>(buf.size());
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    m_systemDialogOpen = true;
    const BOOL picked = GetOpenFileNameW(&ofn);
    m_systemDialogOpen = false;
    if (!picked) return;

    // One file: the full path. Several: the folder, then each file name, each ending with \0.
    std::vector<std::filesystem::path> files;
    const std::wstring first(buf.data());
    const wchar_t* p = buf.data() + first.size() + 1;
    if (*p == L'\0') {
        files.emplace_back(first);
    } else {
        while (*p != L'\0' && files.size() < 64) {
            const std::wstring name(p);
            files.emplace_back(std::filesystem::path(first) / name);
            p += name.size() + 1;
        }
    }
    ImportMacroFiles(files);
}

void MainWindow::ImportMacroFiles(const std::vector<std::filesystem::path>& files) {
    struct Loaded {
        std::filesystem::path path;
        macro::ImportResult   result;
    };
    std::vector<Loaded> loaded;
    std::wstring errors;
    for (const auto& f : files) {
        auto r = macro::ImportMacroFile(f);
        if (r) {
            loaded.push_back({f, std::move(*r)});
        } else {
            if (!errors.empty()) errors += L" · ";
            errors += f.filename().wstring() + L": " + Utf8ToWide(std::string(macro::DescribeImportError(r.error())));
        }
    }
    if (loaded.empty()) {
        ShowToast(errors.empty() ? std::wstring(L"Nothing to import") : errors, true);
        return;
    }

    // Show what will be added before anything changes: macros from other people can press any key
    size_t total = 0;
    bool risky = false;
    bool text  = false;
    std::wstring summary;
    for (const auto& l : loaded) {
        summary += std::format(L"{} - {}{}\n", l.path.filename().wstring(),
                               Utf8ToWide(std::string(macro::DescribeImportFormat(l.result.format))),
                               l.result.sourceVersion.empty() ? L"" : L" " + Utf8ToWide(l.result.sourceVersion));
        size_t shown = 0;
        for (const auto& m : l.result.project.macros) {
            ++total;
            risky = risky || UsesRiskyKeys(m.actions);
            text  = text || TypesText(m.actions);
            if (shown++ < 6) {
                summary += std::format(L"   • {}: {}, {}\n", ShortName(m.name, 40), TriggerLabel(m),
                                       ActionCountLabel(macro::CountActions(m.actions)));
            }
        }
        if (shown > 6) summary += std::format(L"   … and {} more\n", shown - 6);

        size_t notes = 0;
        for (const auto kind : {macro::ImportNoteKind::Dropped, macro::ImportNoteKind::Approximated, macro::ImportNoteKind::Info}) {
            for (const auto& n : l.result.notes) {
                if (n.kind != kind || notes >= 8) continue;
                const wchar_t* prefix = kind == macro::ImportNoteKind::Dropped ? L"Skipped" :
                                        kind == macro::ImportNoteKind::Approximated ? L"Check" : L"Note";
                summary += std::format(L"   {}: {}{}\n", prefix, Utf8ToWide(n.text), n.count > 1 ? std::format(L" (×{})", n.count) : L"");
                ++notes;
            }
        }
    }
    if (!errors.empty()) summary += L"\nNot imported: " + errors + L"\n";
    if (risky) {
        summary += L"\nWARNING: These macros press the Windows or Menu key. A macro from someone else can use them to "
                   L"open programs on your PC. Only import macros from sources you trust.\n";
    } else if (text) {
        summary += L"\nThese macros type text. Check what they type before you switch them on.\n";
    }
    summary += std::format(L"\nAdd {} macro{}? They start switched off.", total, total == 1 ? L"" : L"s");

    m_systemDialogOpen = true;
    const UINT flags = static_cast<UINT>(MB_YESNO | (risky ? MB_ICONWARNING | MB_DEFBUTTON2 : MB_ICONQUESTION));
    const int answer = MessageBoxW(m_hwnd, summary.c_str(), L"Import macros", flags);
    m_systemDialogOpen = false;
    if (answer != IDYES) {
        ShowToast(L"Import cancelled", false);
        return;
    }

    size_t added = 0;
    for (auto& l : loaded) {
        for (auto& m : l.result.project.macros) {
            if (m_macroProject.macros.size() >= macro::kMaxMacros) break;
            m.enabled = false;
            m_macroProject.macros.push_back(std::move(m));
            ++added;
        }
    }
    macro::EnsureUniqueIds(m_macroProject);
    m_macroTab      = MacroTab::List;
    m_macroSearch.clear();
    m_macroScroll   = static_cast<int>(m_macroProject.macros.size()); // clamped when drawn: shows the newest at the end
    ApplyMacroChange();
    ShowToast(added < total ? std::format(L"Imported {} of {} macros (limit reached)", added, total)
                            : std::format(L"Imported {} macro{} - switch {} on in the list", added, added == 1 ? L"" : L"s",
                                          added == 1 ? L"it" : L"them"),
              added < total);
}

void MainWindow::ExportMacrosDialog(std::optional<size_t> index) {
    macro::MacroProject out;
    std::wstring defaultName = L"cadence-macros";
    if (index) {
        if (*index >= m_macroProject.macros.size()) return;
        out.macros.push_back(m_macroProject.macros[*index]);
        defaultName = SafeFileName(m_macroProject.macros[*index].name);
    } else {
        out = m_macroProject;
    }
    for (auto& m : out.macros) m.enabled = false;

    std::vector<wchar_t> fileBuf(MAX_PATH, L'\0');
    const std::wstring initial = defaultName + L".cadmacro";
    std::copy_n(initial.c_str(), std::min<size_t>(initial.size(), MAX_PATH - 1), fileBuf.data());
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = m_hwnd;
    ofn.lpstrFilter = L"Cadence macros (*.cadmacro)\0*.cadmacro\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = fileBuf.data();
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrDefExt = L"cadmacro";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    m_systemDialogOpen = true;
    const BOOL picked = GetSaveFileNameW(&ofn);
    m_systemDialogOpen = false;
    if (!picked) return;

    if (macro::SaveProjectFile(std::filesystem::path(fileBuf.data()), out)) {
        ShowToast(out.macros.size() == 1 ? L"Macro exported" : std::format(L"{} macros exported", out.macros.size()), false);
    } else {
        ShowToast(L"Could not export macros", true);
    }
}

} // namespace cadence::ui
