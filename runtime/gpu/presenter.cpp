#include "presenter.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>

namespace
{
    // Milestone-1 frame colour: a dim hue that advances 2 degrees per swap, so the window
    // visibly follows the title's swap rate (a stalled title shows a frozen colour).
    void SwapColour(uint64_t index, float rgba[4])
    {
        const float h = float(index % 180) / 30.0f; // 0..6
        const float v = 0.35f, s = 0.6f;
        const float c = v * s;
        const float x = c * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f));
        float r = 0, g = 0, b = 0;
        switch (int(h))
        {
        case 0: r = c, g = x; break;
        case 1: r = x, g = c; break;
        case 2: g = c, b = x; break;
        case 3: g = x, b = c; break;
        case 4: r = x, b = c; break;
        default: r = c, b = x; break;
        }
        const float m = v - c;
        rgba[0] = r + m;
        rgba[1] = g + m;
        rgba[2] = b + m;
        rgba[3] = 1.0f;
    }
}

Presenter::~Presenter()
{
    m_device.reset();
    if (m_window != nullptr)
        SDL_DestroyWindow(m_window);
}

bool Presenter::Init(uint32_t width, uint32_t height, bool gpu_validation)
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
    m_device = Rhi::CreateDevice(Rhi::Backend::D3D12, desc);
    if (m_device == nullptr)
        return false;
    m_title_time_ns = SDL_GetTicksNS();
    return true;
}

bool Presenter::PumpEvents()
{
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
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

void Presenter::OnSwap(const Video::SwapInfo& swap)
{
    if (const uint32_t w = m_pending_width.exchange(0), h = m_pending_height.exchange(0); w != 0 && h != 0)
        m_device->Resize(w, h);
    if (!m_device->BeginFrame())
        return;
    {
        Rhi::ScopedMarker marker(*m_device, "VdSwap frame (milestone 1: clear only)");
        float rgba[4];
        SwapColour(swap.index, rgba);
        m_device->ClearBackBuffer(rgba);
    }
    // Sync interval 1: present on the host's vertical blank, like the console's swap.
    if (m_device->EndFrame(1))
    {
        const uint64_t n = m_presented.fetch_add(1) + 1;
        if (n == 1 || n % 600 == 0)
            LOG_GPU(INFO, "Presented frame %llu (VdSwap #%llu)", static_cast<unsigned long long>(n),
                    static_cast<unsigned long long>(swap.index));
    }
}
