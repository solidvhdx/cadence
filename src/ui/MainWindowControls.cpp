#include "ui/MainWindow.hpp"
#include "ui/UiHelpers.hpp"

#include <algorithm>
#include <cmath>
#include <format>

// Controls tab: mouse (CPS) and keyboard (KPS) settings.

namespace cadence::ui {

void MainWindow::RenderControlsTab(float w, float& y) {
    if (m_config.activeMode == OperatingMode::CPS) {
        RenderCpsControls(w, y);
    } else {
        RenderKpsControls(w, y);
    }
}

void MainWindow::RenderCpsControls(float w, float& y) {
    auto& c = m_config.cps;
    auto& s = m_config.settings;
    const float pad = ThemeTokens::kPadX;
    const D2D1_COLOR_F accent = ActiveAccent();
    const bool isHoldPattern  = (c.pattern == ClickPattern::ContinuousHold);

    // 0. COMPACT ROBLOX MODE STRIP (32px, visible only when Roblox Mode is enabled)
    if (s.robloxMode) {
        const D2D1_RECT_F bar{0.0f, y, w, y + 32.0f};
        m_renderer.FillRect(bar, HexColor(0x7C5CFC, 0.06f));
        m_renderer.FillCircle(pad + 4.0f, y + 16.0f, 3.0f, ThemeTokens::kEmerald);
        m_renderer.DrawText(L"Roblox Mode", {pad + 13.0f, y, pad + 98.0f, y + 32.0f}, TextStyle::BodyMedium, ThemeTokens::kTextPrimary);

        const D2D1_RECT_F autoRc{pad + 96.0f, y + 6.0f, pad + 162.0f, y + 26.0f};
        const bool lockOn = s.targetWindowLock && s.targetAutoRoblox;
        m_renderer.FillRoundedRect(autoRc, 5.0f, lockOn ? HexColor(0x10B981, 0.16f) : ThemeTokens::kBgKeycap);
        m_renderer.DrawRoundedRect(autoRc, 5.0f, lockOn ? HexColor(0x10B981, 0.45f) : ThemeTokens::kHairline);
        m_renderer.DrawText(L"Auto-Lock", autoRc, TextStyle::Caption, lockOn ? ThemeTokens::kEmerald : ThemeTokens::kTextMuted,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(autoRc, "rblx_lock", [this]() {
            const bool enable = !(m_config.settings.targetWindowLock && m_config.settings.targetAutoRoblox);
            m_config.settings.targetWindowLock = enable;
            m_config.settings.targetAutoRoblox = enable;
            ApplyConfigChange();
        });

        constexpr uint32_t kFpsChoices[5] = {0, 60, 120, 144, 240};
        constexpr const wchar_t* kFpsLabels[5] = {L"Off", L"60", L"120", L"144", L"240"};
        float fx = w - pad - 150.0f;
        for (int i = 0; i < 5; ++i) {
            const float fw = (i >= 2) ? 30.0f : 26.0f;
            const D2D1_RECT_F fr{fx, y + 6.0f, fx + fw, y + 26.0f};
            const bool sel = (s.targetFps == kFpsChoices[i]);
            const std::string fid = std::format("fps_{}", i);
            if (sel || IsHovered(fid)) {
                m_renderer.FillRoundedRect(fr, 4.0f, sel ? ThemeTokens::kBgHover : HexColor(0xFFFFFF, 0.04f));
            }
            if (sel) m_renderer.DrawRoundedRect(fr, 4.0f, ThemeTokens::kHairlineStrong);
            m_renderer.DrawText(kFpsLabels[i], fr, TextStyle::MonoSmall, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(fr, fid, [this, fps = kFpsChoices[i]]() {
                m_config.settings.targetFps = fps;
                if (m_config.settings.frameSafeGuard && fps > 0) {
                    const uint32_t minH = MinFrameHoldMs(fps);
                    if (m_config.cps.holdDurationMs < minH) m_config.cps.holdDurationMs = minH;
                }
                ApplyConfigChange();
            });
            fx += fw + 2.0f;
        }
        y += 32.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    }

    // 1. RATE CONTROL SECTION (or Continuous Hold card)
    if (isHoldPattern) {
        y += 12.0f;
        m_renderer.DrawText(L"CONTINUOUS HOLD", {pad, y, w - pad, y + 14.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
        static constexpr const wchar_t* kBtnLabels[] = {L"Left", L"Right", L"Middle"};
        const std::wstring holdDesc = std::format(L"Holds {} mouse button down until stopped",
                                                  kBtnLabels[std::min<size_t>(static_cast<size_t>(c.button), 2)]);
        m_renderer.DrawText(holdDesc, {pad, y + 18.0f, w - pad, y + 40.0f}, TextStyle::BodyMedium, ThemeTokens::kTextPrimary);
        y += 46.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    } else {
        y += 14.0f;
        m_renderer.DrawText(L"CLICK RATE", {pad, y, pad + 140.0f, y + 14.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);

        const D2D1_RECT_F minusRc{w - pad - 52.0f, y - 2.0f, w - pad - 28.0f, y + 18.0f};
        const D2D1_RECT_F plusRc {w - pad - 24.0f, y - 2.0f, w - pad,        y + 18.0f};
        m_renderer.FillRoundedRect(minusRc, 5.0f, IsHovered("rate_minus") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(minusRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"−", minusRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(minusRc, "rate_minus", [this]() {
            const double step = (m_config.cps.rateCps > 50.0) ? 5.0 : 0.5;
            m_config.cps.rateCps = std::clamp(std::round((m_config.cps.rateCps - step) * 2.0) / 2.0, 0.5, kMaxRate);
            ApplyConfigChange();
        });

        m_renderer.FillRoundedRect(plusRc, 5.0f, IsHovered("rate_plus") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(plusRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"+", plusRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(plusRc, "rate_plus", [this]() {
            const double step = (m_config.cps.rateCps >= 50.0) ? 5.0 : 0.5;
            m_config.cps.rateCps = std::clamp(std::round((m_config.cps.rateCps + step) * 2.0) / 2.0, 0.5, kMaxRate);
            ApplyConfigChange();
        });

        const double intervalMs = 1000.0 / std::max(0.5, c.rateCps);
        const std::wstring mainVal  = m_editingRate
            ? (m_rateEditBuf + L"|")
            : (c.displayAsMs ? std::format(L"{:.1f}", intervalMs) : std::format(L"{:.1f}", c.rateCps));
        const std::wstring mainUnit = c.displayAsMs ? L"ms" : L"CPS";
        const std::wstring subMeta  = c.altKeyEnabled
            ? std::format(L"{:.0f}/s LMB ↔ {}", c.rateCps * 2.0, FormatVkName(c.altKeyVk))
            : (c.displayAsMs ? std::format(L"{:.1f} CPS", c.rateCps) : std::format(L"{:.1f} ms", intervalMs));

        const float measuredValW = std::clamp(m_renderer.MeasureTextWidth(mainVal, TextStyle::MonoHero), 58.0f, 126.0f);
        const D2D1_RECT_F valRc{pad, y + 16.0f, pad + measuredValW + 16.0f, y + 50.0f};
        m_renderer.FillRoundedRect(valRc, 6.0f, m_editingRate ? ThemeTokens::kBgElevated : (IsHovered("rate_edit") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed));
        m_renderer.DrawRoundedRect(valRc, 6.0f, m_editingRate ? accent : (IsHovered("rate_edit") ? ThemeTokens::kHairlineHover : ThemeTokens::kHairline));
        m_renderer.DrawText(mainVal, {valRc.left + 8.0f, valRc.top, valRc.right - 6.0f, valRc.bottom}, TextStyle::MonoHero, ThemeTokens::kTextPrimary);
        RegisterHit(valRc, "rate_edit", [this]() {
            m_editingRate = true;
            m_rateEditBuf.clear();
            RequestRender();
        });

        const D2D1_RECT_F unitRc{valRc.right + 8.0f, y + 28.0f, valRc.right + 52.0f, y + 46.0f};
        m_renderer.DrawText(mainUnit, unitRc, TextStyle::BodyMedium, IsHovered("unit_toggle") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
        RegisterHit(unitRc, "unit_toggle", [this]() {
            if (m_editingRate) CommitRateEdit();
            m_config.cps.displayAsMs = !m_config.cps.displayAsMs;
            SaveConfigNow(); RequestRender();
        });

        const bool cpsActive = (m_engine.State(OperatingMode::CPS) == EngineState::Active);
        std::wstring rightMeta = subMeta;
        if (cpsActive && m_telemetry.actualRate > 0.05) {
            rightMeta = std::format(L"{:.1f} live", m_telemetry.actualRate);
        }
        const bool showFpsHint = s.robloxMode && s.targetFps > 0;
        m_renderer.DrawText(rightMeta, {w - pad - 154.0f, showFpsHint ? (y + 23.0f) : (y + 28.0f), w - pad, showFpsHint ? (y + 37.0f) : (y + 46.0f)},
                            TextStyle::MonoSmall,
                            cpsActive ? ThemeTokens::kEmerald : ThemeTokens::kTextMuted,
                            DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (showFpsHint) {
            const uint32_t safeMax = SafeMaxPollingRate(s.targetFps);
            const bool overSafe    = (c.rateCps > static_cast<double>(safeMax));
            const std::wstring hint = overSafe
                ? std::format(L"> {} polling @ {} FPS", safeMax, s.targetFps)
                : std::format(L"{} FPS safe", s.targetFps);
            m_renderer.DrawText(hint, {w - pad - 160.0f, y + 39.0f, w - pad, y + 53.0f},
                                TextStyle::Caption,
                                overSafe ? ThemeTokens::kAmber : ThemeTokens::kEmerald,
                                DWRITE_TEXT_ALIGNMENT_TRAILING);
        }

        y += 60.0f;
        m_mainSliderRc = {pad, y, w - pad, y + 18.0f};
        const float rateT = RateToSliderT(c.rateCps);
        m_renderer.DrawSlider(m_mainSliderRc, rateT, accent, IsHovered("main_slider"), m_dragSlider == DragSlider::MainRate);
        RegisterSlider(m_mainSliderRc, "main_slider", DragSlider::MainRate);

        y += 26.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    }

    // 2. CORE ROWS: Button + Dual-Input Alternate Key
    const float rowH = 42.0f;
    m_renderer.DrawText(L"Button", {pad, y, pad + 82.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);
    const D2D1_RECT_F btnTrack{w - pad - 218.0f, y + 8.0f, w - pad - 70.0f, y + 34.0f};
    m_renderer.FillRoundedRect(btnTrack, 7.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(btnTrack, 7.0f, ThemeTokens::kHairline);
    const wchar_t* btnNames[3] = {L"Left", L"Right", L"Mid"};
    const float segW = (btnTrack.right - btnTrack.left - 4.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F sr{btnTrack.left + 2.0f + i * segW, btnTrack.top + 2.0f, btnTrack.left + 2.0f + (i + 1) * segW, btnTrack.bottom - 2.0f};
        const bool sel = (static_cast<int>(c.button) == i);
        if (sel) {
            m_renderer.FillRoundedRect(sr, 5.0f, ThemeTokens::kBgElevated);
            m_renderer.DrawRoundedRect(sr, 5.0f, ThemeTokens::kHairlineStrong);
        }
        m_renderer.DrawText(btnNames[i], sr, TextStyle::BodyMedium, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(sr, std::format("mb_{}", i), [this, i]() {
            m_config.cps.button = static_cast<MouseButton>(i);
            ApplyConfigChange();
        });
    }

    // Dual-Input Alternate Key chip (e.g. "↔ F" or "+ Key")
    const D2D1_RECT_F altRc{w - pad - 64.0f, y + 8.0f, w - pad, y + 34.0f};
    const bool recAlt = (m_captureKind == CaptureKind::CpsAltKey);
    const std::wstring altLbl = recAlt ? L"Key…" : (c.altKeyEnabled ? (L"↔ " + FormatVkName(c.altKeyVk)) : L"+ Key");
    if (c.altKeyEnabled || recAlt) {
        m_renderer.FillRoundedRect(altRc, 6.0f, HexColor(0x7C5CFC, recAlt ? 0.34f : 0.22f));
        m_renderer.DrawRoundedRect(altRc, 6.0f, HexColor(0x7C5CFC, 0.72f));
    } else {
        m_renderer.FillRoundedRect(altRc, 6.0f, IsHovered("alt_key") ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
        m_renderer.DrawRoundedRect(altRc, 6.0f, ThemeTokens::kHairlineStrong);
    }
    m_renderer.DrawText(altLbl, altRc, TextStyle::MonoSmall,
                        (c.altKeyEnabled || recAlt) ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                        DWRITE_TEXT_ALIGNMENT_CENTER);
    RegisterHit(altRc, "alt_key", [this]() {
        if (m_config.cps.altKeyEnabled) {
            m_config.cps.altKeyEnabled = false;
            ApplyConfigChange();
        } else {
            BeginKeyCapture(CaptureKind::CpsAltKey);
        }
    });

    y += rowH;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    // Activation + Hotkey
    m_renderer.DrawText(L"Activation", {pad, y, pad + 110.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);
    const D2D1_RECT_F actTrack{w - pad - 186.0f, y + 8.0f, w - pad - 72.0f, y + 34.0f};
    m_renderer.FillRoundedRect(actTrack, 7.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(actTrack, 7.0f, ThemeTokens::kHairline);
    const float actW = (actTrack.right - actTrack.left - 4.0f) * 0.5f;
    const wchar_t* actNames[2] = {L"Toggle", L"Hold"};
    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F sr{actTrack.left + 2.0f + i * actW, actTrack.top + 2.0f, actTrack.left + 2.0f + (i + 1) * actW, actTrack.bottom - 2.0f};
        const bool sel = (static_cast<int>(c.activation) == i);
        if (sel) {
            m_renderer.FillRoundedRect(sr, 5.0f, ThemeTokens::kBgElevated);
            m_renderer.DrawRoundedRect(sr, 5.0f, ThemeTokens::kHairlineStrong);
        }
        m_renderer.DrawText(actNames[i], sr, TextStyle::BodyMedium, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(sr, std::format("act_{}", i), [this, i]() {
            m_config.cps.activation = static_cast<ActivationMode>(i);
            ApplyConfigChange();
        });
    }

    const D2D1_RECT_F hkRc{w - pad - 64.0f, y + 8.0f, w - pad, y + 34.0f};
    const bool recHk = (m_captureKind == CaptureKind::ModeHotkey);
    m_renderer.DrawKeycap(hkRc, recHk ? L"Press…" : FormatHotkey(c.hotkey), recHk, IsHovered("hk_cap"), accent);
    RegisterHit(hkRc, "hk_cap", [this]() { BeginKeyCapture(CaptureKind::ModeHotkey); });

    y += rowH;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    // Jitter (hidden when ContinuousHold)
    if (!isHoldPattern) {
        m_renderer.DrawText(L"Timing jitter", {pad, y, pad + 96.0f, y + 38.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
        if (c.jitterEnabled) {
            const D2D1_RECT_F nrRc{pad + 102.0f, y + 9.0f, pad + 196.0f, y + 29.0f};
            m_renderer.FillRoundedRect(nrRc, 5.0f,
                                       c.naturalRhythm ? D2D1_COLOR_F{accent.r, accent.g, accent.b, 0.22f}
                                                       : (IsHovered("nat_rhy") ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap));
            m_renderer.DrawRoundedRect(nrRc, 5.0f,
                                       c.naturalRhythm ? D2D1_COLOR_F{accent.r, accent.g, accent.b, 0.70f}
                                                       : ThemeTokens::kHairline);
            m_renderer.DrawText(L"Natural drift", nrRc, TextStyle::Caption,
                                c.naturalRhythm ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(nrRc, "nat_rhy", [this]() {
                m_config.cps.naturalRhythm = !m_config.cps.naturalRhythm;
                ApplyConfigChange();
            });
        }
        const std::wstring jitStr = c.jitterEnabled ? std::format(L"±{:.1f} ms", c.jitterMs) : L"Off";
        m_renderer.DrawText(jitStr, {w - pad - 106.0f, y, w - pad - 42.0f, y + 38.0f}, TextStyle::MonoSmall,
                            c.jitterEnabled ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const D2D1_RECT_F swRc{w - pad - 32.0f, y + 10.0f, w - pad, y + 28.0f};
        m_renderer.DrawSwitch(swRc, m_jitterAnimT, accent, IsHovered("jit_sw"));
        RegisterHit(swRc, "jit_sw", [this]() {
            m_config.cps.jitterEnabled = !m_config.cps.jitterEnabled;
            SyncEngineAndHotkeys(); UpdateWindowSizeForLayout(); SaveConfigNow(); StartAnimTimer();
        });

        y += 38.0f;
        if (c.jitterEnabled) {
            m_jitterSliderRc = {pad, y - 2.0f, w - pad, y + 16.0f};
            const float jt = static_cast<float>((c.jitterMs - 0.5) / 24.5);
            m_renderer.DrawSlider(m_jitterSliderRc, jt, accent, IsHovered("jit_slider"), m_dragSlider == DragSlider::Jitter);
            RegisterSlider(m_jitterSliderRc, "jit_slider", DragSlider::Jitter);
            y += 24.0f;
        }
    }

    m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);

    // 3. COLLAPSIBLE ADVANCED DRAWER
    const D2D1_RECT_F advHdr{0.0f, y, w, y + 36.0f};
    m_renderer.DrawText(L"Pattern, hold & position", {pad, y, w - pad - 24.0f, y + 36.0f}, TextStyle::Body,
                        IsHovered("adv_hdr") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
    m_renderer.DrawChevron(w - pad - 6.0f, y + 18.0f, 8.0f, m_advancedOpen, ThemeTokens::kTextSecondary);
    RegisterHit(advHdr, "adv_hdr", [this]() {
        m_advancedOpen = !m_advancedOpen;
        UpdateWindowSizeForLayout();
        RequestRender();
    });
    y += 36.0f;

    if (m_advancedOpen) {
        m_renderer.DrawText(L"Click pattern", {pad, y, pad + 140.0f, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        const D2D1_RECT_F patRc{w - pad - 120.0f, y + 3.0f, w - pad, y + 25.0f};
        m_renderer.FillRoundedRect(patRc, 5.0f, IsHovered("pat_cyc") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(patRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(PatternLabel(c.pattern), patRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(patRc, "pat_cyc", [this]() {
            m_config.cps.pattern = static_cast<ClickPattern>((static_cast<int>(m_config.cps.pattern) + 1) % 5);
            ApplyConfigChange(true);
        });
        y += 28.0f;

        if (c.pattern == ClickPattern::CustomBurst) {
            DrawStepperRow(w, y, L"Burst count", std::format(L"{}×", c.burstCount), "burst",
                [this]() { m_config.cps.burstCount = std::max(2u, m_config.cps.burstCount - 1); ApplyConfigChange(); },
                [this]() { m_config.cps.burstCount = std::min(20u, m_config.cps.burstCount + 1); ApplyConfigChange(); });

            DrawStepperRow(w, y, L"Burst cooldown", std::format(L"{} ms", c.burstCooldownMs), "bcd",
                [this]() { m_config.cps.burstCooldownMs = (m_config.cps.burstCooldownMs > 20) ? m_config.cps.burstCooldownMs - 10 : 10; ApplyConfigChange(); },
                [this]() { m_config.cps.burstCooldownMs = std::min(5000u, m_config.cps.burstCooldownMs + 10); ApplyConfigChange(); });
        }

        if (!isHoldPattern) {
            const std::wstring holdLbl = (s.robloxMode && s.targetFps > 0)
                ? std::format(L"Press hold (min {}ms)", MinFrameHoldMs(s.targetFps))
                : L"Press hold";
            DrawStepperRow(w, y, holdLbl.c_str(), std::format(L"{} ms", c.holdDurationMs), "hold",
                [this]() { m_config.cps.holdDurationMs = (m_config.cps.holdDurationMs > 2) ? m_config.cps.holdDurationMs - 2 : 1; ApplyConfigChange(); },
                [this]() { m_config.cps.holdDurationMs = std::min(150u, m_config.cps.holdDurationMs + 2); ApplyConfigChange(); });
        }

        m_renderer.DrawText(L"Cursor", {pad, y, pad + 90.0f, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        const D2D1_RECT_F curTrack{w - pad - 186.0f, y + 3.0f, w - pad, y + 25.0f};
        m_renderer.FillRoundedRect(curTrack, 5.0f, ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(curTrack, 5.0f, ThemeTokens::kHairline);
        const float cw = (curTrack.right - curTrack.left - 4.0f) * 0.5f;
        const wchar_t* curLabels[2] = {L"Follow (Cam)", L"Locked"};
        for (int i = 0; i < 2; ++i) {
            const D2D1_RECT_F sr{curTrack.left + 2.0f + i * cw, curTrack.top + 2.0f, curTrack.left + 2.0f + (i + 1) * cw, curTrack.bottom - 2.0f};
            const bool sel = (static_cast<int>(c.cursorMode) == i);
            if (sel) {
                m_renderer.FillRoundedRect(sr, 4.0f, ThemeTokens::kBgElevated);
                m_renderer.DrawRoundedRect(sr, 4.0f, ThemeTokens::kHairlineStrong);
            }
            m_renderer.DrawText(curLabels[i], sr, TextStyle::Caption, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(sr, std::format("cur_{}", i), [this, i]() {
                m_config.cps.cursorMode = static_cast<CursorMode>(i);
                ApplyConfigChange(true);
            });
        }
        y += 28.0f;

        if (c.cursorMode == CursorMode::LockedPoint) {
            // Ensure at least 1 displayed point (mirrored from lockX/lockY if empty)
            const size_t nPts      = std::max<size_t>(1, c.lockPoints.size());
            const size_t chipItems = (nPts < kMaxClickPoints) ? (nPts + 1) : nPts;
            const float  chipRowsH = static_cast<float>((chipItems + 2) / 3) * 24.0f + 2.0f;
            const float  boxH      = 110.0f + chipRowsH;
            const D2D1_RECT_F boxRc{pad, y + 2.0f, w - pad, y + 2.0f + boxH};
            m_renderer.FillRoundedRect(boxRc, 7.0f, ThemeTokens::kBgRecessed);
            m_renderer.DrawRoundedRect(boxRc, 7.0f, ThemeTokens::kHairline);

            float ly = boxRc.top + 6.0f;
            const float lp = pad + 8.0f;
            const float rp = w - pad - 8.0f;

            // Header: Points (N/8) + Window % | Screen toggle
            m_renderer.DrawText(std::format(L"Points ({}/{})", nPts, kMaxClickPoints), {lp, ly, lp + 110.0f, ly + 22.0f},
                                TextStyle::Caption, ThemeTokens::kTextSecondary);
            const D2D1_RECT_F csTrack{rp - 126.0f, ly, rp, ly + 22.0f};
            m_renderer.FillRoundedRect(csTrack, 4.0f, ThemeTokens::kBgKeycap);
            m_renderer.DrawRoundedRect(csTrack, 4.0f, ThemeTokens::kHairline);
            const float csw = (csTrack.right - csTrack.left - 4.0f) * 0.5f;
            const wchar_t* csLbl[2] = {L"Screen", L"Window %"};
            for (int i = 0; i < 2; ++i) {
                const D2D1_RECT_F sr{csTrack.left + 2.0f + i * csw, csTrack.top + 2.0f, csTrack.left + 2.0f + (i + 1) * csw, csTrack.bottom - 2.0f};
                const bool sel = (static_cast<int>(c.coordSpace) == i);
                if (sel) m_renderer.FillRoundedRect(sr, 3.0f, ThemeTokens::kBgHover);
                m_renderer.DrawText(csLbl[i], sr, TextStyle::Caption, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                                    DWRITE_TEXT_ALIGNMENT_CENTER);
                RegisterHit(sr, std::format("cs_{}", i), [this, i]() {
                    m_config.cps.coordSpace = static_cast<CoordSpace>(i);
                    ApplyConfigChange();
                });
            }
            ly += 26.0f;

            // Multi-point chips + "+ Pick"
            float cx = lp;
            float cy = ly;
            for (size_t i = 0; i < nPts; ++i) {
                const ClickPoint pt = (i < c.lockPoints.size()) ? c.lockPoints[i] : ClickPoint{c.lockX, c.lockY, 0.5, 0.5};
                const std::wstring lbl = (c.coordSpace == CoordSpace::WindowRelative)
                    ? std::format(L"#{} {:.0f}%,{:.0f}%", i + 1, pt.xPct * 100.0, pt.yPct * 100.0)
                    : std::format(L"#{} {},{}", i + 1, pt.x, pt.y);
                const float chipW = std::min(110.0f, m_renderer.MeasureTextWidth(lbl, TextStyle::MonoSmall) + (nPts > 1 ? 22.0f : 12.0f));
                if (cx + chipW > rp && cx > lp) {
                    cx = lp;
                    cy += 24.0f;
                }
                const D2D1_RECT_F chRc{cx, cy, cx + chipW, cy + 20.0f};
                const std::string cid = std::format("pt_{}", i);
                m_renderer.FillRoundedRect(chRc, 4.0f, IsHovered(cid) ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
                m_renderer.DrawRoundedRect(chRc, 4.0f, ThemeTokens::kHairline);
                m_renderer.DrawText(lbl, {chRc.left + 5.0f, chRc.top, chRc.right - (nPts > 1 ? 14.0f : 4.0f), chRc.bottom},
                                    TextStyle::MonoSmall, ThemeTokens::kTextPrimary);
                if (nPts > 1) {
                    const D2D1_RECT_F delRc{chRc.right - 15.0f, chRc.top, chRc.right - 2.0f, chRc.bottom};
                    const std::string did = std::format("ptdel_{}", i);
                    m_renderer.DrawText(L"×", delRc, TextStyle::Caption, IsHovered(did) ? ThemeTokens::kDangerHover : ThemeTokens::kTextMuted,
                                        DWRITE_TEXT_ALIGNMENT_CENTER);
                    RegisterHit(delRc, did, [this, i]() {
                        if (i < m_config.cps.lockPoints.size() && m_config.cps.lockPoints.size() > 1) {
                            m_config.cps.lockPoints.erase(m_config.cps.lockPoints.begin() + static_cast<std::ptrdiff_t>(i));
                            m_config.cps.lockX = m_config.cps.lockPoints.front().x;
                            m_config.cps.lockY = m_config.cps.lockPoints.front().y;
                            ApplyConfigChange(true);
                        }
                    });
                } else {
                    RegisterHit(chRc, cid, [this]() { BeginGlobalPick(PickKind::LockedCoords); });
                }
                cx += chipW + 5.0f;
            }
            if (nPts < kMaxClickPoints) {
                const bool pickingAdd = (m_pickKind == PickKind::LockedCoordsAdd || m_pickKind == PickKind::LockedCoords);
                const float pickW = 54.0f;
                if (cx + pickW > rp && cx > lp) {
                    cx = lp;
                    cy += 24.0f;
                }
                const D2D1_RECT_F addRc{cx, cy, cx + pickW, cy + 20.0f};
                m_renderer.FillRoundedRect(addRc, 4.0f, pickingAdd ? accent : HexColor(0x7C5CFC, 0.22f));
                m_renderer.DrawRoundedRect(addRc, 4.0f, HexColor(0x7C5CFC, 0.55f));
                m_renderer.DrawText(pickingAdd ? L"Click…" : L"+ Pick", addRc, TextStyle::Caption, ThemeTokens::kTextWhite,
                                    DWRITE_TEXT_ALIGNMENT_CENTER);
                RegisterHit(addRc, "pick_xy_add", [this]() {
                    BeginGlobalPick(m_config.cps.lockPoints.empty() ? PickKind::LockedCoords : PickKind::LockedCoordsAdd);
                });
            }
            ly += chipRowsH + 4.0f;

            // Click radius stepper
            m_renderer.DrawText(L"Click radius", {lp, ly, lp + 110.0f, ly + 24.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
            const D2D1_RECT_F rdRc{rp - 102.0f, ly + 2.0f, rp - 82.0f, ly + 22.0f};
            const D2D1_RECT_F riRc{rp - 20.0f,  ly + 2.0f, rp,         ly + 22.0f};
            m_renderer.FillRoundedRect(rdRc, 4.0f, IsHovered("rad_d") ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
            m_renderer.DrawRoundedRect(rdRc, 4.0f, ThemeTokens::kHairline);
            m_renderer.DrawText(L"−", rdRc, TextStyle::Caption, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(rdRc, "rad_d", [this]() {
                if (m_config.cps.clickRadiusPx > 0) --m_config.cps.clickRadiusPx;
                ApplyConfigChange();
            });
            const std::wstring radStr = (c.clickRadiusPx == 0) ? L"Exact" : std::format(L"±{} px", c.clickRadiusPx);
            m_renderer.DrawText(radStr, {rdRc.right, ly, riRc.left, ly + 24.0f}, TextStyle::MonoSmall, ThemeTokens::kTextPrimary,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            m_renderer.FillRoundedRect(riRc, 4.0f, IsHovered("rad_i") ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
            m_renderer.DrawRoundedRect(riRc, 4.0f, ThemeTokens::kHairline);
            m_renderer.DrawText(L"+", riRc, TextStyle::Caption, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(riRc, "rad_i", [this]() {
                m_config.cps.clickRadiusPx = std::min(20u, m_config.cps.clickRadiusPx + 1u);
                ApplyConfigChange();
            });
            ly += 26.0f;

            // UI hover settle (1 frame)
            m_renderer.DrawText(L"UI hover settle (1 frame)", {lp, ly, rp - 40.0f, ly + 24.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
            const D2D1_RECT_F hsSw{rp - 32.0f, ly + 3.0f, rp, ly + 21.0f};
            m_renderer.DrawSwitch(hsSw, c.hoverSettle ? 1.0f : 0.0f, accent, IsHovered("hs_sw"));
            RegisterHit(hsSw, "hs_sw", [this]() {
                m_config.cps.hoverSettle = !m_config.cps.hoverSettle;
                ApplyConfigChange();
            });
            ly += 26.0f;

            // Stop if mouse moves
            m_renderer.DrawText(L"Stop if mouse moves", {lp, ly, rp - 40.0f, ly + 24.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
            const D2D1_RECT_F smSw{rp - 32.0f, ly + 3.0f, rp, ly + 21.0f};
            m_renderer.DrawSwitch(smSw, c.stopOnMouseMove ? 1.0f : 0.0f, accent, IsHovered("sm_sw"));
            RegisterHit(smSw, "sm_sw", [this]() {
                m_config.cps.stopOnMouseMove = !m_config.cps.stopOnMouseMove;
                ApplyConfigChange();
            });

            y = boxRc.bottom + 6.0f;
        }

        m_renderer.DrawText(L"Repeat limit", {pad, y, pad + 140.0f, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        const D2D1_RECT_F limRc{w - pad - 120.0f, y + 3.0f, w - pad, y + 25.0f};
        m_renderer.FillRoundedRect(limRc, 5.0f, IsHovered("lim_cyc") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(limRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(LimitLabel(c.limitMode), limRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(limRc, "lim_cyc", [this]() {
            m_config.cps.limitMode = static_cast<RepeatLimitMode>((static_cast<int>(m_config.cps.limitMode) + 1) % 3);
            ApplyConfigChange(true);
        });
        y += 28.0f;

        if (c.limitMode != RepeatLimitMode::Unlimited) {
            const std::wstring lv = (c.limitMode == RepeatLimitMode::Count)
                ? std::format(L"{} clicks", c.limitValue)
                : std::format(L"{} s", c.limitValue);
            DrawStepperRow(w, y, L"Limit value", lv, "limv",
                [this]() {
                    const uint32_t step = (m_config.cps.limitMode == RepeatLimitMode::Count) ? 50u : 5u;
                    m_config.cps.limitValue = (m_config.cps.limitValue > step) ? m_config.cps.limitValue - step : 1u;
                    ApplyConfigChange();
                },
                [this]() {
                    const uint32_t step = (m_config.cps.limitMode == RepeatLimitMode::Count) ? 50u : 5u;
                    m_config.cps.limitValue += step;
                    ApplyConfigChange();
                });
        }
    }

    // Parallel KPS running banner
    if (s.parallelCpsKps && m_engine.State(OperatingMode::KPS) == EngineState::Active) {
        const D2D1_RECT_F bRc{pad, y + 4.0f, w - pad, y + 30.0f};
        m_renderer.FillRoundedRect(bRc, 6.0f, HexColor(0x10B981, 0.10f));
        m_renderer.DrawRoundedRect(bRc, 6.0f, HexColor(0x10B981, 0.32f));
        m_renderer.DrawText(std::format(L"● Keyboard KPS running ({})", FormatVkName(m_config.kps.targetVk)),
                            {bRc.left + 10.0f, bRc.top, bRc.right - 68.0f, bRc.bottom}, TextStyle::Caption, ThemeTokens::kEmerald);
        const D2D1_RECT_F stopOther{bRc.right - 64.0f, bRc.top + 3.0f, bRc.right - 6.0f, bRc.bottom - 3.0f};
        m_renderer.DrawText(L"Stop KPS", stopOther, TextStyle::Caption,
                            IsHovered("stop_kps_ban") ? ThemeTokens::kTextWhite : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(stopOther, "stop_kps_ban", [this]() {
            m_engine.Stop(OperatingMode::KPS);
            RequestRender();
        });
        y += 34.0f;
    }
}

void MainWindow::RenderKpsControls(float w, float& y) {
    auto& k = m_config.kps;
    auto& s = m_config.settings;
    const float pad = ThemeTokens::kPadX;
    const D2D1_COLOR_F accent = ActiveAccent();
    const bool isHoldCycle = (k.inputMode == KeyInputMode::HoldCycle);
    const bool isContHold  = (k.inputMode == KeyInputMode::ContinuousHold);

    // 1. RATE / HOLD CYCLE / CONTINUOUS HOLD HERO
    if (isContHold) {
        y += 12.0f;
        m_renderer.DrawText(L"CONTINUOUS HOLD", {pad, y, w - pad, y + 14.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
        m_renderer.DrawText(std::format(L"Holds {} down until stopped (Auto-Walk / Charge)", FormatVkName(k.targetVk)),
                            {pad, y + 18.0f, w - pad, y + 40.0f}, TextStyle::BodyMedium, ThemeTokens::kTextPrimary);
        y += 46.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    } else if (isHoldCycle) {
        y += 12.0f;
        m_renderer.DrawText(L"HOLD & RELEASE CYCLE", {pad, y, w - pad - 70.0f, y + 14.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
        m_renderer.DrawText(L"ScanCode", {w - pad - 70.0f, y, w - pad, y + 14.0f}, TextStyle::MonoSmall, accent, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 20.0f;

        const float cardW = (w - 2.0f * pad - 10.0f) * 0.5f;
        auto cycleCard = [&](float x0, const wchar_t* title, uint32_t valMs, const char* idPrefix,
                             std::function<void()> onDec, std::function<void()> onInc) {
            const D2D1_RECT_F cr{x0, y, x0 + cardW, y + 50.0f};
            m_renderer.FillRoundedRect(cr, 7.0f, ThemeTokens::kBgRecessed);
            m_renderer.DrawRoundedRect(cr, 7.0f, ThemeTokens::kHairline);
            m_renderer.DrawText(title, {cr.left + 10.0f, cr.top + 6.0f, cr.right - 10.0f, cr.top + 20.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);
            const D2D1_RECT_F dRc{cr.left + 10.0f, cr.top + 24.0f, cr.left + 32.0f, cr.top + 44.0f};
            const D2D1_RECT_F iRc{cr.right - 32.0f, cr.top + 24.0f, cr.right - 10.0f, cr.top + 44.0f};
            const std::string did = std::string(idPrefix) + "_d";
            const std::string iid = std::string(idPrefix) + "_i";
            m_renderer.FillRoundedRect(dRc, 4.0f, IsHovered(did) ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
            m_renderer.DrawRoundedRect(dRc, 4.0f, ThemeTokens::kHairline);
            m_renderer.DrawText(L"−", dRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(dRc, did, std::move(onDec));
            m_renderer.DrawText(std::format(L"{} ms", valMs), {dRc.right, cr.top + 22.0f, iRc.left, cr.top + 46.0f},
                                TextStyle::MonoStat, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            m_renderer.FillRoundedRect(iRc, 4.0f, IsHovered(iid) ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap);
            m_renderer.DrawRoundedRect(iRc, 4.0f, ThemeTokens::kHairline);
            m_renderer.DrawText(L"+", iRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(iRc, iid, std::move(onInc));
        };

        cycleCard(pad, L"Hold duration", k.holdCycleMs, "hc_h",
                  [this]() { m_config.kps.holdCycleMs = (m_config.kps.holdCycleMs > 70u) ? m_config.kps.holdCycleMs - 50u : 20u; ApplyConfigChange(); },
                  [this]() { m_config.kps.holdCycleMs = std::min(60000u, m_config.kps.holdCycleMs + 50u); ApplyConfigChange(); });
        cycleCard(pad + cardW + 10.0f, L"Release gap", k.gapCycleMs, "hc_g",
                  [this]() { m_config.kps.gapCycleMs = (m_config.kps.gapCycleMs > 30u) ? m_config.kps.gapCycleMs - 20u : 10u; ApplyConfigChange(); },
                  [this]() { m_config.kps.gapCycleMs = std::min(60000u, m_config.kps.gapCycleMs + 20u); ApplyConfigChange(); });
        y += 60.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    } else {
        y += 14.0f;
        m_renderer.DrawText(L"KEY PRESS RATE", {pad, y, pad + 140.0f, y + 14.0f}, TextStyle::Caption, ThemeTokens::kTextMuted);

        const D2D1_RECT_F minusRc{w - pad - 52.0f, y - 2.0f, w - pad - 28.0f, y + 18.0f};
        const D2D1_RECT_F plusRc {w - pad - 24.0f, y - 2.0f, w - pad,        y + 18.0f};
        m_renderer.FillRoundedRect(minusRc, 5.0f, IsHovered("rate_minus") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(minusRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"−", minusRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(minusRc, "rate_minus", [this]() {
            const double step = (m_config.kps.rateKps > 50.0) ? 5.0 : 0.5;
            m_config.kps.rateKps = std::clamp(std::round((m_config.kps.rateKps - step) * 2.0) / 2.0, 0.5, kMaxRate);
            ApplyConfigChange();
        });

        m_renderer.FillRoundedRect(plusRc, 5.0f, IsHovered("rate_plus") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(plusRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(L"+", plusRc, TextStyle::BodyMedium, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(plusRc, "rate_plus", [this]() {
            const double step = (m_config.kps.rateKps >= 50.0) ? 5.0 : 0.5;
            m_config.kps.rateKps = std::clamp(std::round((m_config.kps.rateKps + step) * 2.0) / 2.0, 0.5, kMaxRate);
            ApplyConfigChange();
        });

        const double intervalMs = 1000.0 / std::max(0.5, k.rateKps);
        const std::wstring mainVal  = m_editingRate
            ? (m_rateEditBuf + L"|")
            : (k.displayAsMs ? std::format(L"{:.1f}", intervalMs) : std::format(L"{:.1f}", k.rateKps));
        const std::wstring mainUnit = k.displayAsMs ? L"ms" : L"KPS";
        const std::wstring subMeta  = k.displayAsMs ? std::format(L"{:.1f} KPS", k.rateKps) : std::format(L"{:.1f} ms", intervalMs);

        const float measuredValW = std::clamp(m_renderer.MeasureTextWidth(mainVal, TextStyle::MonoHero), 58.0f, 126.0f);
        const D2D1_RECT_F valRc{pad, y + 16.0f, pad + measuredValW + 16.0f, y + 50.0f};
        m_renderer.FillRoundedRect(valRc, 6.0f, m_editingRate ? ThemeTokens::kBgElevated : (IsHovered("rate_edit") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed));
        m_renderer.DrawRoundedRect(valRc, 6.0f, m_editingRate ? accent : (IsHovered("rate_edit") ? ThemeTokens::kHairlineHover : ThemeTokens::kHairline));
        m_renderer.DrawText(mainVal, {valRc.left + 8.0f, valRc.top, valRc.right - 6.0f, valRc.bottom}, TextStyle::MonoHero, ThemeTokens::kTextPrimary);
        RegisterHit(valRc, "rate_edit", [this]() {
            m_editingRate = true;
            m_rateEditBuf.clear();
            RequestRender();
        });

        const D2D1_RECT_F unitRc{valRc.right + 8.0f, y + 28.0f, valRc.right + 52.0f, y + 46.0f};
        m_renderer.DrawText(mainUnit, unitRc, TextStyle::BodyMedium, IsHovered("unit_toggle") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
        RegisterHit(unitRc, "unit_toggle", [this]() {
            if (m_editingRate) CommitRateEdit();
            m_config.kps.displayAsMs = !m_config.kps.displayAsMs;
            SaveConfigNow(); RequestRender();
        });

        const bool kpsActive = (m_engine.State(OperatingMode::KPS) == EngineState::Active);
        std::wstring rightMeta = subMeta;
        if (kpsActive && m_telemetry.actualRate > 0.05) {
            rightMeta = std::format(L"{:.1f} live", m_telemetry.actualRate);
        }
        m_renderer.DrawText(rightMeta, {w - pad - 110.0f, y + 28.0f, w - pad, y + 46.0f},
                            TextStyle::MonoSmall,
                            kpsActive ? ThemeTokens::kEmerald : ThemeTokens::kTextMuted,
                            DWRITE_TEXT_ALIGNMENT_TRAILING);

        y += 58.0f;
        m_mainSliderRc = {pad, y, w - pad, y + 18.0f};
        const float rateT = RateToSliderT(k.rateKps);
        m_renderer.DrawSlider(m_mainSliderRc, rateT, accent, IsHovered("main_slider"), m_dragSlider == DragSlider::MainRate);
        RegisterSlider(m_mainSliderRc, "main_slider", DragSlider::MainRate);

        y += 28.0f;
        m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);
    }

    // 2. KPS CORE ROWS: inline 4-way Key mode (Single | Seq | Cycle | Hold)
    const float rowH = 42.0f;
    m_renderer.DrawText(L"Key mode", {pad, y, pad + 82.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);
    const D2D1_RECT_F kmTrack{w - pad - 236.0f, y + 8.0f, w - pad, y + 34.0f};
    m_renderer.FillRoundedRect(kmTrack, 7.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(kmTrack, 7.0f, ThemeTokens::kHairline);
    const wchar_t* kmNames[4] = {L"Single", L"Seq", L"Cycle", L"Hold"};
    const float kmW = (kmTrack.right - kmTrack.left - 4.0f) * 0.25f;
    for (int i = 0; i < 4; ++i) {
        const D2D1_RECT_F sr{kmTrack.left + 2.0f + i * kmW, kmTrack.top + 2.0f, kmTrack.left + 2.0f + (i + 1) * kmW, kmTrack.bottom - 2.0f};
        const bool sel = (static_cast<int>(k.inputMode) == i);
        if (sel) {
            m_renderer.FillRoundedRect(sr, 5.0f, ThemeTokens::kBgElevated);
            m_renderer.DrawRoundedRect(sr, 5.0f, ThemeTokens::kHairlineStrong);
        }
        m_renderer.DrawText(kmNames[i], sr, TextStyle::Caption, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(sr, std::format("km_{}", i), [this, i]() {
            m_config.kps.inputMode = static_cast<KeyInputMode>(i);
            ApplyConfigChange(true);
        });
    }
    y += rowH;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    if (k.inputMode != KeyInputMode::Sequence) {
        m_renderer.DrawText(L"Target Key", {pad, y, pad + 90.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);

        const D2D1_RECT_F keyRc{w - pad - 60.0f, y + 8.0f, w - pad, y + 34.0f};
        const bool recKey = (m_captureKind == CaptureKind::KpsTargetKey);
        m_renderer.DrawKeycap(keyRc, recKey ? L"Press…" : FormatVkName(k.targetVk), recKey, IsHovered("kps_key"), accent);
        RegisterHit(keyRc, "kps_key", [this]() { BeginKeyCapture(CaptureKind::KpsTargetKey); });

        float rx = keyRc.left - 6.0f;
        rx = DrawModifierChip(rx, y, L"Alt",   k.modAlt,   "mod_alt",   &m_config.kps.modAlt);
        rx = DrawModifierChip(rx, y, L"Shift", k.modShift, "mod_shift", &m_config.kps.modShift);
        DrawModifierChip(rx, y, L"Ctrl",       k.modCtrl,  "mod_ctrl",  &m_config.kps.modCtrl);
    } else {
        m_renderer.DrawText(L"Sequence", {pad, y, pad + 80.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);
        std::wstring seqTxt;
        for (size_t i = 0; i < k.sequenceVks.size(); ++i) {
            if (i > 0) seqTxt += L"→";
            seqTxt += FormatVkName(k.sequenceVks[i]);
        }
        m_renderer.DrawText(seqTxt, {pad + 82.0f, y, w - pad - 62.0f, y + rowH}, TextStyle::MonoSmall, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);

        const D2D1_RECT_F addRc{w - pad - 56.0f, y + 9.0f, w - pad - 28.0f, y + 33.0f};
        const bool recSeq = (m_captureKind == CaptureKind::KpsSeqAppend);
        m_renderer.DrawKeycap(addRc, recSeq ? L"…" : L"+", recSeq, IsHovered("seq_add"), accent);
        RegisterHit(addRc, "seq_add", [this]() { BeginKeyCapture(CaptureKind::KpsSeqAppend); });

        const D2D1_RECT_F popRc{w - pad - 24.0f, y + 9.0f, w - pad, y + 33.0f};
        m_renderer.DrawKeycap(popRc, L"×", false, IsHovered("seq_pop"), accent);
        RegisterHit(popRc, "seq_pop", [this]() {
            if (m_config.kps.sequenceVks.size() > 1) m_config.kps.sequenceVks.pop_back();
            ApplyConfigChange();
        });
    }

    y += rowH;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    m_renderer.DrawText(L"Activation", {pad, y, pad + 110.0f, y + rowH}, TextStyle::Body, ThemeTokens::kTextSecondary);
    const D2D1_RECT_F actTrack{w - pad - 186.0f, y + 8.0f, w - pad - 72.0f, y + 34.0f};
    m_renderer.FillRoundedRect(actTrack, 7.0f, ThemeTokens::kBgRecessed);
    m_renderer.DrawRoundedRect(actTrack, 7.0f, ThemeTokens::kHairline);
    const float actW = (actTrack.right - actTrack.left - 4.0f) * 0.5f;
    const wchar_t* actNames[2] = {L"Toggle", L"Hold"};
    for (int i = 0; i < 2; ++i) {
        const D2D1_RECT_F sr{actTrack.left + 2.0f + i * actW, actTrack.top + 2.0f, actTrack.left + 2.0f + (i + 1) * actW, actTrack.bottom - 2.0f};
        const bool sel = (static_cast<int>(k.activation) == i);
        if (sel) {
            m_renderer.FillRoundedRect(sr, 5.0f, ThemeTokens::kBgElevated);
            m_renderer.DrawRoundedRect(sr, 5.0f, ThemeTokens::kHairlineStrong);
        }
        m_renderer.DrawText(actNames[i], sr, TextStyle::BodyMedium, sel ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(sr, std::format("kact_{}", i), [this, i]() {
            m_config.kps.activation = static_cast<ActivationMode>(i);
            ApplyConfigChange();
        });
    }

    const D2D1_RECT_F hkRc{w - pad - 64.0f, y + 8.0f, w - pad, y + 34.0f};
    const bool recHk = (m_captureKind == CaptureKind::ModeHotkey);
    m_renderer.DrawKeycap(hkRc, recHk ? L"Press…" : FormatHotkey(k.hotkey), recHk, IsHovered("hk_cap"), accent);
    RegisterHit(hkRc, "hk_cap", [this]() { BeginKeyCapture(CaptureKind::ModeHotkey); });

    y += rowH;
    m_renderer.DrawLine(pad, y, w - pad, y, ThemeTokens::kHairlineSoft);

    if (!isContHold) {
        m_renderer.DrawText(L"Jitter", {pad, y, pad + 56.0f, y + 38.0f}, TextStyle::Body, ThemeTokens::kTextSecondary);
        if (k.jitterEnabled && !isHoldCycle) {
            const D2D1_RECT_F nrRc{pad + 60.0f, y + 9.0f, pad + 154.0f, y + 29.0f};
            m_renderer.FillRoundedRect(nrRc, 5.0f,
                                       k.naturalRhythm ? D2D1_COLOR_F{accent.r, accent.g, accent.b, 0.22f}
                                                       : (IsHovered("knat_rhy") ? ThemeTokens::kBgElevated : ThemeTokens::kBgKeycap));
            m_renderer.DrawRoundedRect(nrRc, 5.0f,
                                       k.naturalRhythm ? D2D1_COLOR_F{accent.r, accent.g, accent.b, 0.70f}
                                                       : ThemeTokens::kHairline);
            m_renderer.DrawText(L"Natural drift", nrRc, TextStyle::Caption,
                                k.naturalRhythm ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
            RegisterHit(nrRc, "knat_rhy", [this]() {
                m_config.kps.naturalRhythm = !m_config.kps.naturalRhythm;
                ApplyConfigChange();
            });
        }
        const std::wstring jitStr = k.jitterEnabled ? std::format(L"±{:.1f} ms", k.jitterMs) : L"Off";
        m_renderer.DrawText(jitStr, {w - pad - 106.0f, y, w - pad - 42.0f, y + 38.0f}, TextStyle::MonoSmall,
                            k.jitterEnabled ? ThemeTokens::kTextPrimary : ThemeTokens::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const D2D1_RECT_F swRc{w - pad - 32.0f, y + 10.0f, w - pad, y + 28.0f};
        m_renderer.DrawSwitch(swRc, m_jitterAnimT, accent, IsHovered("jit_sw"));
        RegisterHit(swRc, "jit_sw", [this]() {
            m_config.kps.jitterEnabled = !m_config.kps.jitterEnabled;
            SyncEngineAndHotkeys(); UpdateWindowSizeForLayout(); SaveConfigNow(); StartAnimTimer();
        });

        y += 38.0f;
        if (k.jitterEnabled) {
            m_jitterSliderRc = {pad, y - 2.0f, w - pad, y + 16.0f};
            const float jt = static_cast<float>((k.jitterMs - 0.5) / 24.5);
            m_renderer.DrawSlider(m_jitterSliderRc, jt, accent, IsHovered("jit_slider"), m_dragSlider == DragSlider::Jitter);
            RegisterSlider(m_jitterSliderRc, "jit_slider", DragSlider::Jitter);
            y += 24.0f;
        }
    }

    m_renderer.DrawLine(0.0f, y, w, y, ThemeTokens::kHairline);

    const D2D1_RECT_F advHdr{0.0f, y, w, y + 36.0f};
    m_renderer.DrawText(L"Hold duration & dispatch", {pad, y, w - pad - 24.0f, y + 36.0f}, TextStyle::Body,
                        IsHovered("adv_hdr") ? ThemeTokens::kTextPrimary : ThemeTokens::kTextSecondary);
    m_renderer.DrawChevron(w - pad - 6.0f, y + 18.0f, 8.0f, m_advancedOpen, ThemeTokens::kTextSecondary);
    RegisterHit(advHdr, "adv_hdr", [this]() {
        m_advancedOpen = !m_advancedOpen;
        UpdateWindowSizeForLayout();
        RequestRender();
    });
    y += 36.0f;

    if (m_advancedOpen) {
        if (!isHoldCycle && !isContHold) {
            DrawStepperRow(w, y, L"Press duration", std::format(L"{} ms", k.pressDurationMs), "kp",
                [this]() { m_config.kps.pressDurationMs = (m_config.kps.pressDurationMs > 5) ? m_config.kps.pressDurationMs - 5 : 1; ApplyConfigChange(); },
                [this]() { m_config.kps.pressDurationMs = std::min(300u, m_config.kps.pressDurationMs + 5); ApplyConfigChange(); });
        }

        m_renderer.DrawText(L"Dispatch method", {pad, y, pad + 140.0f, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        const D2D1_RECT_F dmRc{w - pad - 128.0f, y + 3.0f, w - pad, y + 25.0f};
        m_renderer.FillRoundedRect(dmRc, 5.0f, IsHovered("dm_cyc") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(dmRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(k.dispatchMethod == KeyDispatchMethod::ScanCode ? L"Scan Code (Games)" : L"Virtual Key",
                            dmRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(dmRc, "dm_cyc", [this]() {
            m_config.kps.dispatchMethod = (m_config.kps.dispatchMethod == KeyDispatchMethod::ScanCode) ? KeyDispatchMethod::VirtualKey : KeyDispatchMethod::ScanCode;
            ApplyConfigChange();
        });
        y += 28.0f;

        m_renderer.DrawText(L"Repeat limit", {pad, y, pad + 140.0f, y + 28.0f}, TextStyle::Body, ThemeTokens::kTextMuted);
        const D2D1_RECT_F limRc{w - pad - 128.0f, y + 3.0f, w - pad, y + 25.0f};
        m_renderer.FillRoundedRect(limRc, 5.0f, IsHovered("klim_cyc") ? ThemeTokens::kBgElevated : ThemeTokens::kBgRecessed);
        m_renderer.DrawRoundedRect(limRc, 5.0f, ThemeTokens::kHairlineStrong);
        m_renderer.DrawText(LimitLabel(k.limitMode), limRc, TextStyle::Body, ThemeTokens::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(limRc, "klim_cyc", [this]() {
            m_config.kps.limitMode = static_cast<RepeatLimitMode>((static_cast<int>(m_config.kps.limitMode) + 1) % 3);
            ApplyConfigChange(true);
        });
        y += 28.0f;

        if (k.limitMode != RepeatLimitMode::Unlimited) {
            const std::wstring lv = (k.limitMode == RepeatLimitMode::Count)
                ? std::format(L"{} presses", k.limitValue)
                : std::format(L"{} s", k.limitValue);
            DrawStepperRow(w, y, L"Limit value", lv, "kl",
                [this]() {
                    const uint32_t step = (m_config.kps.limitMode == RepeatLimitMode::Count) ? 50u : 5u;
                    m_config.kps.limitValue = (m_config.kps.limitValue > step) ? m_config.kps.limitValue - step : 1u;
                    ApplyConfigChange();
                },
                [this]() {
                    const uint32_t step = (m_config.kps.limitMode == RepeatLimitMode::Count) ? 50u : 5u;
                    m_config.kps.limitValue += step;
                    ApplyConfigChange();
                });
        }
    }

    // Parallel CPS running banner
    if (s.parallelCpsKps && m_engine.State(OperatingMode::CPS) == EngineState::Active) {
        const D2D1_RECT_F bRc{pad, y + 4.0f, w - pad, y + 30.0f};
        m_renderer.FillRoundedRect(bRc, 6.0f, HexColor(0x10B981, 0.10f));
        m_renderer.DrawRoundedRect(bRc, 6.0f, HexColor(0x10B981, 0.32f));
        m_renderer.DrawText(std::format(L"● Mouse CPS running ({:.1f} CPS)", m_config.cps.rateCps),
                            {bRc.left + 10.0f, bRc.top, bRc.right - 68.0f, bRc.bottom}, TextStyle::Caption, ThemeTokens::kEmerald);
        const D2D1_RECT_F stopOther{bRc.right - 64.0f, bRc.top + 3.0f, bRc.right - 6.0f, bRc.bottom - 3.0f};
        m_renderer.DrawText(L"Stop CPS", stopOther, TextStyle::Caption,
                            IsHovered("stop_cps_ban") ? ThemeTokens::kTextWhite : ThemeTokens::kTextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        RegisterHit(stopOther, "stop_cps_ban", [this]() {
            m_engine.Stop(OperatingMode::CPS);
            RequestRender();
        });
        y += 34.0f;
    }
}

} // namespace cadence::ui
