#include "presenter.h"
#include "log.h"
#include "port_config.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <functional>

Presenter::~Presenter()
{
    m_device.reset();
    m_overlay.reset(); // after the device: its Dear ImGui backend needs the context
    if (m_window != nullptr)
        SDL_DestroyWindow(m_window);
}

bool Presenter::Init(uint32_t width, uint32_t height, bool gpu_validation, bool streamline)
{
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        LOG_GPU(ERROR, "SDL_Init(VIDEO) failed: %s", SDL_GetError());
        return false;
    }
    m_window = SDL_CreateWindow("Condemned", int(width), int(height), SDL_WINDOW_RESIZABLE);
    if (m_window == nullptr)
    {
        LOG_GPU(ERROR, "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    Rhi::NativeWindow native;
    native.hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(m_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (native.hwnd == nullptr)
    {
        LOG_GPU(ERROR, "SDL window has no Win32 HWND");
        return false;
    }
    int pixel_w = 0, pixel_h = 0;
    SDL_GetWindowSizeInPixels(m_window, &pixel_w, &pixel_h);
    Rhi::DeviceDesc desc;
    desc.window = native;
    desc.width = uint32_t(pixel_w);
    desc.height = uint32_t(pixel_h);
    desc.validation = gpu_validation;
    desc.streamline = streamline;
    desc.hdr = Port::Config::Get().hdr; // graphics.ini; SDR unless the display is in HDR mode
    desc.peak_nits = Port::Config::Get().peak_brightness;
    desc.paper_white_nits = Port::Config::Get().paper_white;
    if (const char* base = SDL_GetBasePath(); base != nullptr)
        desc.cache_dir = std::string(base) + "shader_cache"; // next to the executable (build output, never committed)
    m_device = Rhi::CreateDevice(Rhi::Backend::D3D12, desc);
    if (m_device == nullptr)
        return false;
    m_overlay = std::make_unique<PerfOverlay>(*m_device);
    m_title_time_ns = SDL_GetTicksNS();
    m_init_time_ns = SDL_GetTicksNS();
    if (Port::Config::Get().borderless)
        SetBorderless(true);
    return true;
}

// Borderless fullscreen: SDL's fullscreen with no exclusive mode set is a borderless window
// covering the display at the desktop's mode. The swap chain follows through the usual resize
// (SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED); presentation stays flip-model, so VSync off still
// tears (or lets G-Sync / FreeSync follow the frame rate) and Alt-Tab is instant.
void Presenter::SetBorderless(bool on)
{
    if (!SDL_SetWindowFullscreen(m_window, on))
        LOG_GPU(WARN, "Borderless fullscreen %s failed: %s", on ? "on" : "off", SDL_GetError());
    else
        LOG_GPU(INFO, "Borderless fullscreen %s", on ? "on" : "off");
}

bool Presenter::PumpEvents(const std::function<void(const SDL_Event&)>& on_event)
{
    // Borderless switched on the in-game PC Settings page (port_config.h).
    if (bool on = false; Port::TakeBorderlessRequest(on) && ((SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) != 0) != on)
        SetBorderless(on);
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
        // Alt+Enter / F11: borderless fullscreen on or off.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
            (e.key.scancode == SDL_SCANCODE_F11 ||
             ((e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER) && (e.key.mod & SDL_KMOD_ALT) != 0)))
        {
            SetBorderless((SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) == 0);
            continue;
        }
        // F3: performance overlay on or off for this session (graphics.ini PerformanceOverlay).
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F3 && m_overlay != nullptr)
        {
            m_overlay->Toggle();
            continue;
        }
        if (on_event)
            on_event(e);
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            return false;
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
        {
            m_pending_width = uint32_t(e.window.data1);
            m_pending_height = uint32_t(e.window.data2); // applied on the GPU thread before its next frame
        }
    }
    // Title: swaps presented per second, once a second.
    const uint64_t now = SDL_GetTicksNS();
    if (now - m_title_time_ns >= SDL_NS_PER_SECOND)
    {
        const uint64_t presented = m_presented.load();
        char title[128];
        snprintf(title, sizeof(title), "Condemned - %llu frames, %.1f fps (%s)", static_cast<unsigned long long>(presented),
                 double(presented - m_title_presented) * double(SDL_NS_PER_SECOND) / double(now - m_title_time_ns),
                 m_device->AdapterName().c_str());
        SDL_SetWindowTitle(m_window, title);
        m_title_presented = presented;
        m_title_time_ns = now;
    }
    return true;
}

void Presenter::SetCaptures(const std::string& prefix, std::vector<double> seconds)
{
    std::sort(seconds.begin(), seconds.end(), std::greater<double>()); // next one at the back
    m_capture_prefix = prefix;
    m_capture_seconds = std::move(seconds);
}

// Game thread, inside VdSwap: frame `index`'s simulation ends; the low-latency setting is
// applied (here, the thread that also waits); Reflex or Anti-Lag 2 may wait; the next frame's
// simulation starts.
void Presenter::OnSwapIssued(uint64_t index)
{
    const auto mode = Port::Config::Get().low_latency;
    m_device->MarkLatency(Rhi::LatencyMarker::SimulationEnd, index);
    if (!m_low_latency_set || mode != m_low_latency)
    {
        m_low_latency_set = true;
        m_low_latency = mode;
        m_device->SetLowLatency(mode == Port::Config::LowLatency::On      ? Rhi::LowLatencyMode::On
                                : mode == Port::Config::LowLatency::Boost ? Rhi::LowLatencyMode::Boost
                                                                        : Rhi::LowLatencyMode::Off);
    }
    m_device->LatencySleep(index + 1);
    m_device->MarkLatency(Rhi::LatencyMarker::SimulationStart, index + 1);
}

void Presenter::OnSwap(const Video::SwapInfo& swap, Rhi::Texture* frame)
{
    if (!m_capture_seconds.empty() &&
        double(SDL_GetTicksNS() - m_init_time_ns) / double(SDL_NS_PER_SECOND) >= m_capture_seconds.back())
    {
        char path[512];
        snprintf(path, sizeof(path), "%s-%g.bbuf", m_capture_prefix.c_str(), m_capture_seconds.back());
        m_device->CaptureNextPresent(path);
        m_capture_seconds.pop_back();
    }
    m_overlay->OnFrame(SDL_GetTicksNS());
    // VSync on (graphics.ini): present on the host's vertical blank, like the console's swap.
    // Off: at once (tearing where supported).
    m_device->MarkLatency(Rhi::LatencyMarker::RenderSubmitEnd, swap.index);
    if (m_device->EndFrame(frame, Port::Config::Get().vsync ? 1 : 0))
    {
        const uint64_t n = m_presented.fetch_add(1) + 1;
        if (n == 1 || n % 600 == 0)
            LOG_GPU(INFO, "Presented frame %llu (VdSwap #%llu)%s", static_cast<unsigned long long>(n),
                    static_cast<unsigned long long>(swap.index), frame == nullptr ? ", nothing resolved yet" : "");
    }
    // Between frames: apply a resize the main thread saw.
    if (const uint32_t w = m_pending_width.exchange(0), h = m_pending_height.exchange(0); w != 0 && h != 0)
        m_device->Resize(w, h);
}