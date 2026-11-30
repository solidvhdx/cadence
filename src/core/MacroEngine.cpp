#include "core/MacroEngine.hpp"
#include "core/MacroFormat.hpp"

#include <algorithm>
#include <bit>
#include <optional>

namespace cadence::macro {

namespace {

constexpr uint16_t kVkShift  = 0x10;
constexpr uint16_t kVkCtrl   = 0x11;
constexpr uint16_t kVkAlt    = 0x12;
constexpr uint16_t kVkLWin   = 0x5B;
constexpr uint16_t kVkRWin   = 0x5C;
constexpr uint16_t kVkLShift = 0xA0;
constexpr uint16_t kVkRShift = 0xA1;
constexpr uint16_t kVkLCtrl  = 0xA2;
constexpr uint16_t kVkRCtrl  = 0xA3;
constexpr uint16_t kVkLAlt   = 0xA4;
constexpr uint16_t kVkRAlt   = 0xA5;

std::string Fingerprint(const Macro& macro) {
    MacroProject single;
    single.macros.push_back(macro);
    return SerializeProject(single);
}

bool IsWheelCode(uint16_t code) noexcept {
    return code >= kWheelUp && code <= kWheelRight;
}

struct TriggerMatch {
    InputDevice device = InputDevice::Keyboard;
    uint16_t    code   = 0;
    uint8_t     mods   = 0;
    TriggerMode mode   = TriggerMode::Toggle;
};

std::optional<TriggerMatch> TriggerOf(const Macro& m) noexcept {
    if (const auto* k = std::get_if<KeyTrigger>(&m.trigger)) {
        if (k->vk == 0 || k->vk > 254) return std::nullopt;
        return TriggerMatch{InputDevice::Keyboard, k->vk, k->modifiers, k->mode};
    }
    if (const auto* t = std::get_if<MouseTrigger>(&m.trigger)) {
        return TriggerMatch{InputDevice::Mouse, MouseInputCode(t->input), t->modifiers, t->mode};
    }
    return std::nullopt;
}

uint64_t NextSeed(uint64_t& state) noexcept {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

} // namespace

uint16_t MouseInputCode(MouseInput input) noexcept {
    switch (input) {
        case MouseInput::Left:       return kMouseLeft;
        case MouseInput::Right:      return kMouseRight;
        case MouseInput::Middle:     return kMouseMiddle;
        case MouseInput::X1:         return kMouseX1;
        case MouseInput::X2:         return kMouseX2;
        case MouseInput::WheelUp:    return kWheelUp;
        case MouseInput::WheelDown:  return kWheelDown;
        case MouseInput::WheelLeft:  return kWheelLeft;
        case MouseInput::WheelRight: return kWheelRight;
    }
    return kMouseX1;
}

bool HasUsableTrigger(const Macro& macro) noexcept {
    return TriggerOf(macro).has_value();
}

MacroEngine::MacroEngine(SinkFactory sinks, ClockFactory clocks, Listener onRunningChanged)
    : m_sinkFactory(std::move(sinks)), m_clockFactory(std::move(clocks)), m_listener(std::move(onRunningChanged)) {}

MacroEngine::~MacroEngine() {
    for (auto& slot : m_slots) {
        if (slot->worker.joinable()) slot->worker.request_stop();
    }
    for (auto& slot : m_slots) {
        if (slot->worker.joinable()) slot->worker.join();
    }
}

MacroEngine::Slot* MacroEngine::Find(std::string_view id) const noexcept {
    for (const auto& slot : m_slots) {
        if (slot->macro.id == id) return slot.get();
    }
    return nullptr;
}

void MacroEngine::Notify() const {
    if (m_listener) m_listener();
}

void MacroEngine::SetMacros(const std::vector<Macro>& macros) {
    std::vector<std::unique_ptr<Slot>> next;
    next.reserve(macros.size());
    for (const Macro& m : macros) {
        std::string fp = Fingerprint(m);
        auto it = std::find_if(m_slots.begin(), m_slots.end(), [&](const std::unique_ptr<Slot>& s) {
            return s && s->macro.id == m.id && s->fingerprint == fp;
        });
        if (it != m_slots.end()) {
            next.push_back(std::move(*it)); // unchanged: keeps running, the worker's slot address stays valid
            continue;
        }
        auto slot         = std::make_unique<Slot>();
        slot->macro       = m;
        slot->fingerprint = std::move(fp);
        next.push_back(std::move(slot));
    }
    bool stoppedAny = false;
    for (auto& old : m_slots) {
        if (!old) continue;
        stoppedAny = stoppedAny || old->running.load(std::memory_order_acquire);
        StopSlot(*old, true); // joined before the slot it works on is destroyed
    }
    m_slots = std::move(next);
    if (stoppedAny) Notify();
}

void MacroEngine::SetEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    if (!enabled) {
        StopAll();
        for (auto& slot : m_slots) slot->releaseArmed = false;
    }
    Notify();
}

uint8_t MacroEngine::HeldModifiers() const noexcept {
    unsigned mods = 0;
    if (m_keysDown[kVkCtrl] || m_keysDown[kVkLCtrl] || m_keysDown[kVkRCtrl])     mods |= kModCtrl;
    if (m_keysDown[kVkShift] || m_keysDown[kVkLShift] || m_keysDown[kVkRShift]) mods |= kModShift;
    if (m_keysDown[kVkAlt] || m_keysDown[kVkLAlt] || m_keysDown[kVkRAlt])       mods |= kModAlt;
    if (m_keysDown[kVkLWin] || m_keysDown[kVkRWin])                             mods |= kModWin;
    return static_cast<uint8_t>(mods);
}

void MacroEngine::SyncHeldModifiers(uint8_t actualHeldMods) noexcept {
    if ((actualHeldMods & kModCtrl) == 0)  m_keysDown[kVkCtrl]  = m_keysDown[kVkLCtrl]  = m_keysDown[kVkRCtrl]  = false;
    if ((actualHeldMods & kModShift) == 0) m_keysDown[kVkShift] = m_keysDown[kVkLShift] = m_keysDown[kVkRShift] = false;
    if ((actualHeldMods & kModAlt) == 0)   m_keysDown[kVkAlt]   = m_keysDown[kVkLAlt]   = m_keysDown[kVkRAlt]   = false;
    if ((actualHeldMods & kModWin) == 0)   m_keysDown[kVkLWin]  = m_keysDown[kVkRWin]   = false;
}

void MacroEngine::OnInput(const InputEvent& event) {
    if (event.device == InputDevice::Keyboard && event.code < m_keysDown.size()) {
        m_keysDown[event.code] = event.down;
    }
    if (!m_enabled) return;

    if (!event.down) {
        for (auto& slot : m_slots) {
            if (!slot->macro.enabled) continue;
            const auto t = TriggerOf(slot->macro);
            if (t && t->device == event.device && t->code == event.code) HandleRelease(*slot);
        }
        return;
    }

    // Among the macros on this key, the ones requiring the most of the held modifiers win:
    // with Ctrl held, Ctrl+H fires instead of plain H; without it, plain H fires even while Shift is held.
    const uint8_t held = HeldModifiers();
    int best = -1;
    for (const auto& slot : m_slots) {
        if (!slot->macro.enabled) continue;
        const auto t = TriggerOf(slot->macro);
        if (!t || t->device != event.device || t->code != event.code) continue;
        if ((t->mods & held) != t->mods) continue;
        best = std::max(best, std::popcount(static_cast<unsigned>(t->mods)));
    }
    if (best < 0) return;
    for (auto& slot : m_slots) {
        if (!slot->macro.enabled) continue;
        const auto t = TriggerOf(slot->macro);
        if (!t || t->device != event.device || t->code != event.code) continue;
        if ((t->mods & held) != t->mods || std::popcount(static_cast<unsigned>(t->mods)) != best) continue;
        HandlePress(*slot, IsWheelCode(event.code));
    }
}

void MacroEngine::HandlePress(Slot& slot, bool fromWheel) {
    const auto t = TriggerOf(slot.macro);
    if (!t) return;
    TriggerMode mode = t->mode;
    // A wheel notch has no "held" state: Hold and On release behave like On press
    if (fromWheel && (mode == TriggerMode::Hold || mode == TriggerMode::OnRelease)) mode = TriggerMode::OnPress;

    const bool running = slot.running.load(std::memory_order_acquire);
    if (m_suspended) {
        // Cadence has focus: nothing starts, but a looping macro can still be switched off with its own key
        if (mode == TriggerMode::Toggle && running) StopSlot(slot, false);
        return;
    }
    switch (mode) {
        case TriggerMode::Toggle:
            if (running) StopSlot(slot, false);
            else         StartSlot(slot, 0);
            break;
        case TriggerMode::Hold:
            if (!running) StartSlot(slot, 0);
            break;
        case TriggerMode::OnPress:
            if (!running) {
                StartSlot(slot, 1);
            } else if (slot.macro.options.retrigger == RetriggerPolicy::Restart) {
                StopSlot(slot, true);
                StartSlot(slot, 1);
            }
            break;
        case TriggerMode::OnRelease:
            slot.releaseArmed = true;
            break;
    }
}

void MacroEngine::HandleRelease(Slot& slot) {
    const auto t = TriggerOf(slot.macro);
    if (!t) return;
    if (t->mode == TriggerMode::Hold && !IsWheelCode(t->code)) {
        StopSlot(slot, false);
    } else if (t->mode == TriggerMode::OnRelease && slot.releaseArmed) {
        slot.releaseArmed = false;
        if (m_suspended) return; // pressed in the game, released over Cadence: would type into Cadence
        const bool running = slot.running.load(std::memory_order_acquire);
        if (!running) {
            StartSlot(slot, 1);
        } else if (slot.macro.options.retrigger == RetriggerPolicy::Restart) {
            StopSlot(slot, true);
            StartSlot(slot, 1);
        }
    }
}

void MacroEngine::StartSlot(Slot& slot, uint64_t loops) {
    if (slot.worker.joinable()) {
        slot.worker.request_stop();
        slot.worker.join();
    }
    slot.running.store(true, std::memory_order_release);
    const uint64_t seed = NextSeed(m_seed);
    Slot* s = &slot;
    slot.worker = std::jthread([this, s, loops, seed](std::stop_token stop) {
        if (!s->sink)  s->sink  = m_sinkFactory();
        if (!s->clock) s->clock = m_clockFactory();
        RunResult result{};
        if (s->sink && s->clock) {
            MacroRunner runner(*s->sink, *s->clock, seed);
            result = runner.Run(s->macro, loops, stop);
        }
        s->failedInputs.store(result.failedInputs, std::memory_order_release);
        s->running.store(false, std::memory_order_release);
        Notify();
    });
    Notify();
}

void MacroEngine::StopSlot(Slot& slot, bool wait) {
    if (!slot.worker.joinable()) return;
    slot.worker.request_stop();
    if (wait) slot.worker.join();
}

void MacroEngine::Start(std::string_view id, uint64_t loops) {
    if (Slot* slot = Find(id)) StartSlot(*slot, loops);
}

void MacroEngine::Stop(std::string_view id) {
    if (Slot* slot = Find(id)) StopSlot(*slot, false);
}

void MacroEngine::StopAll() {
    for (auto& slot : m_slots) StopSlot(*slot, false);
}

bool MacroEngine::IsRunning(std::string_view id) const noexcept {
    const Slot* slot = Find(id);
    return slot && slot->running.load(std::memory_order_acquire);
}

size_t MacroEngine::RunningCount() const noexcept {
    size_t n = 0;
    for (const auto& slot : m_slots) {
        if (slot->running.load(std::memory_order_acquire)) ++n;
    }
    return n;
}

uint64_t MacroEngine::FailedInputs(std::string_view id) const noexcept {
    const Slot* slot = Find(id);
    return slot ? slot->failedInputs.load(std::memory_order_acquire) : 0;
}

} // namespace cadence::macro
