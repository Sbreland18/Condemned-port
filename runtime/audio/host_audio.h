#pragma once
// The windowed runner's audio sink (Kernel::AudioSink): picks the output backend from
// audio.ini (spatial_output.h or xaudio2_output.h), runs the dynamic-range preset and the
// master gain over each render-driver frame, then hands it to the backend.
//
// Master gain = Volume (audio.ini) x 0 while --mute, x 0 while the window is unfocused and
// MuteOnFocusLoss is on. Gain changes ramp over one 256-sample frame (no clicks).

#include "audio_settings.h"
#include "audio_sink.h"

#include <array>
#include <atomic>
#include <memory>

namespace Audio
{
    class HostAudio final : public Kernel::AudioSink
    {
    public:
        HostAudio();
        ~HostAudio() override;
        HostAudio(const HostAudio&) = delete;
        HostAudio& operator=(const HostAudio&) = delete;

        // Opens the backend `settings.output` asks for (auto: spatial when a spatial format
        // is on, else XAudio2; a forced spatial that fails falls back to XAudio2). False
        // (logged) if no backend opened.
        bool Init(const Settings& settings, bool muted);
        // Window focus (SDL_EVENT_WINDOW_FOCUS_GAINED / _LOST).
        void SetFocused(bool focused);
        const char* BackendName() const;

        uint32_t WaitForSpace(uint32_t max_queued, uint32_t timeout_ms) override;
        void Submit(const float* interleaved) override;

    private:
        float TargetGain() const;

        Settings m_settings;
        bool m_muted = false;
        std::atomic<bool> m_focused{true};
        std::unique_ptr<Kernel::AudioSink> m_backend;
        const char* m_backend_name = "none";
        DynamicRangeProcessor m_dynamics; // render-driver thread only
        std::array<float, Kernel::kAudioFrameChannels * Kernel::kAudioFrameSamples> m_frame{};
    };
}
