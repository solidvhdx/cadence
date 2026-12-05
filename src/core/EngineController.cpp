#include "core/EngineController.hpp"
#include "core/StringUtil.hpp"

#include <avrt.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace cadence {

namespace {

class MmcssGuard {
public:
    explicit MmcssGuard(bool enable) {
        if (enable) {
            DWORD taskIdx = 0;
            m_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
        }
    }
    ~MmcssGuard() {
        if (m_handle) {
            AvRevertMmThreadCharacteristics(m_handle);
        }
    }
    MmcssGuard(const MmcssGuard&)            = delete;
    MmcssGuard& operator=(const MmcssGuard&) = delete;

private:
    HANDLE m_handle = nullptr;
};

uint64_t SplitMix64(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

Millis ApplyNaturalRhythm(Millis baseInterval, double& phase, uint32_t& nextPauseIn, uint64_t& rng) noexcept {
    constexpr double kTwoPi = 6.283185307179586;
    const double stepRad    = (baseInterval.count() / 10000.0) * kTwoPi;
    const double mod        = 0.85 + 0.30 * (static_cast<double>(SplitMix64(rng) & 0xFFFFu) / 65535.0);
    phase += stepRad * mod;
    if (phase >= kTwoPi) phase = std::fmod(phase, kTwoPi);

    Millis out{baseInterval.count() * (1.0 + 0.11 * std::sin(phase))};
    if (nextPauseIn == 0) {
        out += Millis{70.0 + static_cast<double>(SplitMix64(rng) % 81u)};
        nextPauseIn = 42u + static_cast<uint32_t>(SplitMix64(rng) % 47u);
    } else {
        --nextPauseIn;
    }
    return out;
}

void ResolveLockedScreenPoint(const CpsConfig& cfg, size_t pointIndex, uint64_t& rng, int32_t& outX, int32_t& outY) noexcept {
    ClickPoint pt{cfg.lockX, cfg.lockY, 0.5, 0.5};
    if (!cfg.lockPoints.empty()) {
        pt = cfg.lockPoints[pointIndex % cfg.lockPoints.size()];
    }

    int32_t bx = pt.x;
    int32_t by = pt.y;
    if (cfg.coordSpace == CoordSpace::WindowRelative) {
        if (HWND fg = GetForegroundWindow()) {
            RECT cr{};
            POINT origin{0, 0};
            if (GetClientRect(fg, &cr) && ClientToScreen(fg, &origin)) {
                const int32_t cw = cr.right - cr.left;
                const int32_t ch = cr.bottom - cr.top;
                if (cw > 0 && ch > 0) {
                    const double xp = std::isfinite(pt.xPct) ? std::clamp(pt.xPct, 0.0, 1.0) : 0.5;
                    const double yp = std::isfinite(pt.yPct) ? std::clamp(pt.yPct, 0.0, 1.0) : 0.5;
                    bx = origin.x + static_cast<int32_t>(std::lround(xp * static_cast<double>(cw)));
                    by = origin.y + static_cast<int32_t>(std::lround(yp * static_cast<double>(ch)));
                }
            }
        }
    }

    int32_t dx = 0;
    int32_t dy = 0;
    const int32_t rad = static_cast<int32_t>(std::min(cfg.clickRadiusPx, 20u));
    if (rad > 0) {
        const uint64_t span = static_cast<uint64_t>(2 * rad + 1);
        for (int attempt = 0; attempt < 8; ++attempt) {
            const int32_t rx = static_cast<int32_t>(SplitMix64(rng) % span) - rad;
            const int32_t ry = static_cast<int32_t>(SplitMix64(rng) % span) - rad;
            if (rx * rx + ry * ry <= rad * rad) {
                dx = rx;
                dy = ry;
                break;
            }
        }
    }

    constexpr int32_t kLimit = 1'000'000;
    outX = std::clamp(bx + dx, -kLimit, kLimit);
    outY = std::clamp(by + dy, -kLimit, kLimit);
}

POINT ClampToVirtualScreen(int32_t x, int32_t y) noexcept {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    return POINT{
        std::clamp(static_cast<int>(x), vx, vx + vw - 1),
        std::clamp(static_cast<int>(y), vy, vy + vh - 1)
    };
}

} // namespace

EngineController::EngineController() {
    m_cpsChan.wakeEvent   = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_cpsChan.cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_kpsChan.wakeEvent   = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_kpsChan.cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    TimingEngine::SetPowerThrottlingDisabled(true);

    m_cpsChan.worker = std::jthread([this](std::stop_token st) {
        WorkerLoop(OperatingMode::CPS, st);
    });
    m_kpsChan.worker = std::jthread([this](std::stop_token st) {
        WorkerLoop(OperatingMode::KPS, st);
    });
}

EngineController::~EngineController() {
    Stop();
    auto shutdown = [](Channel& ch) {
        ch.worker.request_stop();
        ch.abortWait.store(true, std::memory_order_release);
        if (ch.cancelEvent) SetEvent(ch.cancelEvent);
        if (ch.wakeEvent)   SetEvent(ch.wakeEvent);
        if (ch.worker.joinable()) ch.worker.join();
        if (ch.wakeEvent)   CloseHandle(ch.wakeEvent);
        if (ch.cancelEvent) CloseHandle(ch.cancelEvent);
    };
    shutdown(m_cpsChan);
    shutdown(m_kpsChan);

    m_mouse.ReleaseAll();
    m_altKeyboard.ReleaseAll();
    m_keyboard.ReleaseAll();
}

void EngineController::SetStateChangedCallback(std::function<void(EngineState)> cb) {
    std::scoped_lock lock(m_cbMutex);
    m_stateCallback = std::move(cb);
}

EngineState EngineController::State(OperatingMode mode) const noexcept {
    return ChannelFor(mode).state.load(std::memory_order_acquire);
}

bool EngineController::AnyActive() const noexcept {
    return State(OperatingMode::CPS) == EngineState::Active || State(OperatingMode::KPS) == EngineState::Active;
}

EngineState EngineController::State() const noexcept {
    const EngineState c = State(OperatingMode::CPS);
    const EngineState k = State(OperatingMode::KPS);
    if (c == EngineState::Active || k == EngineState::Active) return EngineState::Active;
    if (c == EngineState::Armed || k == EngineState::Armed)   return EngineState::Armed;
    if (c == EngineState::Paused || k == EngineState::Paused) return EngineState::Paused;
    return EngineState::Idle;
}

void EngineController::TransitionState(OperatingMode mode, EngineState newState) {
    Channel& ch = ChannelFor(mode);
    const EngineState prev = ch.state.exchange(newState, std::memory_order_acq_rel);
    if (prev != newState) {
        std::function<void(EngineState)> cb;
        {
            std::scoped_lock lock(m_cbMutex);
            cb = m_stateCallback;
        }
        if (cb) {
            cb(State());
        }
    }
}

void EngineController::UpdateConfig(OperatingMode mode,
                                    const CpsConfig& cps,
                                    const KpsConfig& kps,
                                    const GlobalSettings& settings) {
    auto next = std::make_shared<const EngineSettings>(EngineSettings{mode, cps, kps, settings});
    const auto prev = m_settings.exchange(std::move(next), std::memory_order_acq_rel);
    const bool modeChanged = !prev || prev->mode != mode;

    TimingEngine::SetPowerThrottlingDisabled(settings.disablePowerThrottle);

    if (modeChanged && !settings.parallelCpsKps) {
        // Legacy single-mode behavior: stop the other channel when switching tabs
        const OperatingMode other = (mode == OperatingMode::CPS) ? OperatingMode::KPS : OperatingMode::CPS;
        if (State(other) != EngineState::Idle) {
            Stop(other);
        }
    }
    if (!settings.parallelCpsKps) {
        // If parallel was just disabled while both were running, stop the non-viewed channel
        const OperatingMode other = (mode == OperatingMode::CPS) ? OperatingMode::KPS : OperatingMode::CPS;
        if (State(mode) != EngineState::Idle && State(other) != EngineState::Idle) {
            Stop(other);
        }
    }
}

std::string EngineController::QueryWindowProcessName(HWND hwnd) {
    if (!hwnd) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};

    wchar_t pathBuf[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::string result;
    if (QueryFullProcessImageNameW(proc, 0, pathBuf, &len) && len > 0) {
        std::wstring_view sv(pathBuf, len);
        const size_t slash = sv.find_last_of(L"\\/");
        if (slash != std::wstring_view::npos) {
            sv.remove_prefix(slash + 1);
        }
        result = WideToUtf8(sv);
    }
    CloseHandle(proc);
    return result;
}

bool EngineController::IsRobloxWindow(HWND hwnd) {
    if (!hwnd) return false;
    const std::string proc = QueryWindowProcessName(hwnd);
    if (_stricmp(proc.c_str(), "RobloxPlayerBeta.exe") == 0) {
        return true;
    }
    // Microsoft Store UWP client runs inside ApplicationFrameHost.exe / Windows10Universal.exe with title "Roblox"
    if (_stricmp(proc.c_str(), "ApplicationFrameHost.exe") == 0 ||
        _stricmp(proc.c_str(), "Windows10Universal.exe") == 0) {
        wchar_t title[64]{};
        const int len = GetWindowTextW(hwnd, title, 64);
        if (len > 0 && _wcsicmp(title, L"Roblox") == 0) {
            return true;
        }
    }
    return false;
}

bool EngineController::MatchesTargetWindow(const GlobalSettings& gs, HWND fg) {
    if (!gs.targetWindowLock) return true;
    if (!fg) return false;
    if (gs.targetAutoRoblox) {
        return IsRobloxWindow(fg);
    }
    if (gs.targetProcessName.empty()) {
        return true;
    }
    const std::string procName = QueryWindowProcessName(fg);
    return _stricmp(procName.c_str(), gs.targetProcessName.c_str()) == 0;
}

bool EngineController::MatchesTargetWindowLock(const GlobalSettings& gs, HWND& cachedHwnd, bool& cachedMatch) const noexcept {
    if (!gs.targetWindowLock) return true;
    if (!gs.targetAutoRoblox && gs.targetProcessName.empty()) return true;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == cachedHwnd) {
        return cachedMatch;
    }
    cachedHwnd  = fg;
    cachedMatch = MatchesTargetWindow(gs, fg);
    return cachedMatch;
}

bool EngineController::IsSelfWindowBlocking(bool checkCursorForMouse, CursorMode cursorMode) const noexcept {
    const HWND appHwnd = m_appHwnd.load(std::memory_order_acquire);
    if (!appHwnd || !IsWindowVisible(appHwnd) || IsIconic(appHwnd)) {
        return false;
    }

    // 1. If Cadence window is foreground/focused, never click or press into it
    if (GetForegroundWindow() == appHwnd) {
        return true;
    }

    // 2. For mouse follow-cursor clicks, also protect if cursor hovers directly over Cadence window
    if (checkCursorForMouse && cursorMode == CursorMode::FollowCursor) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            HWND under = WindowFromPoint(pt);
            if (under && (under == appHwnd || GetAncestor(under, GA_ROOT) == appHwnd)) {
                return true;
            }
        }
    }
    return false;
}

void EngineController::ReleaseChannelInputs(OperatingMode mode) noexcept {
    if (mode == OperatingMode::CPS) {
        m_mouse.ReleaseAll();
        m_altKeyboard.ReleaseAll();
    } else {
        m_keyboard.ReleaseAll();
    }
}

void EngineController::Start(bool fromUiButton) {
    Start(Settings()->mode, fromUiButton);
}

void EngineController::Start(OperatingMode mode, bool fromUiButton) {
    const auto cfg = Settings();

    if (!cfg->settings.parallelCpsKps) {
        const OperatingMode other = (mode == OperatingMode::CPS) ? OperatingMode::KPS : OperatingMode::CPS;
        if (State(other) != EngineState::Idle) {
            Stop(other);
        }
    }

    Channel& ch = ChannelFor(mode);
    ch.perf.ResetSession();
    ch.abortWait.store(false, std::memory_order_release);
    if (ch.cancelEvent) ResetEvent(ch.cancelEvent);

    const bool selfFocused = m_appFocused.load(std::memory_order_acquire) ||
                             IsSelfWindowBlocking(mode == OperatingMode::CPS, cfg->cps.cursorMode);

    if (cfg->settings.stopOnSelfFocus && selfFocused) {
        if (fromUiButton) {
            TransitionState(mode, EngineState::Armed);
        } else {
            Stop(mode);
        }
        return;
    }

    TransitionState(mode, EngineState::Active);
    if (ch.wakeEvent) SetEvent(ch.wakeEvent);
}

void EngineController::Stop(OperatingMode mode) {
    Channel& ch = ChannelFor(mode);
    ch.holdKeyActive.store(false, std::memory_order_release);
    ch.abortWait.store(true, std::memory_order_release);
    if (ch.cancelEvent) SetEvent(ch.cancelEvent);
    if (ch.wakeEvent)   ResetEvent(ch.wakeEvent);

    TransitionState(mode, EngineState::Idle);
    ReleaseChannelInputs(mode);
}

void EngineController::Stop() {
    Stop(OperatingMode::CPS);
    Stop(OperatingMode::KPS);
}

void EngineController::PanicStop() {
    Stop();
}

void EngineController::TogglePause() {
    TogglePause(Settings()->mode);
}

void EngineController::TogglePause(OperatingMode mode) {
    Channel& ch = ChannelFor(mode);
    const EngineState st = ch.state.load(std::memory_order_acquire);
    if (st == EngineState::Active) {
        ch.abortWait.store(true, std::memory_order_release);
        if (ch.cancelEvent) SetEvent(ch.cancelEvent);
        if (ch.wakeEvent)   ResetEvent(ch.wakeEvent);
        ReleaseChannelInputs(mode);
        TransitionState(mode, EngineState::Paused);
    } else if (st == EngineState::Paused) {
        if (Settings()->settings.stopOnSelfFocus && m_appFocused.load(std::memory_order_acquire)) {
            TransitionState(mode, EngineState::Armed);
            return;
        }
        ch.abortWait.store(false, std::memory_order_release);
        if (ch.cancelEvent) ResetEvent(ch.cancelEvent);
        TransitionState(mode, EngineState::Active);
        if (ch.wakeEvent) SetEvent(ch.wakeEvent);
    }
}

void EngineController::HandleHotkeyPress(OperatingMode hotkeyMode) {
    const auto cfg = Settings();
    if (!cfg->settings.parallelCpsKps && hotkeyMode != cfg->mode) {
        return;
    }

    const ActivationMode activation = (hotkeyMode == OperatingMode::CPS) ? cfg->cps.activation : cfg->kps.activation;
    Channel& ch = ChannelFor(hotkeyMode);

    if (activation == ActivationMode::Toggle) {
        if (ch.state.load(std::memory_order_acquire) == EngineState::Idle) {
            Start(hotkeyMode, false);
        } else {
            Stop(hotkeyMode);
        }
    } else {
        ch.holdKeyActive.store(true, std::memory_order_release);
        if (ch.state.load(std::memory_order_acquire) == EngineState::Idle) {
            Start(hotkeyMode, false);
        }
    }
}

void EngineController::HandleHotkeyRelease(OperatingMode hotkeyMode) {
    const auto cfg = Settings();
    if (!cfg->settings.parallelCpsKps && hotkeyMode != cfg->mode) {
        return;
    }

    const ActivationMode activation = (hotkeyMode == OperatingMode::CPS) ? cfg->cps.activation : cfg->kps.activation;
    Channel& ch = ChannelFor(hotkeyMode);

    if (activation == ActivationMode::Hold) {
        ch.holdKeyActive.store(false, std::memory_order_release);
        if (ch.state.load(std::memory_order_acquire) != EngineState::Idle) {
            Stop(hotkeyMode);
        }
    }
}

void EngineController::NotifyAppFocusChanged(bool isFocused) {
    m_appFocused.store(isFocused, std::memory_order_release);

    if (!Settings()->settings.stopOnSelfFocus) {
        return;
    }

    for (OperatingMode m : {OperatingMode::CPS, OperatingMode::KPS}) {
        Channel& ch = ChannelFor(m);
        const EngineState st = ch.state.load(std::memory_order_acquire);
        if (isFocused) {
            if (st == EngineState::Active || st == EngineState::Paused) {
                Stop(m);
            }
        } else {
            if (st == EngineState::Armed) {
                ch.abortWait.store(false, std::memory_order_release);
                if (ch.cancelEvent) ResetEvent(ch.cancelEvent);
                TransitionState(m, EngineState::Active);
                if (ch.wakeEvent) SetEvent(ch.wakeEvent);
            }
        }
    }
}

TelemetrySnapshot EngineController::GetTelemetry() {
    return GetTelemetry(Settings()->mode);
}

TelemetrySnapshot EngineController::GetTelemetry(OperatingMode mode) {
    Channel& ch = ChannelFor(mode);
    return ch.perf.ComputeSnapshot(
        ch.timing.NowQpc(),
        ch.timing.QpcFrequency(),
        ch.state.load(std::memory_order_acquire) == EngineState::Active
    );
}

void EngineController::WorkerLoop(OperatingMode mode, std::stop_token st) {
    Channel& ch = ChannelFor(mode);
    while (!st.stop_requested()) {
        // Completely parked when idle/paused/armed -> 0.00% CPU
        if (ch.state.load(std::memory_order_acquire) != EngineState::Active) {
            WaitForSingleObject(ch.wakeEvent, INFINITE);
            if (st.stop_requested()) break;
            if (ch.state.load(std::memory_order_acquire) != EngineState::Active) continue;
        }

        MmcssGuard mmcss(Settings()->settings.mmcssPriority);

        SessionState session{};
        session.startQpc      = ch.timing.NowQpc();
        session.nextTargetQpc = session.startQpc;
        session.rngState      = static_cast<uint64_t>(session.startQpc) ^ (mode == OperatingMode::CPS ? 0xA5A5A5A5ULL : 0x5A5A5A5AULL);
        session.rhythmPhase   = static_cast<double>(SplitMix64(session.rngState) % 6283u) * 0.001;
        session.nextPauseIn   = 42u + static_cast<uint32_t>(SplitMix64(session.rngState) % 47u);
        HWND cachedTargetHwnd  = nullptr;
        bool cachedTargetMatch = false;
        std::string cachedTargetProc;
        bool cachedAutoRoblox  = false;

        while (!st.stop_requested() &&
               ch.state.load(std::memory_order_acquire) == EngineState::Active &&
               !ch.abortWait.load(std::memory_order_acquire)) {
            const auto snapshot = Settings();
            const EngineSettings& cfg = *snapshot;

            // Invalidate HWND match cache if target settings changed while running
            if (cachedAutoRoblox != cfg.settings.targetAutoRoblox || cachedTargetProc != cfg.settings.targetProcessName) {
                cachedTargetHwnd = nullptr;
                cachedAutoRoblox = cfg.settings.targetAutoRoblox;
                cachedTargetProc = cfg.settings.targetProcessName;
            }

            if (cfg.settings.stopOnSelfFocus && IsSelfWindowBlocking(mode == OperatingMode::CPS, cfg.cps.cursorMode)) {
                Stop(mode);
                break;
            }

            if (!MatchesTargetWindowLock(cfg.settings, cachedTargetHwnd, cachedTargetMatch)) {
                ReleaseChannelInputs(mode);
                session.hasPlacedPos = false;
                if (!ch.timing.WaitFor(Millis{25.0}, ch.cancelEvent, ch.abortWait, false)) {
                    break;
                }
                session.nextTargetQpc    = ch.timing.NowQpc();
                session.lastEventQpc     = 0;
                session.expectedInterval = Millis{0.0};
                continue;
            }

            // Repeat limit check (Count or Duration)
            const RepeatLimitMode limMode = (mode == OperatingMode::CPS) ? cfg.cps.limitMode : cfg.kps.limitMode;
            const uint32_t limVal         = (mode == OperatingMode::CPS) ? cfg.cps.limitValue : cfg.kps.limitValue;
            if (limMode == RepeatLimitMode::Count && session.events >= limVal) {
                Stop(mode);
                break;
            }
            if (limMode == RepeatLimitMode::Duration) {
                const Seconds elapsed = ch.timing.QpcToMillis(ch.timing.NowQpc() - session.startQpc);
                if (elapsed >= Seconds{static_cast<double>(limVal)}) {
                    Stop(mode);
                    break;
                }
            }

            if (mode == OperatingMode::CPS) {
                const uint64_t budget = (limMode == RepeatLimitMode::Count)
                    ? static_cast<uint64_t>(limVal) - session.events
                    : std::numeric_limits<uint64_t>::max();
                RunCpsCycle(cfg.cps, cfg.settings, budget, session);
            } else {
                RunKpsCycle(cfg.kps, cfg.settings, session);
            }
        }

        ReleaseChannelInputs(mode);
    }
}

void EngineController::RunCpsCycle(const CpsConfig& cfg,
                                   const GlobalSettings& gs,
                                   uint64_t eventBudget,
                                   SessionState& s) {
    Channel& ch = m_cpsChan;
    const bool hybridSpin      = gs.hybridQpcTimer;
    const bool stopOnSelfFocus = gs.stopOnSelfFocus;

    // Continuous Hold pattern: press mouse button once and hold cleanly until stopped or window unfocused
    if (cfg.pattern == ClickPattern::ContinuousHold) {
        int32_t tx = cfg.lockX;
        int32_t ty = cfg.lockY;
        if (cfg.cursorMode == CursorMode::LockedPoint) {
            ResolveLockedScreenPoint(cfg, s.pointIndex, s.rngState, tx, ty);
            if (cfg.hoverSettle) {
                m_mouse.MoveTo(tx, ty, cfg.lockedMicroWiggle);
                const uint32_t settleMs = std::clamp(gs.targetFps > 0 ? (1000u / gs.targetFps) : 16u, 6u, 18u);
                if (!ch.timing.WaitFor(Millis{static_cast<double>(settleMs)}, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                    return;
                }
                m_mouse.SendDown(cfg.button, CursorMode::FollowCursor, 0, 0, false);
            } else {
                m_mouse.SendDown(cfg.button, CursorMode::LockedPoint, tx, ty, cfg.lockedMicroWiggle);
            }
            s.lastPlacedPos = ClampToVirtualScreen(tx, ty);
            s.hasPlacedPos  = true;
        } else {
            m_mouse.SendDown(cfg.button, CursorMode::FollowCursor, 0, 0, false);
        }

        while (!ch.abortWait.load(std::memory_order_acquire) &&
               ch.state.load(std::memory_order_acquire) == EngineState::Active) {
            if (!ch.timing.WaitFor(Millis{25.0}, ch.cancelEvent, ch.abortWait, false)) {
                return;
            }
            if (stopOnSelfFocus && IsSelfWindowBlocking(true, cfg.cursorMode)) {
                Stop(OperatingMode::CPS);
                return;
            }
            if (gs.targetWindowLock && !MatchesTargetWindow(gs, GetForegroundWindow())) {
                m_mouse.ReleaseAll();
                return;
            }
            if (cfg.cursorMode == CursorMode::LockedPoint && cfg.stopOnMouseMove && s.hasPlacedPos) {
                POINT cur{};
                if (GetCursorPos(&cur) &&
                    (std::abs(cur.x - s.lastPlacedPos.x) > 40 || std::abs(cur.y - s.lastPlacedPos.y) > 40)) {
                    Stop(OperatingMode::CPS);
                    return;
                }
            }
            if (cfg.limitMode == RepeatLimitMode::Duration) {
                const Seconds elapsed = ch.timing.QpcToMillis(ch.timing.NowQpc() - s.startQpc);
                if (elapsed >= Seconds{static_cast<double>(cfg.limitValue)}) {
                    Stop(OperatingMode::CPS);
                    return;
                }
            }
        }
        return;
    }

    const bool dualInput = cfg.altKeyEnabled && cfg.altKeyVk >= 1 && cfg.altKeyVk <= 254;
    const double effRate = std::clamp(cfg.rateCps, 0.5, 500.0) * (dualInput ? 2.0 : 1.0);
    const Millis baseInterval{1000.0 / effRate};
    const Millis shapedBase   = (cfg.jitterEnabled && cfg.naturalRhythm)
                                    ? ApplyNaturalRhythm(baseInterval, s.rhythmPhase, s.nextPauseIn, s.rngState)
                                    : baseInterval;
    const Millis jitter       = cfg.jitterEnabled ? ch.timing.SampleJitter(Millis{cfg.jitterMs}) : Millis{0.0};
    Millis nextInterval       = std::max(Millis{0.5}, shapedBase + jitter);

    if (!ch.timing.WaitUntil(s.nextTargetQpc, ch.cancelEvent, ch.abortWait, hybridSpin)) {
        return;
    }

    if (stopOnSelfFocus && IsSelfWindowBlocking(true, cfg.cursorMode)) {
        Stop(OperatingMode::CPS);
        return;
    }

    // Stop on manual mouse movement when in Locked mode
    if (cfg.cursorMode == CursorMode::LockedPoint && cfg.stopOnMouseMove && s.hasPlacedPos) {
        POINT cur{};
        if (GetCursorPos(&cur) &&
            (std::abs(cur.x - s.lastPlacedPos.x) > 40 || std::abs(cur.y - s.lastPlacedPos.y) > 40)) {
            Stop(OperatingMode::CPS);
            return;
        }
    }

    const int64_t dispatchQpc = ch.timing.NowQpc();
    const Millis actualInterval = (s.lastEventQpc > 0)
        ? ch.timing.QpcToMillis(dispatchQpc - s.lastEventQpc)
        : Millis{0.0};
    s.lastEventQpc = dispatchQpc;

    uint32_t clicksInPattern = 1;
    if (!dualInput) {
        if (cfg.pattern == ClickPattern::Double)           clicksInPattern = 2;
        else if (cfg.pattern == ClickPattern::TripleBurst) clicksInPattern = 3;
        else if (cfg.pattern == ClickPattern::CustomBurst) clicksInPattern = std::clamp(cfg.burstCount, 2u, 20u);
    }
    clicksInPattern = static_cast<uint32_t>(std::clamp<uint64_t>(eventBudget, 1, clicksInPattern));

    // Frame-Safe Guard: when enabled in Roblox Mode, guarantee Hold & Gap >= 1 frame without silent truncation
    Millis hold{static_cast<double>(cfg.holdDurationMs)};
    if (gs.robloxMode && gs.frameSafeGuard && gs.targetFps > 0 && !dualInput) {
        const Millis minFrame{static_cast<double>(MinFrameHoldMs(gs.targetFps))};
        hold = std::max(hold, minFrame);
        const Millis minPerClick = hold + minFrame;
        if (nextInterval < minPerClick * static_cast<double>(clicksInPattern)) {
            nextInterval = minPerClick * static_cast<double>(clicksInPattern);
        }
    } else {
        const double dutyCap = dualInput ? 0.65 : 0.45;
        const Millis maxHold = std::max(Millis{0.2}, (nextInterval / static_cast<double>(clicksInPattern)) * dutyCap);
        hold = std::min(hold, maxHold);
    }

    if (dualInput && s.altKeyTurn) {
        // Alternate turn: dispatch altKeyVk via ScanCode in the CPS worker for zero-jitter LMB <-> F alternation
        s.altKeyTurn = false;
        m_altKeyboard.SendKeyDown(cfg.altKeyVk, KeyDispatchMethod::ScanCode);
        if (hold >= Millis{0.25}) {
            if (!ch.timing.WaitFor(hold, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                return;
            }
        }
        m_altKeyboard.SendKeyUp(cfg.altKeyVk, KeyDispatchMethod::ScanCode);
        ++s.events;
        ch.perf.RecordEvent(dispatchQpc, s.expectedInterval, actualInterval);
    } else {
        if (dualInput) s.altKeyTurn = true;

        int32_t tx = cfg.lockX;
        int32_t ty = cfg.lockY;
        if (cfg.cursorMode == CursorMode::LockedPoint) {
            ResolveLockedScreenPoint(cfg, s.pointIndex, s.rngState, tx, ty);
            ++s.pointIndex;
            if (cfg.hoverSettle) {
                m_mouse.MoveTo(tx, ty, cfg.lockedMicroWiggle);
                s.lastPlacedPos = ClampToVirtualScreen(tx, ty);
                s.hasPlacedPos  = true;
                const uint32_t settleMs = std::clamp(gs.targetFps > 0 ? (1000u / gs.targetFps) : 16u, 6u, 18u);
                if (!ch.timing.WaitFor(Millis{static_cast<double>(settleMs)}, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                    return;
                }
            }
        }

        const Millis maxHoldForGap = std::max(Millis{0.2}, (nextInterval / static_cast<double>(clicksInPattern)) * 0.45);
        for (uint32_t i = 0; i < clicksInPattern; ++i) {
            if (ch.abortWait.load(std::memory_order_acquire)) break;
            if (stopOnSelfFocus && IsSelfWindowBlocking(true, cfg.cursorMode)) {
                Stop(OperatingMode::CPS);
                return;
            }

            if (cfg.cursorMode == CursorMode::LockedPoint && cfg.hoverSettle) {
                // Already settled at (tx, ty): emit pure Down / Up without re-moving
                m_mouse.SendDown(cfg.button, CursorMode::FollowCursor, 0, 0, false);
            } else {
                m_mouse.SendDown(cfg.button, cfg.cursorMode, tx, ty, cfg.lockedMicroWiggle);
                if (cfg.cursorMode == CursorMode::LockedPoint) {
                    s.lastPlacedPos = ClampToVirtualScreen(tx, ty);
                    s.hasPlacedPos  = true;
                }
            }

            if (hold >= Millis{0.25}) {
                if (!ch.timing.WaitFor(hold, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                    return;
                }
            }

            if (cfg.cursorMode == CursorMode::LockedPoint && cfg.hoverSettle) {
                m_mouse.SendUp(cfg.button, CursorMode::FollowCursor, 0, 0);
            } else {
                m_mouse.SendUp(cfg.button, cfg.cursorMode, tx, ty);
            }

            ++s.events;
            if (i == 0) {
                ch.perf.RecordEvent(dispatchQpc, s.expectedInterval, actualInterval);
            } else {
                const int64_t subQpc = ch.timing.NowQpc();
                const Millis  subDt  = ch.timing.QpcToMillis(subQpc - s.lastEventQpc);
                s.lastEventQpc = subQpc;
                ch.perf.RecordEvent(subQpc, Millis{0.0}, subDt);
            }

            if (i + 1 < clicksInPattern) {
                const Millis intraGap = std::min(Millis{22.0}, maxHoldForGap);
                if (!ch.timing.WaitFor(intraGap, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                    return;
                }
            }
        }
    }

    const int64_t nowAfter = ch.timing.NowQpc();
    if (!dualInput && cfg.pattern == ClickPattern::CustomBurst) {
        const Millis cooldown = std::max(Millis{0.5}, Millis{static_cast<double>(cfg.burstCooldownMs)} + jitter);
        s.nextTargetQpc    = nowAfter + ch.timing.ToQpcTicks(cooldown);
        s.expectedInterval = ch.timing.QpcToMillis(s.nextTargetQpc - s.lastEventQpc);
    } else {
        const int64_t stepQpc = ch.timing.ToQpcTicks(nextInterval);
        s.nextTargetQpc += stepQpc;
        if (s.nextTargetQpc < nowAfter - stepQpc) {
            s.nextTargetQpc = nowAfter + stepQpc;
        }
        s.expectedInterval = (clicksInPattern == 1)
            ? nextInterval
            : ch.timing.QpcToMillis(std::max<int64_t>(0, s.nextTargetQpc - s.lastEventQpc));
    }
}

void EngineController::RunKpsCycle(const KpsConfig& cfg,
                                   const GlobalSettings& gs,
                                   SessionState& s) {
    Channel& ch = m_kpsChan;
    const bool hybridSpin      = gs.hybridQpcTimer;
    const bool stopOnSelfFocus = gs.stopOnSelfFocus;

    // Continuous Hold mode: holds key/chord down continuously until stopped or unfocused
    if (cfg.inputMode == KeyInputMode::ContinuousHold) {
        m_keyboard.SendChordDown(cfg.targetVk, cfg.modCtrl, cfg.modShift, cfg.modAlt, cfg.dispatchMethod);
        while (!ch.abortWait.load(std::memory_order_acquire) &&
               ch.state.load(std::memory_order_acquire) == EngineState::Active) {
            if (!ch.timing.WaitFor(Millis{25.0}, ch.cancelEvent, ch.abortWait, false)) {
                return;
            }
            if (stopOnSelfFocus && IsSelfWindowBlocking(false, CursorMode::FollowCursor)) {
                Stop(OperatingMode::KPS);
                return;
            }
            if (gs.targetWindowLock && !MatchesTargetWindow(gs, GetForegroundWindow())) {
                m_keyboard.ReleaseAll();
                return;
            }
            if (cfg.limitMode == RepeatLimitMode::Duration) {
                const Seconds elapsed = ch.timing.QpcToMillis(ch.timing.NowQpc() - s.startQpc);
                if (elapsed >= Seconds{static_cast<double>(cfg.limitValue)}) {
                    Stop(OperatingMode::KPS);
                    return;
                }
            }
        }
        return;
    }

    // Hold Cycle mode: e.g. hold E for 600 ms, release for 100 ms, repeat (ProximityPrompt / Charge)
    if (cfg.inputMode == KeyInputMode::HoldCycle) {
        if (!ch.timing.WaitUntil(s.nextTargetQpc, ch.cancelEvent, ch.abortWait, hybridSpin)) {
            return;
        }
        if (stopOnSelfFocus && IsSelfWindowBlocking(false, CursorMode::FollowCursor)) {
            Stop(OperatingMode::KPS);
            return;
        }

        const int64_t dispatchQpc = ch.timing.NowQpc();
        const Millis actualInterval = (s.lastEventQpc > 0)
            ? ch.timing.QpcToMillis(dispatchQpc - s.lastEventQpc)
            : Millis{0.0};
        s.lastEventQpc = dispatchQpc;

        const Millis jitter   = cfg.jitterEnabled ? ch.timing.SampleJitter(Millis{cfg.jitterMs}) : Millis{0.0};
        const Millis holdTime = std::max(Millis{20.0}, Millis{static_cast<double>(cfg.holdCycleMs)} + jitter);
        const Millis gapTime  = std::max(Millis{10.0}, Millis{static_cast<double>(cfg.gapCycleMs)});

        m_keyboard.SendChordDown(cfg.targetVk, cfg.modCtrl, cfg.modShift, cfg.modAlt, cfg.dispatchMethod);
        if (!ch.timing.WaitFor(holdTime, ch.cancelEvent, ch.abortWait, hybridSpin)) {
            return;
        }
        m_keyboard.SendChordUp(cfg.targetVk, cfg.modCtrl, cfg.modShift, cfg.modAlt, cfg.dispatchMethod);

        ++s.events;
        ch.perf.RecordEvent(dispatchQpc, s.expectedInterval, actualInterval);

        const int64_t nowAfter = ch.timing.NowQpc();
        s.nextTargetQpc    = nowAfter + ch.timing.ToQpcTicks(gapTime);
        s.expectedInterval = holdTime + gapTime;
        return;
    }

    const Millis baseInterval{1000.0 / std::clamp(cfg.rateKps, 0.5, 500.0)};
    const Millis shapedBase   = (cfg.jitterEnabled && cfg.naturalRhythm)
                                    ? ApplyNaturalRhythm(baseInterval, s.rhythmPhase, s.nextPauseIn, s.rngState)
                                    : baseInterval;
    const Millis jitter       = cfg.jitterEnabled ? ch.timing.SampleJitter(Millis{cfg.jitterMs}) : Millis{0.0};
    Millis nextInterval       = std::max(Millis{0.5}, shapedBase + jitter);

    if (!ch.timing.WaitUntil(s.nextTargetQpc, ch.cancelEvent, ch.abortWait, hybridSpin)) {
        return;
    }

    if (stopOnSelfFocus && IsSelfWindowBlocking(false, CursorMode::FollowCursor)) {
        Stop(OperatingMode::KPS);
        return;
    }

    const int64_t dispatchQpc = ch.timing.NowQpc();
    const Millis actualInterval = (s.lastEventQpc > 0)
        ? ch.timing.QpcToMillis(dispatchQpc - s.lastEventQpc)
        : Millis{0.0};
    s.lastEventQpc = dispatchQpc;

    Millis hold{static_cast<double>(cfg.pressDurationMs)};
    if (gs.robloxMode && gs.frameSafeGuard && gs.targetFps > 0) {
        const Millis minFrame{static_cast<double>(MinFrameHoldMs(gs.targetFps))};
        hold = std::max(hold, minFrame);
        if (nextInterval < hold + minFrame) {
            nextInterval = hold + minFrame;
        }
    } else {
        hold = std::min(hold, std::max(Millis{0.2}, nextInterval * 0.55));
    }

    if (cfg.inputMode == KeyInputMode::Sequence && !cfg.sequenceVks.empty()) {
        const uint16_t vk = cfg.sequenceVks[s.seqIndex % cfg.sequenceVks.size()];
        ++s.seqIndex;
        m_keyboard.SendKeyDown(vk, cfg.dispatchMethod);
        if (hold >= Millis{0.25}) {
            if (!ch.timing.WaitFor(hold, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                return;
            }
        }
        m_keyboard.SendKeyUp(vk, cfg.dispatchMethod);
    } else {
        m_keyboard.SendChordDown(cfg.targetVk, cfg.modCtrl, cfg.modShift, cfg.modAlt, cfg.dispatchMethod);
        if (hold >= Millis{0.25}) {
            if (!ch.timing.WaitFor(hold, ch.cancelEvent, ch.abortWait, hybridSpin)) {
                return;
            }
        }
        m_keyboard.SendChordUp(cfg.targetVk, cfg.modCtrl, cfg.modShift, cfg.modAlt, cfg.dispatchMethod);
    }

    ++s.events;
    ch.perf.RecordEvent(dispatchQpc, s.expectedInterval, actualInterval);

    const int64_t stepQpc = ch.timing.ToQpcTicks(nextInterval);
    s.nextTargetQpc += stepQpc;
    const int64_t nowAfter = ch.timing.NowQpc();
    if (s.nextTargetQpc < nowAfter - stepQpc) {
        s.nextTargetQpc = nowAfter + stepQpc;
    }
    s.expectedInterval = nextInterval;
}

} // namespace cadence
