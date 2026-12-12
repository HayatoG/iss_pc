// SPDX-License-Identifier: GPL-2.0-or-later
// tlg: user settings changed at run time from the in-game menu (tlg_overlay.h) and kept
// in tlg.ini (TLG_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once
#include "tlg_perf_stats.h"

#include "../../src/cheat_hook.h"

#include <atomic>
#include <string>
#include <cstdint>

namespace TlgSettings {

enum Upscaler : int { UpscalerOff = 0, UpscalerFsr3 = 1, UpscalerFsr4 = 2, UpscalerFsr411 = 3,
                      UpscalerTaa = 4, UpscalerDlss = 5, UpscalerCount };
/// FSR 4 v07 or FSR 4.1.1: the same inputs, settings and placement in the frame.
inline bool IsFsr4(int upscaler) {
    return upscaler == UpscalerFsr4 || upscaler == UpscalerFsr411;
}
enum Preset : int { NativeAA = 0, Quality, Balanced, Performance, UltraPerformance, PresetCount };
enum DebugView : int { DebugNone = 0, DebugReactive = 1, DebugMotion = 2, DebugViewCount };

/// Live output resolutions: the upscaler's output and the UI host targets.
inline constexpr int OutputWidths[] = {1280, 1920, 2560, 3840};
inline constexpr int OutputHeights[] = {720, 1080, 1440, 2160};
inline constexpr int OutputCount = 4;
inline constexpr int OutputDefault = 1; ///< 1920x1080, the game's own size

inline constexpr int kBackportPrefs = 32;
/// A/B switches read once at start (recompiler_toggles.h, device creation); tlg.ini keys.
inline constexpr const char* kExtraKeys[] = {"wqm", "lds_small", "lds_multi", "lds_readlane",
                                             "lane_divergence", "rfl_all", "block1d", "bc_tiny",
                                             "no_msaa", "dynamic_stride"};
inline constexpr int kExtraPrefs = sizeof(kExtraKeys) / sizeof(kExtraKeys[0]);

struct Values {
    // Native scene dimensions, applied once at startup; independent of output upscaling.
    std::atomic<int> iss_native_output{0}, iss_native_percent{100};
    std::atomic<bool> iss_native_hud_edges{true};  // 2026-11-07: HUD at screen edges by default
    /// FSR 3.1 temporal upscaling of the inFAMOUS image (renderer v2, gpu_v2/gpu/iss_temporal_upscaler.h). Read
    /// per frame; with it off the renderer behaves as before. Needs the game hooks (src/iss_temporal_hook.h).
    std::atomic<bool> iss_temporal{false};
    /// Off / no object motion, as the launcher's ISS_UPSCALER=off and ISS_OBJECT_MOTION=0 set
    /// them: a direct run (run.sh, the probe) must not pay the native-AA FSR 3 render and the
    /// ~10% object motion cost (jitter only matters while an upscaler runs).
    std::atomic<int> upscaler{UpscalerOff};
    std::atomic<int> preset{NativeAA};
    std::atomic<bool> sharpen{true};
    std::atomic<float> sharpness{0.3f};
    std::atomic<bool> jitter{true};
    std::atomic<bool> reactive{false};
    std::atomic<bool> object_motion{false};
    std::atomic<float> reactive_scale{1.0f};
    std::atomic<float> reactive_threshold{0.2f};
    std::atomic<float> reactive_max{0.9f};
    std::atomic<int> debug_view{DebugNone};
    std::atomic<bool> show_fps{false};
    /// Sensor mode's aiming speed (the graffiti cursor), percent of the default: 25..200.
    std::atomic<int> sensor_aim{100};
    /// The graffiti guide was shown once; the menu's Controls tab opens it again.
    std::atomic<bool> graffiti_guide_seen{false};
    /// Performance overlay (tlg_perf_stats.h): items shown, font size and background opacity
    /// in percent, corner (0 top left, 1 top right, 2 bottom left, 3 bottom right), layout
    /// (0 one line, 1 one item per line). menu_tab: the menu's last tab.
    std::atomic<unsigned> overlay_items{TlgPerfStats::DefaultItems};
    std::atomic<int> overlay_scale{100}, overlay_corner{1}, overlay_opacity{50}, overlay_layout{0};
    std::atomic<int> menu_tab{0};
    std::atomic<float> red_orb_multiplier{1.0f};
    std::atomic<bool> red_orbs_supported{false};
    /// Damage and orb pickup multipliers (src/damage_hook.h, src/orb_hook.h), 0.1x to 100x.
    /// The game's code reads these floats directly.
    std::atomic<float> damage_dealt{1.0f}, damage_taken{1.0f};
    std::atomic<float> green_orb_multiplier{1.0f}, blue_orb_multiplier{1.0f}, gold_orb_multiplier{1.0f};
    std::atomic<bool> damage_supported{false}, orb_pickup_supported{false};
    std::atomic<bool> cheats[TLG_CHEAT_COUNT]{};
    std::atomic<uint32_t> cheats_supported{0};
    /// Damage hook (src/actor_hook.h): enemy health bar, off by default.
    std::atomic<bool> enemy_health_bar{false};
    std::atomic<bool> actor_watch_supported{false};
    // Graphics (tlg_graphics.h). Live: applied on the next frame.
    std::atomic<int> display_mode{0};
    // Vulkan reports actual acquisition, rather than inferring exclusivity from a window flag.
    std::atomic<int> exclusive_status{0}; // 0 off, 1 waiting, 2 acquired, -1 unavailable
    std::atomic<const char*> exclusive_problem{nullptr};
    std::atomic<bool> vsync{true};
    /// Adaptive VSync (renderer v2, 2026-11-05, off by default): the display's FifoRelaxed mode,
    /// where a late frame is shown at once instead of waiting a whole extra refresh. For GPUs
    /// without Mailbox that run near 30/60 FPS. Live; TLG_PRESENT_MODE still overrides it.
    std::atomic<bool> vsync_relaxed{false};
    /// HDR boost (renderer v2, 2026-11-20, off by default): lifts the game's HDR shadows and
    /// midtones (vk_presenter.cpp / post_process.frag) by hdr_boost_strength percent (110..300).
    /// Only acts while the game outputs HDR10. Live. ISS_HDR_BOOST still overrides both.
    std::atomic<bool> hdr_boost{false};
    std::atomic<int> hdr_boost_strength{150};
    /// 60 by default (2026-11-05): renderer v2 now applies it (videoout_driver.cpp), and evenly
    /// paced 60 FPS measured far steadier in fights than uncapped (3% vs 30-53% frame jumps).
    std::atomic<int> fps_limit{60};
    /// Off by default (2026-10-16): a draw whose pipeline was still compiling was skipped, and the
    /// object vanished for a frame (grey flashes when the camera turns). Measured in the city with the
    /// first-run cache: 0 skipped draws against 85, same FPS, better worst frame (67 ms against 117).
    std::atomic<bool> async_shaders{false};
    std::atomic<bool> fsr1{false};
    std::atomic<bool> rcas{true};
    std::atomic<int> rcas_strength{60};
    /// Set by the presenter: sharpening ran on the last frame (it needs FSR 1 when the game's
    /// image is smaller than the window).
    std::atomic<bool> rcas_applied{false};
    /// Set by the presenter: the game's image and the window it is shown in, in pixels.
    std::atomic<int> image_width{0}, image_height{0}, window_width{0}, window_height{0};
    std::atomic<int> frames_queued{1};
    // Startup: run.py turns them into patches and environment variables; "Apply and restart".
    std::atomic<int> render_resolution{0};
    std::atomic<int> engine_fps{120};
    std::atomic<bool> deferred_readback{true};
    std::atomic<bool> stale_readback{false};
    /// Set before an "Apply and restart"; cleared once the new launch shows the game. run.py
    /// restores the previous startup options when a launch never cleared it.
    std::atomic<bool> restart_unconfirmed{false};
    int startup_render_resolution = 0, startup_engine_fps = 120;
    /// The engine rate this launch really runs at (run.py's TLG_ENGINE_FPS): 60 when the frame
    /// rate patch does not apply to this game build.
    std::atomic<int> applied_engine_fps{120};
    bool startup_deferred_readback = true, startup_stale_readback = false;
    // FSR 4 checks (menu): the provider's auto exposure, the jitter sign it is given.
    std::atomic<bool> fsr4_auto_exposure{true};
    std::atomic<bool> fsr4_invert_jitter{false};
    std::atomic<int> active_render_width{1920}, active_render_height{1080};
    std::atomic<int> output_res{OutputDefault}; ///< index into OutputWidths
    /// Live resolution and preset changes (run.sh): 0 off by default (startup patch, fastest
    /// on the Steam Deck and older GPUs), -1 auto (strong discrete GPUs), 1 on. On restart.
    std::atomic<int> live_resolution{0};
    /// Why FSR 4 cannot run (assets, device features), or null. Set by the renderer.
    std::atomic<const char*> fsr4_problem{nullptr};
    std::atomic<bool> fsr4_supported{false}, fsr411_supported{false};
    /// DLSS (tlg_dlss.dll, NVIDIA RTX) is ready, or why not (null before the device exists).
    std::atomic<bool> dlss_supported{false};
    std::atomic<const char*> dlss_problem{nullptr};

    /// Fix switches that apply on the next start (the launcher turns them into TLG_BPnn /
    /// TLG_<NAME> variables): bp01..bp32 and the A/B keys of ExtraKeys(). -1 = not in tlg.ini
    /// (the built-in default), 0 / 1 = chosen. Kept so Save() does not drop what the launcher wrote.
    std::atomic<int> backport_pref[kBackportPrefs];
    std::atomic<int> extra_pref[kExtraPrefs];
    Values() {
        for (auto& p : backport_pref) p = -1;
        for (auto& p : extra_pref) p = -1;
    }

    /// Startup settings for the explicit TLG_RENDER_RES compatibility patch only.
    int startup_preset = NativeAA;
    int startup_upscaler = UpscalerFsr3;
    bool startup_object_motion = true;
    int startup_output_res = OutputDefault;
    int startup_live_resolution = 0;

    // Draw distance (tlg_view.h, src/view_hook.h; inFAMOUS 1.07 only, view_supported). Live:
    // the LOD values on the next frame, the clip planes for cameras the game creates afterwards.
    std::atomic<float> lod_scale{1.0f}, region_lod{1.0f}, region_fade{1.0f};
    std::atomic<float> near_clip{10.0f}, far_clip{1.0e7f};
    std::atomic<float> lod_bands[6]{400.0f, 750.0f, 1500.0f, 3500.0f, 6000.0f, 15000.0f};
    std::atomic<bool> view_supported{false};
    /// The game's dynamic-quality object/particle culling (tlg_view.cpp, view_hook.h column +0x10):
    /// 0 the game's own, 1 never drop objects, 2 start dropping them at level 11 (performance).
    std::atomic<int> dyn_cull{0};
    /// Percent of the game's 24 MB / 10 MB draw list budgets (25..100). Read once at start: it patches code.
    std::atomic<int> draw_budget{100};
    /// Lowest dynamic quality level the game may use (0..14; 1 by default, 0 = the game's own ladder). Live.
    std::atomic<int> quality_floor{1};
    /// Frame rate the automatic quality aims for (tlg_quality.h); 0 = off. Live.
    std::atomic<int> quality_target_fps{0};
    /// Extra texture LOD bias of the game's draws (vk_rasterizer.cpp), any game.
    std::atomic<float> mip_lod_bias{0.0f};

    // Mouse and keyboard (src/runtime_pad.c through tlggpu_input_settings; native direct aim):
    // the mouse turns the camera (right stick). Live from the menu.
    std::atomic<bool> mouse_enabled{true}, mouse_invert_y{false};
    /// Controller vibration (src/runtime_pad.c pad_vibration). Live from the menu.
    std::atomic<bool> rumble{true};
    std::atomic<float> mouse_sensitivity{1.0f};
    /// Keyboard and mouse button remap (TLG_KEY_MAP syntax); written by Load only, read once.
    std::string key_map;
    // Append experimental settings so established renderer field offsets stay stable.
    std::atomic<int> iss_native_ui_16_9{0};  // 2026-11-07: UI canvas of the screen's own shape by default
    /// Upscaler behind iss_temporal (renderer v2): 0 FSR 3.1, 1 NVIDIA DLSS. DLSS needs a bridge DLL and the
    /// player's own nvngx_dlss.dll (iss_temporal_dlss.h); without them the renderer uses FSR 3.1. Read at start.
    std::atomic<int> iss_temporal_backend{0};
    /// Internal resolution behind iss_temporal: 0 as iss_native_percent says (100% = anti-aliasing at the output
    /// size), 1 Quality 1.5x, 2 Balanced 1.7x, 3 Performance 2x, 4 Ultra performance 3x. Needs iss_native_output.
    /// Read at start by the game side (src/iss_native_resolution.h).
    std::atomic<int> iss_temporal_mode{0};
    /// Folder with the player's nvngx_dlss.dll (and tlg_dlss.dll when it is not next to the executable). Empty:
    /// <user data>/dlss, then the executable's folder. Written by Load only, read at start.
    std::string dlss_dll_dir;
    std::atomic<bool> iss_unlimited_smoke_dash{false};
    std::atomic<bool> iss_power_switch_enabled{true};
    std::atomic<int> iss_power_keys[4]{62,63,64,65}; // SDL F5/F6/F7/F8
    std::atomic<bool> iss_power_instant{true};
    std::atomic<bool> iss_pad_speaker{true}; // controller-speaker sounds on/off (Insert > Controls)
    std::atomic<float> iss_power_glow{2.04f};
    /// In-game keyboard & mouse bindings (tlg.ini key_binds, TLG_KEY_MAP syntax, only what differs from
    /// the defaults). Changed by the menu while the game reads it: use KeyBinds()/SetKeyBinds().
    std::string key_binds;
};

Values& Get();
/// Thread-safe access to Values::key_binds (the bindings window writes it, the pad thread reads it).
std::string KeyBinds();
void SetKeyBinds(const std::string& value);

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// Checks the loaded choice before the first frame; unsupported FSR 4 uses FSR 3.1.
void ConfigureUpscalerSupport(bool fsr4, bool fsr411);
/// After device creation: DLSS availability; a DLSS setting falls back to FSR 3.1 without it.
void ConfigureDlssSupport(bool available, const char* problem);
/// Startup-patched scene dimensions cannot change until run.sh prepares a new image.
bool FixedRenderSession();
int RenderPreset();
bool ResolutionNeedsRestart();
/// A startup graphics option differs from the one this launch started with.
bool GraphicsNeedRestart();
/// Writes the file (menu changes).
void Save();
// Writes only the Smoke preference atomically; false leaves preference/runtime unchanged.
bool SaveUnlimitedSmokeDash(bool enabled);

/// Render resolution divisor of a preset (1.0 native, 1.5 quality, ...).
float PresetScale(int preset);
const char* PresetName(int preset);
const char* UpscalerName(int upscaler);

} // namespace TlgSettings
