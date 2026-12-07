// D3D12 backend of the RHI (rhi.h): device, direct queue, flip-model swap chain, one command
// list per back buffer, frame fences, and PIX-compatible debug markers.

#include "d3d12_backend.h"
#include "log.h"

#include <array>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr uint32_t kBackBufferCount = 3;
    constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

    // PIXBeginEvent / PIXEndEvent / PIXScopedEvent for D3D12 command lists without the
    // WinPixEventRuntime: ID3D12GraphicsCommandList::BeginEvent with metadata 0
    // (WINPIX_EVENT_UNICODE_VERSION in pix3.h) and a null-terminated UTF-16 string, the
    // legacy encoding that PIX, RenderDoc and Nsight decode.
    constexpr UINT kPixEventUnicodeVersion = 0;

    void PIXBeginEvent(ID3D12GraphicsCommandList* list, const char* name)
    {
        wchar_t wide[128];
        size_t i = 0;
        for (; name[i] != '\0' && i + 1 < std::size(wide); i++)
            wide[i] = wchar_t(static_cast<unsigned char>(name[i]));
        wide[i] = L'\0';
        list->BeginEvent(kPixEventUnicodeVersion, wide, UINT((i + 1) * sizeof(wchar_t)));
    }

    void PIXEndEvent(ID3D12GraphicsCommandList* list)
    {
        list->EndEvent();
    }

    class PIXScopedEvent
    {
    public:
        PIXScopedEvent(ID3D12GraphicsCommandList* list, const char* name) : m_list(list) { PIXBeginEvent(m_list, name); }
        ~PIXScopedEvent() { PIXEndEvent(m_list); }
        PIXScopedEvent(const PIXScopedEvent&) = delete;
        PIXScopedEvent& operator=(const PIXScopedEvent&) = delete;

    private:
        ID3D12GraphicsCommandList* m_list;
    };

    bool Check(HRESULT hr, const char* what)
    {
        if (SUCCEEDED(hr))
            return true;
        LOG_GPU(ERROR, "D3D12: %s failed (HRESULT 0x%08lX)", what, static_cast<unsigned long>(hr));
        return false;
    }

    D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = resource;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        return b;
    }

    std::string Narrow(const wchar_t* s)
    {
        std::string out;
        for (; *s != L'\0'; s++)
            out.push_back(*s < 0x80 ? char(*s) : '?');
        return out;
    }

    class D3D12Device final : public Rhi::Device
    {
    public:
        ~D3D12Device() override
        {
            WaitIdle();
            if (m_fence_event != nullptr)
                CloseHandle(m_fence_event);
        }

        bool Init(const Rhi::NativeWindow& window, uint32_t width, uint32_t height, bool debug_layer)
        {
            m_hwnd = static_cast<HWND>(window.hwnd);
            UINT factory_flags = 0;
            if (debug_layer)
            {
                ComPtr<ID3D12Debug> debug;
                if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
                {
                    debug->EnableDebugLayer();
                    factory_flags |= DXGI_CREATE_FACTORY_DEBUG;
                    LOG_GPU(INFO, "D3D12 debug layer enabled");
                }
                else
                    LOG_GPU(WARN, "D3D12 debug layer requested but not available (Graphics Tools not installed?)");
            }
            if (!Check(CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2"))
                return false;

            // First hardware adapter, by GPU preference, that supports feature level 12.0.
            for (UINT i = 0;; i++)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) ==
                    DXGI_ERROR_NOT_FOUND)
                    break;
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                    continue;
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device))))
                {
                    m_adapter_name = Narrow(desc.Description);
                    break;
                }
            }
            if (m_device == nullptr)
            {
                LOG_GPU(ERROR, "D3D12: no hardware adapter with feature level 12.0");
                return false;
            }

            D3D12_COMMAND_QUEUE_DESC queue_desc{};
            queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            if (!Check(m_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue"))
                return false;
            m_queue->SetName(L"Condemned direct queue");

            DXGI_SWAP_CHAIN_DESC1 sc{};
            sc.Width = width;
            sc.Height = height;
            sc.Format = kBackBufferFormat;
            sc.SampleDesc.Count = 1;
            sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sc.BufferCount = kBackBufferCount;
            sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            ComPtr<IDXGISwapChain1> swap_chain;
            if (!Check(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &sc, nullptr, nullptr, &swap_chain),
                       "CreateSwapChainForHwnd") ||
                !Check(swap_chain.As(&m_swap_chain), "IDXGISwapChain3"))
                return false;
            m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER); // SDL handles fullscreen

            D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
            heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            heap_desc.NumDescriptors = kBackBufferCount;
            if (!Check(m_device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&m_rtv_heap)), "CreateDescriptorHeap"))
                return false;
            m_rtv_size = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

            for (uint32_t i = 0; i < kBackBufferCount; i++)
                if (!Check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_frames[i].allocator)),
                           "CreateCommandAllocator"))
                    return false;
            if (!Check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_frames[0].allocator.Get(), nullptr,
                                                   IID_PPV_ARGS(&m_list)),
                       "CreateCommandList"))
                return false;
            m_list->Close();
            if (!Check(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence"))
                return false;
            m_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (m_fence_event == nullptr || !CreateRenderTargets())
                return false;
            m_width = width;
            m_height = height;
            LOG_GPU(INFO, "D3D12 device on \"%s\": %ux%u, %u back buffers", m_adapter_name.c_str(), width, height,
                    kBackBufferCount);
            return true;
        }

        std::string AdapterName() const override { return m_adapter_name; }

        bool BeginFrame() override
        {
            m_index = m_swap_chain->GetCurrentBackBufferIndex();
            Frame& f = m_frames[m_index];
            WaitForFence(f.fence_value);
            if (!Check(f.allocator->Reset(), "CommandAllocator::Reset") ||
                !Check(m_list->Reset(f.allocator.Get(), nullptr), "CommandList::Reset"))
                return false;
            PIXBeginEvent(m_list.Get(), "Frame");
            const auto barrier = Transition(f.back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_list->ResourceBarrier(1, &barrier);
            return true;
        }

        void ClearBackBuffer(const float rgba[4]) override
        {
            PIXScopedEvent event(m_list.Get(), "Clear back buffer");
            m_list->ClearRenderTargetView(Rtv(m_index), rgba, 0, nullptr);
        }

        bool EndFrame(uint32_t sync_interval) override
        {
            Frame& f = m_frames[m_index];
            const auto barrier = Transition(f.back_buffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
            m_list->ResourceBarrier(1, &barrier);
            PIXEndEvent(m_list.Get());
            if (!Check(m_list->Close(), "CommandList::Close"))
                return false;
            ID3D12CommandList* lists[] = {m_list.Get()};
            m_queue->ExecuteCommandLists(1, lists);
            const HRESULT present = m_swap_chain->Present(sync_interval, 0);
            f.fence_value = ++m_fence_counter;
            m_queue->Signal(m_fence.Get(), f.fence_value);
            if (present == DXGI_ERROR_DEVICE_REMOVED || present == DXGI_ERROR_DEVICE_RESET)
            {
                LOG_GPU(ERROR, "D3D12: device lost on Present (reason 0x%08lX)",
                        static_cast<unsigned long>(m_device->GetDeviceRemovedReason()));
                return false;
            }
            return Check(present, "Present");
        }

        void PushMarker(const char* name) override { PIXBeginEvent(m_list.Get(), name); }
        void PopMarker() override { PIXEndEvent(m_list.Get()); }

        bool Resize(uint32_t width, uint32_t height) override
        {
            if (width == 0 || height == 0 || (width == m_width && height == m_height))
                return true;
            WaitIdle();
            for (Frame& f : m_frames)
                f.back_buffer.Reset();
            if (!Check(m_swap_chain->ResizeBuffers(kBackBufferCount, width, height, kBackBufferFormat, 0), "ResizeBuffers") ||
                !CreateRenderTargets())
                return false;
            m_width = width;
            m_height = height;
            LOG_GPU(INFO, "D3D12 back buffers resized to %ux%u", width, height);
            return true;
        }

        bool CompileShader(const std::string& hlsl, bool pixel, std::vector<uint8_t>& bytecode, std::string& error) override
        {
            return Rhi::CompileD3D12Shader(hlsl, pixel, bytecode, error);
        }

    private:
        struct Frame
        {
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12Resource> back_buffer;
            uint64_t fence_value = 0;
        };

        D3D12_CPU_DESCRIPTOR_HANDLE Rtv(uint32_t index) const
        {
            D3D12_CPU_DESCRIPTOR_HANDLE h = m_rtv_heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += SIZE_T(index) * m_rtv_size;
            return h;
        }

        bool CreateRenderTargets()
        {
            for (uint32_t i = 0; i < kBackBufferCount; i++)
            {
                if (!Check(m_swap_chain->GetBuffer(i, IID_PPV_ARGS(&m_frames[i].back_buffer)), "GetBuffer"))
                    return false;
                m_device->CreateRenderTargetView(m_frames[i].back_buffer.Get(), nullptr, Rtv(i));
                m_frames[i].back_buffer->SetName(L"Swap chain back buffer");
            }
            return true;
        }

        void WaitForFence(uint64_t value)
        {
            if (value == 0 || m_fence->GetCompletedValue() >= value)
                return;
            m_fence->SetEventOnCompletion(value, m_fence_event);
            WaitForSingleObject(m_fence_event, INFINITE);
        }

        void WaitIdle()
        {
            if (m_queue == nullptr || m_fence == nullptr)
                return;
            m_queue->Signal(m_fence.Get(), ++m_fence_counter);
            WaitForFence(m_fence_counter);
        }

        HWND m_hwnd = nullptr;
        ComPtr<IDXGIFactory6> m_factory;
        ComPtr<ID3D12Device> m_device;
        ComPtr<ID3D12CommandQueue> m_queue;
        ComPtr<IDXGISwapChain3> m_swap_chain;
        ComPtr<ID3D12DescriptorHeap> m_rtv_heap;
        ComPtr<ID3D12GraphicsCommandList> m_list;
        ComPtr<ID3D12Fence> m_fence;
        HANDLE m_fence_event = nullptr;
        std::array<Frame, kBackBufferCount> m_frames;
        uint32_t m_rtv_size = 0;
        uint32_t m_index = 0;
        uint64_t m_fence_counter = 0;
        uint32_t m_width = 0, m_height = 0;
        std::string m_adapter_name;
    };
}

std::unique_ptr<Rhi::Device> Rhi::CreateD3D12Device(const DeviceDesc& desc)
{
    auto device = std::make_unique<D3D12Device>();
    if (!device->Init(desc.window, desc.width, desc.height, desc.validation))
        return nullptr;
    return device;
}
