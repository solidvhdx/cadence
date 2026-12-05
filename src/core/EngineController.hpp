#pragma once

#include "core/KeyboardInputEngine.hpp"
#include "core/MouseInputEngine.hpp"
#include "core/PerformanceMonitor.hpp"
#include "core/TimingEngine.hpp"
#include "core/Types.hpp"
#include "core/Units.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace cadence {

// Immutable configuration snapshot shared between the UI thread (writer) and the workers (readers).
struct EngineSettings {
    OperatingMode  mode = OperatingMode::CPS;
    CpsConfig      cps{};
    KpsConfig      kps{};
    GlobalSettings settings{};
};

class EngineController {
public:
    EngineController();
    ~EngineController();

    EngineController(const EngineController&)            = delete;
    EngineController& operator=(const EngineController&) = delete;

    void SetAppWindow(HWND hwnd) noexcept { m_appHwnd.store(hwnd, std::memory_order_release); }
    void SetStateChangedCallback(std::function<void(EngineState)> cb);

    // Thread-safe config synchronization from UI thread (publishes a new immutable snapshot)
    void UpdateConfig(OperatingMode mode,
                      const CpsConfig& cps,
                      const KpsConfig& kps,
                      const GlobalSettings& settings);

    // Transport controls (per-channel and convenience overloads for active mode)
    void Start(bool fromUiButton = false);
    void Start(OperatingMode mode, bool fromUiButton = false);
    void Stop();
    void Stop(OperatingMode mode);
    void PanicStop();
    void TogglePause();
    void TogglePause(OperatingMode mode);

    // Hotkey entry points (handles both Toggle and Hold modes, supporting parallel CPS + KPS)
    void HandleHotkeyPress(OperatingMode hotkeyMode);
    void HandleHotkeyRelease(OperatingMode hotkeyMode);

    // Called from MainWindow on WM_ACTIVATE / WM_SETFOCUS / WM_KILLFOCUS
    void NotifyAppFocusChanged(bool isFocused);

    // Combined state (Active if either channel is Active, else Armed/Paused/Idle)
    [[nodiscard]] EngineState State() const noexcept;
    [[nodiscard]] EngineState State(OperatingMode mode) const noexcept;
    [[nodiscard]] bool        AnyActive() const noexcept;

    [[nodiscard]] TelemetrySnapshot GetTelemetry();
    [[nodiscard]] TelemetrySnapshot GetTelemetry(OperatingMode mode);
    [[nodiscard]] TimingEngine&     Timing() noexcept { return m_cpsChan.timing; }

    // Helpers: read-only Win32 window queries (zero process memory access)
    static std::string QueryWindowProcessName(HWND hwnd);
    static bool        IsRobloxWindow(HWND hwnd);
    static bool        MatchesTargetWindow(const GlobalSettings& gs, HWND fg);

private:
    struct SessionState {
        int64_t  startQpc         = 0;
        int64_t  nextTargetQpc    = 0;
        int64_t  lastEventQpc     = 0;
        Millis   expectedInterval{0.0};
        uint64_t events           = 0;
        size_t   seqIndex         = 0;
        size_t   pointIndex       = 0;
        bool     altKeyTurn       = false; // Dual-Input parity (false = mouse, true = alt key)
        bool     hasPlacedPos     = false;
        POINT    lastPlacedPos{};
        uint64_t rngState         = 0x9E3779B97F4A7C15ULL;
        double   rhythmPhase      = 0.0;
        uint32_t nextPauseIn      = 60;
    };

    struct Channel {
        TimingEngine             timing;
        PerformanceMonitor       perf;
        std::atomic<EngineState> state{EngineState::Idle};
        std::atomic<bool>        abortWait{false};
        std::atomic<bool>        holdKeyActive{false};
        HANDLE                   wakeEvent   = nullptr;
        HANDLE                   cancelEvent = nullptr;
        std::jthread             worker;
    };

    [[nodiscard]] std::shared_ptr<const EngineSettings> Settings() const noexcept {
        return m_settings.load(std::memory_order_acquire);
    }
    [[nodiscard]] Channel&       ChannelFor(OperatingMode mode) noexcept { return mode == OperatingMode::CPS ? m_cpsChan : m_kpsChan; }
    [[nodiscard]] const Channel& ChannelFor(OperatingMode mode) const noexcept { return mode == OperatingMode::CPS ? m_cpsChan : m_kpsChan; }

    void WorkerLoop(OperatingMode mode, std::stop_token st);
    void RunCpsCycle(const CpsConfig& cfg, const GlobalSettings& gs, uint64_t eventBudget, SessionState& session);
    void RunKpsCycle(const KpsConfig& cfg, const GlobalSettings& gs, SessionState& session);

    void ReleaseChannelInputs(OperatingMode mode) noexcept;
    [[nodiscard]] bool IsSelfWindowBlocking(bool checkCursorForMouse, CursorMode cursorMode) const noexcept;
    [[nodiscard]] bool MatchesTargetWindowLock(const GlobalSettings& gs, HWND& cachedHwnd, bool& cachedMatch) const noexcept;
    void TransitionState(OperatingMode mode, EngineState newState);

    Channel             m_cpsChan;
    Channel             m_kpsChan;
    MouseInputEngine    m_mouse;
    KeyboardInputEngine m_altKeyboard; // Dedicated to CPS Dual-Input so it never collides with KPS held keys
    KeyboardInputEngine m_keyboard;    // Dedicated to KPS channel

    std::atomic<HWND> m_appHwnd{nullptr};
    std::atomic<bool> m_appFocused{true};

    // Lock-free for workers: one atomic load per cycle instead of copying vectors/strings under a mutex
    std::atomic<std::shared_ptr<const EngineSettings>> m_settings{std::make_shared<const EngineSettings>()};

    std::mutex                       m_cbMutex;
    std::function<void(EngineState)> m_stateCallback;
};

} // namespace cadence
