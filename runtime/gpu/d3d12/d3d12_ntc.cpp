// NVIDIA Neural Texture Compression (LibNTC 0.10.1) in the D3D12 backend: inference on load
// (d3d12_upscalers.h, Rhi::Device::DecodeNeuralTexture; docs/phase5-rt.md "Neural Texture
// Compression"). LibNTC (runtime/thirdparty/ntc, tools/fetch_sdks.py; NVIDIA RTX SDKs License)
// is built by runtime/CMakeLists.txt into libntc.dll next to the executable, delay-loaded, so
// the game starts without it.
//
// The library only describes the work: this file makes the latent texture, the weight buffer
// and the output texture, runs LibNTC's decompression shader on its own command list on the
// device's queue, waits for it, and reads the decoded RGBA texels back. The texels then go the
// way of a DDS replacement (material_overrides). The shader is the Int8 one (DP4a): CoopVec is
// turned off, as LibNTC's D3D12 CoopVec path is marked for testing only.

#include "d3d12_upscalers.h"

#include "log.h"

#if defined(CONDEMNED_HAS_NTC)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#endif
#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <libntc/ntc.h>
#include <libntc/shaders/Bindings.h>

#include <cstring>
#include <filesystem>
#endif

namespace Rhi::D3D12
{
#if defined(CONDEMNED_HAS_NTC)
    namespace
    {
        using Microsoft::WRL::ComPtr;

        std::string NtcError(const char* what, ntc::Status s)
        {
            const char* detail = ntc::GetLastErrorMessage();
            return std::string(what) + ": " + ntc::StatusToString(s) + (detail != nullptr && *detail ? std::string(" (") + detail + ")" : "");
        }

        D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
        {
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = r;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = from;
            b.Transition.StateAfter = to;
            return b;
        }

        class NtcDecoder final : public NeuralTextureDecoder
        {
        public:
            ~NtcDecoder() override
            {
                if (m_context != nullptr)
                    ntc::DestroyContext(m_context);
                if (m_event != nullptr)
                    CloseHandle(m_event);
            }

            bool Init(ID3D12Device* device, ID3D12CommandQueue* queue, std::string& error)
            {
                m_device = device;
                m_queue = queue;
                ntc::ContextParameters params;
                params.graphicsApi = ntc::GraphicsAPI::D3D12;
                params.d3d12Device = device;
                params.enableCooperativeVector = false; // the Int8 (DP4a) shader only
                const ntc::Status s = ntc::CreateContext(&m_context, params);
                // CudaUnavailable: no CUDA device (not NVIDIA); decoding on D3D12 still works.
                if (s != ntc::Status::Ok && s != ntc::Status::CudaUnavailable)
                {
                    error = NtcError("LibNTC context", s);
                    m_context = nullptr;
                    return false;
                }
                // Root signature (Bindings.h): b0, t1 (latents), t2 (weights, raw), s3 static
                // bilinear wrap; u0 space1 (the output).
                D3D12_DESCRIPTOR_RANGE ranges[2] = {};
                ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                ranges[0].NumDescriptors = 1;
                ranges[0].BaseShaderRegister = NTC_BINDING_DECOMPRESSION_LATENT_TEXTURE;
                ranges[0].RegisterSpace = NTC_BINDING_DECOMPRESSION_INPUT_SPACE;
                ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                ranges[1].NumDescriptors = 1;
                ranges[1].BaseShaderRegister = NTC_BINDING_DECOMPRESSION_OUTPUT_TEXTURES;
                ranges[1].RegisterSpace = NTC_BINDING_DECOMPRESSION_OUTPUT_SPACE;
                ranges[1].OffsetInDescriptorsFromTableStart = 1;
                D3D12_ROOT_PARAMETER root[3] = {};
                root[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
                root[0].Descriptor.ShaderRegister = NTC_BINDING_DECOMPRESSION_CONSTANT_BUFFER;
                root[0].Descriptor.RegisterSpace = NTC_BINDING_DECOMPRESSION_INPUT_SPACE;
                root[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
                root[1].Descriptor.ShaderRegister = NTC_BINDING_DECOMPRESSION_WEIGHT_BUFFER;
                root[1].Descriptor.RegisterSpace = NTC_BINDING_DECOMPRESSION_INPUT_SPACE;
                root[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                root[2].DescriptorTable.NumDescriptorRanges = 2;
                root[2].DescriptorTable.pDescriptorRanges = ranges;
                D3D12_STATIC_SAMPLER_DESC sampler = {};
                sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
                sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                sampler.MaxLOD = D3D12_FLOAT32_MAX;
                sampler.ShaderRegister = NTC_BINDING_DECOMPRESSION_LATENT_SAMPLER;
                sampler.RegisterSpace = NTC_BINDING_DECOMPRESSION_INPUT_SPACE;
                D3D12_ROOT_SIGNATURE_DESC rs = {};
                rs.NumParameters = 3;
                rs.pParameters = root;
                rs.NumStaticSamplers = 1;
                rs.pStaticSamplers = &sampler;
                ComPtr<ID3DBlob> blob, message;
                if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &message)) ||
                    FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_root))))
                {
                    error = "the decompression root signature could not be made";
                    return false;
                }
                D3D12_DESCRIPTOR_HEAP_DESC hd = {};
                hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                hd.NumDescriptors = 2;
                hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
                if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m_heap))) ||
                    FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocator))) ||
                    FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocator.Get(), nullptr, IID_PPV_ARGS(&m_list))) ||
                    FAILED(m_list->Close()) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence))))
                {
                    error = "the decoder's command list could not be made";
                    return false;
                }
                m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                m_name = "NVIDIA Neural Texture Compression 0.10.1 (Int8 decoding on load)";
                return m_event != nullptr;
            }

            const std::string& Name() const override { return m_name; }

            bool Decode(const void* data, size_t size, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba,
                        std::string& error) override
            {
                ntc::IStream* stream = nullptr;
                ntc::Status s = m_context->OpenReadOnlyMemory(data, size, &stream);
                if (s != ntc::Status::Ok)
                {
                    error = NtcError("reading the file", s);
                    return false;
                }
                ntc::ITextureSetMetadata* metadata = nullptr;
                s = m_context->CreateTextureSetMetadataFromStream(stream, &metadata);
                bool ok = false;
                if (s != ntc::Status::Ok)
                    error = NtcError("the texture set's header", s);
                else
                {
                    ok = Run(*metadata, data, size, width, height, rgba, error);
                    m_context->DestroyTextureSetMetadata(metadata);
                }
                m_context->CloseMemory(stream);
                return ok;
            }

        private:
            ComPtr<ID3D12Resource> MakeBuffer(uint64_t bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
            {
                D3D12_HEAP_PROPERTIES hp = {};
                hp.Type = heap;
                D3D12_RESOURCE_DESC rd = {};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width = std::max<uint64_t>(bytes, 256);
                rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
                rd.SampleDesc.Count = 1;
                rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                ComPtr<ID3D12Resource> r;
                if (FAILED(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r))))
                    return nullptr;
                return r;
            }

            bool Run(ntc::ITextureSetMetadata& metadata, const void* file, size_t file_size, uint32_t& width, uint32_t& height,
                     std::vector<uint8_t>& rgba, std::string& error)
            {
                const ntc::TextureSetDesc& desc = metadata.GetDesc();
                if (metadata.GetTextureCount() < 1 || desc.width <= 0 || desc.height <= 0)
                {
                    error = "the texture set holds no texture";
                    return false;
                }
                int first_channel = 0, channels = 0;
                metadata.GetTexture(0)->GetChannels(first_channel, channels);
                width = uint32_t(desc.width);
                height = uint32_t(desc.height);

                // The weights: Int8 (the DP4a shader), never the CoopVec layouts.
                const ntc::InferenceWeightType weight_type = ntc::InferenceWeightType::GenericInt8;
                if (!metadata.IsInferenceWeightTypeSupported(weight_type))
                {
                    error = "the texture set has no Int8 weights (it was saved for CoopVec only)";
                    return false;
                }
                const void* weights = nullptr;
                size_t weights_size = 0, converted_size = 0;
                ntc::Status s = metadata.GetInferenceWeights(weight_type, &weights, &weights_size, &converted_size);
                if (s != ntc::Status::Ok)
                {
                    error = NtcError("the inference weights", s);
                    return false;
                }

                // The pass: mip 0 of the first texture, into one RGBA output, values as stored
                // (linear: the texels are the game's bytes, encoded as the game samples them).
                ntc::OutputTextureDesc out = {};
                out.descriptorIndex = 0;
                out.firstChannel = first_channel;
                out.numChannels = std::min(channels, 4);
                out.rgbColorSpace = out.alphaColorSpace = ntc::ColorSpace::Linear;
                out.ditherScale = 0.0f;               // no noise: the decoded texels are repeatable
                out.quantizationScale = 1.0f / 255.0f; // 8-bit output (ntc.h)
                ntc::MakeDecompressionComputePassParameters mp;
                mp.textureSetMetadata = &metadata;
                mp.weightType = weight_type;
                mp.mipLevel = 0;
                mp.pOutputTextures = &out;
                mp.numOutputTextures = 1;
                ntc::ComputePassDesc pass;
                s = m_context->MakeDecompressionComputePass(mp, &pass);
                if (s != ntc::Status::Ok)
                {
                    error = NtcError("the decompression pass", s);
                    return false;
                }
                if (!MakePipeline(pass, error))
                    return false;

                // The latent texture: B4G4R4A4 array, every mip and layer from the file.
                const ntc::LatentTextureDesc ld = metadata.GetLatentTextureDesc();
                D3D12_HEAP_PROPERTIES def = {};
                def.Type = D3D12_HEAP_TYPE_DEFAULT;
                D3D12_RESOURCE_DESC td = {};
                td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                td.Width = uint64_t(ld.width);
                td.Height = uint32_t(ld.height);
                td.DepthOrArraySize = uint16_t(ld.arraySize);
                td.MipLevels = uint16_t(ld.mipLevels);
                td.Format = DXGI_FORMAT_B4G4R4A4_UNORM;
                td.SampleDesc.Count = 1;
                ComPtr<ID3D12Resource> latents;
                if (FAILED(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                             IID_PPV_ARGS(&latents))))
                {
                    error = "the latent texture could not be made";
                    return false;
                }
                const uint32_t subresources = uint32_t(ld.mipLevels) * uint32_t(ld.arraySize);
                std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(subresources);
                std::vector<UINT> rows(subresources);
                std::vector<UINT64> row_bytes(subresources);
                UINT64 latent_upload_size = 0;
                m_device->GetCopyableFootprints(&td, 0, subresources, 0, footprints.data(), rows.data(), row_bytes.data(),
                                                &latent_upload_size);

                // The output texture and its readback.
                D3D12_RESOURCE_DESC od = {};
                od.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                od.Width = width;
                od.Height = height;
                od.DepthOrArraySize = od.MipLevels = 1;
                od.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                od.SampleDesc.Count = 1;
                od.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                ComPtr<ID3D12Resource> output;
                if (FAILED(m_device->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &od, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                             nullptr, IID_PPV_ARGS(&output))))
                {
                    error = "the output texture could not be made";
                    return false;
                }
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT out_fp = {};
                UINT64 readback_size = 0;
                m_device->GetCopyableFootprints(&od, 0, 1, 0, &out_fp, nullptr, nullptr, &readback_size);

                // One upload buffer: constants, weights, latents (each 512-byte aligned).
                const uint64_t cb_size = (pass.constantBufferSize + 255) & ~uint64_t(255);
                const uint64_t weights_offset = (cb_size + 511) & ~uint64_t(511);
                const uint64_t latents_offset = (weights_offset + weights_size + 511) & ~uint64_t(511);
                ComPtr<ID3D12Resource> upload =
                    MakeBuffer(latents_offset + latent_upload_size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
                // Buffers start in COMMON (D3D12 ignores other initial states for buffers); the copy
                // into the weights promotes them to COPY_DEST.
                ComPtr<ID3D12Resource> weight_buffer = MakeBuffer(weights_size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
                ComPtr<ID3D12Resource> readback = MakeBuffer(readback_size, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COMMON);
                uint8_t* mapped = nullptr;
                if (upload == nullptr || weight_buffer == nullptr || readback == nullptr ||
                    FAILED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
                {
                    error = "the decoder's buffers could not be made";
                    return false;
                }
                std::memcpy(mapped, pass.constantBufferData, pass.constantBufferSize);
                std::memcpy(mapped + weights_offset, weights, weights_size);
                const uint8_t* bytes = static_cast<const uint8_t*>(file);
                std::vector<uint8_t> unpacked;
                for (int mip = 0; mip < ld.mipLevels && error.empty(); mip++)
                    for (int layer = 0; layer < ld.arraySize; layer++)
                    {
                        ntc::LatentTextureFootprint fp;
                        s = metadata.GetLatentTextureFootprint(mip, layer, fp);
                        if (s != ntc::Status::Ok)
                        {
                            error = NtcError("a latent footprint", s);
                            break;
                        }
                        const uint64_t at = fp.buffer.rangeInStream.offset, n = fp.buffer.rangeInStream.size;
                        if (at + n > file_size)
                        {
                            error = "the file is shorter than its latents";
                            break;
                        }
                        const uint8_t* src = bytes + at;
                        if (fp.buffer.compressionType != ntc::CompressionType::None)
                        {
                            unpacked.resize(size_t(fp.buffer.uncompressedSize));
                            s = m_context->DecompressBuffer(fp.buffer.compressionType, src, size_t(n), unpacked.data(), unpacked.size(),
                                                            fp.buffer.uncompressedCrc32);
                            if (s != ntc::Status::Ok)
                            {
                                error = NtcError("unpacking the latents (GDeflate)", s);
                                break;
                            }
                            src = unpacked.data();
                        }
                        const uint32_t sub = uint32_t(mip) + uint32_t(layer) * uint32_t(ld.mipLevels);
                        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& f = footprints[sub];
                        const size_t copy = std::min<size_t>(size_t(fp.rowPitch), size_t(row_bytes[sub]));
                        for (UINT y = 0; y < rows[sub]; y++)
                            std::memcpy(mapped + latents_offset + f.Offset + uint64_t(y) * f.Footprint.RowPitch, src + y * fp.rowPitch, copy);
                    }
                upload->Unmap(0, nullptr);
                if (!error.empty())
                    return false;

                // Views.
                const UINT inc = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_heap->GetCPUDescriptorHandleForHeapStart();
                D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
                sv.Format = DXGI_FORMAT_B4G4R4A4_UNORM;
                sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                sv.Texture2DArray.MipLevels = UINT(ld.mipLevels);
                sv.Texture2DArray.ArraySize = UINT(ld.arraySize);
                m_device->CreateShaderResourceView(latents.Get(), &sv, cpu);
                cpu.ptr += inc;
                D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {};
                uv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                m_device->CreateUnorderedAccessView(output.Get(), nullptr, &uv, cpu);

                // Record: uploads, the decode, the readback.
                m_allocator->Reset();
                m_list->Reset(m_allocator.Get(), nullptr);
                m_list->CopyBufferRegion(weight_buffer.Get(), 0, upload.Get(), weights_offset, weights_size);
                for (uint32_t sub = 0; sub < subresources; sub++)
                {
                    D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
                    dst.pResource = latents.Get();
                    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dst.SubresourceIndex = sub;
                    src.pResource = upload.Get();
                    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    src.PlacedFootprint = footprints[sub];
                    src.PlacedFootprint.Offset += latents_offset;
                    m_list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                }
                const D3D12_RESOURCE_BARRIER to_read[2] = {
                    Transition(latents.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    Transition(weight_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
                m_list->ResourceBarrier(2, to_read);
                ID3D12DescriptorHeap* heaps[] = {m_heap.Get()};
                m_list->SetDescriptorHeaps(1, heaps);
                m_list->SetComputeRootSignature(m_root.Get());
                m_list->SetPipelineState(m_pipeline.Get());
                m_list->SetComputeRootConstantBufferView(0, upload->GetGPUVirtualAddress());
                m_list->SetComputeRootShaderResourceView(1, weight_buffer->GetGPUVirtualAddress());
                m_list->SetComputeRootDescriptorTable(2, m_heap->GetGPUDescriptorHandleForHeapStart());
                // PIX marker: metadata 0 and a UTF-16 string, as d3d12_device.cpp's PIXBeginEvent.
                static const wchar_t kMarker[] = L"NTC: decode texture set (Int8)";
                m_list->BeginEvent(0, kMarker, sizeof(kMarker));
                m_list->Dispatch(UINT(pass.dispatchWidth), UINT(pass.dispatchHeight), 1);
                m_list->EndEvent();
                const D3D12_RESOURCE_BARRIER to_copy =
                    Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                m_list->ResourceBarrier(1, &to_copy);
                D3D12_TEXTURE_COPY_LOCATION dst = {}, src = {};
                dst.pResource = readback.Get();
                dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dst.PlacedFootprint = out_fp;
                src.pResource = output.Get();
                src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                src.SubresourceIndex = 0;
                m_list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                if (FAILED(m_list->Close()))
                {
                    error = "the decoder's command list did not close";
                    return false;
                }
                ID3D12CommandList* lists[] = {m_list.Get()};
                m_queue->ExecuteCommandLists(1, lists);
                m_queue->Signal(m_fence.Get(), ++m_fence_value);
                if (m_fence->GetCompletedValue() < m_fence_value)
                {
                    m_fence->SetEventOnCompletion(m_fence_value, m_event);
                    WaitForSingleObject(m_event, INFINITE);
                }

                const uint8_t* texels = nullptr;
                D3D12_RANGE read = {0, SIZE_T(readback_size)};
                if (FAILED(readback->Map(0, &read, reinterpret_cast<void**>(const_cast<uint8_t**>(&texels)))))
                {
                    error = "the decoded texels could not be read back";
                    return false;
                }
                rgba.resize(size_t(width) * height * 4);
                for (uint32_t y = 0; y < height; y++)
                    std::memcpy(rgba.data() + size_t(y) * width * 4, texels + out_fp.Offset + uint64_t(y) * out_fp.Footprint.RowPitch,
                                size_t(width) * 4);
                D3D12_RANGE none = {0, 0};
                readback->Unmap(0, &none);
                return true;
            }

            bool MakePipeline(const ntc::ComputePassDesc& pass, std::string& error)
            {
                if (m_pipeline != nullptr && pass.computeShader == m_shader)
                    return true;
                D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
                pd.pRootSignature = m_root.Get();
                pd.CS.pShaderBytecode = pass.computeShader;
                pd.CS.BytecodeLength = pass.computeShaderSize;
                m_pipeline.Reset();
                if (pass.computeShader == nullptr || FAILED(m_device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&m_pipeline))))
                {
                    error = "LibNTC's decompression shader did not make a pipeline";
                    return false;
                }
                m_shader = pass.computeShader;
                return true;
            }

            ID3D12Device* m_device = nullptr;
            ID3D12CommandQueue* m_queue = nullptr;
            ntc::IContext* m_context = nullptr;
            ComPtr<ID3D12RootSignature> m_root;
            ComPtr<ID3D12PipelineState> m_pipeline;
            const void* m_shader = nullptr;
            ComPtr<ID3D12DescriptorHeap> m_heap;
            ComPtr<ID3D12CommandAllocator> m_allocator;
            ComPtr<ID3D12GraphicsCommandList> m_list;
            ComPtr<ID3D12Fence> m_fence;
            uint64_t m_fence_value = 0;
            HANDLE m_event = nullptr;
            std::string m_name;
        };
    }

    std::unique_ptr<NeuralTextureDecoder> CreateNtcDecoder(ID3D12Device* device, ID3D12CommandQueue* queue, std::string& error)
    {
        // libntc.dll is delay-loaded: check that it is there before the first call into it.
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        const std::filesystem::path dll = std::filesystem::path(exe).parent_path() / L"libntc.dll";
        HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module == nullptr)
        {
            error = "libntc.dll is not next to the executable";
            return nullptr;
        }
        auto decoder = std::make_unique<NtcDecoder>();
        if (!decoder->Init(device, queue, error))
            return nullptr;
        return decoder;
    }
#else
    std::unique_ptr<NeuralTextureDecoder> CreateNtcDecoder(ID3D12Device* device, ID3D12CommandQueue* queue, std::string& error)
    {
        (void)device, (void)queue;
        error = "this build has no LibNTC (run tools/fetch_sdks.py and configure again)";
        return nullptr;
    }
#endif
}
