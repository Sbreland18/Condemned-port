#pragma once
// Runtime options of the PC port (CLAUDE.md §7: modern enhancements behind config flags), read
// from graphics.ini next to the executable (written with the defaults when missing). Patches
// (/patches) and the windowed runner read them through Port::Config::Get(); the headless
// runner and ctest keep the defaults.

#include <string>

namespace Port
{
    struct Config
    {
        // Frame rate (patches/frame_rate.cpp). unlock_fps: the title presents every frame as
        // soon as it is drawn (presentation interval 0) and its own 45 fps cap (MaxFPS in
        // autoexec.cfg) is replaced by fps_limit. fps_limit: 0 = no cap.
        bool unlock_fps = true;
        float fps_limit = 0.0f;
        // Host swap chain: wait for the display's vertical blank. Off presents immediately
        // (with tearing where the display allows it, e.g. VRR / G-Sync / FreeSync).
        bool vsync = true;
        // The graphics API (runtime/gpu/rhi.h backends; docs/phase6-vulkan.md): D3D12, or the
        // Phase 6 Vulkan backend. Read at startup; where Vulkan cannot start the game uses D3D12
        // (logged).
        enum class GraphicsBackend : unsigned char { D3D12, Vulkan };
        GraphicsBackend backend = GraphicsBackend::D3D12;
        // Aspect ratio of the game's back buffer (patches/widescreen.cpp): 0 = the desktop
        // display's. Wider than 16:9 widens the picture (Hor+: the same height, more to the
        // sides); 16:9 and narrower keep the Xbox 360's 1280x720.
        float aspect = 0.0f;
        // Derived at startup by ResolveRenderSize: the back buffer the title creates and the
        // host's logical render target (1280 x 720 unless widened).
        unsigned render_width = 1280, render_height = 720;
        // HDR10 output (runtime/gpu/d3d12): used when the display is in HDR mode (Windows HDR on);
        // otherwise SDR. paper_white: nits for the title's SDR white (0 = Windows' SDR content
        // brightness); peak: nits that the brightest highlights are expanded to (0 = the
        // display's reported peak, at most 4x paper white).
        bool hdr = true;
        float paper_white = 0.0f, peak_brightness = 0.0f;
        // HDR black point in steps of half a percent of the SDR code range, -10 (lift) to 10
        // (crush); 0 = as the title draws it (Rhi::Device::SetHdrLevels).
        int black_level = 0;
        // Window (runtime/gpu/presenter.cpp): start in borderless fullscreen (Alt+Enter / F11
        // toggle either way).
        bool borderless = false;
        // While the window is not focused (patches/frame_rate.cpp): pause the game, or else
        // cap the frame rate at background_fps (0 = no cap).
        bool pause_on_focus_loss = true;
        float background_fps = 30.0f;
        // Effect toggles (patches/post_fx.cpp), read by the game on every use: head bob, the
        // camera kick when hit, the blur and distortion of melee hits, bloom, and the black
        // bars of scripted scenes. On = the game's own behaviour.
        bool head_bob = true, camera_shake = true, damage_blur = true, bloom = true, letterbox = true;
        // Photo Mode (runtime/kernel/photo_mode.h): F9, or a gamepad's Back + right stick click,
        // freezes the world for a free camera. Off: the keys do nothing.
        bool photo_mode = true;
        // Performance overlay (runtime/gpu/perf_overlay.h): frame rate, frame-time graph, 1% and
        // 0.1% lows, video memory. F3 shows or hides it for the session.
        bool performance_overlay = false;
        // Achievement pop-ups (runtime/gpu/achievement_popup.h, CLAUDE.md §5.5): a toast when an
        // achievement unlocks, where AchievementPosition says, with a chime unless
        // AchievementSound is off. Unlocks are kept whatever these say. graphics.ini
        // AchievementPopups, AchievementPosition, AchievementSound; take effect at once.
        bool achievement_popups = true;
        enum class PopupPosition : unsigned char { BottomCenter, BottomLeft, BottomRight, TopLeft, TopCenter, TopRight };
        PopupPosition achievement_position = PopupPosition::BottomCenter;
        bool achievement_sound = true;
        // Ray-traced shadows (Phase 5, docs/phase5-rt.md "Milestone 3"): the shadows of the
        // game's lights come from rays traced through the scene instead of its stencil shadow
        // volumes. Needs DirectX Raytracing 1.1; ignored without it.
        bool rt_shadows = false;
        // Ray-traced ambient occlusion (docs/phase5-rt.md "Milestone 3"): the light the game's
        // base pass gives each surface (its ambient term) is darkened where nearby geometry
        // closes it in. Needs DirectX Raytracing 1.1; ignored without it.
        bool rt_ao = false;
        // Ray-traced reflections (docs/phase5-rt.md "Milestone 3"): the game's reflective
        // materials (cars, wet ground) trace their reflection ray instead of sampling a cube map,
        // and show the texture of the surface it hits. Needs DirectX Raytracing 1.1 and shader
        // model 6.5; ignored without them.
        bool rt_reflections = false;
        // Ray-traced global illumination (docs/phase5-rt.md "Milestone 3"): one bounce of the
        // engine's lights, traced from each surface of the base pass and added to it. Needs
        // DirectX Raytracing 1.1; ignored without it.
        bool rt_gi = false;
        // Static geometry cache for the ray-traced effects (docs/phase5-rt.md "Static geometry
        // cache"): still geometry the camera saw is kept, so walls and objects off screen still
        // block light. Used only when one of them is on.
        bool rt_static_cache = true;
        // ReSTIR GI (docs/phase5-rt.md "ReSTIR GI"): the global illumination's bounce light
        // from one sample a pixel each frame, reused over time and from neighbouring pixels,
        // in place of twelve fixed rays a pixel (less noise, no fixed pattern). Used only with
        // RtGi.
        bool rt_restir = true;
        // NRD ReBLUR (docs/phase5-rt.md "Denoising"): NVIDIA's denoiser over ReSTIR GI's bounce
        // light, per tile of the frame, in place of the apply pass's 5x5 average alone. Used
        // only with RtGi and RtRestir, and only in builds with NRD (tools/fetch_sdks.py).
        bool rt_nrd = true;
        // Soft ray-traced shadows (RtShadows): each light a disc of rt_light_radius world
        // units, one ray a pixel, denoised by NRD SIGMA. Off: hard shadows.
        bool rt_soft_shadows = true;
        float rt_light_radius = 2.0f; // 0.5 to 64
        // DLSS Ray Reconstruction (docs/phase5-rt.md "Denoising"): with Upscaler = dlss on a
        // GeForce RTX GPU, DLSS denoises the ray-traced GI as it upscales, in place of NRD
        // (which stays the denoiser elsewhere). Used only with RtGi and RtRestir.
        bool rt_ray_reconstruction = true;
        // AMD FSR Ray Regeneration (docs/phase5-rt.md "FSR Ray Regeneration"): with Upscaler =
        // fsr on an AMD Radeon RX 9000 series GPU or later, it denoises the ray-traced GI before
        // FSR upscales, in place of NRD (which stays the denoiser elsewhere). Used only with
        // RtGi and RtRestir.
        bool rt_ray_regeneration = true;
        // PBR material overrides (runtime/gpu/material_overrides.h): texture replacements and
        // materials (roughness, metallic, emissive) from <mods>\materials. Applied at once.
        bool material_overrides = true;
        // DirectStorage (runtime/gpu/d3d12/d3d12_direct_storage.h): material overrides' texture
        // files are read asynchronously, without holding up the frame. Applied at the next start.
        bool direct_storage = true;
        // Neural Texture Compression (docs/phase5-rt.md "Neural Texture Compression"): material
        // overrides' <identity>.ntc files are decoded on the GPU when first used (NVIDIA LibNTC,
        // the Int8 / DP4a shader, any D3D12 GPU). Applied at the next start.
        bool neural_textures = true;
        bool neural_textures_bc7 = true; // NeuralTexturesBc7: keep them as BC7 (encoded on the GPU)
        // Path tracing (docs/phase5-rt.md "Path tracing"): the ray-traced GI (ReSTIR, turned on
        // with it) follows each path for RtBounces diffuse bounces (1-8) and samples each
        // surface's specular lobe as well. Off: the hybrid RT of the other options.
        bool rt_path_tracing = false;
        uint32_t rt_bounces = 3;
        // The DirectX 12 Agility SDK runtime (D3D12Core.dll in the D3D12 folder next to the
        // executable, runtime/gpu/d3d12/d3d12_agility.cpp): Shader Model 6.10 and the newer
        // feature queries. Off, or without the folder: Windows's own D3D12. Next start.
        bool agility_sdk = true;
        // Element mask buffers (runtime/gpu/element_masks.h): each frame, the colour before the
        // HUD is drawn, a HUD mask and a first-person arms mask, for the upscalers / frame
        // generation (Streamline tags) and the DLSS 5 slot. Read each frame.
        bool mask_buffers = false;
        // DXR 1.2 (docs/phase5-rt.md "DXR 1.2"): opacity micromaps for the alpha-tested
        // geometry (each triangle's opacity baked, so the hardware skips the shader test where
        // it is known), and Shader Execution Reordering for the path tracer's bounces (a ray
        // generation shader that lets the GPU regroup threads by what they hit). Both need
        // DXR tier 1.2; next start.
        bool opacity_micromaps = false;
        bool rt_ser = false;
        // NVIDIA Neural Radiance Cache (docs/phase5-rt.md "Neural Radiance Cache"): with path
        // tracing, the GI's paths end at a small network trained as the game runs instead of
        // further bounces. NVIDIA GPUs (the SDK runs it on CUDA); next start.
        bool rt_nrc = false;
        // The cache's tuning (ini only, docs/phase5-rt.md "Tuning"): the average radiance of a
        // bright scene (the SDK's maxExpectedAverageRadianceValue, 0.01 to 100) and the smallest
        // detail it resolves, in world units (0.25 to 64).
        float rt_nrc_radiance = 1.0f;
        float rt_nrc_feature_size = 2.0f;
        // The DLSS 5 slot (runtime/gpu/dlss5_slot.h): with files the player supplies in the
        // dlss5 folder next to the game, on a GeForce RTX 50, Streamline is asked to load them.
        // Nothing is shipped or downloaded. Next start.
        bool dlss5 = false;
        // Rendering tier (runtime/gpu/render_caps.h): auto picks from what the GPU reports at
        // start; the others cap it (a tier the GPU cannot run falls back). Full: RTX 50 path
        // tracing + DLSS; RayTraced: ray tracing + neural rendering where the GPU has LinAlg;
        // Raster: the original rasterizer only, every ray-traced option off. Next start.
        enum class RenderTier : unsigned char { Auto, Full, RayTraced, Raster };
        RenderTier render_tier = RenderTier::Auto;
        // Temporal upscaler / anti-aliasing (runtime/gpu/command_processor.cpp): the scene,
        // drawn with sub-pixel camera jitter, is reconstructed by the vendor upscaler before
        // post-processing and the HUD. Only the upscalers this build has (tools/fetch_sdks.py)
        // are offered.
        enum class Upscaler : unsigned char { Off, Fsr, Xess, Dlss };
        Upscaler upscaler = Upscaler::Off;
        // The upscaler's mode: Native draws the scene at the game's resolution (anti-aliasing
        // only); the others draw it smaller and upscale it (Rhi::UpscalerQuality, same order).
        enum class UpscalerMode : unsigned char { Native, Quality, Balanced, Performance, UltraPerformance };
        UpscalerMode upscaler_mode = UpscalerMode::Native;
        // Dynamic resolution (runtime/gpu/command_processor_draw.cpp, UpdateDynamicResolution):
        // the target frame rate (0 = off). With an upscaler on, the 3D scene's render size
        // follows the GPU frame time, between the mode's size and the smallest the upscaler
        // takes, so that the GPU's work fits the target.
        float dynamic_res_fps = 0.0f;
        // Low latency: the game thread waits at the start of each frame so that it does not run
        // ahead of the GPU. NVIDIA Reflex on NVIDIA GPUs (d3d12_streamline.cpp), AMD Anti-Lag 2
        // on AMD GPUs (d3d12_antilag.cpp; Boost is On there). On by default, as NVIDIA's Reflex
        // checklist asks. graphics.ini LowLatency (Reflex, its earlier name, is read too).
        enum class LowLatency : unsigned char { Off, On, Boost };
        LowLatency low_latency = LowLatency::On;
        // Frame generation (docs/phase4-modern.md "Frame generation"; DirectX 12): the SDK's
        // swap chain presents generated frames between the rendered ones, frame_gen_factor
        // frames shown per rendered one (2, 3, 4 or 6; more than 2 only where the GPU allows
        // it, else the most it allows, logged). graphics.ini FrameGeneration: off, or fsr, xess
        // or dlss with an optional _2x/_3x/_4x/_6x (e.g. dlss_4x). DLSS turns Reflex on while it
        // runs, XeSS uses Intel XeSS Low Latency in its place. Read each frame (the swap chain
        // is remade between frames).
        enum class FrameGen : unsigned char { Off, Fsr, Xess, Dlss };
        FrameGen frame_gen = FrameGen::Off;
        unsigned char frame_gen_factor = 2;
        // The element masks are built when asked for or when frame generation needs their
        // HUD-less colour.
        bool MasksWanted() const { return mask_buffers || frame_gen != FrameGen::Off; }
        // Colour filter for colour vision deficiency (CLAUDE.md §5.5), applied as the picture is
        // presented (presenter.cpp): colours a protan, deutan or tritan viewer confuses are moved
        // towards ones they tell apart. graphics.ini ColorFilter; takes effect at once.
        enum class ColorFilter : unsigned char { Off, Protanopia, Deuteranopia, Tritanopia };
        ColorFilter color_filter = ColorFilter::Off;
        // Subtitle text size: the HUD scene with larger subtitles (tools/xui_mod.py
        // SUBTITLE_SCENES, patches/xui_center.cpp). graphics.ini SubtitleSize; the HUD is made
        // when a level or checkpoint loads, so a change shows from the next load.
        enum class SubtitleSize : unsigned char { Normal, Large, ExtraLarge };
        SubtitleSize subtitle_size = SubtitleSize::Normal;
        // Settings preset (Phase 6 milestone 6), graphics.ini Preset. Choosing one (PC Settings >
        // Graphics) writes its settings once (kSteamDeckPreset in port_config.cpp); any of them
        // can be changed afterwards. Custom changes nothing. SteamDeck: for the Steam Deck's
        // 1280 x 800 (16:10) screen: Vulkan, borderless, the display's aspect ratio, 60 fps with
        // VSync, AMD FSR (where the build has it) with dynamic resolution at 60 fps, the
        // ray-traced effects off.
        // Auto, Ultra, High, Medium, Low (runtime/gpu/graphics_preset.h): chosen from the GPU
        // (Auto, at every start while it stays selected; a new graphics.ini starts with it) or
        // by hand; their settings depend on the GPU, so the presenter applies them
        // (SetPresetApplier). Changing one of a preset's settings afterwards makes it Custom.
        enum class Preset : unsigned char { Custom, SteamDeck, Auto, Ultra, High, Medium, Low };
        Preset preset = Preset::Custom;

        static const Config& Get();
    };

    // Defaults, then `path` over them; writes the defaults if `path` does not exist. Problems
    // are logged and the line skipped. Call once, before the title starts.
    void LoadConfig(const std::string& path);

    // A change from the in-game PC Settings page (patches/xui_pc_settings.cpp): `value` is
    // checked as a graphics.ini line would be, applied, and written into the file LoadConfig
    // read (that setting's line is replaced, comments kept; appended if missing). Settings the
    // running game reads each frame (frame rate, VSync, background behaviour) take effect at
    // once; AspectRatio and HDR at the next start. Game thread; the presenter reads `vsync`
    // from its own thread (a single bool, read once per present). False if `value` is invalid.
    // from_preset: written by a preset (the Preset setting itself is left as it is); otherwise a
    // change to one of the settings presets write sets Preset = custom.
    bool SetConfigValue(const char* name, const std::string& value, bool from_preset = false);
    // The presenter's: writes the settings of Auto (detected), Ultra, High, Medium or Low for
    // this GPU. Called by SetConfigValue("Preset", ...).
    void SetPresetApplier(void (*applier)(Config::Preset preset));
    // What Auto found, for PC Settings > Graphics: the GPU ("RTX 3080 Ti, 12 GB") and the level.
    void SetDetectedGpu(const std::string& gpu, const std::string& level);
    std::string DetectedGpu();
    std::string DetectedLevel();
    // The DLSS 5 slot's state at start, for PC Settings > Advanced (set by the presenter from
    // runtime/gpu/dlss5_slot.h): "no files", "files", "loaded".
    void SetDlss5Status(const std::string& status);
    std::string Dlss5Status();

    // Settings kept in the runner's other files (bindings.ini: HostInput, audio.ini: HostAudio),
    // set from the PC Settings pages too. Each file's owner registers itself before the guest
    // starts; it applies a value at once and saves it to its file.
    class SettingsOwner
    {
    public:
        virtual ~SettingsOwner() = default;
        // The setting's current value as its file writes it ("" if this owner does not keep it).
        virtual std::string GetSetting(const char* name) const = 0;
        // False if this owner does not keep the setting or `value` is invalid.
        virtual bool SetSetting(const char* name, const std::string& value) = 0;
    };
    void AddSettingsOwner(SettingsOwner* owner); // host main thread, before the guest starts
    // Through the owners: "" / false when none keeps `name`. Game thread.
    std::string GetOwnedSetting(const char* name);
    bool SetOwnedSetting(const char* name, const std::string& value);
    // `path` with its `name = value` line replaced (a line added if there is none), every other
    // line kept. False (logged) if the file could not be written.
    bool WriteIniValue(const std::string& path, const char* name, const std::string& value,
                       const char* old_name = nullptr);

    // Borderless fullscreen switched from the PC Settings page: the presenter's event loop
    // (main thread) takes the request and switches, as Alt+Enter / F11 do.
    void RequestBorderless(bool on);
    // True and `on` set when a request is pending (cleared by the call).
    bool TakeBorderlessRequest(bool& on);

    // A menu has the focus (patches/xui_menu_input.cpp): the input layer then turns the
    // MenuBack keys (bindings.ini; Escape) into the B button, so they go back a screen.
    void SetMenuActive(bool active);
    bool MenuActive();

    // HDR10 output as the presenter found it (render thread sets it after the device starts,
    // and again when the levels change), for the PC Settings > HDR calibration page.
    struct HdrDisplay
    {
        bool active = false; // HDR10 presented (setting on and the display in HDR mode)
        float paper_white = 0.0f, peak = 0.0f, display_peak = 0.0f, auto_paper_white = 0.0f;
    };
    void SetHdrDisplay(const HdrDisplay& hdr);
    HdrDisplay GetHdrDisplay();

    // Frame generation on this GPU, as the presenter found it at start: per SDK (Config's
    // FrameGen order: fsr, xess, dlss) the most frames shown per rendered one, 0 where it is not
    // available; for the PC Settings > Graphics choices.
    struct FrameGenSupport
    {
        bool known = false; // set by the presenter (false before, and on Vulkan: none)
        unsigned char max_factor[3] = {};
    };
    void SetFrameGenSupport(const FrameGenSupport& support);
    FrameGenSupport GetFrameGenSupport();
    // The HDR calibration page has the focus (patches/xui_menu_input.cpp): the presenter draws
    // the test marks.
    void SetHdrCalibrating(bool on);
    bool HdrCalibrating();

    // The controller prompts the renderer shows (runtime/gpu/button_glyphs.h): chosen by the
    // input layer from bindings.ini ButtonPrompts and the gamepad last used.
    enum class PromptSet
    {
        Xbox,
        PlayStation
    };
    void SetPromptSet(PromptSet set);
    PromptSet GetPromptSet();

    // Back-buffer width for `aspect` (or, when it is 0, for display_width : display_height),
    // rounded to a multiple of 32 pixels: from 1280 (16:9) to 2560 (32:9). Call after
    // LoadConfig and before the title starts; the headless runner keeps 1280.
    void ResolveRenderSize(int display_width, int display_height);

    // Window focus, set by the windowed runner's event loop (focus lost, minimised) and read
    // by the frame limiter. True until told otherwise (headless runs, tests).
    void SetWindowFocused(bool focused);
    bool WindowFocused();
    // --no-pause-unfocused (tests, scripted runs): keep running at full rate without focus.
    void SetIgnoreFocus(bool ignore);
    // --fg-generated-only (testing): frame generation presents only its generated frames, so
    // that a screen capture shows them (FSR onlyPresentGenerated, XeSS's debug feature).
    void SetFrameGenGeneratedOnly(bool only);
    bool FrameGenGeneratedOnly();

    // --dump-xui-schema NAMES@OUT (development, tools/xui_mod.py): when the first XUI scene is
    // shown, patches/xui_schema_dump.cpp looks up each class name listed in NAMES and writes the
    // property definitions of the classes found, and their bases, to OUT. Empty: off.
    void SetXuiSchemaDump(const std::string& names_path, const std::string& out_path);
    const std::string& XuiSchemaDumpNames();
    const std::string& XuiSchemaDumpOut();
}
