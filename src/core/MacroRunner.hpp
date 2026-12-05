#pragma once

// Plays a macro's actions. Portable C++ (no Windows headers): input goes to an InputSink and time comes
// from a MacroClock, so tests drive the runner with a recording sink and a virtual clock.

#include "core/Macro.hpp"

#include <cstdint>
#include <optional>
#include <stop_token>

namespace cadence::macro {

struct ScreenPoint {
    int32_t x = 0;
    int32_t y = 0;
};

struct WindowRect {
    int32_t left   = 0;
    int32_t top    = 0;
    int32_t width  = 0;
    int32_t height = 0;
};

// Receives a running macro's input. Implementations remember what they hold down, so ReleaseAll() can let go.
class InputSink {
public:
    virtual ~InputSink() = default;
    virtual bool MoveAbsolute(int32_t x, int32_t y)                 = 0; // virtual-desktop pixels
    virtual bool MoveRelative(int32_t dx, int32_t dy)               = 0;
    virtual bool Button(MouseButtonId button, bool down)            = 0;
    virtual bool Wheel(int32_t delta, bool horizontal)              = 0;
    virtual bool Key(uint16_t vk, bool down, bool scanCode)         = 0;
    virtual bool Char(char32_t ch)                                  = 0; // one Unicode character, down and up
    [[nodiscard]] virtual std::optional<ScreenPoint> CursorPos()    = 0;
    [[nodiscard]] virtual std::optional<WindowRect>  ForegroundClientRect() { return std::nullopt; }
    virtual void ReleaseAll()                                       = 0;
};

// Monotonic time and sleeping that ends early when the macro is stopped
class MacroClock {
public:
    virtual ~MacroClock() = default;
    [[nodiscard]] virtual int64_t NowMicros() = 0;
    // Returns false as soon as stop is requested (also when it already was)
    virtual bool SleepUntil(int64_t deadlineMicros, std::stop_token stop) = 0;
};

enum class RunEnd : uint8_t { Completed, Stopped };

struct RunResult {
    RunEnd   end          = RunEnd::Completed;
    uint64_t loops        = 0; // finished passes through the action list
    uint64_t actions      = 0; // executed actions, including those inside groups
    uint64_t inputs       = 0; // input events handed to the sink
    uint64_t failedInputs = 0; // refused by the system, e.g. when the target window runs as administrator
};

class MacroRunner {
public:
    // A fixed seed makes random waits repeatable (tests); the engine seeds each run differently
    MacroRunner(InputSink& sink, MacroClock& clock, uint64_t seed = 0x9E3779B97F4A7C15ull) noexcept;

    // Plays the action list `loops` times (0 = until stopped; options.maxRuns caps it).
    // Waits follow a fixed schedule, so time spent sending input never adds up over long loops.
    // Before returning it always releases every key and button it still holds.
    RunResult Run(const Macro& macro, uint64_t loops, std::stop_token stop);

private:
    bool RunList(const std::vector<Action>& actions, int depth);
    bool RunAction(const Action& action, int depth);
    bool RunGroup(const GroupAction& group, int depth);
    bool RunMove(const MouseMoveAction& a);
    bool RunButton(const MouseButtonAction& a);
    bool RunKey(const KeyAction& a);
    bool RunText(const TextAction& a);
    [[nodiscard]] ScreenPoint ResolveAbsolute(int32_t fallbackX, int32_t fallbackY, bool windowRelative, double xPct, double yPct);

    bool WaitMs(double ms);          // scaled by the macro's speed
    bool YieldIfIdle(int64_t deadlineBefore);
    bool Throttle();                 // inputs-per-second limit
    bool Send(bool ok);              // counts an input
    uint32_t RandomBetween(uint32_t lo, uint32_t hi) noexcept;

    InputSink&      m_sink;
    MacroClock&     m_clock;
    uint64_t        m_rng;
    std::stop_token m_stop;
    RunResult       m_result{};
    double          m_speed       = 1.0;
    int64_t         m_deadline    = 0;  // when the current wait schedule says we are
    int64_t         m_minGap      = 0;  // micros between limited inputs
    int64_t         m_lastLimited = 0;
};

} // namespace cadence::macro
