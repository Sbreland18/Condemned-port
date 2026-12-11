// Windowed runner (Phase 2): the title with an SDL3 window and the RHI (D3D12 backend). The host main
// thread pumps window events while the guest runs on its own threads; frames are presented
// on the GPU command-processor thread when it reaches each VdSwap. Options and exit codes as
// in runtime/kernel/runner.cpp (no watchdog unless --timeout is given), plus:
//   --gpu-validation   enable the RHI backend's debug/validation layer (D3D12 debug layer, or the
//                      Vulkan validation layer built by tools/build_vulkan_layers.py)
//   --gpu-based-validation  the same with GPU-based validation (much slower)
//   --trace-draws N[@F] log every draw's GPU state for N frames, from frame F (default 0)
//   --shader-dump DIR  write each translated shader's HLSL to DIR
//   --show-resolve A   present the resolve target at guest address A (hex) instead of the frame
//   --show-draw N      present the logical render target as it is after draw N of each frame
//   --scene-view V     present a scene buffer instead of the frame (runtime/gpu/scene_buffers.h):
//                      depth, normals, motion, reprojection or objects (per-object motion);
//                      masks: the element masks (element_masks.h, with MaskBuffers = on)
//   --rt-view V        ray tracing (Phase 5): capture the scene geometry, build its acceleration
//                      structures and present a traced view of them instead of the frame
//                      (runtime/rt/rt_scene.h): normals, depth, draws, lights, cache or behind;
//                      nrc: the Neural Radiance Cache's light (with RtPathTracing and RtNrc)
//   --no-streamline    do not load NVIDIA Streamline (DLSS) on an NVIDIA GPU
//   --jitter           jitter the 3D scene as for a temporal upscaler, without one (to check the
//                      jitter's cancellation with --scene-view reprojection)
//   --no-object-motion camera motion vectors only (for comparison): without it, scene draws
//                      also write their own motion, from their previous-frame constants, when
//                      an upscaler runs or with --jitter (docs/phase4-modern.md)
//   --check-frame N    at VdSwap N read back the presented frame and exit: 0 if it looks rendered
//                      (enough distinct colours and lit pixels, see CheckFrame), 6 if not
//   --capture-output PREFIX@S1,S2,...  write the back buffer as presented (HDR10: PQ / Rec.2020)
//                      to PREFIX-S.bbuf at S seconds after the window opens (tools/bbuf.py reads it)
//   --test-achievement ID@S[,ID@S...]  unlock achievement ID at S seconds after the window
//                      opens, as the title would (for checking the pop-up and the list; it is
//                      kept in the profile like any unlock: use with a scratch save folder)
//   --config-dir DIR   read and write graphics.ini, bindings.ini and audio.ini in DIR instead of
//                      next to the executable (scripted test runs keep the player's own files)
//   --dump-xui-schema NAMES@OUT  write the XUI classes named in NAMES (one per line) and their
//                      property definitions to OUT (patches/xui_schema_dump.cpp, tools/xui_mod.py)
//   --dump-textures DIR  write each 2D texture the title uploads to DIR as <identity>.dds, the
//                      names material overrides use (runtime/gpu/material_overrides.h)
// Closing the window ends the process with exit code 0.

#include "process_exit.h"
#include "achievements.h"
#include "audio_sink.h"
#include "command_processor.h"
#include "host_input.h"
#include "kernel_objects.h"
#include "kernel_video.h"
#include "shader_prebuild.h"
#include "log.h"
#include "presenter.h"
#include "graphics_preset.h"
#include "rt_scene.h"
#include "runner.h"
#include "host_audio.h"
#include "port_config.h"
#include "vfs.h"

#define SDL_MAIN_HANDLED // console program: plain main(), SDL_SetMainReady below
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_main.h>

#include <chrono>
#include <string>
#include <unordered_set>
#include <vector>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOGDI // wingdi.h defines ERROR, which collides with LogSeverity::ERROR
#include <windows.h>
#endif

namespace
{
    // Render test (ctest title_screen_renders): the frame must not be blank or flat. Thresholds
    // are well below the title screen's (logged), which before the renderer drew it was black
    // or a single colour.
    [[noreturn]] void CheckFrame(Rhi::Device& device, Rhi::Texture* frame, uint64_t swap)
    {
        constexpr size_t kMinColours = 5000;
        constexpr double kMinLit = 0.2; // fraction of pixels with any channel above 16/255
        std::vector<uint8_t> rgba;
        if (frame == nullptr || !device.ReadTexture(*frame, rgba) || rgba.empty())
        {
            LOG_GPU(ERROR, "Frame check at VdSwap #%llu: no frame could be read back; exiting with code 6",
                    static_cast<unsigned long long>(swap));
            Kernel::EndProcess(6);
        }
        std::unordered_set<uint32_t> colours;
        size_t lit = 0;
        const size_t pixels = rgba.size() / 4;
        for (size_t i = 0; i < pixels; i++)
        {
            const uint8_t* p = &rgba[i * 4];
            colours.insert(uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16);
            lit += (p[0] > 16 || p[1] > 16 || p[2] > 16) ? 1 : 0;
        }
        const double lit_fraction = double(lit) / double(pixels);
        const bool pass = colours.size() >= kMinColours && lit_fraction >= kMinLit;
        LOG_GPU(INFO, "Frame check at VdSwap #%llu: %ux%u, %zu distinct colours (need %zu), %.1f%% lit (need %.0f%%): %s",
                static_cast<unsigned long long>(swap), frame->Width(), frame->Height(), colours.size(), kMinColours,
                lit_fraction * 100.0, kMinLit * 100.0, pass ? "pass" : "FAIL");
        Kernel::EndProcess(pass ? 0 : 6);
    }
}

#ifdef _WIN32
// DirectX 12 Agility SDK (tools/fetch_sdks.py; the build copies D3D12Core.dll into the D3D12
// folder next to the executable): Windows's d3d12.dll reads these exports and loads that
// runtime instead of its own when it is newer. d3d12.dll is delay-loaded (runtime/CMakeLists.txt),
// so graphics.ini AgilitySdk = off can still lower the version before the first D3D12 call;
// asking for version 1 makes Windows use its own runtime. Version from the package's d3d12.h
// (D3D12_SDK_VERSION 621).
extern "C"
{
    __declspec(dllexport) extern unsigned int D3D12SDKVersion = 621;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}
#endif

int main(int argc, char** argv)
{
    // Options of the windowed runner only: removed before Runner::Load parses the rest.
    int gpu_validation = 0;
    bool streamline = true;
    uint32_t trace_draw_frames = 0, trace_draw_first = 0;
    const char* shader_dump_dir = "";
    uint32_t show_resolve = 0, show_draw = 0;
    SceneBuffers::DebugView scene_view = SceneBuffers::DebugView::Off;
    bool mask_view = false;
    RtScene::DebugView rt_view = RtScene::DebugView::Off;
    bool jitter = false;
    bool object_motion = true;
    uint64_t check_frame = 0;
    std::string capture_prefix;
    std::vector<double> capture_seconds;
    bool mute = false;
    bool prebuild_shaders = false; // --prebuild-shaders: build the shader cache, then exit (the launcher's shader step)
    std::string config_dir; // empty: next to the executable
    std::string texture_dump_dir;
    std::vector<std::pair<uint16_t, double>> test_achievements; // --test-achievement
    for (int i = 1; i < argc;)
    {
        int consumed = 0;
        if (strcmp(argv[i], "--gpu-validation") == 0)
            gpu_validation = std::max(gpu_validation, 1), consumed = 1;
        else if (strcmp(argv[i], "--gpu-based-validation") == 0)
            gpu_validation = 2, consumed = 1;
        else if (strcmp(argv[i], "--config-dir") == 0 && i + 1 < argc)
        {
            config_dir = argv[i + 1];
            if (!config_dir.empty() && config_dir.back() != '\\' && config_dir.back() != '/')
                config_dir += '\\';
            consumed = 2;
        }
        else if (strcmp(argv[i], "--trace-draws") == 0 && i + 1 < argc)
        {
            char* end = nullptr;
            trace_draw_frames = uint32_t(strtoul(argv[i + 1], &end, 10));
            if (*end == '@')
                trace_draw_first = uint32_t(strtoul(end + 1, nullptr, 10));
            consumed = 2;
        }
        else if (strcmp(argv[i], "--shader-dump") == 0 && i + 1 < argc)
            shader_dump_dir = argv[i + 1], consumed = 2;
        else if (strcmp(argv[i], "--show-resolve") == 0 && i + 1 < argc)
            show_resolve = uint32_t(strtoul(argv[i + 1], nullptr, 16)), consumed = 2;
        else if (strcmp(argv[i], "--show-draw") == 0 && i + 1 < argc)
            show_draw = uint32_t(strtoul(argv[i + 1], nullptr, 10)), consumed = 2;
        else if (strcmp(argv[i], "--no-streamline") == 0)
            streamline = false, consumed = 1;
        else if (strcmp(argv[i], "--jitter") == 0)
            jitter = true, consumed = 1;
        else if (strcmp(argv[i], "--no-object-motion") == 0)
            object_motion = false, consumed = 1;
        else if (strcmp(argv[i], "--scene-view") == 0 && i + 1 < argc && strcmp(argv[i + 1], "masks") == 0)
            mask_view = true, consumed = 2; // element_masks.h (needs MaskBuffers = on)
        else if (strcmp(argv[i], "--scene-view") == 0 && i + 1 < argc)
        {
            if (!SceneBuffers::ParseDebugView(argv[i + 1], scene_view))
                LOG_GPU(WARN, "--scene-view %s: not off, depth, normals, motion or reprojection; ignored", argv[i + 1]);
            consumed = 2;
        }
        else if (strcmp(argv[i], "--rt-view") == 0 && i + 1 < argc)
        {
            if (!RtScene::ParseDebugView(argv[i + 1], rt_view))
                LOG_RT(WARN, "--rt-view %s: not off, normals, depth, draws, lights, cache, behind or nrc; ignored", argv[i + 1]);
            consumed = 2;
        }
        else if (strcmp(argv[i], "--mute") == 0)
            mute = true, consumed = 1;
        else if (strcmp(argv[i], "--prebuild-shaders") == 0)
            prebuild_shaders = true, consumed = 1;
        else if (strcmp(argv[i], "--test-achievement") == 0 && i + 1 < argc)
        {
            for (const char* p = argv[i + 1]; *p != 0;)
            {
                char* end = nullptr;
                const unsigned long id = strtoul(p, &end, 10);
                if (end == p || *end != '@')
                    break;
                const double at = strtod(end + 1, &end);
                test_achievements.emplace_back(uint16_t(id), at);
                p = *end == ',' ? end + 1 : end;
                if (*end != ',')
                    break;
            }
            LOG_KERNEL(INFO, "--test-achievement: %zu unlock(s) scheduled", test_achievements.size());
            consumed = 2;
        }
        else if (strcmp(argv[i], "--capture-output") == 0 && i + 1 < argc)
        {
            const std::string arg = argv[i + 1];
            const size_t at = arg.rfind('@');
            capture_prefix = arg.substr(0, at);
            for (const char* p = at == std::string::npos ? "" : arg.c_str() + at + 1; *p != 0;)
            {
                char* end = nullptr;
                capture_seconds.push_back(strtod(p, &end));
                if (end == p)
                    break;
                p = *end == ',' ? end + 1 : end;
            }
            consumed = 2;
        }
        else if (strcmp(argv[i], "--no-pause-unfocused") == 0)
            Port::SetIgnoreFocus(true), consumed = 1;
        else if (strcmp(argv[i], "--fg-generated-only") == 0)
            Port::SetFrameGenGeneratedOnly(true), consumed = 1;
        else if (strcmp(argv[i], "--dump-xui-schema") == 0 && i + 1 < argc)
        {
            const std::string arg = argv[i + 1];
            const size_t at = arg.find('@');
            if (at == std::string::npos)
                LOG_KERNEL(ERROR, "--dump-xui-schema wants NAMES@OUT, got %s", arg.c_str());
            else
                Port::SetXuiSchemaDump(arg.substr(0, at), arg.substr(at + 1));
            consumed = 2;
        }
        else if (strcmp(argv[i], "--check-frame") == 0 && i + 1 < argc)
            check_frame = strtoull(argv[i + 1], nullptr, 10), consumed = 2;
        else if (strcmp(argv[i], "--dump-textures") == 0 && i + 1 < argc)
            texture_dump_dir = argv[i + 1], consumed = 2;
        else if (strcmp(argv[i], "--simulate-gpu") == 0 && i + 1 < argc)
        {
            // Testing graphics_preset.h's detection: Preset = auto picks for that GPU.
            if (!GraphicsPreset::SetSimulation(argv[i + 1]))
                LOG_GPU(WARN, "--simulate-gpu %s: unknown (rtx5090, rtx3080ti, rx9070, arcb580, gtx1060, steamdeck)", argv[i + 1]);
            consumed = 2;
        }
        if (consumed == 0)
        {
            i++;
            continue;
        }
        for (int k = i; k + consumed < argc; k++)
            argv[k] = argv[k + consumed];
        argc -= consumed;
    }

    uint32_t entry = 0;
    if (const int code = Runner::Load(argc, argv, "Condemned (windowed)", 0, &entry); code != 0)
        return code;

    SDL_SetMainReady();
    // The settings files: next to the executable, or in --config-dir.
    if (config_dir.empty())
        if (const char* base = SDL_GetBasePath(); base != nullptr)
            config_dir = base;
    Port::LoadConfig(config_dir + "graphics.ini"); // problems logged (port_config.h)
#ifdef _WIN32
    if (!Port::Config::Get().agility_sdk)
    {
        D3D12SDKVersion = 1; // older than any Windows runtime: Windows's own is used
        LOG_GPU(INFO, "Agility SDK: off (graphics.ini AgilitySdk); Windows's own D3D12 runtime");
    }
#endif
    {
        // Back-buffer size from AspectRatio (graphics.ini) or the desktop display's shape.
        int display_w = 0, display_h = 0;
        if (SDL_Init(SDL_INIT_VIDEO))
            if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay()); mode != nullptr)
                display_w = mode->w, display_h = mode->h;
        Port::ResolveRenderSize(display_w, display_h);
    }
    Presenter presenter;
    if (!presenter.Init(Port::Config::Get().render_width, Port::Config::Get().render_height, gpu_validation, streamline))
        return 5;
    if (!capture_seconds.empty())
        presenter.SetCaptures(capture_prefix, capture_seconds);
    HostInput input;
    input.Init(presenter.Window(), config_dir + "bindings.ini"); // failures logged
    Kernel::SetInputProvider(&input);
    Port::AddSettingsOwner(&input); // PC Settings > Controls & Audio
    // Audio output for the XAudio render driver (audio.ini next to the executable: backend,
    // dynamic-range preset, mute on focus loss, volume); --mute keeps it (and so the title's
    // audio clock) running at volume 0, as the ctest runs do.
    Audio::HostAudio audio;
    {
        const Audio::Settings audio_settings = Audio::LoadSettings(config_dir + "audio.ini"); // problems logged
        if (audio.Init(audio_settings, mute, config_dir + "audio.ini")) // failures logged; the render driver then paces itself
            Kernel::SetAudioSink(&audio);
        Port::AddSettingsOwner(&audio);
    }
    CommandProcessor command_processor(&presenter.GetDevice());
    command_processor.SetDrawTrace(trace_draw_frames, trace_draw_first);
    command_processor.SetShaderDumpDir(shader_dump_dir);
    command_processor.ConfigureMaterials(Vfs::ModsDirectory(), texture_dump_dir, Port::Config::Get().direct_storage,
                                         Port::Config::Get().neural_textures, Port::Config::Get().neural_textures_bc7);
    command_processor.SetShowResolve(show_resolve);
    command_processor.SetShowDraw(show_draw);
    command_processor.SetSceneDebugView(scene_view);
    command_processor.SetMaskDebugView(mask_view);
    // Ray tracing: only when asked for, and only on a device that has it.
    RtScene rt_scene(presenter.GetDevice());
    const bool rt_shadows = Port::Config::Get().rt_shadows, rt_ao = Port::Config::Get().rt_ao;
    // Path tracing turns on the ray-traced GI, with ReSTIR.
    const bool rt_path_tracing = Port::Config::Get().rt_path_tracing;
    const bool rt_reflections = Port::Config::Get().rt_reflections, rt_gi = Port::Config::Get().rt_gi || rt_path_tracing;
    const bool rt_restir = Port::Config::Get().rt_restir || rt_path_tracing;
    if (rt_view != RtScene::DebugView::Off || rt_shadows || rt_ao || rt_reflections || rt_gi)
    {
        if (rt_scene.Available())
        {
            rt_scene.SetDebugView(rt_view);
            rt_scene.SetStaticCache(Port::Config::Get().rt_static_cache);
            rt_scene.SetRestir(rt_restir);
            rt_scene.SetPathTracing(rt_path_tracing ? Port::Config::Get().rt_bounces : 0);
            if (rt_path_tracing)
                LOG_RT(INFO, "Path tracing on (graphics.ini RtPathTracing): %u bounces, specular lobes, ReSTIR GI",
                       Port::Config::Get().rt_bounces);
            rt_scene.SetNrd(Port::Config::Get().rt_nrd);
            rt_scene.SetNrc(rt_path_tracing && Port::Config::Get().rt_nrc);
            rt_scene.SetNrcTuning(Port::Config::Get().rt_nrc_radiance, Port::Config::Get().rt_nrc_feature_size);
            if (Port::Config::Get().rt_nrc && !rt_path_tracing)
                LOG_RT(INFO, "Neural Radiance Cache (graphics.ini RtNrc): off, as it serves path tracing (RtPathTracing is off)");
            if (rt_gi)
                LOG_RT(INFO, "Global illumination sampling: %s (graphics.ini RtRestir)",
                       rt_restir ? "ReSTIR" : "twelve fixed rays a pixel");
            if (rt_gi && rt_restir)
            {
                LOG_RT(INFO, "Global illumination denoiser: %s (graphics.ini RtNrd)", Port::Config::Get().rt_nrd ? "NRD ReBLUR" : "none");
                if (Port::Config::Get().rt_ray_regeneration && Port::Config::Get().upscaler == Port::Config::Upscaler::Fsr)
                    LOG_RT(INFO, "With Upscaler = fsr: AMD FSR Ray Regeneration in NRD's place where the GPU has it (graphics.ini RtRayRegeneration)");
            }
            if (!Port::Config::Get().rt_static_cache)
                LOG_RT(INFO, "Static geometry cache off (graphics.ini RtStaticCache): only what the camera draws blocks rays");
            command_processor.SetSceneObserver(&rt_scene);
            command_processor.SetRtShadows(rt_shadows);
            const bool soft_shadows = rt_shadows && Port::Config::Get().rt_soft_shadows;
            command_processor.SetRtSoftShadows(soft_shadows);
            rt_scene.SetSoftShadows(soft_shadows ? Port::Config::Get().rt_light_radius : 0.0f);
            if (soft_shadows)
                LOG_RT(INFO, "Soft shadows on (graphics.ini RtSoftShadows): lights %.1f units in radius, NRD SIGMA",
                       double(Port::Config::Get().rt_light_radius));
            command_processor.SetRtAo(rt_ao);
            command_processor.SetRtReflections(rt_reflections);
            command_processor.SetRtGi(rt_gi);
            if (rt_shadows)
                LOG_RT(INFO, "Ray-traced shadows on (graphics.ini RtShadows)");
            if (rt_ao)
                LOG_RT(INFO, "Ray-traced ambient occlusion on (graphics.ini RtAo)");
            if (rt_gi)
                LOG_RT(INFO, "Ray-traced global illumination on (graphics.ini RtGi)");
            if (rt_reflections)
                LOG_RT(INFO, "Ray-traced reflections on (graphics.ini RtReflections)%s",
                       presenter.GetDevice().RasterRayQueries() ? "" : ", but this device has no shader model 6.5: ignored");
        }
        else
            LOG_RT(WARN, "RtShadows / RtAo / RtReflections / RtGi / --rt-view: this device has no ray tracing (DXR 1.1); ignored");
    }
    command_processor.SetJitter(jitter);
    command_processor.SetObjectMotion(object_motion);
    command_processor.IndexImageShaders();
    if (prebuild_shaders)
    {
        // The launcher's "shader prep": fill the DXIL cache now, with progress, and stop
        // before the title starts.
        ShaderPrebuild now;
        now.RunNow(presenter.GetDevice());
        LOG_GPU(INFO, "Shader prebuild done (--prebuild-shaders): exiting before the title starts");
        return 0;
    }
    ShaderPrebuild shader_prebuild; // the title's pixel shaders, compiled in the background
    shader_prebuild.Start(presenter.GetDevice());
    Video::SetCommandSink(&command_processor);
    Video::SetSwapIssuedHandler([&](uint64_t index) { presenter.OnSwapIssued(index); });
    Video::SetSwapHandler([&](const Video::SwapInfo& swap) {
        command_processor.EndFrame(swap.index);
        presenter.OnSwap(swap, command_processor.FrontBuffer());
        if (check_frame != 0 && swap.index >= check_frame)
            CheckFrame(presenter.GetDevice(), command_processor.FrontBuffer(), swap.index);
    });

    // Every exit (Kernel::EndProcess) first writes the pipeline cache, which is otherwise
    // saved every 300 frames.
    Kernel::SetExitHook([](void* p) { static_cast<Presenter*>(p)->GetDevice().SaveCaches(); }, &presenter);
    if (!Kernel::StartMainThread(entry))
        return 1;
    const uint32_t timeout_ms = Runner::TimeoutMs();
    const auto start = std::chrono::steady_clock::now();
    for (;;)
    {
        const bool open = presenter.PumpEvents([&](const SDL_Event& e) {
            if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
            {
                audio.SetFocused(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
                Port::SetWindowFocused(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED); // pause / background cap
            }
            else if (e.type == SDL_EVENT_WINDOW_MINIMIZED)
                Port::SetWindowFocused(false);
            input.HandleEvent(e);
        });
        input.Update();
        if (!open)
        {
            LOG_KERNEL(INFO, "Window closed; exiting");
            Kernel::EndProcess(0); // guest threads are still running; end them with the process
        }
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        for (auto it = test_achievements.begin(); it != test_achievements.end();)
            if (elapsed >= it->second)
            {
                LOG_KERNEL(INFO, "--test-achievement: unlocking %u", it->first);
                Achievements::Unlock(it->first);
                it = test_achievements.erase(it);
            }
            else
                ++it;
        if (Kernel::WaitMainThread(5))
            return Runner::ReportExit();
        if (timeout_ms != INFINITE && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeout_ms))
            Runner::ReportTimeoutAndExit();
    }
}
