#pragma once

// Windows implementations of the macro runner's input sink and clock

#include "core/KeyboardInputEngine.hpp"
#include "core/MacroEngine.hpp"
#include "core/MacroRunner.hpp"
#include "core/TimingEngine.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace cadence::macro {

// Sends input with SendInput, tagged as Cadence's own so the hotkey listener ignores it.
// One sink per running macro: it releases exactly what that macro holds.
class Win32InputSink final : public InputSink {
public:
    Win32InputSink() = default;
    ~Win32InputSink() override;
    Win32InputSink(const Win32InputSink&)            = delete;
    Win32InputSink& operator=(const Win32InputSink&) = delete;

    bool MoveAbsolute(int32_t x, int32_t y) override;
    bool MoveRelative(int32_t dx, int32_t dy) override;
    bool Button(MouseButtonId button, bool down) override;
    bool Wheel(int32_t delta, bool horizontal) override;
    bool Key(uint16_t vk, bool down, bool scanCode) override;
    bool Char(char32_t ch) override;
    [[nodiscard]] std::optional<ScreenPoint> CursorPos() override;
    [[nodiscard]] std::optional<WindowRect>  ForegroundClientRect() override;
    void ReleaseAll() override;

private:
    KeyboardInputEngine  m_keys;
    std::atomic<uint8_t> m_heldButtons{0}; // bit per MouseButtonId
};

// QueryPerformanceCounter time; waits use the waitable high-resolution timer and end at once on stop.
// Not shared between threads: every running macro has its own clock.
class Win32MacroClock final : public MacroClock {
public:
    Win32MacroClock();
    ~Win32MacroClock() override;
    Win32MacroClock(const Win32MacroClock&)            = delete;
    Win32MacroClock& operator=(const Win32MacroClock&) = delete;

    [[nodiscard]] int64_t NowMicros() override;
    bool SleepUntil(int64_t deadlineMicros, std::stop_token stop) override;

private:
    TimingEngine      m_timing;
    HANDLE            m_cancel = nullptr;
    std::atomic<bool> m_abort{false};
};

// Lightweight 1x1 GDI BitBlt pixel sampler (uses only standard gdi32/user32 calls already imported by Cadence)
class Win32ScreenSampler final : public ScreenSampler {
public:
    Win32ScreenSampler() = default;
    ~Win32ScreenSampler() override;
    Win32ScreenSampler(const Win32ScreenSampler&)            = delete;
    Win32ScreenSampler& operator=(const Win32ScreenSampler&) = delete;

    [[nodiscard]] std::optional<uint32_t> SampleRgb(const ColorSampleQuery& query) override;

    // One-shot pixel sampler for the Macro Editor color picker
    [[nodiscard]] static std::optional<uint32_t> SampleScreenPixel(int32_t screenX, int32_t screenY) noexcept;

private:
    bool EnsureSurface() noexcept;

    HDC       m_memDc  = nullptr;
    HBITMAP   m_dib    = nullptr;
    HGDIOBJ   m_oldBmp = nullptr;
    uint32_t* m_bits   = nullptr;
};

} // namespace cadence::macro
