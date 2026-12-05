#include "core/MacroRunner.hpp"

#include <algorithm>
#include <cmath>

namespace cadence::macro {

namespace {

// Being further behind the wait schedule than this (a stalled thread, a slow target) restarts the schedule
// from now instead of racing through the following waits to catch up
constexpr int64_t kMaxLagMicros = 20'000;

// An endless loop without any wait still sleeps this long per pass, so it never spins a core or floods input
constexpr double kIdleYieldMs = 1.0;

// A glide sends one move per step of about this length
constexpr double kGlideStepMs = 8.0;

constexpr uint16_t kVkReturn  = 0x0D;
constexpr uint16_t kVkTab     = 0x09;
constexpr uint16_t kVkShift   = 0x10;
constexpr uint16_t kVkControl = 0x11;
constexpr uint16_t kVkMenu    = 0x12;
constexpr uint16_t kVkLWin    = 0x5B;

struct ModKey {
    uint8_t  bit;
    uint16_t vk;
};
constexpr ModKey kModKeys[] = {{kModCtrl, kVkControl}, {kModShift, kVkShift}, {kModAlt, kVkMenu}, {kModWin, kVkLWin}};

uint64_t SplitMix64(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Decodes UTF-8 (already validated by SanitizeText; anything odd becomes U+FFFD)
char32_t NextCodePoint(const std::string& s, size_t& i) noexcept {
    const auto b0 = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    char32_t cp = b0;
    if (b0 >= 0xF0)      { len = 4; cp = b0 & 0x07u; }
    else if (b0 >= 0xE0) { len = 3; cp = b0 & 0x0Fu; }
    else if (b0 >= 0xC0) { len = 2; cp = b0 & 0x1Fu; }
    else if (b0 >= 0x80) { ++i; return 0xFFFD; }
    if (i + len > s.size()) {
        i = s.size();
        return 0xFFFD;
    }
    for (size_t k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
    i += len;
    return cp;
}

double SmoothStep(double t) noexcept {
    return t * t * (3.0 - 2.0 * t);
}

} // namespace

MacroRunner::MacroRunner(InputSink& sink, MacroClock& clock, uint64_t seed) noexcept
    : m_sink(sink), m_clock(clock), m_rng(seed) {}

RunResult MacroRunner::Run(const Macro& macro, uint64_t loops, std::stop_token stop) {
    m_stop   = std::move(stop);
    m_result = {};
    m_speed  = std::isfinite(macro.options.speed) ? std::clamp(macro.options.speed, kMinSpeed, kMaxSpeed) : 1.0;

    const uint32_t ips = std::min(macro.options.inputsPerSecond, kMaxInputsPerSecond);
    m_minGap      = ips > 0 ? 1'000'000 / static_cast<int64_t>(ips) : 0;
    m_deadline    = m_clock.NowMicros();
    m_lastLimited = m_deadline - m_minGap;

    uint64_t limit = loops;
    if (macro.options.maxRuns > 0 && (limit == 0 || limit > macro.options.maxRuns)) limit = macro.options.maxRuns;

    bool ok = !m_stop.stop_requested();
    while (ok && (limit == 0 || m_result.loops < limit)) {
        const int64_t before = m_deadline;
        ok = RunList(macro.actions, 0);
        if (!ok) break;
        ++m_result.loops;
        if (limit == 0 || m_result.loops < limit) ok = YieldIfIdle(before);
    }

    m_sink.ReleaseAll();
    m_result.end = ok ? RunEnd::Completed : RunEnd::Stopped;
    return m_result;
}

bool MacroRunner::RunList(const std::vector<Action>& actions, int depth) {
    for (const auto& action : actions) {
        if (m_stop.stop_requested()) return false;
        ++m_result.actions;
        if (!RunAction(action, depth)) return false;
    }
    return !m_stop.stop_requested();
}

bool MacroRunner::RunAction(const Action& action, int depth) {
    if (const auto* move = std::get_if<MouseMoveAction>(&action.data)) return RunMove(*move);
    if (const auto* button = std::get_if<MouseButtonAction>(&action.data)) return RunButton(*button);
    if (const auto* wheel = std::get_if<MouseWheelAction>(&action.data)) {
        return Throttle() && Send(m_sink.Wheel(wheel->delta, wheel->horizontal));
    }
    if (const auto* key = std::get_if<KeyAction>(&action.data)) return RunKey(*key);
    if (const auto* text = std::get_if<TextAction>(&action.data)) return RunText(*text);
    if (const auto* wait = std::get_if<WaitAction>(&action.data)) {
        return WaitMs(static_cast<double>(RandomBetween(wait->minMs, wait->maxMs)));
    }
    if (const auto* group = std::get_if<GroupAction>(&action.data)) return RunGroup(*group, depth);
    return true; // comments do nothing
}

bool MacroRunner::RunGroup(const GroupAction& group, int depth) {
    if (depth >= kMaxGroupDepth) return true; // never reached for validated macros
    for (uint64_t pass = 0; group.repeat == 0 || pass < group.repeat; ++pass) {
        const int64_t before = m_deadline;
        if (!RunList(group.actions, depth + 1)) return false;
        if (group.repeat == 0 && !YieldIfIdle(before)) return false;
    }
    return true;
}

ScreenPoint MacroRunner::ResolveAbsolute(int32_t fallbackX, int32_t fallbackY, bool windowRelative, double xPct, double yPct) {
    if (windowRelative) {
        if (const auto rect = m_sink.ForegroundClientRect(); rect && rect->width > 0 && rect->height > 0) {
            const double xp = std::isfinite(xPct) ? std::clamp(xPct, 0.0, 1.0) : 0.5;
            const double yp = std::isfinite(yPct) ? std::clamp(yPct, 0.0, 1.0) : 0.5;
            return ScreenPoint{
                rect->left + static_cast<int32_t>(std::lround(xp * static_cast<double>(rect->width))),
                rect->top  + static_cast<int32_t>(std::lround(yp * static_cast<double>(rect->height)))
            };
        }
    }
    return ScreenPoint{fallbackX, fallbackY};
}

bool MacroRunner::RunMove(const MouseMoveAction& a) {
    if (a.mode == MoveMode::Relative) {
        if (a.durationMs == 0) {
            return Send(m_sink.MoveRelative(a.x, a.y));
        }
        const double duration = static_cast<double>(a.durationMs);
        const int    steps    = std::clamp(static_cast<int>(std::lround(duration / kGlideStepMs)), 1, 1000);
        const double slice    = duration / steps;
        int32_t doneX = 0;
        int32_t doneY = 0;
        for (int i = 1; i <= steps; ++i) {
            if (!WaitMs(slice)) return false;
            const double e = SmoothStep(static_cast<double>(i) / steps);
            const auto x = static_cast<int32_t>(std::lround(a.x * e));
            const auto y = static_cast<int32_t>(std::lround(a.y * e));
            if (x != doneX || y != doneY) {
                if (!Send(m_sink.MoveRelative(x - doneX, y - doneY))) return false;
                doneX = x;
                doneY = y;
            }
        }
        return true;
    }

    const ScreenPoint dst = ResolveAbsolute(a.x, a.y, a.windowRelative, a.xPct, a.yPct);
    if (a.durationMs == 0) {
        return Send(m_sink.MoveAbsolute(dst.x, dst.y));
    }
    const double duration = static_cast<double>(a.durationMs);
    const int    steps    = std::clamp(static_cast<int>(std::lround(duration / kGlideStepMs)), 1, 1000);
    const double slice    = duration / steps;

    const auto start = m_sink.CursorPos();
    if (!start) return Send(m_sink.MoveAbsolute(dst.x, dst.y));
    for (int i = 1; i <= steps; ++i) {
        if (!WaitMs(slice)) return false;
        const double e = SmoothStep(static_cast<double>(i) / steps);
        const auto x = static_cast<int32_t>(std::lround(start->x + (dst.x - start->x) * e));
        const auto y = static_cast<int32_t>(std::lround(start->y + (dst.y - start->y) * e));
        if (!Send(m_sink.MoveAbsolute(x, y))) return false;
    }
    return true;
}

bool MacroRunner::RunButton(const MouseButtonAction& a) {
    if (a.move == MoveMode::Absolute) {
        const ScreenPoint dst = ResolveAbsolute(a.x, a.y, a.windowRelative, a.xPct, a.yPct);
        if (!Send(m_sink.MoveAbsolute(dst.x, dst.y))) return false;
    } else if (a.move == MoveMode::Relative) {
        if (!Send(m_sink.MoveRelative(a.x, a.y))) return false;
    }
    if (a.mode != PressMode::Up) {
        if (!Throttle() || !Send(m_sink.Button(a.button, true))) return false;
    }
    if (a.mode == PressMode::Press && a.holdMs > 0 && !WaitMs(a.holdMs)) return false;
    if (a.mode != PressMode::Down) {
        if (!Throttle() || !Send(m_sink.Button(a.button, false))) return false;
    }
    return true;
}

bool MacroRunner::RunKey(const KeyAction& a) {
    const bool down = (a.mode != PressMode::Up);
    const bool up   = (a.mode != PressMode::Down);
    if (down) {
        for (const auto& mod : kModKeys) {
            if ((a.modifiers & mod.bit) && (!Throttle() || !Send(m_sink.Key(mod.vk, true, a.scanCode)))) return false;
        }
        if (!Throttle() || !Send(m_sink.Key(a.vk, true, a.scanCode))) return false;
    }
    if (a.mode == PressMode::Press && a.holdMs > 0 && !WaitMs(a.holdMs)) return false;
    if (up) {
        if (!Throttle() || !Send(m_sink.Key(a.vk, false, a.scanCode))) return false;
        for (auto it = std::rbegin(kModKeys); it != std::rend(kModKeys); ++it) {
            if ((a.modifiers & it->bit) && (!Throttle() || !Send(m_sink.Key(it->vk, false, a.scanCode)))) return false;
        }
    }
    return true;
}

bool MacroRunner::RunText(const TextAction& a) {
    size_t i = 0;
    while (i < a.text.size()) {
        if (m_stop.stop_requested()) return false;
        const char32_t cp = NextCodePoint(a.text, i);
        if (!Throttle()) return false;
        if (cp == U'\n' || cp == U'\t') {
            // A typed line break or tab is the real key, so it also works in games and terminals
            const uint16_t vk = (cp == U'\n') ? kVkReturn : kVkTab;
            if (!Send(m_sink.Key(vk, true, false)) || !Send(m_sink.Key(vk, false, false))) return false;
        } else if (!Send(m_sink.Char(cp))) {
            return false;
        }
    }
    return true;
}

bool MacroRunner::WaitMs(double ms) {
    const auto micros = static_cast<int64_t>(std::llround(ms * 1000.0 / m_speed));
    const int64_t now = m_clock.NowMicros();
    if (m_deadline < now - kMaxLagMicros) m_deadline = now;
    m_deadline += micros;
    if (m_deadline <= now) return !m_stop.stop_requested();
    return m_clock.SleepUntil(m_deadline, m_stop);
}

bool MacroRunner::YieldIfIdle(int64_t deadlineBefore) {
    // A pass that scheduled no time at all would loop flat out: give the system a breather
    if (m_deadline != deadlineBefore) return !m_stop.stop_requested();
    return WaitMs(kIdleYieldMs * m_speed);
}

bool MacroRunner::Throttle() {
    if (m_minGap <= 0) return !m_stop.stop_requested();
    const int64_t earliest = m_lastLimited + m_minGap;
    const int64_t now      = m_clock.NowMicros();
    if (now < earliest) {
        if (!m_clock.SleepUntil(earliest, m_stop)) return false;
        m_lastLimited = earliest;
        // Time spent waiting for the limit counts as time already waited
        m_deadline = std::max(m_deadline, earliest);
    } else {
        m_lastLimited = now;
    }
    return !m_stop.stop_requested();
}

bool MacroRunner::Send(bool ok) {
    ++m_result.inputs;
    if (!ok) ++m_result.failedInputs;
    return true; // a refused input is counted, the macro carries on
}

uint32_t MacroRunner::RandomBetween(uint32_t lo, uint32_t hi) noexcept {
    if (hi <= lo) return lo;
    const uint64_t range = static_cast<uint64_t>(hi - lo) + 1;
    const uint64_t r     = SplitMix64(m_rng) >> 32;            // 32 random bits
    return lo + static_cast<uint32_t>((r * range) >> 32);      // same result on every compiler
}

} // namespace cadence::macro
