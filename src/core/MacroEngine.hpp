#pragma once

// Runs macros when their triggers fire. Portable C++ (no Windows headers): input sinks, clocks and screen
// color samplers come from factories, so all trigger logic is tested deterministically without Win32.

#include "core/Macro.hpp"
#include "core/MacroRunner.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace cadence::macro {

enum class InputDevice : uint8_t { Keyboard, Mouse };

// Mouse buttons use the Windows mouse virtual-key codes; wheel turns use these pseudo codes (press only)
inline constexpr uint16_t kMouseLeft   = 0x01;
inline constexpr uint16_t kMouseRight  = 0x02;
inline constexpr uint16_t kMouseMiddle = 0x04;
inline constexpr uint16_t kMouseX1     = 0x05;
inline constexpr uint16_t kMouseX2     = 0x06;
inline constexpr uint16_t kWheelUp     = 0x0101;
inline constexpr uint16_t kWheelDown   = 0x0102;
inline constexpr uint16_t kWheelLeft   = 0x0103;
inline constexpr uint16_t kWheelRight  = 0x0104;

struct InputEvent {
    InputDevice device = InputDevice::Keyboard;
    uint16_t    code   = 0;   // virtual-key code, or one of the mouse codes above
    bool        down   = true;
};

struct ColorSampleQuery {
    int32_t x              = 0;
    int32_t y              = 0;
    bool    useCursor      = false;
    bool    windowRelative = false;
    double  xPct           = 0.5;
    double  yPct           = 0.5;
};

// External screen pixel reader for ColorTrigger (implemented via Win32 GDI BitBlt in production, fake in tests)
class ScreenSampler {
public:
    virtual ~ScreenSampler() = default;
    // Returns 0x00RRGGBB or nullopt if the pixel cannot be read
    [[nodiscard]] virtual std::optional<uint32_t> SampleRgb(const ColorSampleQuery& query) = 0;
};

[[nodiscard]] uint16_t MouseInputCode(MouseInput input) noexcept;

// Key, mouse, and color triggers can start macros; NoTrigger is manual-only
[[nodiscard]] bool HasUsableTrigger(const Macro& macro) noexcept;

// Channel-wise RGB distance comparison within tolerancePct (0..100%) and max-channel difference in %
[[nodiscard]] bool    ColorWithinTolerance(uint32_t actualRgb, uint32_t targetRgb, uint8_t tolerancePct) noexcept;
[[nodiscard]] uint8_t ColorDiffPercent(uint32_t actualRgb, uint32_t targetRgb) noexcept;

class MacroEngine {
public:
    using SinkFactory    = std::function<std::unique_ptr<InputSink>()>;
    using ClockFactory   = std::function<std::unique_ptr<MacroClock>()>;
    using Listener       = std::function<void()>;
    using SamplerFactory = std::function<std::unique_ptr<ScreenSampler>()>;

    MacroEngine(SinkFactory sinks, ClockFactory clocks, Listener onRunningChanged = nullptr,
                SamplerFactory samplers = nullptr);
    ~MacroEngine();
    MacroEngine(const MacroEngine&)            = delete;
    MacroEngine& operator=(const MacroEngine&) = delete;

    // Takes the current macros. Unchanged macros keep running; changed, switched off or removed ones stop.
    void SetMacros(const std::vector<Macro>& macros);

    // Off stops every macro and ignores triggers
    void SetEnabled(bool enabled);
    [[nodiscard]] bool Enabled() const noexcept { return m_enabled; }

    // While Cadence has focus: triggers start nothing (a Toggle macro can still be stopped with its key)
    void SetInputSuspended(bool suspended) noexcept { m_suspended.store(suspended, std::memory_order_release); }

    // A physical key or mouse transition, auto-repeat already removed
    void OnInput(const InputEvent& event);

    // Clears modifier keys the OS reports as no longer held (heals dropped KEY_UP across UAC / Lock-Screen)
    void SyncHeldModifiers(uint8_t actualHeldMods) noexcept;

    // Manual run, independent of triggers and of Enabled (loops 0 = until stopped)
    void Start(std::string_view id, uint64_t loops);
    void Stop(std::string_view id);
    void StopAll();

    [[nodiscard]] bool     IsRunning(std::string_view id) const noexcept;
    [[nodiscard]] size_t   RunningCount() const noexcept;
    [[nodiscard]] uint64_t FailedInputs(std::string_view id) const noexcept; // of the last finished run

private:
    struct Slot {
        Macro                       macro;
        std::string                 fingerprint;
        std::jthread                worker;
        std::atomic<bool>           running{false};
        std::atomic<uint64_t>       failedInputs{0};
        std::unique_ptr<InputSink>  sink;   // created by the worker on its first run, reused afterwards
        std::unique_ptr<MacroClock> clock;
        bool                                  releaseArmed    = false;
        bool                                  colorWasMatched = false;
        std::chrono::steady_clock::time_point nextColorSample{};
    };

    [[nodiscard]] Slot* Find(std::string_view id) const noexcept;
    void StartSlot(Slot& slot, uint64_t loops);
    void StopSlot(Slot& slot, bool wait);
    void HandlePress(Slot& slot, bool fromWheel);
    void HandleRelease(Slot& slot);
    [[nodiscard]] uint8_t HeldModifiers() const noexcept;
    void Notify() const;

    void RefreshColorWatcher();
    void StopColorWatcher();
    void ColorWatchLoop(std::stop_token stop);

    SinkFactory                        m_sinkFactory;
    ClockFactory                       m_clockFactory;
    Listener                           m_listener;
    SamplerFactory                     m_samplerFactory;
    std::vector<std::unique_ptr<Slot>> m_slots;
    std::array<bool, 256>              m_keysDown{};
    bool                               m_enabled = false;
    std::atomic<bool>                  m_suspended{false};
    std::mutex                         m_slotMtx;
    std::jthread                       m_colorThread;
    uint64_t                           m_seed = 0x5DEECE66Dull;
};

} // namespace cadence::macro
