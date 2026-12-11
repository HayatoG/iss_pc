// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <cstdlib>
#include "common/assert.h"
#include "common/debug.h"
#include "common/perf_stats.h"
#include "common/thread.h"
#include "runtime_timeline.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "tlg_graphics.h"
#include "tlg_settings.h"

#include <algorithm>
#include <atomic>
#include <optional>

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Libraries::VideoOut {

namespace {
std::atomic<u64> next_trace_id{1};
}

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
}

VideoOutDriver::~VideoOutDriver() = default;

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

void VideoOutDriver::Flip(const Request& req, u64 vblank_count, bool already_presented) {
    const u64 present_start = iss::timeline::enabled ? Common::Perf::NowNs() : 0;
    const u64 frame_address = iss::timeline::enabled
                                  ? reinterpret_cast<u64>(req.frame) : 0;
    const u64 frame_id = iss::timeline::enabled ? req.frame->id : 0;
    const u64 frame_ready_tick = iss::timeline::enabled ? req.frame->ready_tick : 0;
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_flip_begin", req.trace_id, vblank_count,
                            static_cast<u64>(static_cast<s64>(req.index)),
                            static_cast<u64>(req.eop), static_cast<u64>(req.flip_arg),
                            frame_address);
    }
    // ISS_PRESENT_ASAP: the picture may already be on screen; what follows is what the game sees.
    if (!already_presented) {
        // Update HDR status before presenting.
        presenter->SetHDR(req.port->is_hdr);

        // Present the frame.
        presenter->Present(req.frame);
    }
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_present_return", req.trace_id, vblank_count,
                            frame_address, frame_ready_tick,
                            frame_id, 0, Common::Perf::NowNs() - present_start);
    }

    // Update flip status.
    auto* port = req.port;
    u64 flip_count{};
    s32 flip_pending{};
    s32 gc_pending{};
    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        if (req.eop) {
            --flip_status.gc_queue_num;
        }
        --flip_status.flip_pending_num;
        flip_count = flip_status.count;
        flip_pending = flip_status.flip_pending_num;
        gc_pending = flip_status.gc_queue_num;
    }
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_flip_status", req.trace_id, vblank_count,
                            flip_count, static_cast<u64>(flip_pending),
                            static_cast<u64>(gc_pending),
                            static_cast<u64>(static_cast<s64>(req.index)));
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }

    // Reset prev flip label
    const s32 previous_index = port->prev_index;
    if (previous_index != -1) {
        port->buffer_labels[previous_index] = 0;
        port->SignalVoLabel();
    }
    // save to prev buf index
    port->prev_index = req.index;
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_flip_events_labels_done", req.trace_id, vblank_count,
                            static_cast<u64>(static_cast<s64>(previous_index)),
                            static_cast<u64>(static_cast<s64>(req.index)),
                            static_cast<u64>(port->flip_events.size()),
                            static_cast<u64>(req.eop));
    }
}

void VideoOutDriver::DrawBlankFrame() {
    const auto empty_frame = presenter->PrepareBlankFrame(true);
    presenter->Present(empty_frame, false, false);
}

void VideoOutDriver::DrawLastFrame() {
    const auto frame = presenter->PrepareLastFrame();
    if (frame != nullptr) {
        presenter->Present(frame, true);
    }
}

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    u64 trace_id{};
    s32 pending{};
    {
        std::unique_lock lock{port->port_mutex};
        if (index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            ++port->flip_status.gc_queue_num;
        }
        ++port->flip_status.flip_pending_num; // integral GPU and CPU pending flips counter
        port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
        trace_id = next_trace_id.fetch_add(1, std::memory_order_relaxed);
        pending = port->flip_status.flip_pending_num;
    }
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_flip_accept", trace_id, 0,
                            static_cast<u64>(static_cast<s64>(index)),
                            static_cast<u64>(is_eop), static_cast<u64>(flip_arg),
                            static_cast<u64>(pending));
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendCommand([=, this]() {
            SubmitFlipInternal(port, index, flip_arg, is_eop, trace_id);
        });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop, trace_id);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop,
                                        u64 trace_id) {
    const u64 prepare_start = iss::timeline::enabled ? Common::Perf::NowNs() : 0;
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_prepare_begin", trace_id, 0,
                            static_cast<u64>(static_cast<s64>(index)),
                            static_cast<u64>(is_eop));
    }
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }
    if (iss::timeline::enabled) {
        iss::timeline::Emit("vo_prepare_end", trace_id, 0,
                            reinterpret_cast<u64>(frame), frame->ready_tick,
                            static_cast<u64>(frame->id),
                            static_cast<u64>(static_cast<s64>(index)),
                            Common::Perf::NowNs() - prepare_start);
    }

    {
        std::scoped_lock lock{mutex};
        requests.push({
            .frame = frame,
            .port = port,
            .flip_arg = flip_arg,
            .index = index,
            .eop = is_eop,
            .trace_id = trace_id,
        });
        requests_cv.notify_one(); // ISS_PRESENT_ASAP waits for it between vblanks
        if (iss::timeline::enabled) {
            iss::timeline::Emit("vo_queue_push", trace_id, 0,
                                requests.size(), reinterpret_cast<u64>(frame),
                                frame->ready_tick, static_cast<u64>(frame->id));
        }
    }
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(vblank_period);

    Common::AccurateTimer timer{vblank_period};

    const auto receive_request = [this](u64 vblank_count, s32 flip_rate,
                                        u64& queue_depth) -> Request {
        std::scoped_lock lk{mutex};
        queue_depth = requests.size();
        if (iss::timeline::enabled) {
            iss::timeline::Emit("vo_poll", requests.empty() ? 0 : requests.front().trace_id,
                                vblank_count, queue_depth,
                                static_cast<u64>(flip_rate),
                                static_cast<u64>(!requests.empty()));
        }
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop();
            if (iss::timeline::enabled) {
                iss::timeline::Emit("vo_queue_pop", request.trace_id, vblank_count,
                                    requests.size(), reinterpret_cast<u64>(request.frame),
                                    request.frame->ready_tick,
                                    static_cast<u64>(request.frame->id));
            }
            return request;
        }
        return {};
    };

    // ISS_FLIP_RATE=n: the flips are taken every n+1 vblanks whatever rate the guest set (its
    // 30 FPS option sets 1: with BB_VBLANK_HZ=240 the flips snap to a 120 Hz grid).
    const s32 forced_flip_rate = [] {
        const char* value = std::getenv("ISS_FLIP_RATE");
        return value && *value ? std::atoi(value) : -1;
    }();
    // BB_FPS_LIMIT=n (launcher "FPS limit", 0 = off): a flip is taken only once 1/n s passed since
    // the last one (half a vblank of tolerance, so jitter does not cost a whole tick); the guest
    // waits for its queued flip, which paces the game itself.
    // Without BB_FPS_LIMIT, the in-game menu's "Frame rate limit" (tlg.ini fps_limit) applies,
    // live, never above the engine rate the patches applied (renderer v2 ignored it before
    // 2026-11-05: fps_limit=60 still ran at 90-115 FPS).
    const u32 launcher_limit = EmulatorSettings.GetFrameLimit();
    u32 frame_limit = ~0u;
    auto min_flip_interval = std::chrono::nanoseconds(0);
    auto last_flip = std::chrono::steady_clock::time_point{};
    s32 seen_flip_rate = -1;
    bool was_paused = false;
    // ISS_PRESENT_ASAP=1: a finished frame goes on screen when it is ready instead of at the next
    // vblank tick (BB_VBLANK_HZ=240: 4.17 ms steps, so ~8.9 ms frames showed after 8.33 or
    // 12.5 ms). The guest sees nothing new: flip status, flip events and the buffer label still
    // change at the tick that would have taken the request (same flip rate and frame limit test),
    // one flip per tick; the vblank ticks keep their rate. Only with a present that does not wait
    // for the display (Mailbox, Immediate): with vsync or exclusive fullscreen (FIFO) a present
    // blocks until a refresh, which would hold up the ticks. With a frame limit, a frame is shown
    // early only if the limit's interval since the last shown frame had passed when it was ready;
    // otherwise it waits for its tick as without the switch.
    // The present must end before the next tick: it starts no later than the next tick minus a
    // margin of twice the recent present time + 0.25 ms (0.3-1.5 ms).
    const bool present_asap = [] {
        const char* p = std::getenv("ISS_PRESENT_ASAP");
        const bool on = p && p[0] == '1';
        if (on) std::fprintf(stderr, "VIDEOOUT present_asap=1\n");
        return on;
    }();
    // ISS_PRESENT_STATS=1 (diagnosis; also with ISS_PRESENT_ASAP=1): present thread counters every 10 s.
    const bool present_stats = present_asap || [] {
        const char* p = std::getenv("ISS_PRESENT_STATS");
        return p && p[0] == '1';
    }();
    std::optional<Request> shown_early; // on screen, the guest not yet told
    auto last_present = std::chrono::steady_clock::time_point{};
    double present_ns_avg = 750'000.0; // recent present time (exponential average)
    struct PresentStats {
        u64 ticks{}, waits{}, early{}, at_tick{}, held_by_limit{}, no_early_mode{}, overruns{};
        u64 present_ns{}, present_max{}, presents{}, margin_ns{}, tick_max{};
        std::chrono::steady_clock::time_point since{};
    } stats{};
    const auto note_present = [&](std::chrono::steady_clock::time_point begin) {
        const auto ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - begin)
                                .count());
        present_ns_avg = present_ns_avg * 0.9 + double(ns) * 0.1;
        stats.present_ns += ns;
        stats.present_max = std::max(stats.present_max, ns);
        ++stats.presents;
    };
    while (!token.stop_requested()) {
        timer.Start();
        const auto tick_start = std::chrono::steady_clock::now();
        if (main_port.flip_rate != seen_flip_rate) {
            seen_flip_rate = main_port.flip_rate;
            std::fprintf(stderr, "VIDEOOUT flip_rate=%d (guest) forced=%d\n", seen_flip_rate,
                         forced_flip_rate);
        }
        const s32 flip_rate = forced_flip_rate >= 0 ? forced_flip_rate : main_port.flip_rate;
        {
            const auto& settings = TlgSettings::Get();
            const u32 limit =
                launcher_limit
                    ? launcher_limit
                    : u32(TlgGraphics::PresentLimit(
                          settings.fps_limit.load(std::memory_order_relaxed),
                          settings.applied_engine_fps.load(std::memory_order_relaxed)));
            if (limit != frame_limit) {
                frame_limit = limit;
                min_flip_interval = frame_limit ? std::chrono::nanoseconds(1000000000 / frame_limit) -
                                                      vblank_period / 2
                                                : std::chrono::nanoseconds(0);
                std::fprintf(stderr, "VIDEOOUT fps_limit=%u%s\n", frame_limit,
                             launcher_limit ? " (BB_FPS_LIMIT)" : " (menu)");
            }
        }

        const bool paused = DebugState.IsGuestThreadsPaused();
        if (iss::timeline::enabled && paused != was_paused) {
            iss::timeline::Emit("vo_pause_change", 0, 0,
                                static_cast<u64>(paused));
        }
        was_paused = paused;
        if (paused) {
            DrawLastFrame();
            timer.End();
            continue;
        }

        // Check if it's time to take a request.
        auto& vblank_status = main_port.vblank_status;
        const u64 vblank_count = vblank_status.count;
        u64 presented_trace_id{};
        const bool limit_ok =
            frame_limit == 0 || std::chrono::steady_clock::now() - last_flip >= min_flip_interval;
        const bool flip_due = vblank_status.count % (flip_rate + 1) == 0 && limit_ok;
        if (shown_early) {
            // Already on screen: the guest is told at the tick that would have taken it without
            // ISS_PRESENT_ASAP (same flip rate and frame limit test).
            if (flip_due) {
                presented_trace_id = shown_early->trace_id;
                last_flip = std::chrono::steady_clock::now();
                Flip(*shown_early, vblank_count, true);
                shown_early.reset();
                FRAME_END;
            } else {
                ++stats.held_by_limit;
            }
        } else if (flip_due) {
            u64 queue_depth{};
            const auto request = receive_request(vblank_count, flip_rate,
                                                 queue_depth);
            if (!request) {
                if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                    if (!main_port.is_open) {
                        DrawBlankFrame();
                    } else if (ImGui::Core::MustKeepDrawing()) {
                        DrawLastFrame();
                    }
                }
            } else {
                presented_trace_id = request.trace_id;
                const auto present_begin = std::chrono::steady_clock::now();
                last_flip = present_begin;
                last_present = present_begin;
                Flip(request, vblank_count);
                if (present_stats) {
                    note_present(present_begin);
                    ++stats.at_tick;
                }
                FRAME_END;
            }
        }

        u64 new_vblank_count{};
        u64 vblank_event_count{};
        {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
            new_vblank_count = vblank_status.count;
            vblank_event_count = main_port.vblank_events.size();
        }
        if (iss::timeline::enabled) {
            iss::timeline::Emit("vo_vblank", presented_trace_id, vblank_count,
                                new_vblank_count,
                                static_cast<u64>(main_port.flip_rate),
                                vblank_event_count);
        }

        // ISS_PRESENT_ASAP: until shortly before the next tick, show a frame the next flip tick
        // would take. The wait and the present are inside this tick's interval, so timer.End()
        // keeps the vblank rate.
        const bool early_mode = present_asap && presenter->PresentsWithoutWait();
        if (present_asap && !early_mode) ++stats.no_early_mode;
        if (early_mode && !shown_early && vblank_status.count % (flip_rate + 1) == 0) {
            const auto margin = std::chrono::nanoseconds(
                std::clamp<s64>(s64(2.0 * present_ns_avg) + 250'000, 300'000, 1'500'000));
            stats.margin_ns += u64(margin.count());
            ++stats.waits;
            auto deadline = tick_start + vblank_period - margin;
            // With a frame limit: not before the limit's interval since the last shown frame.
            const auto earliest = frame_limit ? last_present + std::chrono::nanoseconds(
                                                                  1000000000 / frame_limit) -
                                                    std::chrono::microseconds(250)
                                              : std::chrono::steady_clock::time_point{};
            bool take = false;
            if (earliest < deadline) {
                std::unique_lock lk{mutex};
                if (requests_cv.wait_until(lk, deadline, [this] { return !requests.empty(); })) {
                    take = true;
                }
            }
            if (take && frame_limit && std::chrono::steady_clock::now() < earliest) {
                // A frame that came before the limit allows is left to its tick (as without
                // ISS_PRESENT_ASAP): no wait inside the tick, which would put the present
                // close to the next tick (120 cap: 159 late ticks per 100 s, fp1-cap120-on).
                take = false;
                ++stats.held_by_limit;
            }
            if (take) {
                std::scoped_lock lk{mutex};
                if (!requests.empty()) {
                    shown_early = requests.front();
                    requests.pop();
                }
            }
            if (shown_early) {
                const auto present_begin = std::chrono::steady_clock::now();
                presenter->SetHDR(shown_early->port->is_hdr);
                presenter->Present(shown_early->frame);
                last_present = present_begin;
                note_present(present_begin);
                ++stats.early;
            }
        }

        timer.End();
        if (present_stats) {
            const auto now = std::chrono::steady_clock::now();
            const auto tick_ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         now - tick_start)
                                         .count());
            ++stats.ticks;
            stats.tick_max = std::max(stats.tick_max, tick_ns);
            stats.overruns += tick_ns > u64(vblank_period.count());
            if (stats.since == std::chrono::steady_clock::time_point{}) stats.since = now;
            if (now - stats.since >= std::chrono::seconds(10)) {
                std::fprintf(stderr,
                             "PRESENT_STATS asap=%d early_mode=%d ticks=%llu early=%llu at_tick=%llu "
                             "held_by_limit=%llu no_early_mode=%llu present_avg_us=%.0f "
                             "present_max_us=%.0f margin_avg_us=%.0f tick_overruns=%llu "
                             "tick_max_us=%.0f\n",
                             int(present_asap), int(early_mode), (unsigned long long)stats.ticks,
                             (unsigned long long)stats.early, (unsigned long long)stats.at_tick,
                             (unsigned long long)stats.held_by_limit,
                             (unsigned long long)stats.no_early_mode,
                             stats.presents ? double(stats.present_ns) / 1e3 / double(stats.presents)
                                            : 0.0,
                             double(stats.present_max) / 1e3,
                             stats.waits ? double(stats.margin_ns) / 1e3 / double(stats.waits) : 0.0,
                             (unsigned long long)stats.overruns, double(stats.tick_max) / 1e3);
                stats = PresentStats{};
                stats.since = now;
            }
        }
    }
}

} // namespace Libraries::VideoOut
