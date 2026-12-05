// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <cstdlib>
#include <limits>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "tlg_settings.h"
#include "tlg_graphics.h"
#include "swapchain_policy.h"
#include "swapchain_drain.h"
#include "iss_frame_log.h"
#include "iss_frame_boundary.h"

void iss::frame_log::Boundary(int kind) {
    BoundaryImpl(kind);
}
#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif
#include <array>
#include <atomic>

namespace Vulkan {
extern bool g_iss_full_screen_exclusive;
extern std::atomic<u64> g_iss_gpu_busy_ns; // vk_scheduler.cpp: GPU busy time since the last report

// Adapted from axylpup/shadPS4 second-son-v1.1, 5e96c249 + f6f32614:
// mark the drain point under queue-submit serialization, wait OUTSIDE that
// lock so a later submission can satisfy earlier semaphore dependencies.
static vk::Result WaitForSwapchainIdle(const Instance& instance){
    const auto device=instance.GetDevice();
    const std::array queues={instance.GetPresentQueue(),instance.GetGraphicsQueue()};
    const unsigned count=queues[0]==queues[1]?1:2;
    std::array<vk::Fence,2> fences{};
    vk::Result result=vk::Result::eSuccess;
    unsigned submitted=0;
    for(unsigned i=0;i<count;i++){
        const auto created=device.createFence({});result=created.result;fences[i]=created.value;
        if(result!=vk::Result::eSuccess)break;
    }
    SubmitPresentationDrain(Scheduler::submit_mutex,[&]{
      if(result==vk::Result::eSuccess){
        for(unsigned i=0;i<count;i++){
            result=queues[i].submit(nullptr,fences[i]);
            if(result!=vk::Result::eSuccess)break;
            ++submitted;
        }
      }
    },[&]{if(submitted){
        const auto waited=device.waitForFences({submitted,fences.data()},true,std::numeric_limits<u64>::max());
        if(waited!=vk::Result::eSuccess)result=waited;
    }});
    for(auto fence:fences)if(fence)device.destroyFence(fence);
    return result;
}

void Swapchain::ReleaseExclusive(){
#ifdef _WIN32
    if(exclusive_active && swapchain){
        auto release=reinterpret_cast<PFN_vkReleaseFullScreenExclusiveModeEXT>(instance.GetDevice().getProcAddr("vkReleaseFullScreenExclusiveModeEXT"));
        if(release){const auto result=release(instance.GetDevice(),swapchain);
            std::fprintf(stderr,"EXCLUSIVE release result=%d\n",int(result));}
    }
#endif
    exclusive_active=false;
    exclusive_attempts=0;exclusive_retry_ns=0;
    if(exclusive_configured)TlgSettings::Get().exclusive_status=1;
}

bool Swapchain::SyncExclusiveState(){
    const bool wanted=window.WantsExclusive();
    if(wanted!=exclusive_requested)needs_recreation=true;
    // Adaptive VSync toggled in the menu: the present mode is chosen at swapchain creation.
    static bool relaxed_seen=TlgSettings::Get().vsync_relaxed.load(std::memory_order_relaxed);
    if(const bool relaxed=TlgSettings::Get().vsync_relaxed.load(std::memory_order_relaxed);relaxed!=relaxed_seen){
        relaxed_seen=relaxed;needs_recreation=true;
    }
    if(!window.CanPresent()){
        ReleaseExclusive();return false;
    }
    if(!wanted && exclusive_active)ReleaseExclusive();
#ifdef _WIN32
    if(exclusive_configured && wanted && !exclusive_active && !needs_recreation){
        if(TlgSettings::Get().display_mode!=TlgGraphics::ExclusiveFullscreen)return false;
        const u64 now=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if(now>=exclusive_retry_ns){
            exclusive_retry_ns=now+1000000000ull;
            if(exclusive_attempts==0){
                const HWND hwnd=static_cast<HWND>(window.GetWindowInfo().render_surface);
                RECT client{};POINT origin{};MONITORINFO monitor{sizeof(MONITORINFO)};
                GetClientRect(hwnd,&client);ClientToScreen(hwnd,&origin);
                GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor);
                std::fprintf(stderr,"EXCLUSIVE geometry client=%ld,%ld %ldx%ld monitor=%ld,%ld %ldx%ld foreground=%d topmost=%d\n",
                    origin.x,origin.y,client.right,client.bottom,monitor.rcMonitor.left,monitor.rcMonitor.top,
                    monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top,
                    int(GetForegroundWindow()==hwnd),int(bool(GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)));
            }
            auto acquire=reinterpret_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(instance.GetDevice().getProcAddr("vkAcquireFullScreenExclusiveModeEXT"));
            const auto result=acquire?acquire(instance.GetDevice(),swapchain):VK_ERROR_EXTENSION_NOT_PRESENT;
            ++exclusive_attempts;
            exclusive_active=result==VK_SUCCESS;
            TlgSettings::Get().exclusive_status=exclusive_active?2:1;
            TlgSettings::Get().exclusive_problem=exclusive_active?nullptr:"Waiting for exclusive ownership; presentation paused until acquired";
            std::fprintf(stderr,"EXCLUSIVE acquire result=%d active=%d\n",int(result),int(exclusive_active));
            const auto action=WsiPolicy::ExclusiveAcquire(result,exclusive_attempts);
            ASSERT_MSG(action!=WsiPolicy::Action::Fatal,"Device lost during exclusive acquisition");
            if(action==WsiPolicy::Action::Fallback){
                TlgSettings::Get().exclusive_status=-1;
                TlgSettings::Get().exclusive_problem="Driver refused exclusive ownership; returned to Borderless";
                TlgSettings::Get().display_mode=TlgGraphics::Borderless;
                std::fprintf(stderr,"EXCLUSIVE acquisition refused after %u attempts; returning to Borderless\n",exclusive_attempts);
                return false;
            }
        }
    }
#endif
    return WsiPolicy::CanPresentExclusive(exclusive_configured,wanted,exclusive_active);
}

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_}, surface{CreateSurface(instance.GetInstance(), window)} {
    FindPresentFormat();
    FindPresentMode();

    Create(window.GetWidth(), window.GetHeight());
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    Destroy();
    instance.GetInstance().destroySurfaceKHR(surface);
}

void Swapchain::Create(u32 width_, u32 height_) {
    width = width_;
    height = height_;
    needs_recreation = false;

    Destroy();

    SetSurfaceProperties();
    // The standalone Win32 probe reproduces exclusive acquisition refusal
    // with Mailbox on this driver, while FIFO acquires successfully. Keep the
    // user's normal presentation policy outside explicit exclusive mode.
    FindPresentMode();
    if(window.WantsExclusive())present_mode=vk::PresentModeKHR::eFifo;

    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? SURFACE_FORMAT_HDR : surface_format;
    vk::SwapchainCreateInfoKHR swapchain_info = {
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = nullptr,
    };

    exclusive_requested=window.WantsExclusive();exclusive_configured=false;exclusive_retry_ns=0;exclusive_attempts=0;
#ifdef _WIN32
    VkSurfaceFullScreenExclusiveWin32InfoEXT monitor_info{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT};
    VkSurfaceFullScreenExclusiveInfoEXT mode_info{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
    mode_info.fullScreenExclusive=VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
    mode_info.pNext=&monitor_info;
    if(exclusive_requested && g_iss_full_screen_exclusive){
        const HWND hwnd=static_cast<HWND>(window.GetWindowInfo().render_surface);
        monitor_info.hmonitor=MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST);
        VkPhysicalDeviceSurfaceInfo2KHR surface_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
        surface_info.surface=surface;surface_info.pNext=&mode_info;
        VkSurfaceCapabilitiesFullScreenExclusiveEXT exclusive_caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT};
        VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};caps.pNext=&exclusive_caps;
        auto query=reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(instance.GetInstance().getProcAddr("vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
        if(query && query(instance.GetPhysicalDevice(),&surface_info,&caps)==VK_SUCCESS && exclusive_caps.fullScreenExclusiveSupported){
            swapchain_info.pNext=&mode_info;exclusive_configured=true;
        }
    }
#endif
    if(exclusive_requested && !exclusive_configured){
        TlgSettings::Get().exclusive_status=-1;
        TlgSettings::Get().exclusive_problem="Exclusive presentation is unsupported on this surface; returned to Borderless";
        TlgSettings::Get().display_mode=TlgGraphics::Borderless;
        std::fprintf(stderr,"EXCLUSIVE refused: driver/surface unavailable; requesting Borderless\n");
    }else if(exclusive_configured){TlgSettings::Get().exclusive_status=1;}
    else if(TlgSettings::Get().exclusive_status!=-1)TlgSettings::Get().exclusive_status=0;

    auto [swapchain_result, chain] = instance.GetDevice().createSwapchainKHR(swapchain_info);
    if(swapchain_result!=vk::Result::eSuccess && exclusive_configured){
        std::fprintf(stderr,"EXCLUSIVE swapchain refused: %s; retrying standard presentation\n",vk::to_string(swapchain_result).c_str());
        exclusive_configured=false;swapchain_info.pNext=nullptr;
        TlgSettings::Get().exclusive_status=-1;
        TlgSettings::Get().exclusive_problem="Driver refused exclusive swapchain; returned to Borderless";
        TlgSettings::Get().display_mode=TlgGraphics::Borderless;
        const auto retry=instance.GetDevice().createSwapchainKHR(swapchain_info);
        swapchain_result=retry.result;chain=retry.value;
    }
    ASSERT_MSG(swapchain_result == vk::Result::eSuccess, "Failed to create swapchain: {}",
               vk::to_string(swapchain_result));
    swapchain = chain;

    SetupImages();
    RefreshSemaphores();
}

void Swapchain::Recreate(u32 width_, u32 height_) {
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width_, height_,
              needs_hdr);
    Create(width_, height_);
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    auto result = WaitForSwapchainIdle(instance);
    if (result != vk::Result::eSuccess) {
        LOG_WARNING(ImGui, "Failed to wait for Vulkan device idle on mode change: {}",
                    vk::to_string(result));
    }

    needs_hdr = hdr;
    Recreate(width, height);
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? SURFACE_FORMAT_HDR.format
                                                 : surface_format.format);
}

// iss: the present submit shares the one graphics queue with the game's work. Its wait on the
// acquire semaphore holds that queue until the presentation engine gives the image back (up to a
// display refresh), and the game's compute queued behind it waits too (the label the game thread
// spins on: the 26 ms vsync misses at 75 Hz). The present thread waits for the image instead (an
// acquire fence), so the semaphore is already signaled when the submit reaches the queue
// (ISS_PRESENT_ACQUIRE_FENCE=0 off). The image comes back ~10.5 ms after the acquire returns;
// city at 75 Hz, frames >25 ms: 17.9 -> 2.7 a minute, p99 21.9 -> 16.8 ms.
// PRESENT_ACQUIRE lines (every 15 s) give the CPU time spent in each part.
namespace {
struct AcquireStats {
    u64 window_start = 0, count = 0, call_ns = 0, fence_ns = 0, fence_max = 0;
    u64 over1 = 0, over5 = 0, over10 = 0;
};
AcquireStats acquire_stats;
u64 NowNs() {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
                   .count());
}
} // namespace

bool Swapchain::AcquireNextImage() {
    static const bool use_fence = [] {
        const char* p = std::getenv("ISS_PRESENT_ACQUIRE_FENCE");
        return !p || p[0] != '0';
    }();
    vk::Device device = instance.GetDevice();
    if (use_fence && !acquire_fence) {
        auto [fence_result, fence] = device.createFence({});
        ASSERT_MSG(fence_result == vk::Result::eSuccess, "Failed to create the acquire fence");
        acquire_fence = fence;
    }
    const u64 start = NowNs();
    iss::frame_log::Frame(start, [this] { return instance.GetDeviceMemoryUsage(); });
    vk::Result result = device.acquireNextImageKHR(
        swapchain, 100000000ull, image_acquired[frame_index],
        use_fence ? acquire_fence : VK_NULL_HANDLE, &image_index);
    const u64 called = NowNs();
    u64 fenced = called;
    if (use_fence &&
        (result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR)) {
        const auto wait_result =
            device.waitForFences(acquire_fence, true, std::numeric_limits<u64>::max());
        ASSERT_MSG(wait_result == vk::Result::eSuccess, "Acquire fence wait failed: {}",
                   vk::to_string(wait_result));
        const auto reset_result = device.resetFences(acquire_fence);
        ASSERT_MSG(reset_result == vk::Result::eSuccess, "Acquire fence reset failed");
        fenced = NowNs();
    }
    {
        auto& s = acquire_stats;
        if (!s.window_start) {
            s.window_start = start;
        }
        const u64 waited = fenced - called;
        ++s.count;
        s.call_ns += called - start;
        s.fence_ns += waited;
        s.fence_max = std::max(s.fence_max, waited);
        s.over1 += waited > 1'000'000;
        s.over5 += waited > 5'000'000;
        s.over10 += waited > 10'000'000;
        // Time between shown frames in 1 ms steps (the last step: 200 ms or more), for the slowest
        // frames of the window (2026-11-24, launcher "Your last session"): one counter per frame.
        static std::array<u32, 201> pace{};
        static u64 last_shown = 0;
        if (last_shown && start > last_shown) {
            ++pace[std::min<u64>((start - last_shown) / 1'000'000, pace.size() - 1)];
        }
        last_shown = start;
        if (fenced - s.window_start >= 15'000'000'000ull) {
            std::fprintf(stdout,
                         "PRESENT_ACQUIRE fence=%d count=%llu call_ms=%.3f fence_avg_ms=%.3f "
                         "fence_max_ms=%.3f over1=%llu over5=%llu over10=%llu\n",
                         int(use_fence), (unsigned long long)s.count,
                         double(s.call_ns) / 1e6 / double(s.count),
                         double(s.fence_ns) / 1e6 / double(s.count), double(s.fence_max) / 1e6,
                         (unsigned long long)s.over1, (unsigned long long)s.over5,
                         (unsigned long long)s.over10);
            // The graphics card's own time per shown frame in the same window (GPU timestamps,
            // gpu_profile >= 1): the launcher compares it with the frame time to tell whether the
            // card or the processor held the frame rate back (2026-11-24).
            if (const u64 busy = g_iss_gpu_busy_ns.exchange(0, std::memory_order_relaxed)) {
                const double window_ns = double(fenced - s.window_start);
                std::fprintf(stdout, "GPU_FRAME_MS avg=%.2f busy_pct=%.1f frames=%llu\n",
                             double(busy) / 1e6 / double(s.count),
                             window_ns > 0 ? 100.0 * double(busy) / window_ns : 0.0,
                             (unsigned long long)s.count);
            }
            {   // The slowest 1% of frame times, and the frames over 33 / 50 ms (hitches).
                u64 total = 0, over33 = 0, over50 = 0;
                for (size_t ms = 0; ms < pace.size(); ++ms) {
                    total += pace[ms];
                    over33 += ms >= 33 ? pace[ms] : 0;
                    over50 += ms >= 50 ? pace[ms] : 0;
                }
                u64 p99 = 0;
                for (size_t ms = pace.size(), seen = 0; total && ms-- > 0;) {
                    seen += pace[ms];
                    if (seen * 100 >= total) { p99 = ms + 1; break; }
                }
                std::fprintf(stdout, "FRAME_PACE p99_ms=%llu over33=%llu over50=%llu frames=%llu\n",
                             (unsigned long long)p99, (unsigned long long)over33,
                             (unsigned long long)over50, (unsigned long long)total);
                pace.fill(0);
                // The options in force in this window (they change live from the F1 menu).
                const auto& t = TlgSettings::Get();
                std::fprintf(stdout, "SESSION_SETTINGS lod_scale=%.2f quality_floor=%d fps_limit=%d "
                             "render_resolution=%d\n",
                             double(t.lod_scale.load(std::memory_order_relaxed)),
                             t.quality_floor.load(std::memory_order_relaxed),
                             t.fps_limit.load(std::memory_order_relaxed),
                             t.render_resolution.load(std::memory_order_relaxed));
            }
            std::fflush(stdout);
            s = AcquireStats{};
            s.window_start = fenced;
        }
    }

    switch (WsiPolicy::Acquire(static_cast<int32_t>(result))) {
    case WsiPolicy::Action::Continue:
        break;
    case WsiPolicy::Action::Skip:return false;
    case WsiPolicy::Action::ExclusiveLost:
        exclusive_active=false;exclusive_attempts=0;TlgSettings::Get().exclusive_status=1;
        std::fprintf(stderr,"EXCLUSIVE ownership lost during acquire; retry after focus returns\n");return false;
    case WsiPolicy::Action::Recreate:
        needs_recreation = true;
        break;
    default:
        LOG_CRITICAL(Render_Vulkan, "Swapchain acquire returned unknown result {}",
                     vk::to_string(result));
        UNREACHABLE();
        break;
    }

    return !needs_recreation;
}

bool Swapchain::Present() {
    const vk::PresentInfoKHR present_info = {
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &present_ready[image_index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

    auto result = instance.GetPresentQueue().presentKHR(present_info);
    if (WsiPolicy::Present(static_cast<int32_t>(result))==WsiPolicy::Action::Recreate) {
        needs_recreation = true;
    } else if(WsiPolicy::Present(static_cast<int32_t>(result))==WsiPolicy::Action::ExclusiveLost){
        exclusive_active=false;exclusive_attempts=0;TlgSettings::Get().exclusive_status=1;
        std::fprintf(stderr,"EXCLUSIVE ownership lost during present; retry after focus returns\n");
    } else {
        ASSERT_MSG(result == vk::Result::eSuccess, "Swapchain presentation failed: {}",
                   vk::to_string(result));
    }

    frame_index = (frame_index + 1) % image_count;

    return !needs_recreation;
}

void Swapchain::FindPresentFormat() {
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    {
        // HDR diagnosis (2026-11-19): whether the display offers HDR10 (Windows HDR on) and
        // whether BB_HDR=1 allows it; the game's own HDR option is selectable only when both are.
        static bool logged = false;
        if (!logged) {
            logged = true;
            std::fprintf(stderr, "HDR: display offers HDR10 (BT.2020 PQ)=%d, BB_HDR allows it=%d -> game sees HDR=%d\n",
                         int(supports_hdr), int(EmulatorSettings.IsHdrAllowed()),
                         int(supports_hdr && EmulatorSettings.IsHdrAllowed()));
        }
    }
    supports_hdr &= EmulatorSettings.IsHdrAllowed();

    // If there is a single undefined surface format, the device doesn't care, so we'll just use
    // RGBA sRGB.
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eR8G8B8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Try to find a suitable format.
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        vk::Format format = sformat.format;
        if (format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
            continue;
        }

        surface_format.format = format;
        surface_format.colorSpace = sformat.colorSpace;
        return;
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes, falling back to Fifo as "
                          "guaranteed supported option.");
        present_mode = vk::PresentModeKHR::eFifo;
        return;
    }

    // Which modes this display offers (2026-11-05: an RX 560 XT log only said Mailbox was missing).
    static bool modes_logged = false;
    if (!modes_logged) {
        modes_logged = true;
        std::string list;
        for (const auto mode : modes) list += (list.empty() ? "" : ", ") + vk::to_string(mode);
        std::fprintf(stderr, "PRESENT_MODES supported: %s\n", list.c_str());
    }

    // TLG_PRESENT_MODE (explicit) wins; otherwise the menu's Adaptive VSync picks FifoRelaxed.
    const char* explicit_mode = std::getenv("TLG_PRESENT_MODE");
    const auto requested_mode =
        (!explicit_mode || !*explicit_mode) &&
                TlgSettings::Get().vsync_relaxed.load(std::memory_order_relaxed)
            ? std::string("FifoRelaxed")
            : EmulatorSettings.GetPresentMode();
    static std::string last_requested;
    if (requested_mode != last_requested) {
        last_requested = requested_mode;
        std::fprintf(stderr, "PRESENT_MODE requested: %s%s\n", requested_mode.c_str(),
                     explicit_mode && *explicit_mode ? " (TLG_PRESENT_MODE)" : "");
    }
    if (requested_mode == "Mailbox") {
        present_mode = vk::PresentModeKHR::eMailbox;
    } else if (requested_mode == "Fifo") {
        present_mode = vk::PresentModeKHR::eFifo;
    } else if (requested_mode == "Immediate") {
        present_mode = vk::PresentModeKHR::eImmediate;
    } else if (requested_mode == "FifoRelaxed") {
        // TLG_PRESENT_MODE=FifoRelaxed (opt-in): vsync while frames are on time, a late frame is
        // shown at once (may tear) instead of waiting a whole extra refresh. For GPUs without
        // Mailbox that run near 30/60 FPS: plain Fifo turns a 34 ms frame into 50 ms (30 -> 20
        // FPS steps). Falls back to Fifo below where the display does not offer it.
        present_mode = vk::PresentModeKHR::eFifoRelaxed;
    } else {
        LOG_ERROR(Render_Vulkan, "Unknown present mode {}, defaulting to Mailbox.",
                  EmulatorSettings.GetPresentMode());
        present_mode = vk::PresentModeKHR::eMailbox;
    }

    if (std::ranges::find(modes, present_mode) == modes.cend()) {
        // FIFO is guaranteed to be supported by the Vulkan spec.
        constexpr auto fallback = vk::PresentModeKHR::eFifo;
        LOG_WARNING(Render, "Requested present mode {} is not supported, falling back to {}.",
                    vk::to_string(present_mode), vk::to_string(fallback));
        present_mode = fallback;
    }
}

void Swapchain::SetSurfaceProperties() {
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    ASSERT_MSG(capabilities_result == vk::Result::eSuccess,
               "Failed to query surface capabilities: {}", vk::to_string(capabilities_result));

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }

    // Select number of images in swap chain, we prefer one buffer in the background to work on
    image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0) {
        image_count = std::min(image_count, capabilities.maxImageCount);
    }

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
}

void Swapchain::Destroy() {
    vk::Device device = instance.GetDevice();
    ReleaseExclusive();
    const auto wait_result = WaitForSwapchainIdle(instance);
    if (wait_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for device to become idle: {}",
                    vk::to_string(wait_result));
    }

    if(acquire_fence){device.destroyFence(acquire_fence);acquire_fence=nullptr;}

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    if (swapchain) {
        device.destroySwapchainKHR(swapchain);
        swapchain=nullptr;
    }

    for (const auto& sem : image_acquired) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }

    image_acquired.clear();
    present_ready.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    image_acquired.resize(image_count);
    present_ready.resize(image_count);

    for (vk::Semaphore& semaphore : image_acquired) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create image acquired semaphore: {}",
                   vk::to_string(semaphore_result));
        semaphore = sem;
    }
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, image_acquired[i], "Swapchain Semaphore: image_acquired {}", i);
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? SURFACE_FORMAT_HDR.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
