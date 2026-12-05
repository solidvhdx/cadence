#include "ui/MainWindow.hpp"
#include "ui/UiHelpers.hpp"

#include <algorithm>
#include <cmath>
#include <format>

// Frame composition: titlebar, mode tabs, telemetry & settings tabs, footer and toast.

namespace cadence::ui {

void MainWindow::Render(HDC paintDc) {
    if (m_inTray) return;
    if (!m_renderer.BeginFrame()) return;

    m_hits.clear();
    const float w = m_widthDip;
    const float h = m_heightDip;

    if (m_flipping) {
        RenderFlipFrame(w, h);
        m_hits.clear(); // nothing is clickable while the window turns
    } else {
        m_renderer.Clear(ThemeTokens::kBgCanvas);
        RenderFace(w, h);
        if (m_profileOpen && !m_macroSide) {
            RenderProfilePopover();
        }
    }

    if (m_updateModalOpen && m_availableUpdate) {
        RenderUpdateModal(w, h);
    }
    if (m_toastMs > 0.0f) {
        RenderToast(w, h);
    }

    m_renderer.EndFrame(paintDc);
}

void MainWindow::RenderFace(float w, float h) {
    RenderTitlebar(w);
    float y = ThemeTokens::kTitlebarHeight;

    if (m_macroSide) {
        RenderMacroHeader(w, y);
        if (m_macroTab == MacroTab::List) {
            RenderMacroList(w, y);
        } else {
            RenderMacroSettings(w, y);
        }
        RenderMacroFooter(w, h);
        return;
    }

    RenderModeAndTabs(w, y);
    if (m_tab == ViewTab::Controls) {
        RenderControlsTab(w, y);
    } else if (m_tab == ViewTab::Telemetry) {
        RenderTelemetryTab(w, y);
    } else {
        RenderSettingsTab(w, y);
    }
    RenderFooter(w, h);
}

void MainWindow::RenderTitlebar(float w) {
    constexpr float h = ThemeTokens::kTitlebarHeight;
    m_renderer.DrawLine(0.0f, h - 1.0f, w, h - 1.0f, ThemeTokens::kHairline);

    m_renderer.DrawCubeLogo(14.0f, 12.0f, 16.0f, ThemeTokens::kTextPrimary);
    const float brandW = std::ceil(m_renderer.MeasureTextWidth(L"Cadence", TextStyle::Title)) + 4.0f;
    const float slashX = 36.0f + brandW;
    m_renderer.DrawText(L"Cadence", {36.0f, 0.0f, slashX, h}, TextStyle::Title, ThemeTokens::kTextPrimary);
    m_renderer.DrawText(L"/", {slashX, 0.0f, slashX + 10.0f, h}, TextStyle::Body, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);

    // Switch between the autoclicker and the macros (left of the pin)
    const D2D1_RECT_F flipRc{w - 124.0f, 7.0f, w - 98.0f, 33.0f};
    if (m_macroSide) {
        m_renderer.FillRoundedRect(flipRc, 5.0f, HexColor(0x3F6FE8, IsHovered("flip") ? 0.26f : 0.16f));
    } else if (IsHovered("flip")) {
        m_renderer.FillRoundedRect(flipRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
    }
    m_renderer.DrawSwapIcon((flipRc.left + flipRc.right) * 0.5f, (flipRc.top + flipRc.bottom) * 0.5f, 15.0f, m_swapIconAngle,
                            m_macroSide ? ThemeTokens::kAccentMacroText
                                        : (IsHovered("flip") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary));
    RegisterHit(flipRc, "flip", [this]() { FlipSide(); });

    if (m_macroSide) {
        const float labelLeft = slashX + 18.0f;
        const float labelW    = std::ceil(m_renderer.MeasureTextWidth(L"Macros", TextStyle::Body)) + 2.0f;
        m_renderer.DrawText(L"Macros", {labelLeft, 0.0f, labelLeft + labelW, h}, TextStyle::Body, ThemeTokens::kTextSecondary);
        m_profileBtnLeft  = labelLeft;
        m_profileBtnRight = labelLeft + labelW;
    } else {
        // Dynamically sized profile dropdown pill (leaves maximum titlebar drag room!)
        const float profLeft = slashX + 12.0f;
        const std::wstring profName = Utf8ToWide(m_profiles->ActiveProfileName());
        const float nameW = std::clamp(m_renderer.MeasureTextWidth(profName, TextStyle::Body), 36.0f, 120.0f);
        const D2D1_RECT_F profRc{profLeft, 9.0f, profLeft + nameW + 28.0f, 31.0f};
        m_profileBtnLeft  = profRc.left;
        m_profileBtnRight = profRc.right;

        if (IsHovered("profile_btn") || m_profileOpen) {
            m_renderer.FillRoundedRect(profRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
        }
        m_renderer.DrawText(profName, {profRc.left + 6.0f, profRc.top, profRc.right - 20.0f, profRc.bottom},
                            TextStyle::Body,
                            (IsHovered("profile_btn") || m_profileOpen) ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
        m_renderer.DrawChevron(profRc.right - 11.0f, 20.5f, 7.0f, m_profileOpen, ThemeTokens::kTextSecondary);
        RegisterHit(profRc, "profile_btn", [this]() {
            m_profileOpen = !m_profileOpen;
            if (!m_profileOpen) m_namingProfile = false;
            RequestRender();
        });
    }

    // Right controls: Pin | Min | Close
    const D2D1_RECT_F pinRc{w - 92.0f, 7.0f, w - 66.0f, 33.0f};
    if (IsHovered("pin")) m_renderer.FillRoundedRect(pinRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
    const D2D1_COLOR_F pinCol = m_config.settings.alwaysOnTop
        ? ActiveAccent()
        : (IsHovered("pin") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted);
    m_renderer.DrawPinIcon((pinRc.left + pinRc.right) * 0.5f, (pinRc.top + pinRc.bottom) * 0.5f, pinCol);
    RegisterHit(pinRc, "pin", [this]() {
        m_config.settings.alwaysOnTop = !m_config.settings.alwaysOnTop;
        SetAlwaysOnTop(m_config.settings.alwaysOnTop);
        SaveConfigNow();
        RequestRender();
    });

    m_renderer.DrawLine(w - 60.0f, 14.0f, w - 60.0f, 26.0f, ThemeTokens::kHairline);

    const D2D1_RECT_F minRc{w - 54.0f, 8.0f, w - 30.0f, 32.0f};
    if (IsHovered("min")) m_renderer.FillRoundedRect(minRc, 5.0f, HexColor(0xFFFFFF, 0.06f));
    m_renderer.DrawMinimizeIcon((minRc.left + minRc.right) * 0.5f, (minRc.top + minRc.bottom) * 0.5f,
                                IsHovered("min") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted);
    RegisterHit(minRc, "min", [this]() {
        if (m_config.settings.minimizeToTray) HideToTray();
        else ShowWindow(m_hwnd, SW_MINIMIZE);
    });

    const D2D1_RECT_F closeRc{w - 28.0f, 8.0f, w - 6.0f, 32.0f};
    if (IsHovered("close")) m_renderer.FillRoundedRect(closeRc, 5.0f, HexColor(0xDC2626, 0.85f));
    m_renderer.DrawCloseIcon((closeRc.left + closeRc.right) * 0.5f, (closeRc.top + closeRc.bottom) * 0.5f,
                             IsHovered("close") ? ThemeTokens::kTextWhite : ThemeTokens::kTextMuted);
    RegisterHit(closeRc, "close", [this]() { SendMessageW(m_hwnd, WM_CLOSE, 0, 0); });
}

void MainWindow::RenderModeAndTabs(float w, float& y) {
    const float pad = ThemeTokens::kPadX;
    y += 14.0f;

    // 2-Way Tactile Neutral Segmented Mode Switcher (Mouse CPS | Keyboard KPS)
    const D2D1_RECT_F track{pad, y, w - pad, y + 32.0f};
    m_renderer.FillRoundedRect(track, 8.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(track, 8.0f, ThemeTokens::kHairline);

    const float halfW  = (track.right - track.left - 4.0f) * 0.5f;
    const float thumbL = track.left + 2.0f + m_modeAnimT * halfW;
    const D2D1_RECT_F thumb{thumbL, track.top + 2.0f, thumbL + halfW, track.bottom - 2.0f};
    m_renderer.FillRoundedRect(thumb, 6.0f, ThemeTokens::kBgElevated);
    m_renderer.DrawRoundedRect(thumb, 6.0f, ThemeTokens::kHairlineStrong);

    struct ModeTabDef { OperatingMode m; const wchar_t* label; const char* id; D2D1_COLOR_F dotCol; };
    const ModeTabDef mTabs[2] = {
        {OperatingMode::CPS, L"Mouse CPS",    "mode_cps", ThemeTokens::kAccentCps},
        {OperatingMode::KPS, L"Keyboard KPS", "mode_kps", ThemeTokens::kAccentKps}
    };

    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F segRc{track.left + 2.0f + i * halfW, track.top, track.left + 2.0f + (i + 1) * halfW, track.bottom};
        const bool sel = (m_config.activeMode == mTabs[i].m);
        const EngineState chSt = m_engine.State(mTabs[i].m);
        const bool chRunning = (chSt == EngineState::Active);
        const bool chArmed   = (chSt == EngineState::Armed || chSt == EngineState::Paused);
        const float tw = m_renderer.MeasureTextWidth(mTabs[i].label, TextStyle::BodyMedium);
        const float cx = (segRc.left + segRc.right) * 0.5f;
        const D2D1_COLOR_F dotColor = chRunning ? ThemeTokens::kEmerald
                                    : (chArmed ? ThemeTokens::kAmber
                                               : (sel ? mTabs[i].dotCol : ThemeTokens::kTextMuted));
        m_renderer.FillCircle(cx - tw * 0.5f - 7.0f, (segRc.top + segRc.bottom) * 0.5f, chRunning ? 3.2f : 2.6f, dotColor);
        m_renderer.DrawText(mTabs[i].label, {segRc.left + 6.0f, segRc.top, segRc.right, segRc.bottom},
                            TextStyle::BodyMedium, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(segRc, mTabs[i].id, [this, targetM = mTabs[i].m]() {
            if (m_config.activeMode != targetM) {
                if (m_editingRate) CommitRateEdit();
                m_config.activeMode = targetM;
                m_captureKind = CaptureKind::None;
                m_hotkeys.CancelCapture();
                SyncEngineAndHotkeys();
                UpdateWindowSizeForLayout();
                SaveConfigNow();
                StartAnimTimer();
            }
        });
    }

    y += 42.0f;

    struct TabDef { ViewTab t; const wchar_t* label; float x1; float x2; const char* id; };
    const TabDef tabs[] = {
        {ViewTab::Controls,  L"Controls",  pad,          pad + 56.0f,  "tab_ctrl"},
        {ViewTab::Telemetry, L"Telemetry", pad + 68.0f,  pad + 132.0f, "tab_stat"},
        {ViewTab::Settings,  L"Settings",  pad + 144.0f, pad + 198.0f, "tab_set"}
    };
    for (const auto& tb : tabs) {
        const D2D1_RECT_F tr{tb.x1, y, tb.x2, y + 22.0f};
        const bool active = (m_tab == tb.t);
        m_renderer.DrawText(tb.label, tr, active ? TextStyle::BodyMedium : TextStyle::Body,
                            active ? ThemeTokens::kTextPrimary : (IsHovered(tb.id) ? ThemeTokens::kTextSecondary : ThemeTokens::kTextMuted));
        RegisterHit(tr, tb.id, [this, t = tb.t]() {
            if (m_editingRate) CommitRateEdit();
            m_tab = t;
            UpdateWindowSizeForLayout();
            UpdateTelemetryTimer();
            RequestRender();
        });
    }

    // Pixel-perfect Status Indicator measured via DirectWrite (shows parallel CPS + KPS cleanly)
    const EngineState cpsSt = m_engine.State(OperatingMode::CPS);
    const EngineState kpsSt = m_engine.State(OperatingMode::KPS);
    const EngineState st    = m_engine.State();
    D2D1_COLOR_F stDot = ThemeTokens::kTextMuted;
    D2D1_COLOR_F stTxt = ThemeTokens::kTextSecondary;
    std::wstring stLabel = L"Ready";
    if (cpsSt == EngineState::Active && kpsSt == EngineState::Active) {
        stDot = ThemeTokens::kEmerald; stTxt = ThemeTokens::kEmerald; stLabel = L"CPS + KPS";
    } else if (cpsSt == EngineState::Active) {
        stDot = ThemeTokens::kEmerald; stTxt = ThemeTokens::kEmerald; stLabel = L"CPS Running";
    } else if (kpsSt == EngineState::Active) {
        stDot = ThemeTokens::kEmerald; stTxt = ThemeTokens::kEmerald; stLabel = L"KPS Running";
    } else if (st == EngineState::Armed) {
        stDot = ActiveAccent(); stTxt = ActiveAccent(); stLabel = L"Armed";
    } else if (st == EngineState::Paused) {
        stDot = ThemeTokens::kAmber; stTxt = ThemeTokens::kAmber; stLabel = L"Paused";
    }
    const float stW = m_renderer.MeasureTextWidth(stLabel, TextStyle::Body);
    m_renderer.DrawText(stLabel, {w - pad - stW - 4.0f, y, w - pad, y + 22.0f}, TextStyle::Body, stTxt, DWRITE_TEXT_ALIGNMENT_TRAILING);
    m_renderer.FillCircle(w - pad - stW - 9.0f, y + 11.5f, 3.0f, stDot);

    y += 28.0f;
    m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
}

void MainWindow::RenderTelemetryTab(float w, float& y) {
    const float pad = ThemeTokens::kPadX;
    const float colW = w / 3.0f;
    const bool isCps = (m_config.activeMode == OperatingMode::CPS);
    const std::wstring unit = isCps ? L"CPS" : L"KPS";

    const float statH = 62.0f;
    m_renderer.DrawText(std::format(L"Actual {}", unit), {pad, y + 10.0f, colW - 8.0f, y + 26.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
    m_renderer.DrawText(std::format(L"{:.2f}", m_telemetry.actualRate), {pad, y + 28.0f, colW - 8.0f, y + 52.0f}, TextStyle::MonoStat, ThemeTokens::kTextPrimary);

    m_renderer.DrawLine(colW, y, colW, y + statH, ThemeTokens::kHairline);
    m_renderer.DrawText(L"P99 Error", {colW + 14.0f, y + 10.0f, colW * 2.0f - 8.0f, y + 26.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
    m_renderer.DrawText(std::format(L"±{:.2f} ms", m_telemetry.p99ErrorMs), {colW + 14.0f, y + 28.0f, colW * 2.0f - 8.0f, y + 52.0f}, TextStyle::MonoStat, ThemeTokens::kTextPrimary);

    m_renderer.DrawLine(colW * 2.0f, y, colW * 2.0f, y + statH, ThemeTokens::kHairline);
    m_renderer.DrawText(L"Session", {colW * 2.0f + 14.0f, y + 10.0f, w - pad, y + 26.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
    m_renderer.DrawText(std::format(L"{}", m_telemetry.sessionCount), {colW * 2.0f + 14.0f, y + 28.0f, w - pad, y + 52.0f}, TextStyle::MonoStat, ThemeTokens::kTextPrimary);

    y += statH;
    m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);

    y += 12.0f;
    const double targetRate = isCps ? m_config.cps.rateCps : m_config.kps.rateKps;
    m_renderer.DrawText(std::format(L"{} STABILITY   σ {:.2f} ms · guard {:.0f}µs", unit, m_telemetry.jitterStdDevMs, m_engine.Timing().SpinGuard().count()),
                        {pad, y, w - pad - 82.0f, y + 16.0f}, TextStyle::MonoSmall, ThemeTokens::kTextMuted);
    m_renderer.DrawText(std::format(L"TARGET {:.1f}", targetRate),
                        {w - pad - 82.0f, y, w - pad, y + 16.0f}, TextStyle::MonoSmall, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    y += 22.0f;
    const D2D1_RECT_F chartRc{pad, y, w - pad, y + 98.0f};
    std::span<const float> hist(m_telemetry.history.data(), m_telemetry.historyCount);
    m_renderer.DrawSparkline(chartRc, hist, static_cast<float>(targetRate), ActiveAccent());
    y += 110.0f;
}

void MainWindow::RenderSettingsTab(float w, float& y) {
    const float pad        = ThemeTokens::kPadX;
    const float viewTop    = y;
    const float viewBottom = m_heightDip - 84.0f;
    const float viewH      = std::max(80.0f, viewBottom - viewTop);
    const D2D1_COLOR_F accent = ActiveAccent();

    auto& s = m_config.settings;

    // Precompute total virtual content height so m_settingsScroll clamps accurately before drawing
    float contentH = 13.0f * 44.0f + 42.0f + 46.0f; // 13 toggles + panic row + bottom action row
    if (s.targetWindowLock) contentH += 30.0f;
    if (s.miniHudEnabled)   contentH += 30.0f;
    if (s.keepAliveEnabled) contentH += 30.0f;

    m_settingsMaxScroll = std::max(0.0f, contentH - viewH);
    m_settingsScroll    = std::clamp(m_settingsScroll, 0, static_cast<int>(std::ceil(m_settingsMaxScroll)));
    const float rightPad = (m_settingsMaxScroll > 0.5f) ? (pad + 6.0f) : pad;

    auto clipHit = [&](D2D1_RECT_F rc, std::string id, std::function<void()> fn) {
        if (rc.bottom <= viewTop || rc.top >= viewBottom) return;
        D2D1_RECT_F clipped{rc.left, std::max(rc.top, viewTop), rc.right, std::min(rc.bottom, viewBottom)};
        RegisterHit(clipped, std::move(id), std::move(fn));
    };

    auto toggleRow = [&](const wchar_t* title, const wchar_t* subtitle, bool on, const char* id, std::function<void()> onToggle) {
        const float rh = 44.0f;
        m_renderer.DrawText(title,    {pad, y + 6.0f,  w - rightPad - 44.0f, y + 22.0f}, TextStyle::Body,    ThemeTokens::kTextPrimary);
        m_renderer.DrawText(subtitle, {pad, y + 22.0f, w - rightPad - 44.0f, y + 38.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
        const D2D1_RECT_F sr{w - rightPad - 32.0f, y + 13.0f, w - rightPad, y + 31.0f};
        m_renderer.DrawSwitch(sr, on ? 1.0f : 0.0f, accent, IsHovered(id));
        clipHit(sr, id, std::move(onToggle));
        y += rh;
        m_renderer.DrawLine(pad, y, w - rightPad, y, ThemeTokens::kHairlineSoft);
    };

    m_renderer.PushClip({0.0f, viewTop, w, viewBottom});
    y = viewTop - static_cast<float>(m_settingsScroll);

    // 1. Roblox Mode
    toggleRow(L"Roblox Mode", L"Auto-Lock, FPS safe hints & UI hover defaults", s.robloxMode, "set_rblx", [this]() {
        m_config.settings.robloxMode = !m_config.settings.robloxMode;
        if (m_config.settings.robloxMode) {
            m_config.settings.targetWindowLock = true;
            m_config.settings.targetAutoRoblox = true;
            if (m_config.settings.targetFps == 0) m_config.settings.targetFps = 60;
        }
        ApplyConfigChange(true);
    });

    // 2. Target Window Lock + Auto: Roblox chip & Pick App
    toggleRow(L"Lock to target window", L"Only fires while selected app/game is focused", s.targetWindowLock, "set_tlock", [this]() {
        m_config.settings.targetWindowLock = !m_config.settings.targetWindowLock;
        ApplyConfigChange();
    });

    if (s.targetWindowLock) {
        const std::wstring targetTxt = s.targetAutoRoblox
            ? L"Auto: Roblox (Web + Store)"
            : (s.targetProcessName.empty() ? L"No target selected" : Utf8ToWide(s.targetProcessName));
        m_renderer.DrawText(targetTxt, {pad, y, w - rightPad - 156.0f, y + 30.0f}, TextStyle::MonoSmall,
                            (s.targetAutoRoblox || !s.targetProcessName.empty()) ? ThemeTokens::kEmerald : ThemeTokens::kTextMuted);

        const D2D1_RECT_F rblxRc{w - rightPad - 150.0f, y + 4.0f, w - rightPad - 82.0f, y + 26.0f};
        m_renderer.FillRoundedRect(rblxRc, 5.0f,
                                   s.targetAutoRoblox ? HexColor(0x10B981, 0.18f)
                                                      : (IsHovered("set_tauto") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed));
        m_renderer.DrawRoundedRect(rblxRc, 5.0f, s.targetAutoRoblox ? HexColor(0x10B981, 0.55f) : ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"Roblox", rblxRc, TextStyle::Body, s.targetAutoRoblox ? ThemeTokens::kEmerald : ThemeTokens::kTextPrimary,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        clipHit(rblxRc, "set_tauto", [this]() {
            m_config.settings.targetAutoRoblox = !m_config.settings.targetAutoRoblox;
            ApplyConfigChange();
        });

        const bool pickingWin = (m_pickKind == PickKind::TargetWindow);
        const D2D1_RECT_F pickRc{w - rightPad - 76.0f, y + 4.0f, w - rightPad, y + 26.0f};
        m_renderer.FillRoundedRect(pickRc, 5.0f, pickingWin ? accent : (IsHovered("pick_win") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed));
        m_renderer.DrawRoundedRect(pickRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(pickingWin ? L"Click…" : L"Pick App", pickRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        clipHit(pickRc, "pick_win", [this]() { BeginGlobalPick(PickKind::TargetWindow); });
        y += 30.0f;
        m_renderer.DrawLine(pad, y, w - rightPad, y, ThemeTokens::kHairlineSoft);
    }

    // 3. Parallel CPS + KPS
    toggleRow(L"Run CPS & KPS together", L"Mouse and keyboard engines run independently", s.parallelCpsKps, "set_par", [this]() {
        m_config.settings.parallelCpsKps = !m_config.settings.parallelCpsKps;
        ApplyConfigChange();
    });

    // 4. Frame-safe timing guard
    const std::wstring fsSub = s.targetFps > 0
        ? std::format(L"Enforces hold >= {} ms at {} FPS (prevents missed polling frames)", MinFrameHoldMs(s.targetFps), s.targetFps)
        : L"Select 60/120/240 FPS in Roblox Mode to guard hold timing";
    toggleRow(L"Frame-safe timing guard", fsSub.c_str(), s.frameSafeGuard, "set_fsafe", [this]() {
        m_config.settings.frameSafeGuard = !m_config.settings.frameSafeGuard;
        ApplyConfigChange();
    });

    // 5. Mini-HUD status overlay + corner picker
    toggleRow(L"Mini-HUD status overlay", L"Click-through status pill on top of fullscreen games", s.miniHudEnabled, "set_hud", [this]() {
        m_config.settings.miniHudEnabled = !m_config.settings.miniHudEnabled;
        ApplyConfigChange();
    });

    if (s.miniHudEnabled) {
        m_renderer.DrawText(L"Overlay corner", {pad, y, w - rightPad - 144.0f, y + 30.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        for (int i = 0; i < 4; ++i) {
            const auto corner = static_cast<HudCorner>(i);
            const D2D1_RECT_F cr{w - rightPad - 140.0f + i * 36.0f, y + 4.0f, w - rightPad - 108.0f + i * 36.0f, y + 26.0f};
            const bool sel = (s.miniHudCorner == corner);
            const std::string cid = std::format("hud_c{}", i);
            m_renderer.FillRoundedRect(cr, 5.0f, sel ? ThemeTokens::kBgElevated : (IsHovered(cid) ? ThemeTokens::kBgHover : ThemeTokens::kBgRecessed));
            m_renderer.DrawRoundedRect(cr, 5.0f, sel ? accent : ThemeTokens::kHairline);
            m_renderer.DrawText(HudCornerLabel(corner), cr, TextStyle::MonoSmall, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            clipHit(cr, cid, [this, corner]() {
                m_config.settings.miniHudCorner = corner;
                ApplyConfigChange();
            });
        }
        y += 30.0f;
        m_renderer.DrawLine(pad, y, w - rightPad, y, ThemeTokens::kHairlineSoft);
    }

    // 6. Subtle audio tick
    toggleRow(L"Subtle audio tick", L"Soft non-blocking cue on start, stop & kill", s.audioTickEnabled, "set_aud", [this]() {
        m_config.settings.audioTickEnabled = !m_config.settings.audioTickEnabled;
        if (m_config.settings.audioTickEnabled) m_audioCue.Play(SoundCue::Start);
        ApplyConfigChange();
    });

    // 7. Idle Keep-Alive (20 min Roblox idle prevention)
    toggleRow(L"Idle keep-alive", L"Periodic tap while target window is focused", s.keepAliveEnabled, "set_ka", [this]() {
        m_config.settings.keepAliveEnabled = !m_config.settings.keepAliveEnabled;
        m_lastKeepAliveMs = GetTickCount64();
        ApplyConfigChange();
    });

    if (s.keepAliveEnabled) {
        m_renderer.DrawText(L"Interval & key", {pad, y, pad + 106.0f, y + 30.0f}, TextStyle::Body, ThemeTokens::kTextMuted);

        const D2D1_RECT_F kdRc{w - rightPad - 178.0f, y + 5.0f, w - rightPad - 156.0f, y + 25.0f};
        const D2D1_RECT_F kiRc{w - rightPad - 94.0f,  y + 5.0f, w - rightPad - 72.0f,  y + 25.0f};
        m_renderer.FillRoundedRect(kdRc, 4.0f, IsHovered("ka_d") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(kdRc, 4.0f, ThemeTokens::kHairline);
        m_renderer.DrawText(L"−", kdRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        clipHit(kdRc, "ka_d", [this]() {
            m_config.settings.keepAliveIntervalMin = (m_config.settings.keepAliveIntervalMin > 1u) ? m_config.settings.keepAliveIntervalMin - 1u : 1u;
            ApplyConfigChange();
        });
        m_renderer.DrawText(std::format(L"{} min", s.keepAliveIntervalMin), {kdRc.right, y, kiRc.left, y + 30.0f},
                            TextStyle::MonoSmall, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        m_renderer.FillRoundedRect(kiRc, 4.0f, IsHovered("ka_i") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(kiRc, 4.0f, ThemeTokens::kHairline);
        m_renderer.DrawText(L"+", kiRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        clipHit(kiRc, "ka_i", [this]() {
            m_config.settings.keepAliveIntervalMin = std::min(60u, m_config.settings.keepAliveIntervalMin + 1u);
            ApplyConfigChange();
        });

        const D2D1_RECT_F kaKeyRc{w - rightPad - 64.0f, y + 4.0f, w - rightPad, y + 26.0f};
        const bool recKa = (m_captureKind == CaptureKind::KeepAliveKey);
        m_renderer.DrawKeycap(kaKeyRc, recKa ? L"Press…" : FormatVkName(s.keepAliveVk), recKa, IsHovered("ka_key"), accent);
        clipHit(kaKeyRc, "ka_key", [this]() { BeginKeyCapture(CaptureKind::KeepAliveKey); });

        y += 30.0f;
        m_renderer.DrawLine(pad, y, w - rightPad, y, ThemeTokens::kHairlineSoft);
    }

    // 8..13. Core System Settings
    toggleRow(L"Stop when Cadence is focused", L"Prevents self-clicking while window is open", s.stopOnSelfFocus, "set_self", [this]() {
        m_config.settings.stopOnSelfFocus = !m_config.settings.stopOnSelfFocus;
        ApplyConfigChange();
    });
    toggleRow(L"Hybrid QPC timer", L"Auto-calibrated waitable timer + µs spin", s.hybridQpcTimer, "set_qpc", [this]() {
        m_config.settings.hybridQpcTimer = !m_config.settings.hybridQpcTimer;
        ApplyConfigChange();
    });
    toggleRow(L"Ignore Win11 throttling", L"Keeps sub-ms accuracy when minimized", s.disablePowerThrottle, "set_thr", [this]() {
        m_config.settings.disablePowerThrottle = !m_config.settings.disablePowerThrottle;
        ApplyConfigChange();
    });
    toggleRow(L"MMCSS thread priority", L"Pro Audio scheduling while active", s.mmcssPriority, "set_mmcss", [this]() {
        m_config.settings.mmcssPriority = !m_config.settings.mmcssPriority;
        ApplyConfigChange();
    });
    toggleRow(L"Minimize to system tray", L"Trims RAM & pauses UI when hidden", s.minimizeToTray, "set_tray", [this]() {
        m_config.settings.minimizeToTray = !m_config.settings.minimizeToTray;
        ApplyConfigChange();
    });
    toggleRow(L"Check for updates", L"Notifies when a new GitHub release is available", s.checkForUpdates, "set_upd", [this]() {
        m_config.settings.checkForUpdates = !m_config.settings.checkForUpdates;
        ApplyConfigChange();
    });

    // Emergency Kill Keybind
    const float rh = 42.0f;
    m_renderer.DrawText(L"Emergency kill hotkey", {pad, y, w - rightPad - 90.0f, y + rh}, TextStyle::Body, ThemeTokens::kTextPrimary);
    const D2D1_RECT_F pkRc{w - rightPad - 64.0f, y + 8.0f, w - rightPad, y + 34.0f};
    const bool recP = (m_captureKind == CaptureKind::PanicHotkey);
    m_renderer.DrawKeycap(pkRc, recP ? L"Press…" : FormatHotkey(s.panicHotkey), recP, IsHovered("set_panic"), ThemeTokens::kDanger);
    clipHit(pkRc, "set_panic", [this]() { BeginKeyCapture(CaptureKind::PanicHotkey); });
    y += rh;
    m_renderer.DrawLine(pad, y, w - rightPad, y, ThemeTokens::kHairlineSoft);

    // Bottom Actions: Import | Export | Admin | Reset
    y += 10.0f;
    const D2D1_RECT_F impRc{pad,          y, pad + 80.0f,  y + 26.0f};
    const D2D1_RECT_F expRc{pad + 86.0f,  y, pad + 166.0f, y + 26.0f};
    const D2D1_RECT_F admRc{pad + 172.0f, y, w - rightPad - 66.0f, y + 26.0f};
    const D2D1_RECT_F rstRc{w - rightPad - 60.0f, y, w - rightPad, y + 26.0f};

    m_renderer.FillRoundedRect(impRc, 6.0f, IsHovered("set_imp") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(impRc, 6.0f, ThemeTokens::kHairlineStrong);
    m_renderer.DrawText(L"Import", impRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    clipHit(impRc, "set_imp", [this]() { ImportProfileDialog(); });

    m_renderer.FillRoundedRect(expRc, 6.0f, IsHovered("set_exp") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(expRc, 6.0f, ThemeTokens::kHairlineStrong);
    m_renderer.DrawText(L"Export", expRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    clipHit(expRc, "set_exp", [this]() { ExportActiveProfileDialog(); });

    m_renderer.FillRoundedRect(admRc, 6.0f, m_isElevated ? ThemeTokens::kBgCanvas : (IsHovered("set_adm") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed));
    m_renderer.DrawRoundedRect(admRc, 6.0f, m_isElevated ? ThemeTokens::kHairline : ThemeTokens::kHairlineStrong);
    m_renderer.DrawText(m_isElevated ? L"Admin active" : L"Run as Admin", admRc, TextStyle::Body,
                        m_isElevated ? ThemeTokens::kEmerald : ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (!m_isElevated) {
        clipHit(admRc, "set_adm", [this]() { RestartAsAdministrator(); });
    }

    m_renderer.FillRoundedRect(rstRc, 6.0f, IsHovered("set_rst") ? ThemeTokens::kDangerSurface : ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(rstRc, 6.0f, IsHovered("set_rst") ? ThemeTokens::kDangerBorder : ThemeTokens::kHairline);
    m_renderer.DrawText(L"Reset", rstRc, TextStyle::Body, IsHovered("set_rst") ? ThemeTokens::kDangerText : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
    clipHit(rstRc, "set_rst", [this]() {
        m_engine.Stop();
        m_config = AppConfig{};
        m_profiles = std::make_unique<ProfileManager>(m_config);
        m_profileScroll  = 0;
        m_settingsScroll = 0;
        SyncEngineAndHotkeys();
        SetAlwaysOnTop(false);
        UpdateWindowSizeForLayout();
        SaveConfigNow();
        StartAnimTimer();
        RequestRender();
    });

    m_renderer.PopClip();

    // Crisp subtle scrollbar when settings exceed viewport
    const float actualTotalH = (y + 36.0f) - (viewTop - static_cast<float>(m_settingsScroll));
    m_settingsMaxScroll = std::max(0.0f, actualTotalH - viewH);
    if (m_settingsMaxScroll > 0.5f) {
        const float trackH = viewH - 12.0f;
        const float thumbH = std::max(28.0f, trackH * (viewH / std::max(viewH, actualTotalH)));
        const float thumbT = std::clamp(static_cast<float>(m_settingsScroll) / m_settingsMaxScroll, 0.0f, 1.0f);
        const float thumbY = viewTop + 6.0f + thumbT * (trackH - thumbH);
        m_renderer.FillRoundedRect({w - 7.0f, thumbY, w - 4.0f, thumbY + thumbH}, 1.5f, HexColor(0xFFFFFF, 0.20f));
    }
}

void MainWindow::RenderFooter(float w, float h) {
    const float pad = ThemeTokens::kPadX;
    const float footerH = 84.0f;
    const float top = h - footerH;

    m_renderer.FillRect({0.0f, top, w, h}, ThemeTokens::kBgFooter);
    m_renderer.DrawLine(0.0f, top, w, top, ThemeTokens::kHairline);

    const bool isCps       = (m_config.activeMode == OperatingMode::CPS);
    const EngineState st   = m_engine.State(m_config.activeMode);
    const bool running     = (st == EngineState::Active || st == EngineState::Paused);
    const bool armed       = (st == EngineState::Armed);
    const bool bothRunning = (m_engine.State(OperatingMode::CPS) == EngineState::Active &&
                              m_engine.State(OperatingMode::KPS) == EngineState::Active);

    const float sideBtnW = (running || bothRunning) ? 78.0f : 0.0f;
    const D2D1_RECT_F ctaRc{pad, top + 14.0f, w - pad - (sideBtnW > 0.0f ? sideBtnW + 8.0f : 0.0f), top + 50.0f};

    D2D1_COLOR_F ctaBg = ActiveAccent(IsHovered("cta"));
    std::wstring ctaText;
    if (running) {
        ctaBg   = IsHovered("cta") ? ThemeTokens::kDangerHover : ThemeTokens::kDanger;
        ctaText = isCps ? L"Stop CPS" : L"Stop KPS";
    } else if (armed) {
        ctaBg   = IsHovered("cta") ? ThemeTokens::kBgHover : ThemeTokens::kBgElevated;
        ctaText = L"Armed - switch to target window";
    } else {
        ctaText = isCps ? L"Start Clicking" : L"Start Pressing";
    }

    m_renderer.FillRoundedRect(ctaRc, ThemeTokens::kRadiusButton, ctaBg);
    m_renderer.DrawRoundedRect(ctaRc, ThemeTokens::kRadiusButton, armed ? ActiveAccent() : HexColor(0xFFFFFF, 0.14f));
    m_renderer.DrawLine(ctaRc.left + 8.0f, ctaRc.top + 1.0f, ctaRc.right - 8.0f, ctaRc.top + 1.0f, HexColor(0xFFFFFF, 0.15f));

    if (armed) {
        m_renderer.DrawText(ctaText, ctaRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        const HotkeyBinding& activeHk = isCps ? m_config.cps.hotkey : m_config.kps.hotkey;
        m_renderer.DrawText(std::format(L"{}   [{}]", ctaText, FormatHotkey(activeHk)), ctaRc, TextStyle::BodyMedium, ThemeTokens::kTextWhite, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    RegisterHit(ctaRc, "cta", [this]() {
        if (m_editingRate) CommitRateEdit();
        if (m_engine.State(m_config.activeMode) == EngineState::Idle) {
            m_engine.Start(m_config.activeMode, true);
        } else {
            m_engine.Stop(m_config.activeMode);
        }
        RequestRender();
    });

    if (bothRunning) {
        const D2D1_RECT_F pRc{ctaRc.right + 8.0f, ctaRc.top, w - pad, ctaRc.bottom};
        m_renderer.FillRoundedRect(pRc, ThemeTokens::kRadiusButton, IsHovered("stop_all_btn") ? ThemeTokens::kBgHover : ThemeTokens::kBgElevated);
        m_renderer.DrawRoundedRect(pRc, ThemeTokens::kRadiusButton, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"Stop All", pRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(pRc, "stop_all_btn", [this]() {
            m_engine.Stop();
            RequestRender();
        });
    } else if (running) {
        const D2D1_RECT_F pRc{ctaRc.right + 8.0f, ctaRc.top, w - pad, ctaRc.bottom};
        m_renderer.FillRoundedRect(pRc, ThemeTokens::kRadiusButton, IsHovered("pause_btn") ? ThemeTokens::kBgHover : ThemeTokens::kBgElevated);
        m_renderer.DrawRoundedRect(pRc, ThemeTokens::kRadiusButton, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(st == EngineState::Paused ? L"Resume" : L"Pause", pRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(pRc, "pause_btn", [this]() {
            m_engine.TogglePause(m_config.activeMode);
            RequestRender();
        });
    }

    const float metaY   = top + 58.0f;
    const float centerX = w * 0.5f;
    m_renderer.DrawText(std::format(L"{:.2f}% CPU · {:.1f} MB", m_telemetry.cpuPercent, m_telemetry.memoryMb),
                        {pad, metaY, centerX - 32.0f, metaY + 18.0f}, TextStyle::MonoSmall, ThemeTokens::kTextMuted);

    // Installed version, bottom center
    static const std::wstring kVersionLabel = L"v" + Utf8ToWide(CADENCE_VERSION_STR);
    m_renderer.DrawText(kVersionLabel, {centerX - 30.0f, metaY, centerX + 30.0f, metaY + 18.0f},
                        TextStyle::MonoSmall, ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);

    const D2D1_RECT_F killRc{w - pad - 90.0f, metaY, w - pad, metaY + 18.0f};
    m_renderer.DrawText(std::format(L"Kill {}", FormatHotkey(m_config.settings.panicHotkey)),
                        killRc, TextStyle::MonoSmall,
                        IsHovered("kill_btn") ? ThemeTokens::kDangerHover : ThemeTokens::kTextMuted,
                        DWRITE_TEXT_ALIGNMENT_TRAILING);
    RegisterHit(killRc, "kill_btn", [this]() { PanicStopAll(); });
}

void MainWindow::RenderToast(float w, float h) {
    const D2D1_RECT_F rc{16.0f, h - 118.0f, w - 16.0f, h - 88.0f};
    m_renderer.FillRoundedRect(rc, 7.0f, m_toastDanger ? ThemeTokens::kDangerSurface : ThemeTokens::kBgElevated);
    m_renderer.DrawRoundedRect(rc, 7.0f, m_toastDanger ? ThemeTokens::kDangerBorder : ThemeTokens::kHairlineStrong);
    m_renderer.DrawText(m_toastText, {rc.left + 12.0f, rc.top, rc.right - 12.0f, rc.bottom},
                        TextStyle::Body, m_toastDanger ? ThemeTokens::kDangerText : ThemeTokens::kTextPrimary);
}

// =============================================================================
// HIT REGISTRATION & INTERACTION
// =============================================================================

} // namespace cadence::ui
