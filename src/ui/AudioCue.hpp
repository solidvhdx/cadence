#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace cadence::ui {

enum class SoundCue : uint8_t {
    None  = 0,
    Start = 1,
    Stop  = 2,
    Kill  = 3
};

// Lightweight non-blocking audio cue using kernel32 Beep (zero extra DLL imports, 0% idle CPU)
class AudioCue {
public:
    AudioCue();
    ~AudioCue();

    AudioCue(const AudioCue&)            = delete;
    AudioCue& operator=(const AudioCue&) = delete;

    void Play(SoundCue cue);

private:
    void WorkerLoop();

    std::mutex              m_mtx;
    std::condition_variable m_cv;
    SoundCue                m_pending = SoundCue::None;
    bool                    m_exit    = false;
    std::jthread            m_thread;
};

} // namespace cadence::ui
