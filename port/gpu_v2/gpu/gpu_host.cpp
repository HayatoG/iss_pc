// SPDX-License-Identifier: GPL-2.0-or-later
// Linux: renderer v2 behind this port's GPU library interface (gpu/tlggpu.h). The
// runtime (src/runtime_*.c) calls the tlggpu_* functions; they drive the renderer through its own
// host interface (iss_gpu.h), whose callbacks are the runtime's memory functions.
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <imgui.h>
#include <SDL3/SDL.h>
#include "iss_gpu.h"
#include "tlggpu.h"
#include "common/types.h"
#include "core/memory.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "sdl_window.h"
#include "tlg_overlay.h"
#include "tlg_png.h"
#include "tlg_settings.h"
#include "common/perf_stats.h"

extern "C" {
// runtime_memory.c
void* runtime_memory_backing_view(uintptr_t address, uint64_t size);
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size);
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write);
void runtime_memory_visit(void (*visit)(uint64_t address, uint64_t size, uint8_t* backing));
uint64_t runtime_memory_epoch(void);
uint64_t runtime_memory_lock_shared(void);
void runtime_memory_unlock_shared(void);
typedef void (*RuntimeGpuRange)(uintptr_t address, uint64_t size);
void runtime_memory_set_gpu_hooks(RuntimeGpuRange map, RuntimeGpuRange unmap, RuntimeGpuRange invalidate);
// runtime_kernel.c
uint64_t runtime_process_time_us(void);
uint64_t runtime_tsc_frequency(void);
int32_t* runtime_errno(void);
// runtime.c
void runtime_report(void);
// bridge.cpp
void iss_gpu_install_image(uint64_t image_base);
}

extern Frontend::WindowSDL* g_window;
namespace {
std::string g_title, g_serial, g_user_dir;
std::atomic<uint64_t> g_flips{0};

uint8_t* Backing(uint64_t address, uint64_t size) {
    return static_cast<uint8_t*>(runtime_memory_backing_view(address, size));
}
uint64_t Clamp(uint64_t address, uint64_t size) {
    return runtime_memory_clamp(address, size);
}
void VisitMappings(void (*visit)(uint64_t address, uint64_t size, uint8_t* backing)) {
    runtime_memory_visit(visit);
}
int Protect(uint64_t address, uint64_t size, uint32_t permissions) {
    runtime_memory_gpu_protect(address, size, (permissions & 1) != 0, (permissions & 2) != 0);
    return 1;
}
} // namespace

#ifdef ISS_PGO_GENERATE
// Instrumented build (ISS_PGO=generate, CMakeLists.txt). The game ends through _Exit (IssHostExit,
// the watchdog, a crash), which skips the profile write at exit: write every 30 s and at
// IssHostExit. Clang merges each write into the same file (%m), so the counters restart at zero
// after each one. From driveclub-recomp gpu/shim/bbgpu.cpp (GPL-2.0-or-later).
extern "C" int __llvm_profile_write_file(void);
extern "C" void __llvm_profile_reset_counters(void);
static std::mutex g_pgo_mutex;
static void WriteProfile(const char* why) {
    std::scoped_lock lock{g_pgo_mutex};
    const int status = __llvm_profile_write_file();
    __llvm_profile_reset_counters();
    std::printf("PGO: profile %s (%s)\n", status == 0 ? "written" : "write failed", why);
    std::fflush(stdout);
}
static void StartProfileWriter() {
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            WriteProfile("30 s");
        }
    }).detach();
}
#endif

[[noreturn]] void IssHostExit() {
#ifdef ISS_PGO_GENERATE
    WriteProfile("exit");
#endif
    runtime_report();
    std::fflush(nullptr);
    std::_Exit(0);
}

extern "C" void tlggpu_register_kernel(void) {
    // The renderer registers the kernel event queues itself (bridge.cpp, its init thread).
}

extern "C" void tlggpu_init_headless(const TlgGpuConfig*) {}

extern "C" int tlggpu_init(const TlgGpuConfig* config) {
    g_title = config->title ? config->title : "inFAMOUS Second Son";
    g_serial = config->serial ? config->serial : "CUSA00223";
    g_user_dir = config->user_dir ? config->user_dir : ".";
#ifdef ISS_PGO_GENERATE
    StartProfileWriter();
#endif
    // Mappings made from now on reach the renderer; the existing ones are replayed now (they
    // are registered again, with the renderer, when it starts: MemoryManager::SetRasterizer).
    runtime_memory_set_gpu_hooks(
        [](uintptr_t address, uint64_t size) { iss_gpu_map(address, size, Backing(address, size)); },
        [](uintptr_t address, uint64_t size) {
            if (auto* r = Core::Memory::Instance()->GetRasterizer()) r->UnmapMemory(address, size);
        },
        [](uintptr_t address, uint64_t size) {
            if (auto* r = Core::Memory::Instance()->GetRasterizer()) r->InvalidateMemory(address, size);
        });
    static IssGpuCallbacks callbacks{};
    callbacks.struct_size = sizeof(callbacks);
    callbacks.sdk_version = config->sdk_version;
    callbacks.psf_attributes = config->psf_attributes;
    callbacks.width = static_cast<uint32_t>(config->width);
    callbacks.height = static_cast<uint32_t>(config->height);
    callbacks.serial = g_serial.c_str();
    callbacks.title = g_title.c_str();
    callbacks.user_dir = g_user_dir.c_str();
    callbacks.tsc_frequency = runtime_tsc_frequency;
    callbacks.process_time_us = runtime_process_time_us;
    callbacks.errno_location = runtime_errno;
    callbacks.backing = Backing;
    callbacks.clamp = Clamp;
    callbacks.visit_mappings = VisitMappings;
    callbacks.protect = Protect;
    callbacks.image_base = 0; // tlggpu_set_guest_image
    callbacks.mapping_epoch = runtime_memory_epoch;
    callbacks.mapping_lock_shared = runtime_memory_lock_shared;
    callbacks.mapping_unlock_shared = runtime_memory_unlock_shared;
    TlgSettings::Load(); // tlg.ini: the overlay, the menu and the input settings
    // Initial host window shape follows the requested output, independently of
    // scene scale. The game's actual buffers remain guarded in probe.c.
    const int native_output=TlgSettings::Get().iss_native_output;
    if(native_output>0 && native_output<8){   // same table as src/iss_native_resolution.h
        constexpr uint32_t widths[]={0,1920,2560,3440,3840,5120,2560,3840};
        constexpr uint32_t heights[]={0,1080,1440,1440,2160,1440,1080,1080};
        callbacks.width=widths[native_output];callbacks.height=heights[native_output];
    }
    // The launcher's choices (backports_table.py): TLG_RENDERER=2 picked this renderer, and
    // TLG_NATIVE_PASSES sets ISS_NATIVE_PASSES (off by default: NVIDIA's Linux driver).
    const char* native = std::getenv("ISS_NATIVE_PASSES");
    std::printf("GPU: native passes %s (TLG_NATIVE_PASSES)\n", native && native[0] == '1' ? "on" : "off");
    std::printf("GPU: renderer v2 (gpu_v2)\n");
    return iss_gpu_initialize(&callbacks) == 0 ? 0 : -1;
}

extern "C" void tlggpu_set_guest_image(uintptr_t base, uint64_t) {
    iss_gpu_install_image(base);
}

extern "C" uintptr_t iss_gpu_resolve_nid(const char* nid, size_t length);
extern "C" uintptr_t tlggpu_resolve(const char* scoped_nid) {
    // "NID#library...": the renderer's symbols by NID, as this port's own GPU library does.
    const char* hash = std::strchr(scoped_nid, '#');
    return iss_gpu_resolve_nid(scoped_nid, hash ? size_t(hash - scoped_nid) : std::strlen(scoped_nid));
}

extern "C" int tlggpu_handle_fault(void* ucontext, void* address) {
    return iss_gpu_fault(ucontext, address) ? 1 : 0;
}

extern "C" int tlggpu_cpu_write(void*, const void*, int, uint64_t) {
    return 0; // the runtime writes normally (faults reach tlggpu_handle_fault)
}

extern std::atomic<unsigned long long> g_iss_presented_frames;
extern "C" void tlggpu_frame_counters(TlgGpuFrameCounters* out) {
    *out = {};
    // Frames shown: the scripted route detects gameplay by draws per frame (src/runtime_pad.c).
    // NOTE: "shown" counts PRESENTED frames, including the ones the presenter repeats when the game is slower
    // than the display; it is not the game frame count.
    out->shown = out->presented = g_iss_presented_frames.load(std::memory_order_relaxed);
    // submitted: the frames the game has submitted (one SubmitDone per game frame, Liverpool::SubmitDone). The
    // benchmark route clock (TLG_PAD_FRAMES, runtime_pad.c route_clock_us) counts these: the engine steps a fixed
    // time per game frame, whatever the display repeats. Other readers of this struct only print it (freeze report).
    out->submitted = Common::Perf::GuestFrameCounter().load(std::memory_order_relaxed);
}
namespace Vulkan { extern std::atomic<u64> g_iss_total_draws; }
extern "C" uint64_t tlggpu_total_draws(void) {
    return Vulkan::g_iss_total_draws.load(std::memory_order_relaxed);
}
extern "C" unsigned tlggpu_symbol_count(void) {
    return 1; // nonzero: the renderer provides GnmDriver/VideoOut
}
// The runtime's wait marking (runtime_wait_begin/end: freeze report, TLG_WAIT_STATS). Renderer v2
// used to drop it; since 2026-11-26 (road to 120 FPS) event-queue waits and guest GPU readbacks
// are marked (iss_wait_hook_begin/end), so the wait accounting sees what game threads block on.
static std::atomic<TlgGpuWaitBegin> g_wait_begin{nullptr};
static std::atomic<TlgGpuWaitEnd> g_wait_end{nullptr};
extern "C" void tlggpu_set_wait_hooks(TlgGpuWaitBegin begin, TlgGpuWaitEnd end) {
    g_wait_end.store(end, std::memory_order_release);
    g_wait_begin.store(begin, std::memory_order_release);
}
extern "C" void iss_wait_hook_begin(const char* kind, const void* object, const char* name,
                                    uintptr_t frame) {
    if (const auto begin = g_wait_begin.load(std::memory_order_acquire)) begin(kind, object, name, frame);
}
extern "C" void iss_wait_hook_end(void) {
    // Only after a begin that ran (both set together, end first).
    if (g_wait_begin.load(std::memory_order_acquire))
        if (const auto end = g_wait_end.load(std::memory_order_acquire)) end();
}
extern "C" void tlggpu_note_open(const char*) {}
extern "C" void tlggpu_dump_guest_writes(void*) {}

// This port's overlay (gpu/ours/tlg_overlay.cpp): text entry, save dialogs, notices, guides.
extern "C" int tlggpu_text_input_begin(const char* initial, const char* prompt) {
    if (!g_window) return 0;
    g_window->BeginTextInput(initial ? initial : "", prompt ? prompt : "Text");
    return 1;
}
extern "C" int tlggpu_text_input_poll(char* out, uint64_t size) {
    if (!g_window) return 2;
    std::string text;
    const int state = g_window->PollTextInput(text);
    if (size) {
        const size_t n = std::min<size_t>(text.size(), size - 1);
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return state;
}
static TlgOverlay::SaveRow SaveRowOf(const TlgSaveEntry& entry) {
    TlgOverlay::SaveRow row;
    row.title = entry.title ? entry.title : "";
    row.subtitle = entry.subtitle ? entry.subtitle : "";
    row.detail = entry.detail ? entry.detail : "";
    row.mtime = entry.mtime;
    row.bytes = entry.bytes;
    row.is_new = entry.is_new != 0;
    return row;
}
static TlgPng::Image SavePicture(const char* path) {
    TlgPng::Image picture;
    if (path) TlgPng::LoadRgba(path, picture);
    return picture;
}
extern "C" int tlggpu_save_list_begin(int kind, const TlgSaveEntry* entries, int count, int focus) {
    if (!g_window || count <= 0 || !entries) return 0;
    std::vector<TlgOverlay::SaveRow> rows;
    std::vector<TlgPng::Image> pictures;
    for (int i = 0; i < count; ++i) {
        rows.push_back(SaveRowOf(entries[i]));
        pictures.push_back(SavePicture(entries[i].icon));
    }
    TlgOverlay::BeginSaveList(kind, std::move(rows), std::move(pictures), focus);
    return 1;
}
extern "C" int tlggpu_save_list_poll(void) { return TlgOverlay::PollSaveList(); }
extern "C" int tlggpu_save_message_begin(int kind, int code, uint64_t value, const char* text,
                                         int buttons, const TlgSaveEntry* entry) {
    if (!g_window) return 0;
    TlgOverlay::SaveRow row;
    if (entry) row = SaveRowOf(*entry);
    TlgOverlay::BeginSaveMessage(kind, code, value, text ? text : "", buttons, entry ? &row : nullptr,
                                 SavePicture(entry ? entry->icon : nullptr));
    return 1;
}
extern "C" int tlggpu_save_message_poll(void) { return TlgOverlay::PollSaveMessage(); }
extern "C" void tlggpu_save_dialog_close(void) { TlgOverlay::CloseSaveDialog(); }
extern "C" void tlggpu_save_progress(int kind, int active, int percent, const char* text) {
    if (g_window) TlgOverlay::SaveProgress(kind, active, percent, text);
}
extern "C" float tlggpu_sensor_aim_scale(void) {
    return float(TlgSettings::Get().sensor_aim.load()) / 100.0f;
}
extern "C" void tlggpu_graffiti_guide(int force) {
    if (g_window) TlgOverlay::ShowGraffitiGuide(force != 0);
}
extern "C" void tlggpu_save_toast(int kind) {
    if (g_window) TlgOverlay::SaveToast(kind);
}
extern "C" int tlggpu_overlay_captures_input(void) { return TlgOverlay::CapturesInput() ? 1 : 0; }
extern "C" void tlggpu_overlay_notice(const char* text, float seconds) {
    TlgOverlay::Notice(text ? text : "", seconds);
}
// The benchmark panel (scripts/benchmark, runtime_pad.c): this renderer shares the port's overlay
// (gpu/shim/tlg_overlay.cpp), so the progress goes to the same panel as in the classic renderer.
extern "C" void tlggpu_bench_status(int state, float progress, const char* scene, const char* title) {
    TlgOverlay::SetBench(state, progress, scene ? scene : "", title ? title : "");
}
extern "C" void tlggpu_input_settings(TlgGpuInputSettings* out) {
    const auto& s = TlgSettings::Get();
    out->mouse_enabled = s.mouse_enabled ? 1 : 0;
    out->invert_y = s.mouse_invert_y ? 1 : 0;
    out->rumble = s.rumble ? 1 : 0;
    out->sensitivity = s.mouse_sensitivity;
    std::snprintf(out->key_map, sizeof(out->key_map), "%s", s.key_map.c_str());
    std::snprintf(out->key_binds, sizeof(out->key_binds), "%s", TlgSettings::KeyBinds().c_str());
}
extern "C" void tlggpu_mouse_pad_hud(int active, float x, float y, int touching, int clicking) {
    TlgOverlay::SetMousePad(active != 0, x, y, touching != 0, clicking != 0);
}
// tlggpu_mouse_take: window.cpp (the game's mouse, as in this port's renderer).

// The Windows save dialog (save_dialog_ui.cpp, XInput) is left out: the window and the
// presenter find no dialog up.
namespace iss::save_ui {
bool Active() { return false; }
void Draw(float, float, float) {}
void LoadFonts(ImGuiIO&) {}
bool OnEvent(const SDL_Event&) { return false; }
} // namespace iss::save_ui

