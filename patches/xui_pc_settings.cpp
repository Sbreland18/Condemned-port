// PC Settings page in the game's Options menu (main menu and pause menu).
//
// The page itself is a scene, frontEnd_PC.xur, that tools/xui_mod.py `build` adds to the
// player's own assets.xzp (written to the git-ignored mods folder, loaded through
// patches/mods_archive.cpp), together with a "PC Settings" button on frontEnd_Options.xur.
// Its last rows open two more pages: Graphics (frontEnd_PCFx.xur) with the upscaler and the
// effect toggles (patches/post_fx.cpp), and Controls & Audio (frontEnd_PCIn.xur) with the
// mouse and gamepad options of bindings.ini and the audio.ini settings, which go through
// their owners (Port::SetOwnedSetting: runtime/input/host_input.h, runtime/audio/host_audio.h)
// instead of graphics.ini. Controls & Audio's last row opens Accessibility
// (frontEnd_PCAcc.xur: colour filter, subtitle size, achievement pop-ups). PC Settings also opens Ray Tracing
// (frontEnd_PCRt.xur: the ray-traced effects, docs/phase5-rt.md) and Advanced (frontEnd_PCAdv.xur:
// the rendering tier and the Agility SDK, runtime/gpu/render_caps.h) and HDR (frontEnd_PCHdr.xur:
// paper white, peak brightness and black level, applied at once by runtime/gpu/presenter.cpp,
// which draws test marks while the page has the focus). All pages work the same way.
// Its rows are plain XUI checkboxes and choice lists with the Ids below and no class override
// (the game's own option classes would write its profile settings). This file gives them
// their values and applies what the player picks:
//
//   - XuiSceneCreate (hooked in patches/xui_center.cpp) calls XuiPcSettingsSceneCreated. For
//     either page the rows are found with XuiElementGetChildById = sub_82C8E128(r3 parent,
//     r4 Id (UTF-16), r5 HXUIOBJ* out); each list gets its items (message 2013) and every row
//     the current setting (2001 set check, 2008 set selection).
//   - XuiSendMessage = sub_82C86090(r3 handle, r4 XUIMessage*) is hooked: a list asks its own
//     object for the item count (2012) and each item's text (2015); for our lists these are
//     answered here, as the game's list classes do (DifficultyListOverride, sub_828EE498:
//     2012 with data+0 == 0 -> data+4 = count; 2015 -> data+12 = text for item data+0; both
//     set bHandled). When a row reports a change (notification 14: action 1 checkbox pressed,
//     4 selection changed; data+4 = the row), it is read back (2000 get check, 2007 get
//     selection) and the setting goes through Port::SetConfigValue, which applies it and
//     saves graphics.ini. Left / right on a list (2022) are handled here too (see below).
//
// The pause menu (inGameMenu.xur) also gets an "Achievements" button from tools/xui_mod.py: a
// plain XuiNavButton with no scene to open. Its press arrives here as notification 14 with
// action 1 and data+4 = the button, as a checkbox's does; it opens the overlay's achievement
// list (runtime/kernel/achievement_list.h). The pause menu stays underneath and has the
// focus again when the list closes.
//
// Message numbers and layouts are the ones the title's own option scene uses (OptionsScene,
// sub_828EE430 / sub_829A4F70 / sub_829A3438, and the helpers they call: sub_829A2B88 2000,
// sub_829A2BC0 2001, sub_829A2C10 2007, sub_829A2C48 2008, sub_829A2D20 2011, sub_829A2D70
// 2013). XUIMessage
// (sub_829A2A90 / sub_829A2AB8): +0 cbSize 20, +4 message, +8 bHandled, +12 data size,
// +16 data pointer.

#include "xui_pc_settings.h"
#include "xui_menu_input.h"

#include "guest_memory.h"
#include "log.h"
#include "achievement_list.h"
#include "port_config.h"

#include <ppc_recomp_shared.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern "C" void __imp__sub_82C86090(PPCContext& ctx, uint8_t* base);
extern "C" void __imp__sub_82C8E128(PPCContext& ctx, uint8_t* base);

namespace
{
    constexpr uint32_t kNotify = 14, kGetCheck = 2000, kSetCheck = 2001, kGetSel = 2007, kSetSel = 2008,
                       kSetTopItem = 2011, kGetItemCount = 2012, kInsertItems = 2013, kGetSourceText = 2015, kNavigate = 2022;
    constexpr uint32_t kNotifyPress = 1, kNotifySelChanged = 4, kNavLeft = 2, kNavRight = 3;

    struct Choice
    {
        std::string text;  // shown
        std::string value; // graphics.ini value; for the frame limit "original" = UnlockFrameRate off
        uint32_t guest_text = 0;
    };

    enum Page
    {
        kPcPage,
        kEffectsPage,
        kInputPage, // its settings are Port::SetOwnedSetting's, not graphics.ini's
        kAccessPage,
        kRtPage,
        kAdvPage, // Advanced: the rendering tier and the newer DirectX 12 features
        kHdrPage, // HDR calibration: only when HDR10 is presented (Port::GetHdrDisplay)
        kPageCount
    };
    constexpr const char* kPageFiles[kPageCount] = {"frontEnd_PC.xur", "frontEnd_PCFx.xur", "frontEnd_PCIn.xur", "frontEnd_PCAcc.xur",
                                                    "frontEnd_PCRt.xur", "frontEnd_PCAdv.xur", "frontEnd_PCHdr.xur"};

    struct Row
    {
        Page page;
        const char* id;
        const char* setting; // graphics.ini name (on kInputPage: bindings.ini's or audio.ini's)
        bool list;
        std::vector<Choice> choices;
        uint32_t handle = 0;
        int shown = -1; // the value last set or read: check 0/1, or the choice index
    };

    // The pages' rows (the Ids tools/xui_mod.py gives them). Only the game thread runs XUI, so
    // this state is only touched there.
    std::array<Row, 61> g_rows = {{
        {kPcPage, "PC_VSync", "VSync", false, {}},
        {kPcPage, "PC_FrameLimit", "FrameRateLimit", true, {}},
        {kPcPage, "PC_Borderless", "Borderless", false, {}},
        {kPcPage, "PC_PauseUnfocused", "PauseOnFocusLoss", false, {}},
        {kPcPage, "PC_BackgroundFps", "BackgroundFrameRate", true, {}},
        {kPcPage, "PC_HDR", "HDR", false, {}},
        {kPcPage, "PC_Aspect", "AspectRatio", true, {}},
        {kPcPage, "PC_Vulkan", "Backend", false, {}}, // read at the next start (runtime/gpu/presenter.cpp)
        {kPcPage, "PC_PerfOverlay", "PerformanceOverlay", false, {}},
        {kEffectsPage, "FX_Preset", "Preset", true, {}}, // writes other rows' settings (RefreshPages)
        {kEffectsPage, "FX_Detected", "DetectedGpu", true, {}}, // shown only (graphics_preset.h)
        {kEffectsPage, "FX_Upscaler", "Upscaler", true, {}},
        {kEffectsPage, "FX_UpscalerMode", "UpscalerMode", true, {}},
        {kEffectsPage, "FX_DynamicRes", "DynamicResolution", true, {}},
        {kEffectsPage, "FX_LowLatency", "LowLatency", true, {}},
        {kEffectsPage, "FX_FrameGen", "FrameGeneration", true, {}}, // applied between frames (presenter.cpp)
        {kEffectsPage, "FX_HeadBob", "HeadBob", false, {}},
        {kEffectsPage, "FX_CameraShake", "CameraShake", false, {}},
        {kEffectsPage, "FX_DamageBlur", "DamageBlur", false, {}},
        {kEffectsPage, "FX_Bloom", "Bloom", false, {}},
        {kEffectsPage, "FX_Letterbox", "Letterbox", false, {}},
        {kEffectsPage, "FX_PhotoMode", "PhotoMode", false, {}},
        {kInputPage, "IN_MouseSens", "MouseSensitivity", true, {}},
        {kInputPage, "IN_InvertY", "InvertY", false, {}},
        {kInputPage, "IN_GyroAim", "GyroAim", false, {}},
        {kInputPage, "IN_GyroSens", "GyroSensitivity", true, {}},
        {kInputPage, "IN_AdaptiveTriggers", "AdaptiveTriggers", false, {}},
        {kInputPage, "IN_Prompts", "ButtonPrompts", true, {}}, // applied at once (host_input.cpp)
        {kInputPage, "IN_Volume", "Volume", true, {}},
        {kInputPage, "IN_DynamicRange", "DynamicRange", true, {}},
        {kInputPage, "IN_MuteUnfocused", "MuteOnFocusLoss", false, {}},
        {kAccessPage, "ACC_ColorFilter", "ColorFilter", true, {}},
        {kAccessPage, "ACC_SubtitleSize", "SubtitleSize", true, {}},
        {kAccessPage, "ACC_AchPopups", "AchievementPopups", false, {}},
        {kAccessPage, "ACC_AchPosition", "AchievementPosition", true, {}},
        {kAccessPage, "ACC_AchSound", "AchievementSound", false, {}},
        {kRtPage, "RT_Shadows", "RtShadows", false, {}}, // applied at the next start (condemned_main.cpp)
        {kRtPage, "RT_SoftShadows", "RtSoftShadows", false, {}},
        {kRtPage, "RT_Ao", "RtAo", false, {}},
        {kRtPage, "RT_Reflections", "RtReflections", false, {}},
        {kRtPage, "RT_Gi", "RtGi", false, {}},
        {kRtPage, "RT_StaticCache", "RtStaticCache", false, {}},
        {kRtPage, "RT_Restir", "RtRestir", false, {}},
        {kRtPage, "RT_Nrd", "RtNrd", false, {}},
        {kRtPage, "RT_RayRecon", "RtRayReconstruction", false, {}},
        {kRtPage, "RT_RayRegen", "RtRayRegeneration", false, {}},
        {kRtPage, "RT_Materials", "MaterialOverrides", false, {}},
        {kRtPage, "RT_DirectStorage", "DirectStorage", false, {}},
        {kRtPage, "RT_PathTracing", "RtPathTracing", false, {}},
        {kAdvPage, "ADV_Tier", "RenderTier", true, {}}, // applied at the next start (presenter.cpp)
        {kAdvPage, "ADV_Agility", "AgilitySdk", false, {}},
        {kAdvPage, "ADV_Masks", "MaskBuffers", false, {}},
        {kAdvPage, "ADV_Omm", "OpacityMicromaps", false, {}}, // next start
        {kAdvPage, "ADV_Ser", "RtSer", false, {}},            // next start
        {kAdvPage, "ADV_Nrc", "RtNrc", false, {}},            // next start
        {kAdvPage, "ADV_Ntc", "NeuralTextures", false, {}},   // next start
        {kAdvPage, "ADV_NtcBc7", "NeuralTexturesBc7", false, {}}, // next start
        {kAdvPage, "ADV_Dlss5", "Dlss5", true, {}}, // applied at the next start (dlss5_slot.h)
        {kHdrPage, "HDR_PaperWhite", "PaperWhite", true, {}}, // applied at once (presenter.cpp)
        {kHdrPage, "HDR_Peak", "PeakBrightness", true, {}},
        {kHdrPage, "HDR_Black", "BlackLevel", true, {}},
    }};
    // Each page's scene while it is (or was last) open: the Effects page opens on top of the
    // PC Settings page, which stays and is used again after Back.
    std::array<uint32_t, kPageCount> g_scenes{};
    // True while the page is being filled: setting a row's selection sends notifications of its
    // own, which must not be read back as the player's choice.
    bool g_filling = false;

    std::string Number(float v)
    {
        char s[32];
        snprintf(s, sizeof(s), "%g", double(v));
        return s;
    }

    // The choices of a list, with the index of the current setting (a value not among the
    // presets, e.g. FrameRateLimit = 100 typed into graphics.ini, is added as its own choice).
    constexpr const char* kNotAvailable = "n/a"; // an HDR row's only item without HDR10 output

    int BuildChoices(Row& row, const Port::Config& c)
    {
        auto& ch = row.choices;
        ch.clear();
        std::string current;
        if (strcmp(row.setting, "FrameRateLimit") == 0)
        {
            ch = {{"Original 30", "original"}, {"Unlimited", "0"}, {"30", "30"}, {"60", "60"}, {"75", "75"},
                  {"120", "120"}, {"144", "144"}, {"165", "165"}, {"240", "240"}};
            current = !c.unlock_fps ? "original" : Number(c.fps_limit);
        }
        else if (strcmp(row.setting, "BackgroundFrameRate") == 0)
        {
            ch = {{"Unlimited", "0"}, {"15", "15"}, {"30", "30"}, {"60", "60"}};
            current = Number(c.background_fps);
        }
        else if (strcmp(row.setting, "Upscaler") == 0)
        {
            // Offered whether or not this build has the SDK; without it the game logs so and
            // draws the scene as before.
            ch = {{"Off", "off"}, {"AMD FSR", "fsr"}, {"Intel XeSS", "xess"}, {"NVIDIA DLSS", "dlss"}};
            current = c.upscaler == Port::Config::Upscaler::Fsr    ? "fsr"
                      : c.upscaler == Port::Config::Upscaler::Xess ? "xess"
                      : c.upscaler == Port::Config::Upscaler::Dlss ? "dlss"
                                                                   : "off";
        }
        else if (strcmp(row.setting, "UpscalerMode") == 0)
        {
            using Mode = Port::Config::UpscalerMode;
            ch = {{"Native", "native"}, {"Quality", "quality"}, {"Balanced", "balanced"}, {"Performance", "performance"},
                  {"Ultra Perf.", "ultraperformance"}};
            current = c.upscaler_mode == Mode::Quality            ? "quality"
                      : c.upscaler_mode == Mode::Balanced         ? "balanced"
                      : c.upscaler_mode == Mode::Performance      ? "performance"
                      : c.upscaler_mode == Mode::UltraPerformance ? "ultraperformance"
                                                                  : "native";
        }
        else if (strcmp(row.setting, "DynamicResolution") == 0)
        {
            // The target frame rate; works with an upscaler on (the Upscaler row).
            ch = {{"Off", "off"}, {"30 fps", "30"}, {"45 fps", "45"}, {"60 fps", "60"}, {"75 fps", "75"},
                  {"90 fps", "90"}, {"120 fps", "120"}, {"144 fps", "144"}, {"165 fps", "165"}};
            current = c.dynamic_res_fps <= 0.0f ? "off" : Number(c.dynamic_res_fps);
        }
        else if (row.page == kInputPage)
        {
            // Values as the owners write them (%g numbers, the presets' names).
            if (strcmp(row.setting, "MouseSensitivity") == 0 || strcmp(row.setting, "GyroSensitivity") == 0)
                for (const float v : {0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f, 4.0f})
                    ch.push_back({"x" + Number(v), Number(v)});
            else if (strcmp(row.setting, "ButtonPrompts") == 0)
                ch = {{"Automatic", "auto"}, {"Xbox", "xbox"}, {"PlayStation", "playstation"}};
            else if (strcmp(row.setting, "Volume") == 0)
                for (int pct = 0; pct <= 100; pct += 10)
                    ch.push_back({std::to_string(pct) + "%", Number(float(pct) / 100.0f)});
            else
                ch = {{"Home theater", "home_theater"}, {"Headphones", "headphones"}, {"Night", "night"}};
            current = Port::GetOwnedSetting(row.setting);
            if (current.empty()) // no owner (the headless runner): shown, but nothing to change
                current = ch.back().value;
        }
        else if (strcmp(row.setting, "ColorFilter") == 0)
        {
            using F = Port::Config::ColorFilter;
            ch = {{"Off", "off"}, {"Protanopia", "protanopia"}, {"Deuteranopia", "deuteranopia"}, {"Tritanopia", "tritanopia"}};
            current = c.color_filter == F::Protanopia     ? "protanopia"
                      : c.color_filter == F::Deuteranopia ? "deuteranopia"
                      : c.color_filter == F::Tritanopia   ? "tritanopia"
                                                          : "off";
        }
        else if (strcmp(row.setting, "SubtitleSize") == 0)
        {
            using S = Port::Config::SubtitleSize;
            ch = {{"Normal", "normal"}, {"Large", "large"}, {"Extra large", "extra_large"}};
            current = c.subtitle_size == S::Large ? "large" : c.subtitle_size == S::ExtraLarge ? "extra_large" : "normal";
        }
        else if (strcmp(row.setting, "AchievementPosition") == 0)
        {
            ch = {{"Bottom centre", "bottom_center"}, {"Bottom left", "bottom_left"}, {"Bottom right", "bottom_right"},
                  {"Top left", "top_left"},           {"Top centre", "top_center"},   {"Top right", "top_right"}};
            static constexpr const char* kNames[] = {"bottom_center", "bottom_left", "bottom_right",
                                                     "top_left",      "top_center",  "top_right"};
            current = kNames[size_t(c.achievement_position)];
        }
        else if (strcmp(row.setting, "RenderTier") == 0)
        {
            ch = {{"Automatic", "auto"}, {"Full (RTX 50)", "full"}, {"Ray traced", "ray_traced"}, {"Raster only", "raster"}};
            static constexpr const char* kNames[] = {"auto", "full", "ray_traced", "raster"};
            current = kNames[size_t(c.render_tier)];
        }
        else if (strcmp(row.setting, "Preset") == 0)
        {
            // Auto shows the level it picks for this GPU (runtime/gpu/graphics_preset.h).
            const std::string level = Port::DetectedLevel();
            ch = {{level.empty() ? "Auto" : "Auto (" + level + ")", "auto"}, {"Ultra", "ultra"}, {"High", "high"},
                  {"Medium", "medium"}, {"Low", "low"}, {"Steam Deck", "steam_deck"}, {"Custom", "custom"}};
            constexpr const char* kValues[] = {"custom", "steam_deck", "auto", "ultra", "high", "medium", "low"}; // Config::Preset order
            current = kValues[size_t(c.preset)];
        }
        else if (strcmp(row.setting, "Dlss5") == 0)
        {
            // Off / On, with what the slot found at start (runtime/gpu/dlss5_slot.h).
            const std::string found = " (" + Port::Dlss5Status() + ")";
            ch = {{"Off" + found, "off"}, {"On" + found, "on"}};
            current = c.dlss5 ? "on" : "off";
        }
        else if (strcmp(row.setting, "DetectedGpu") == 0)
        {
            const std::string gpu = Port::DetectedGpu();
            ch = {{gpu.empty() ? "Unknown" : gpu, kNotAvailable}};
            current = kNotAvailable;
        }
        else if (row.page == kHdrPage)
        {
            // Without HDR10 output the rows offer nothing to choose: one item saying why
            // (greyed out, in effect). Otherwise "Auto" shows the level it stands for now.
            const Port::HdrDisplay hdr = Port::GetHdrDisplay();
            if (!hdr.active)
            {
                ch = {{c.hdr ? "Not in HDR" : "HDR is off", kNotAvailable}};
                current = kNotAvailable;
            }
            else if (strcmp(row.setting, "PaperWhite") == 0)
            {
                ch = {{"Auto (" + Number(std::round(hdr.auto_paper_white)) + ")", "auto"}};
                for (int v : {80, 100, 120, 140, 160, 180, 200, 240, 280, 320, 400, 480})
                    ch.push_back({std::to_string(v), std::to_string(v)});
                current = c.paper_white > 0.0f ? Number(c.paper_white) : "auto";
            }
            else if (strcmp(row.setting, "PeakBrightness") == 0)
            {
                const float pw = c.paper_white > 0.0f ? c.paper_white : hdr.auto_paper_white;
                const float automatic = std::max(std::min(hdr.display_peak, 4.0f * pw), pw);
                ch = {{"Auto (" + Number(std::round(automatic)) + ")", "auto"}};
                for (int v : {300, 400, 500, 600, 700, 800, 1000, 1200, 1500, 2000, 4000, 10000})
                    ch.push_back({std::to_string(v), std::to_string(v)});
                current = c.peak_brightness > 0.0f ? Number(c.peak_brightness) : "auto";
            }
            else
            {
                for (int v = -10; v <= 10; v++)
                    ch.push_back({v == 0 ? "0 (original)" : (v > 0 ? "+" : "") + std::to_string(v), std::to_string(v)});
                current = std::to_string(c.black_level);
            }
        }
        else if (strcmp(row.setting, "LowLatency") == 0)
        {
            // Offered on every GPU: Reflex on NVIDIA's, Anti-Lag 2 on AMD's (Boost = On); no
            // effect on others (logged).
            ch = {{"Off", "off"}, {"On", "on"}, {"On + Boost", "boost"}};
            using Mode = Port::Config::LowLatency;
            current = c.low_latency == Mode::On ? "on" : c.low_latency == Mode::Boost ? "boost" : "off";
        }
        else if (strcmp(row.setting, "FrameGeneration") == 0)
        {
            // Off, then each SDK this GPU runs, at each multiple it allows (the device's probe
            // at start, d3d12_device.cpp ProbeFrameGeneration): FSR and XeSS 2x here, DLSS
            // 2x-4x on an RTX 40/50 (6x where Streamline says).
            const Port::FrameGenSupport support = Port::GetFrameGenSupport();
            ch = {{"Off", "off"}};
            static constexpr const char* kLabels[3] = {"AMD FSR", "Intel XeSS", "NVIDIA DLSS"};
            static constexpr const char* kValues[3] = {"fsr", "xess", "dlss"};
            for (int k = 0; k < 3; k++)
                for (int f : {2, 3, 4, 6})
                    if (f <= support.max_factor[k])
                        ch.push_back({std::string(kLabels[k]) + " " + std::to_string(f) + "x",
                                      std::string(kValues[k]) + "_" + std::to_string(f) + "x"});
            using G = Port::Config::FrameGen;
            current = c.frame_gen == G::Off ? "off"
                                            : std::string(kValues[size_t(c.frame_gen) - 1]) + "_" + std::to_string(c.frame_gen_factor) + "x";
        }
        else
        {
            ch = {{"Display", "auto"}, {"16:10", "16:10"}, {"16:9", "16:9"}, {"21:9", "21:9"}, {"32:9", "32:9"}};
            if (c.aspect <= 0.0f)
                current = "auto";
            else
                for (const Choice& x : ch)
                    if (x.value != "auto" && std::fabs(float(atof(x.value.c_str())) / float(atof(x.value.c_str() + x.value.find(':') + 1)) - c.aspect) < 0.01f)
                        current = x.value;
            if (current.empty())
                current = Number(c.aspect);
        }
        int index = -1;
        for (size_t i = 0; i < ch.size(); i++)
            if (ch[i].value == current)
                index = int(i);
        if (index < 0)
        {
            ch.push_back({current, current});
            index = int(ch.size() - 1);
        }
        return index;
    }

    bool CheckValue(const Row& row, const Port::Config& c)
    {
        if (row.page == kInputPage)
            return Port::GetOwnedSetting(row.setting) == "on";
        if (strcmp(row.setting, "VSync") == 0)
            return c.vsync;
        if (strcmp(row.setting, "Borderless") == 0)
            return c.borderless;
        if (strcmp(row.setting, "PauseOnFocusLoss") == 0)
            return c.pause_on_focus_loss;
        if (strcmp(row.setting, "HeadBob") == 0)
            return c.head_bob;
        if (strcmp(row.setting, "CameraShake") == 0)
            return c.camera_shake;
        if (strcmp(row.setting, "DamageBlur") == 0)
            return c.damage_blur;
        if (strcmp(row.setting, "Bloom") == 0)
            return c.bloom;
        if (strcmp(row.setting, "Letterbox") == 0)
            return c.letterbox;
        if (strcmp(row.setting, "PhotoMode") == 0)
            return c.photo_mode;
        if (strcmp(row.setting, "PerformanceOverlay") == 0)
            return c.performance_overlay;
        if (strcmp(row.setting, "AchievementPopups") == 0)
            return c.achievement_popups;
        if (strcmp(row.setting, "AchievementSound") == 0)
            return c.achievement_sound;
        if (strcmp(row.setting, "RtShadows") == 0)
            return c.rt_shadows;
        if (strcmp(row.setting, "RtAo") == 0)
            return c.rt_ao;
        if (strcmp(row.setting, "RtReflections") == 0)
            return c.rt_reflections;
        if (strcmp(row.setting, "RtGi") == 0)
            return c.rt_gi;
        if (strcmp(row.setting, "RtStaticCache") == 0)
            return c.rt_static_cache;
        if (strcmp(row.setting, "RtRestir") == 0)
            return c.rt_restir;
        if (strcmp(row.setting, "RtNrd") == 0)
            return c.rt_nrd;
        if (strcmp(row.setting, "RtSoftShadows") == 0)
            return c.rt_soft_shadows;
        if (strcmp(row.setting, "RtRayReconstruction") == 0)
            return c.rt_ray_reconstruction;
        if (strcmp(row.setting, "RtRayRegeneration") == 0)
            return c.rt_ray_regeneration;
        if (strcmp(row.setting, "MaterialOverrides") == 0)
            return c.material_overrides;
        if (strcmp(row.setting, "DirectStorage") == 0)
            return c.direct_storage;
        if (strcmp(row.setting, "RtPathTracing") == 0)
            return c.rt_path_tracing;
        if (strcmp(row.setting, "AgilitySdk") == 0)
            return c.agility_sdk;
        if (strcmp(row.setting, "MaskBuffers") == 0)
            return c.mask_buffers;
        if (strcmp(row.setting, "OpacityMicromaps") == 0)
            return c.opacity_micromaps;
        if (strcmp(row.setting, "RtSer") == 0)
            return c.rt_ser;
        if (strcmp(row.setting, "RtNrc") == 0)
            return c.rt_nrc;
        if (strcmp(row.setting, "NeuralTextures") == 0)
            return c.neural_textures;
        if (strcmp(row.setting, "NeuralTexturesBc7") == 0)
            return c.neural_textures_bc7;
        if (strcmp(row.setting, "Backend") == 0)
            return c.backend == Port::Config::GraphicsBackend::Vulkan;
        return c.hdr;
    }

    // A UTF-16 copy of `text` in guest memory, made once per distinct text and kept (the lists
    // hold on to the pointers they are given).
    uint32_t GuestText(const std::string& text, uint8_t* base)
    {
        static std::map<std::string, uint32_t> made;
        if (const auto it = made.find(text); it != made.end())
            return it->second;
        const uint32_t p = GuestMemory::Alloc(uint32_t(text.size() + 1) * 2);
        made[text] = p;
        for (size_t i = 0; p != 0 && i <= text.size(); i++)
            PPC_STORE_U16(p + uint32_t(i) * 2, i < text.size() ? uint16_t(uint8_t(text[i])) : 0);
        return p;
    }

    // Guest scratch for the calls below: below the caller's stack frame, which is free while
    // its code is not running (the same way patches/xui_center.cpp builds its vector).
    struct Scratch
    {
        PPCContext& ctx;
        uint8_t* base;
        uint32_t msg() const { return uint32_t(ctx.r1.u64 - 0x1000); }
        uint32_t data() const { return msg() + 32; }
        uint32_t text() const { return msg() + 64; }

        // Sends `id` with `words` as its data; returns the call's result, data words in `out`.
        uint32_t Send(uint32_t handle, uint32_t id, std::initializer_list<uint32_t> words, uint32_t data_size,
                      uint32_t* out = nullptr, size_t out_count = 0) const
        {
            for (uint32_t i = 0; i < data_size; i += 4)
                PPC_STORE_U32(data() + i, 0);
            uint32_t i = 0;
            for (uint32_t w : words)
                PPC_STORE_U32(data() + 4 * i++, w);
            PPC_STORE_U32(msg() + 0, 20);
            PPC_STORE_U32(msg() + 4, id);
            PPC_STORE_U32(msg() + 8, 0);
            PPC_STORE_U32(msg() + 12, data_size);
            PPC_STORE_U32(msg() + 16, data());
            PPCContext c = ctx;
            c.r1.u64 = ctx.r1.u64 - 0x4000;
            c.r3.u64 = handle;
            c.r4.u64 = msg();
            __imp__sub_82C86090(c, base);
            for (size_t k = 0; k < out_count; k++)
                out[k] = PPC_LOAD_U32(data() + 4 * uint32_t(k));
            return c.r3.u32;
        }

        uint32_t ChildById(uint32_t parent, const char* id) const
        {
            const size_t n = strlen(id);
            for (size_t i = 0; i <= n; i++)
                PPC_STORE_U16(text() + uint32_t(i) * 2, i < n ? uint16_t(id[i]) : 0);
            const uint32_t out = data();
            PPC_STORE_U32(out, 0);
            PPCContext c = ctx;
            c.r1.u64 = ctx.r1.u64 - 0x4000;
            c.r3.u64 = parent;
            c.r4.u64 = text();
            c.r5.u64 = out;
            __imp__sub_82C8E128(c, base);
            return int32_t(c.r3.u32) < 0 ? 0 : PPC_LOAD_U32(out);
        }
    };

    // Select an item of a list and scroll it into view. A choice list shows one item; selecting
    // one that is scrolled out moves the focus to no element, so the item is made the top one
    // first, the way the title's own options do it (sub_829A3300: 2008 set selection, then
    // 2011 set top item when the item is not visible).
    void SelectVisible(const Scratch& s, uint32_t list, int index)
    {
        s.Send(list, kSetTopItem, {uint32_t(index)}, 4);
        s.Send(list, kSetSel, {uint32_t(index)}, 4);
    }

    Row* RowOf(uint32_t handle)
    {
        if (handle == 0)
            return nullptr;
        for (Row& r : g_rows)
            if (r.handle == handle)
                return &r;
        return nullptr;
    }

    bool IsPage(uint32_t handle)
    {
        for (uint32_t scene : g_scenes)
            if (scene != 0 && scene == handle)
                return true;
        return false;
    }

    void Apply(const Row& row, int value)
    {
        if (row.list && row.choices[size_t(value)].value == kNotAvailable)
            return;
        bool ok = true;
        if (row.page == kInputPage)
            ok = Port::SetOwnedSetting(row.setting, row.list ? row.choices[size_t(value)].value : value ? "on" : "off");
        else if (strcmp(row.setting, "Backend") == 0) // a checkbox: Vulkan, or the default D3D12
            ok = Port::SetConfigValue(row.setting, value ? "vulkan" : "d3d12");
        else if (!row.list)
        {
            ok = Port::SetConfigValue(row.setting, value ? "on" : "off");
            if (strcmp(row.setting, "Borderless") == 0)
                Port::RequestBorderless(value != 0);
        }
        else if (strcmp(row.setting, "FrameRateLimit") == 0 && row.choices[size_t(value)].value == "original")
            ok = Port::SetConfigValue("UnlockFrameRate", "off");
        else if (strcmp(row.setting, "FrameRateLimit") == 0)
            ok = Port::SetConfigValue("UnlockFrameRate", "on") && Port::SetConfigValue("FrameRateLimit", row.choices[size_t(value)].value);
        else
            ok = Port::SetConfigValue(row.setting, row.choices[size_t(value)].value);
        LOG_PATCH(INFO, "PC Settings: %s -> %s%s", row.id, row.list ? row.choices[size_t(value)].text.c_str() : (value ? "on" : "off"),
                  ok ? "" : " (not accepted)");
    }

    // Shows the current settings in the rows of `page` and of the PC Settings page, which stays
    // open under it (after a preset wrote them; other pages' handles may be of closed scenes). A
    // list's items stay as they were inserted; a value not among them is left as shown.
    void RefreshPages(const Scratch& s, Page page)
    {
        const Port::Config& c = Port::Config::Get();
        g_filling = true;
        for (Row& row : g_rows)
        {
            if (row.handle == 0 || (row.page != page && row.page != kPcPage))
                continue;
            if (row.list)
            {
                Row now = row;
                const int index = BuildChoices(now, c);
                if (index == row.shown || size_t(index) >= row.choices.size() || now.choices[size_t(index)].value != row.choices[size_t(index)].value)
                    continue;
                row.shown = index;
                SelectVisible(s, row.handle, index);
            }
            else if (const int on = CheckValue(row, c) ? 1 : 0; on != row.shown)
            {
                row.shown = on;
                s.Send(row.handle, kSetCheck, {uint32_t(on)}, 4);
            }
        }
        g_filling = false;
    }

    // Reads one row and applies it if it changed.
    void ReadBack(const Scratch& s, Row& row)
    {
        uint32_t out[2] = {};
        const uint32_t result = row.list ? s.Send(row.handle, kGetSel, {}, 8, out, 2) : s.Send(row.handle, kGetCheck, {}, 4, out, 1);
        const int value = row.list ? int(out[0]) : int(out[0] != 0);
        if (int32_t(result) < 0 || value == row.shown || (row.list && (value < 0 || size_t(value) >= row.choices.size())))
            return;
        row.shown = value;
        Apply(row, value);
        // A preset writes other rows; a row a preset sets makes it Custom (port_config.cpp).
        if (row.page == kEffectsPage || row.page == kRtPage || row.page == kPcPage)
        {
            RefreshPages(s, row.page);
            if (strcmp(row.setting, "Preset") == 0)
                Port::RequestBorderless(Port::Config::Get().borderless); // as the Borderless row does
        }
    }
}

namespace
{
    uint32_t g_pause_menu = 0;         // inGameMenu.xur's scene, the last one created
    uint32_t g_achievements_button = 0; // its Achievements button
} // namespace

void XuiPcSettingsSceneCreated(const std::string& file, uint32_t scene, PPCContext& ctx, uint8_t* base)
{
    if (_stricmp(file.c_str(), "inGameMenu.xur") == 0)
    {
        g_pause_menu = scene;
        g_achievements_button = Scratch{ctx, base}.ChildById(scene, "Achievements");
        if (g_achievements_button == 0)
            LOG_PATCH(WARN, "Pause menu: no Achievements button (menu package not rebuilt?)");
        return;
    }
    int page = 0;
    while (page < kPageCount && _stricmp(file.c_str(), kPageFiles[page]) != 0)
        page++;
    if (page == kPageCount)
        return;
    const Scratch s{ctx, base};
    const Port::Config& c = Port::Config::Get();
    g_scenes[size_t(page)] = scene;
    g_filling = true;
    int found = 0, rows = 0;
    for (Row& row : g_rows)
    {
        if (row.page != page)
            continue;
        rows++;
        row.handle = s.ChildById(scene, row.id);
        if (row.handle == 0)
        {
            LOG_PATCH(WARN, "PC Settings: %s is not on the page", row.id);
            continue;
        }
        found++;
        if (row.list)
        {
            row.shown = BuildChoices(row, c);
            for (Choice& ch : row.choices)
                ch.guest_text = GuestText(ch.text, base);
            s.Send(row.handle, kInsertItems, {0, uint32_t(row.choices.size())}, 8);
            SelectVisible(s, row.handle, row.shown);
        }
        else
        {
            row.shown = CheckValue(row, c) ? 1 : 0;
            s.Send(row.handle, kSetCheck, {uint32_t(row.shown)}, 4);
        }
    }
    g_filling = false;
    LOG_PATCH(INFO, "PC Settings page %s open: %d of %d rows (scene %08X)", kPageFiles[page], found, rows, scene);
}

// XuiSendMessage(r3 handle, r4 XUIMessage*).
PPC_FUNC(sub_82C86090)
{
    const uint32_t handle = ctx.r3.u32, msg = ctx.r4.u32;
    if (msg != 0)
        XuiMenuMessage(handle, PPC_LOAD_U32(msg + 4));
    if (msg != 0 && g_achievements_button != 0 && handle == g_pause_menu && PPC_LOAD_U32(msg + 4) == kNotify)
    {
        const uint32_t data = PPC_LOAD_U32(msg + 16);
        if (data != 0 && PPC_LOAD_U32(data) == kNotifyPress && PPC_LOAD_U32(data + 4) == g_achievements_button)
        {
            LOG_PATCH(INFO, "Pause menu: Achievements pressed");
            if (!Port::AchievementList::IsOpen())
                Port::AchievementList::RequestToggle();
            PPC_STORE_U32(msg + 8, 1); // handled: the title's pause scene has nothing to do
            ctx.r3.u64 = 0;
            return;
        }
    }
    if (msg == 0 || std::all_of(g_scenes.begin(), g_scenes.end(), [](uint32_t s) { return s == 0; }))
    {
        __imp__sub_82C86090(ctx, base);
        return;
    }
    const uint32_t id = PPC_LOAD_U32(msg + 4), data = PPC_LOAD_U32(msg + 16);
    Row* row = RowOf(handle);
    if (row != nullptr && row->list && data != 0)
    {
        if (id == kGetItemCount && PPC_LOAD_U32(data) == 0)
        {
            PPC_STORE_U32(data + 4, uint32_t(row->choices.size()));
            PPC_STORE_U32(msg + 8, 1);
            ctx.r3.u64 = 0;
            return;
        }
        if (id == kGetSourceText)
        {
            const uint32_t item = PPC_LOAD_U32(data);
            if (item < row->choices.size())
            {
                PPC_STORE_U32(data + 12, row->choices[item].guest_text);
                PPC_STORE_U32(msg + 8, 1);
                ctx.r3.u64 = 0;
                return;
            }
        }
        // Left / right on a list that has the focus itself (not one of its items). XuiList
        // moves its selection only for navigation coming from its items (on the Options page
        // the focused item sends 2022 {direction, source} up to the list, which sets the
        // selection), and unhandled, the navigation bubbles up to the page and takes the focus
        // off the row. So it is handled here: selection one step, bHandled set. The list then
        // reports the change with a notification like any other.
        if (id == kNavigate && PPC_LOAD_U32(data + 4) == handle)
        {
            const uint32_t dir = PPC_LOAD_U32(data);
            if (dir == kNavLeft || dir == kNavRight)
            {
                const int next = row->shown + (dir == kNavRight ? 1 : -1);
                if (next >= 0 && size_t(next) < row->choices.size())
                    SelectVisible(Scratch{ctx, base}, handle, next);
                PPC_STORE_U32(msg + 8, 1);
                ctx.r3.u64 = 0;
                return;
            }
        }
    }
    __imp__sub_82C86090(ctx, base);
    // A checkbox pressed (action 1, sent to the page) or a list's selection changed (action 4,
    // sent to the list, then the page): data+0 action, data+4 the row. Only that row is read,
    // so the notifications while the page closes (from its buttons) change nothing.
    if (id == kNotify && !g_filling && IsPage(handle) && data != 0)
    {
        const uint32_t action = PPC_LOAD_U32(data);
        Row* source = RowOf(PPC_LOAD_U32(data + 4));
        if (source != nullptr && g_scenes[source->page] == handle && (action == kNotifyPress || action == kNotifySelChanged))
        {
            const uint64_t result = ctx.r3.u64;
            ReadBack(Scratch{ctx, base}, *source);
            ctx.r3.u64 = result;
        }
    }
}
