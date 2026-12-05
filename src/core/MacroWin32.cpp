#include "core/MacroWin32.hpp"
#include "core/MouseInputEngine.hpp"

#include <algorithm>
#include <cmath>

namespace cadence::macro {

namespace {

INPUT MakeMouseInput(DWORD flags, DWORD data = 0) noexcept {
    INPUT in{};
    in.type           = INPUT_MOUSE;
    in.mi.dwFlags     = flags;
    in.mi.mouseData   = data;
    in.mi.dwExtraInfo = kCadenceInjectedTag;
    return in;
}

struct ButtonFlags {
    DWORD down;
    DWORD up;
    DWORD data;
};

ButtonFlags FlagsFor(MouseButtonId button) noexcept {
    switch (button) {
        case MouseButtonId::Right:  return {MOUSEEVENTF_RIGHTDOWN,  MOUSEEVENTF_RIGHTUP,  0};
        case MouseButtonId::Middle: return {MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0};
        case MouseButtonId::X1:     return {MOUSEEVENTF_XDOWN,      MOUSEEVENTF_XUP,      XBUTTON1};
        case MouseButtonId::X2:     return {MOUSEEVENTF_XDOWN,      MOUSEEVENTF_XUP,      XBUTTON2};
        default:                    return {MOUSEEVENTF_LEFTDOWN,   MOUSEEVENTF_LEFTUP,   0};
    }
}

int64_t QpcToMicros(int64_t qpc, int64_t freq) noexcept {
    // Split so the multiplication cannot overflow, however long the PC has been running
    return (qpc / freq) * 1'000'000 + ((qpc % freq) * 1'000'000) / freq;
}

int64_t MicrosToQpc(int64_t micros, int64_t freq) noexcept {
    return (micros / 1'000'000) * freq + ((micros % 1'000'000) * freq) / 1'000'000;
}

} // namespace

// ---------------------------------------------------------------------------
// Win32InputSink
// ---------------------------------------------------------------------------
Win32InputSink::~Win32InputSink() {
    ReleaseAll();
}

bool Win32InputSink::MoveAbsolute(int32_t x, int32_t y) {
    INPUT in = MakeMouseInput(0);
    MouseInputEngine::ApplyAbsoluteVirtualCoords(in.mi, x, y);
    return SendInput(1, &in, sizeof(INPUT)) == 1;
}

bool Win32InputSink::MoveRelative(int32_t dx, int32_t dy) {
    INPUT in = MakeMouseInput(MOUSEEVENTF_MOVE);
    in.mi.dx = dx;
    in.mi.dy = dy;
    return SendInput(1, &in, sizeof(INPUT)) == 1;
}

bool Win32InputSink::Button(MouseButtonId button, bool down) {
    const ButtonFlags f = FlagsFor(button);
    INPUT in = MakeMouseInput(down ? f.down : f.up, f.data);
    const auto bit = static_cast<uint8_t>(1u << static_cast<unsigned>(button));
    const bool sent = SendInput(1, &in, sizeof(INPUT)) == 1;
    if (down && sent) {
        m_heldButtons.fetch_or(bit, std::memory_order_acq_rel);
    } else if (!down) {
        m_heldButtons.fetch_and(static_cast<uint8_t>(~bit), std::memory_order_acq_rel);
    }
    return sent;
}

bool Win32InputSink::Wheel(int32_t delta, bool horizontal) {
    // mouseData carries the signed delta in its low 32 bits
    INPUT in = MakeMouseInput(horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL, static_cast<DWORD>(delta));
    return SendInput(1, &in, sizeof(INPUT)) == 1;
}

bool Win32InputSink::Key(uint16_t vk, bool down, bool scanCode) {
    const KeyDispatchMethod method = scanCode ? KeyDispatchMethod::ScanCode : KeyDispatchMethod::VirtualKey;
    return down ? m_keys.SendKeyDown(vk, method) : m_keys.SendKeyUp(vk, method);
}

bool Win32InputSink::Char(char32_t ch) {
    // KEYEVENTF_UNICODE types the character itself, whatever the keyboard layout; beyond U+FFFF as a surrogate pair
    WORD units[2]{};
    UINT count = 0;
    if (ch >= 0x10000 && ch <= 0x10FFFF) {
        const char32_t v = ch - 0x10000;
        units[0] = static_cast<WORD>(0xD800 + (v >> 10));
        units[1] = static_cast<WORD>(0xDC00 + (v & 0x3FF));
        count    = 2;
    } else if (ch < 0xD800 || (ch > 0xDFFF && ch < 0x10000)) {
        units[0] = static_cast<WORD>(ch);
        count    = 1;
    } else {
        return false;
    }

    INPUT inputs[4]{};
    for (UINT i = 0; i < count; ++i) {
        for (UINT half = 0; half < 2; ++half) {
            INPUT& in = inputs[half * count + i];
            in.type           = INPUT_KEYBOARD;
            in.ki.wScan       = units[i];
            in.ki.dwFlags     = KEYEVENTF_UNICODE | (half == 1 ? KEYEVENTF_KEYUP : 0);
            in.ki.dwExtraInfo = kCadenceInjectedTag;
        }
    }
    const UINT total = count * 2;
    return SendInput(total, inputs, sizeof(INPUT)) == total;
}

std::optional<ScreenPoint> Win32InputSink::CursorPos() {
    POINT p{};
    if (!GetCursorPos(&p)) return std::nullopt;
    return ScreenPoint{p.x, p.y};
}

std::optional<WindowRect> Win32InputSink::ForegroundClientRect() {
    HWND fg = GetForegroundWindow();
    if (!fg) return std::nullopt;
    RECT cr{};
    POINT origin{0, 0};
    if (!GetClientRect(fg, &cr) || !ClientToScreen(fg, &origin)) return std::nullopt;
    const int32_t cw = cr.right - cr.left;
    const int32_t ch = cr.bottom - cr.top;
    if (cw <= 0 || ch <= 0) return std::nullopt;
    return WindowRect{origin.x, origin.y, cw, ch};
}

void Win32InputSink::ReleaseAll() {
    m_keys.ReleaseAll();
    const uint8_t held = m_heldButtons.exchange(0, std::memory_order_acq_rel);
    for (unsigned b = 0; b < 5; ++b) {
        if ((held & (1u << b)) == 0) continue;
        const ButtonFlags f = FlagsFor(static_cast<MouseButtonId>(b));
        INPUT in = MakeMouseInput(f.up, f.data);
        SendInput(1, &in, sizeof(INPUT));
    }
}

// ---------------------------------------------------------------------------
// Win32MacroClock
// ---------------------------------------------------------------------------
Win32MacroClock::Win32MacroClock() {
    m_cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

Win32MacroClock::~Win32MacroClock() {
    if (m_cancel) CloseHandle(m_cancel);
}

int64_t Win32MacroClock::NowMicros() {
    return QpcToMicros(m_timing.NowQpc(), m_timing.QpcFrequency());
}

bool Win32MacroClock::SleepUntil(int64_t deadlineMicros, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (deadlineMicros <= NowMicros()) return true;

    m_abort.store(false, std::memory_order_release);
    if (m_cancel) ResetEvent(m_cancel);
    // Registered after the reset: a stop that came in between runs the callback right here
    const std::stop_callback onStop(stop, [this] {
        m_abort.store(true, std::memory_order_release);
        if (m_cancel) SetEvent(m_cancel);
    });
    const int64_t target = MicrosToQpc(deadlineMicros, m_timing.QpcFrequency());
    return m_timing.WaitUntil(target, m_cancel, m_abort, true);
}

// ---------------------------------------------------------------------------
// Win32ScreenSampler (1x1 DIB BitBlt — zero process touch, zero extra DLLs)
// ---------------------------------------------------------------------------
Win32ScreenSampler::~Win32ScreenSampler() {
    if (m_memDc && m_oldBmp) SelectObject(m_memDc, m_oldBmp);
    if (m_dib)   DeleteObject(m_dib);
    if (m_memDc) DeleteDC(m_memDc);
}

bool Win32ScreenSampler::EnsureSurface() noexcept {
    if (m_memDc && m_dib && m_bits) return true;
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    m_memDc = CreateCompatibleDC(screenDc);
    if (!m_memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 1;
    bi.bmiHeader.biHeight      = -1;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* rawBits = nullptr;
    m_dib = CreateDIBSection(screenDc, &bi, DIB_RGB_COLORS, &rawBits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!m_dib || !rawBits) {
        if (m_dib) { DeleteObject(m_dib); m_dib = nullptr; }
        DeleteDC(m_memDc);
        m_memDc = nullptr;
        return false;
    }
    m_oldBmp = SelectObject(m_memDc, m_dib);
    m_bits   = static_cast<uint32_t*>(rawBits);
    return true;
}

std::optional<uint32_t> Win32ScreenSampler::SampleRgb(const ColorSampleQuery& query) {
    int32_t sx = query.x;
    int32_t sy = query.y;
    if (query.useCursor) {
        POINT pt{};
        if (!GetCursorPos(&pt)) return std::nullopt;
        sx = pt.x;
        sy = pt.y;
    } else if (query.windowRelative) {
        HWND fg = GetForegroundWindow();
        if (!fg) return std::nullopt;
        RECT cr{};
        POINT origin{0, 0};
        if (!GetClientRect(fg, &cr) || !ClientToScreen(fg, &origin)) return std::nullopt;
        const int32_t cw = cr.right - cr.left;
        const int32_t ch = cr.bottom - cr.top;
        if (cw <= 0 || ch <= 0) return std::nullopt;
        const double xp = std::isfinite(query.xPct) ? std::clamp(query.xPct, 0.0, 1.0) : 0.5;
        const double yp = std::isfinite(query.yPct) ? std::clamp(query.yPct, 0.0, 1.0) : 0.5;
        sx = origin.x + static_cast<int32_t>(std::lround(xp * static_cast<double>(cw)));
        sy = origin.y + static_cast<int32_t>(std::lround(yp * static_cast<double>(ch)));
    }

    if (!EnsureSurface()) return std::nullopt;
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return std::nullopt;
    const BOOL ok = BitBlt(m_memDc, 0, 0, 1, 1, screenDc, sx, sy, SRCCOPY);
    ReleaseDC(nullptr, screenDc);
    if (!ok) return std::nullopt;
    // 32-bit BI_RGB pixel layout in memory is 0x00RRGGBB on little-endian x64
    return (*m_bits) & 0x00FFFFFFu;
}

std::optional<uint32_t> Win32ScreenSampler::SampleScreenPixel(int32_t screenX, int32_t screenY) noexcept {
    Win32ScreenSampler sampler;
    ColorSampleQuery q{};
    q.x = screenX;
    q.y = screenY;
    return sampler.SampleRgb(q);
}

} // namespace cadence::macro
