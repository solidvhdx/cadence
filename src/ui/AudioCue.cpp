#include "ui/AudioCue.hpp"

#include <windows.h>

namespace cadence::ui {

AudioCue::AudioCue() {
    m_thread = std::jthread([this]() { WorkerLoop(); });
}

AudioCue::~AudioCue() {
    {
        std::scoped_lock lock(m_mtx);
        m_exit = true;
    }
    m_cv.notify_one();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void AudioCue::Play(SoundCue cue) {
    if (cue == SoundCue::None) return;
    {
        std::scoped_lock lock(m_mtx);
        m_pending = cue;
    }
    m_cv.notify_one();
}

void AudioCue::WorkerLoop() {
    for (;;) {
        SoundCue cue = SoundCue::None;
        {
            std::unique_lock lock(m_mtx);
            m_cv.wait(lock, [this]() { return m_exit || m_pending != SoundCue::None; });
            if (m_exit) return;
            cue       = m_pending;
            m_pending = SoundCue::None;
        }
        switch (cue) {
            case SoundCue::Start: Beep(1040, 14); break;
            case SoundCue::Stop:  Beep(640, 16);  break;
            case SoundCue::Kill:  Beep(480, 26);  break;
            default: break;
        }
    }
}

} // namespace cadence::ui
