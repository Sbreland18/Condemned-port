#include "host_audio.h"

#include "log.h"
#include "spatial_output.h"
#include "xaudio2_output.h"

#include <cstring>

namespace Audio
{
    namespace
    {
        // Channel index of LFE in a render-driver frame (FL, FR, FC, LFE, BL, BR; audio_sink.h).
        constexpr int kLfeChannel = 3;
    }

    HostAudio::HostAudio() = default;
    HostAudio::~HostAudio() = default;

    bool HostAudio::Init(const Settings& settings, bool muted)
    {
        m_settings = settings;
        m_muted = muted;
        m_dynamics.SetPreset(settings.dynamic_range);

        if (settings.output != OutputMode::XAudio2)
        {
            auto spatial = std::make_unique<SpatialOutput>();
            if (spatial->Init(settings.output == OutputMode::Auto))
            {
                m_backend = std::move(spatial);
                m_backend_name = "spatial";
            }
            else if (settings.output == OutputMode::Spatial)
                LOG_AUDIO(WARN, "Output = spatial, but spatial audio is unavailable: using XAudio2");
        }
        if (m_backend == nullptr)
        {
            auto xaudio = std::make_unique<XAudio2Output>();
            if (!xaudio->Init())
                return false;
            m_backend = std::move(xaudio);
            m_backend_name = "xaudio2";
        }
        LOG_AUDIO(INFO, "Audio: %s output, dynamic range %s, volume %.2f%s, mute on focus loss %s", m_backend_name,
                  DynamicRangeName(settings.dynamic_range), static_cast<double>(settings.volume),
                  muted ? " (muted by --mute)" : "", settings.mute_on_focus_loss ? "on" : "off");
        return true;
    }

    void HostAudio::SetFocused(bool focused)
    {
        if (m_focused.exchange(focused) != focused && m_settings.mute_on_focus_loss)
            LOG_AUDIO(INFO, "Audio %s (window focus %s)", focused ? "unmuted" : "muted", focused ? "gained" : "lost");
    }

    const char* HostAudio::BackendName() const
    {
        return m_backend_name;
    }

    float HostAudio::TargetGain() const
    {
        if (m_muted || (m_settings.mute_on_focus_loss && !m_focused.load()))
            return 0.0f;
        return m_settings.volume;
    }

    uint32_t HostAudio::WaitForSpace(uint32_t max_queued, uint32_t timeout_ms)
    {
        return m_backend != nullptr ? m_backend->WaitForSpace(max_queued, timeout_ms) : 0;
    }

    void HostAudio::Submit(const float* interleaved)
    {
        if (m_backend == nullptr)
            return;
        std::memcpy(m_frame.data(), interleaved, sizeof(m_frame));
        m_dynamics.Process(m_frame.data(), Kernel::kAudioFrameSamples, Kernel::kAudioFrameChannels, kLfeChannel,
                           TargetGain());
        m_backend->Submit(m_frame.data());
    }
}
