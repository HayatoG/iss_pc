// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/perf_stats.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"
#include "compute_phase.h"

#include <vulkan/vulkan_format_traits.hpp>

namespace Vulkan {

namespace {
/// ISS_BARRIER_POOL=1: buffer barrier entries keep their storage across flushes.
bool BarrierPool() {
    static const bool enabled = [] {
        const char* value = std::getenv("ISS_BARRIER_POOL");
        const bool on = value && value[0] == '1';
        std::fprintf(stderr, "PORT_TUNING barrier_pool=%d\n", on ? 1 : 0);
        return on;
    }();
    return enabled;
}

// ISS_BARRIER_TRACE=1 (diagnostics, off by default): which code flushes barriers, how often, and
// how many flushes only happened because a write hit the unified heap, whose reads are not
// tracked (IsBufferAccessed then always reports a hazard). Reported every 5 s; callers are
// offsets in the executable (symbolize like ISS_PASS_BREAK_TRACE).
struct BarrierTrace {
    u64 flushes{}, memory{}, image_only{}, unified_forced{}, report_ns{};
    bool pending_unified{};
    std::unordered_map<u64, u64> callers;
};
bool BarrierTraceEnabled() {
    static const bool enabled = [] {
        const char* p = std::getenv("ISS_BARRIER_TRACE");
        return p && p[0] == '1';
    }();
    return enabled;
}
BarrierTrace barrier_trace;

// ISS_GUEST_SYNC_BARRIERS=1 (opt-in): see Runtime::FlushHazards.
bool GuestSyncBarriers() {
    static const bool enabled = [] {
        const char* p = std::getenv("ISS_GUEST_SYNC_BARRIERS");
        const bool on = p && p[0] == '1';
        std::fprintf(stderr, "PORT_TUNING guest_sync_barriers=%d\n", on ? 1 : 0);
        return on;
    }();
    return enabled;
}
// ISS_GUEST_SYNC_IMAGES=1 (opt-in, with ISS_GUEST_SYNC_BARRIERS=1): an image barrier that keeps
// the layout (only the access changes, e.g. a feedback-loop render target sampled by one draw and
// drawn to by the next) becomes part of the pending memory barrier, so it waits for the guest's
// synchronization like the buffer hazards. Layout changes and transfers keep their image barrier.
bool GuestSyncImages() {
    static const bool enabled = [] {
        const char* p = std::getenv("ISS_GUEST_SYNC_IMAGES");
        const bool on = p && p[0] == '1' && GuestSyncBarriers();
        std::fprintf(stderr, "PORT_TUNING guest_sync_images=%d\n", on ? 1 : 0);
        return on;
    }();
    return enabled;
}
u64 guest_sync_folded{};
struct GuestSyncStats {
    u64 calls{}, sync{}, image{}, transfer{}, skipped{}, report_ns{};
};
GuestSyncStats guest_sync_stats;
#ifdef _WIN32
extern "C" char __ImageBase;
u64 TraceImageBase() {
    return reinterpret_cast<u64>(&__ImageBase);
}
#else
u64 TraceImageBase() {
    return 0;
}
#endif
} // namespace

bool Runtime::LazyReadList::Lazy() {
    static const bool enabled = [] {
        const char* value = std::getenv("ISS_LAZY_READ_RANGES");
        const bool on = value && value[0] == '1';
        std::fprintf(stderr, "PORT_TUNING lazy_read_ranges=%d\n", on ? 1 : 0);
        return on;
    }();
    return enabled;
}

void Runtime::LazyReadList::Merge() {
    if (pending.empty()) {
        return;
    }
    // The union of the sorted list and the pending ranges, coalesced as IntervalList::Add does
    // (overlapping or touching ranges become one).
    pending.insert(pending.end(), merged.begin(), merged.end());
    std::ranges::sort(pending, {}, &Interval::start);
    merged.Clear();
    Interval current = pending.front();
    for (size_t i = 1; i < pending.size(); ++i) {
        const auto& next = pending[i];
        if (next.start <= current.end) {
            current.end = std::max(current.end, next.end);
        } else {
            merged.Add(current);
            current = next;
        }
    }
    merged.Add(current);
    pending.clear();
}

static vk::ImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
    case AmdGpu::ImageType::Cube:
        return vk::ImageType::e2D;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageType::e3D;
    default:
        UNREACHABLE_MSG("Unexpected image type {}", u32(type));
    }
}

static std::pair<u32, u32> SanitizeCopyLayers(const VideoCore::ImageInfo& src_info,
                                              const VideoCore::ImageInfo& dst_info,
                                              const u32 depth) {
    const auto vk_src_type = ConvertImageType(src_info.type);
    const auto vk_dst_type = ConvertImageType(dst_info.type);

    u32 src_layers = src_info.resources.layers;
    u32 dst_layers = dst_info.resources.layers;

    // 3D images can only use 1 layer.
    if (vk_src_type == vk::ImageType::e3D && src_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D source layers {} to 1.", src_layers);
        src_layers = 1;
    }
    if (vk_dst_type == vk::ImageType::e3D && dst_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D destination layers {} to 1.", dst_layers);
        dst_layers = 1;
    }

    // If the image type is equal, layer count must match. Take the minimum of both.
    if (vk_src_type == vk_dst_type) {
        if (src_layers != dst_layers) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy source layers {} and destination layers {} to minimum.",
                        src_layers, dst_layers);
            src_layers = dst_layers = std::min(src_layers, dst_layers);
        }
    } else {
        // For 2D <-> 3D copies, 2D layer count must equal 3D depth.
        if (vk_src_type == vk::ImageType::e2D && vk_dst_type == vk::ImageType::e3D &&
            src_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D source layers {} to 3D destination depth {}", src_layers,
                        depth);
            src_layers = depth;
        }
        if (vk_src_type == vk::ImageType::e3D && vk_dst_type == vk::ImageType::e2D &&
            dst_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D destination layers {} to 3D source depth {}", dst_layers,
                        depth);
            dst_layers = depth;
        }
    }

    return std::make_pair(src_layers, dst_layers);
}

static u32 BufferImageCopySize(const vk::BufferImageCopy& copy, const vk::Format pixel_format) {
    const u32 row_length = copy.bufferRowLength ? copy.bufferRowLength : copy.imageExtent.width;
    const u32 height = copy.bufferImageHeight ? copy.bufferImageHeight : copy.imageExtent.height;

    const auto block = vk::blockExtent(pixel_format);
    const u32 block_size = vk::blockSize(pixel_format);
    const u32 row_pitch = (row_length / block[0]) * block_size;
    const u32 slice_pitch = (height / block[1]) * row_pitch;

    const u32 width_in_blocks = (copy.imageExtent.width + block[0] - 1) / block[0];
    const u32 height_in_blocks = (copy.imageExtent.height + block[1] - 1) / block[1];
    const u32 num_slices = copy.imageExtent.depth * copy.imageSubresource.layerCount;

    return (num_slices - 1) * slice_pitch + (height_in_blocks - 1) * row_pitch +
           width_in_blocks * block_size;
}

Runtime::Runtime(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_}, staging_pool{instance_, scheduler_} {
    blit_helper = std::make_unique<VideoCore::BlitHelper>(instance, scheduler);

    memory_barrier.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
    memory_barrier.dstAccessMask =
        vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
}

void Runtime::AssertCpRecordingLane() const noexcept {
    scheduler.AssertCpRecordingLane();
}

void Runtime::TickFrame() {
    staging_pool.TickFrame();
}

void Runtime::UploadCopy(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                         std::span<const vk::BufferCopy> copies) {
    AssertCpRecordingLane();
    PassPrologue* prologue = Scheduler::UploadPrepassEnabled() ? scheduler.CurrentPrologue() : nullptr;
    // ISS_UPLOAD_PREPASS statistics: hoisted, no prologue (pass recorded directly), sealed (its begin already
    // replayed), accessed (the destination was used since the last barrier flush), overlap (another hoisted copy).
    static std::array<u64, 6> n{};
    const auto note = [&](u32 k) {
        ++n[k];
        if ((++n[5] & 0x3FFF) == 0)
            std::fprintf(stderr,
                         "UPLOAD_PREPASS attempts=%llu hoisted=%llu no_prologue=%llu sealed=%llu accessed=%llu "
                         "overlap=%llu\n",
                         (unsigned long long)n[5], (unsigned long long)n[0], (unsigned long long)n[1],
                         (unsigned long long)n[2], (unsigned long long)n[3], (unsigned long long)n[4]);
    };
    if (!Scheduler::UploadPrepassEnabled() || !scheduler.IsRendering()) {
        CopyBuffer(src, dst, copies);
        return;
    }
    if (!prologue) {
        note(1);
        CopyBuffer(src, dst, copies);
        return;
    }
    for (const auto& copy : copies) {
        if (IsBufferAccessed(dst, copy.dstOffset, copy.size, true)) {
            note(3);
            CopyBuffer(src, dst, copies);
            return;
        }
    }
    {
        std::scoped_lock lock{prologue->mutex};
        if (prologue->sealed) {
            note(2);
        } else {
            bool overlap = false;
            for (const auto& copy : copies)
                for (const auto& p : prologue->copies)
                    overlap |= p.dst == dst->Handle() && copy.dstOffset < p.region.dstOffset + p.region.size &&
                               p.region.dstOffset < copy.dstOffset + copy.size;
            if (!overlap) {
                for (const auto& copy : copies)
                    prologue->copies.push_back({src->Handle(), dst->Handle(), copy});
                // Ordered before every later command by the prologue's closing barrier: nothing to track,
                // but binding memos keyed on the hazard state are invalidated as for any recorded write.
                ++hazard_seq;
                note(0);
                return;
            }
            note(4);
        }
    }
    CopyBuffer(src, dst, copies);
}

[[gnu::noinline]] void Runtime::CopyBuffer(const VideoCore::Buffer* src,
                                           const VideoCore::Buffer* dst,
                                           std::span<const vk::BufferCopy> copies) {
    AssertCpRecordingLane();
    // ISS_COPY_TRACE=1 (diagnostics, off by default): which code copies buffers while a render
    // pass is open (each one ends the pass). Reported every 5 s, callers as executable offsets.
    static const char copy_trace_mode = [] {
        const char* p = std::getenv("ISS_COPY_TRACE");
        return p && (p[0] == '1' || p[0] == '2') ? p[0] : '0';
    }();
    const bool copy_trace = copy_trace_mode == '1';
    // ISS_COPY_TRACE=2 (diagnostics): every copy by caller and source memory type, with bytes.
    if (copy_trace_mode == '2') {
        struct Entry { u64 copies{}, bytes{}, largest{}; };
        static std::unordered_map<u64, Entry> callers;
        static u64 report_ns{};
        const u64 key = (reinterpret_cast<u64>(__builtin_return_address(0)) - TraceImageBase()) |
                        (u64{static_cast<u32>(src->mem_type)} << 56) |
                        (u64{static_cast<u32>(dst->mem_type)} << 60);
        auto& entry = callers[key];
        ++entry.copies;
        for (const auto& copy : copies) {
            entry.bytes += copy.size;
            entry.largest = std::max<u64>(entry.largest, copy.size);
        }
        const u64 now = Common::Perf::NowNs();
        if (now - report_ns >= 5'000'000'000ULL) {
            const double seconds = report_ns ? double(now - report_ns) / 1e9 : 5.0;
            std::vector<std::pair<u64, Entry>> top(callers.begin(), callers.end());
            std::sort(top.begin(), top.end(),
                      [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
            for (size_t i = 0; i < top.size() && i < 10; ++i) {
                const auto& [k, e] = top[i];
                std::fprintf(stderr,
                             "COPY_TRACE2 caller=+0x%llx src_mem=%u dst_mem=%u %.0f copies/s %.1f MB/s "
                             "largest %.1f KB\n",
                             (unsigned long long)(k & ((u64{1} << 56) - 1)),
                             unsigned((k >> 56) & 0xF), unsigned(k >> 60), e.copies / seconds,
                             e.bytes / 1048576.0 / seconds, e.largest / 1024.0);
            }
            callers.clear();
            report_ns = now;
        }
    }
    if (copy_trace) {
        static std::unordered_map<u64, std::pair<u64, u64>> callers;
        static u64 total{}, in_pass{}, report_ns{};
        ++total;
        if (scheduler.IsRendering()) {
            ++in_pass;
            auto& entry =
                callers[reinterpret_cast<u64>(__builtin_return_address(0)) - TraceImageBase()];
            ++entry.first;
            for (const auto& copy : copies) entry.second += copy.size;
        }
        const u64 now = Common::Perf::NowNs();
        if (now - report_ns >= 5'000'000'000ULL) {
            const double seconds = report_ns ? double(now - report_ns) / 1e9 : 5.0;
            std::vector<std::pair<u64, std::pair<u64, u64>>> top(callers.begin(), callers.end());
            std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) {
                return a.second.first > b.second.first;
            });
            std::fprintf(stderr, "COPY_TRACE copies/s=%.0f in_pass/s=%.0f image_base=0x%llx\n",
                         total / seconds, in_pass / seconds, (unsigned long long)TraceImageBase());
            for (size_t i = 0; i < top.size() && i < 8; ++i) {
                std::fprintf(stderr, "COPY_TRACE caller=+0x%llx %.0f/s %.0f KB/s\n",
                             (unsigned long long)top[i].first, top[i].second.first / seconds,
                             top[i].second.second / 1024.0 / seconds);
            }
            callers.clear();
            total = in_pass = 0;
            report_ns = now;
        }
    }
    scheduler.EndRendering();

    bool needs_flush{};
    for (const auto& copy : copies) {
        needs_flush |= IsBufferAccessed(src, copy.srcOffset, copy.size);
        needs_flush |= IsBufferAccessed(dst, copy.dstOffset, copy.size, true);
    }
    if (needs_flush) {
        Common::Perf::Add(Common::Perf::CopyBarrierFlushes);
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyBuffer(src->Handle(), dst->Handle(), copies);

    for (const auto& copy : copies) {
        AccessBuffer(src, copy.srcOffset, copy.size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferRead);
        AccessBuffer(dst, copy.dstOffset, copy.size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferWrite);
    }
}

void Runtime::FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value) {
    AssertCpRecordingLane();
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, size, true)) {
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.fillBuffer(dst->Handle(), offset, size, value);

    AccessBuffer(dst, offset, size, vk::PipelineStageFlagBits2::eClear,
                 vk::AccessFlagBits2::eTransferWrite);
}

void Runtime::InlineData(VideoCore::Buffer* dst, u64 offset, u32 value) {
    AssertCpRecordingLane();
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, sizeof(value), true)) {
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.updateBuffer(dst->Handle(), offset, sizeof(value), &value);

    AccessBuffer(dst, offset, sizeof(value), vk::PipelineStageFlagBits2::eCopy,
                 vk::AccessFlagBits2::eTransferWrite);
}

void Runtime::WriteOcclusionResults(const VideoCore::Buffer* dst, u64 offset, u32 num_pairs,
                                    vk::QueryPool pool, std::span<const u32> queries) {
    AssertCpRecordingLane();
    static constexpr u64 CounterValid = 1ULL << 63;
    static constexpr u32 MaxPairs = 16;
    num_pairs = std::min(num_pairs, MaxPairs);
    const u64 size = u64{num_pairs} * 2 * sizeof(u64);
    scheduler.EndRendering();
    if (IsBufferAccessed(dst, offset, size, true)) {
        FlushBarriers();
    }

    // Begin counters 0 and end counters valid: the guest sums end - begin over the pairs.
    std::array<u64, 2 * MaxPairs> counters;
    counters.fill(CounterValid);
    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.updateBuffer(dst->Handle(), offset, size, counters.data());
    AccessBuffer(dst, offset, size, vk::PipelineStageFlagBits2::eCopy,
                 vk::AccessFlagBits2::eTransferWrite);
    if (queries.empty()) {
        return;
    }

    // The sample counts replace the low halves of end counters written above.
    FlushBarriers();
    const u32 num_copies = std::min<u32>(static_cast<u32>(queries.size()), num_pairs);
    for (u32 i = 0; i < num_copies; ++i) {
        cmdbuf.copyQueryPoolResults(pool, queries[i], 1, dst->Handle(),
                                    offset + (2 * i + 1) * sizeof(u64), 2 * sizeof(u64),
                                    vk::QueryResultFlagBits::eWait);
    }
    AccessBuffer(dst, offset, size, vk::PipelineStageFlagBits2::eCopy,
                 vk::AccessFlagBits2::eTransferWrite);
}

bool Runtime::Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                      vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                      std::optional<VideoCore::SubresourceRange> subres_range) {
    AssertCpRecordingLane();
    const size_t prev_num_barriers = static_cast<size_t>(image_barriers.size());
    const auto old_layout = image->backing->state.layout;
    const auto old_access = image->backing->state.access_mask;
    const bool was_partial = !image->backing->subresource_states.empty();
    image->GetBarriers(image_barriers, dst_layout, dst_access, dst_stage, subres_range);
    const bool emitted = image_barriers.size() != prev_num_barriers;
    if (emitted && GuestSyncImages()) {
        constexpr vk::AccessFlags2 transfer_access =
            vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite |
            vk::AccessFlagBits2::eHostRead | vk::AccessFlagBits2::eHostWrite;
        constexpr vk::AccessFlags2 write_access =
            vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eColorAttachmentWrite |
            vk::AccessFlagBits2::eDepthStencilAttachmentWrite | vk::AccessFlagBits2::eMemoryWrite;
        size_t keep = prev_num_barriers;
        for (size_t i = prev_num_barriers; i < image_barriers.size(); ++i) {
            const auto& b = image_barriers[i];
            if (b.oldLayout == b.newLayout && b.oldLayout != vk::ImageLayout::eUndefined &&
                !((b.srcAccessMask | b.dstAccessMask) & transfer_access)) {
                memory_barrier.srcStageMask |= b.srcStageMask;
                memory_barrier.srcAccessMask |= b.srcAccessMask & write_access;
                ++guest_sync_folded;
            } else {
                image_barriers[keep++] = b;
            }
        }
        image_barriers.resize(keep);
    }
    // ISS_BARRIER_LOG=1 (diagnosis): per guest frame, the image transitions that emitted
    // barriers, grouped by image shape and layout change; frames with over 1800 are printed.
    static const bool barrier_log = [] {
        const char* p = std::getenv("ISS_BARRIER_LOG");
        return p && p[0] == '1';
    }();
    if (barrier_log && image_barriers.size() != prev_num_barriers) [[unlikely]] {
        static std::mutex log_mutex;
        static std::unordered_map<std::string, std::pair<u64, u64>> groups;
        static u64 group_frame = 0, frame_total = 0;
        static std::atomic<u32> printed{0};
        std::scoped_lock lock{log_mutex};
        const u64 frame = Common::Perf::GuestFrameCounter().load();
        if (frame != group_frame) {
            // ISS_BARRIER_LOG_MIN=<n>: print frames with more than n barriers (default 1800).
            static const u64 log_min = [] {
                const char* p = std::getenv("ISS_BARRIER_LOG_MIN");
                return p && *p ? u64(std::strtoull(p, nullptr, 10)) : u64{1800};
            }();
            // ISS_BARRIER_LOG_SKIP=<n>: ignore the first n guest frames (loading screens).
            static const u64 log_skip = [] {
                const char* p = std::getenv("ISS_BARRIER_LOG_SKIP");
                return p && *p ? u64(std::strtoull(p, nullptr, 10)) : u64{0};
            }();
            if (frame_total > log_min && group_frame > log_skip && printed.fetch_add(1) < 60) {
                std::vector<std::pair<std::string, std::pair<u64, u64>>> top(groups.begin(),
                                                                             groups.end());
                std::sort(top.begin(), top.end(), [](const auto& x, const auto& y) {
                    return x.second.second > y.second.second;
                });
                std::fprintf(stderr, "BARRIER_FRAME frame=%llu barriers=%llu groups=%zu\n",
                             (unsigned long long)group_frame, (unsigned long long)frame_total,
                             top.size());
                for (size_t i = 0; i < std::min<size_t>(top.size(), 10); ++i) {
                    std::fprintf(stderr, "  BARRIER_GROUP calls=%llu barriers=%llu %s\n",
                                 (unsigned long long)top[i].second.first,
                                 (unsigned long long)top[i].second.second, top[i].first.c_str());
                }
            }
            groups.clear();
            frame_total = 0;
            group_frame = frame;
        }
        const u64 emitted = image_barriers.size() - prev_num_barriers;
        frame_total += emitted;
        auto& g = groups[fmt::format(
            "{}x{} mips={} layers={} {} {}/{:x}->{}/{:x} partial={} range={} usage={:x}",
            image->info.size.width, image->info.size.height, image->info.resources.levels,
            image->info.resources.layers, vk::to_string(image->info.pixel_format),
            vk::to_string(old_layout), u64(VkAccessFlags2(old_access)),
            vk::to_string(dst_layout), u64(VkAccessFlags2(dst_access)), int(was_partial),
            int(subres_range.has_value()),
            u32(image->usage.texture | image->usage.storage << 1 |
                image->usage.render_target << 2 | image->usage.depth_target << 3))];
        ++g.first;
        g.second += emitted;
    }
    if (emitted) {
        ++hazard_seq;
        // Compute phases: a pending image barrier is flushed by the next hazard.
        if (iss::phase::g_owner.load(std::memory_order_relaxed) == this) {
            iss::phase::g_foreign.store(true, std::memory_order_relaxed);
        }
        return true;
    }
    return false;
}

void Runtime::UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                          std::span<const vk::BufferImageCopy> upload_copies) {
    AssertCpRecordingLane();
    SetBackingSamples(dst, dst->info.num_samples, false);
    scheduler.EndRendering();

    bool needs_flush =
        Transit(dst, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferWrite);
    for (const auto& copy : upload_copies) {
        const auto copy_size = BufferImageCopySize(copy, dst->info.pixel_format);
        needs_flush |= IsBufferAccessed(src, copy.bufferOffset, copy_size);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyBufferToImage(src->Handle(), dst->GetImage(), vk::ImageLayout::eTransferDstOptimal,
                             upload_copies);

    for (const auto& copy : upload_copies) {
        const auto copy_size = BufferImageCopySize(copy, dst->info.pixel_format);
        AccessBuffer(src, copy.bufferOffset, copy_size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferRead);
    }

    // iss: a texture with several layers or mips goes straight back to the sampled state as a
    // whole. Left in the transfer state, each draw sampling one layer or mip split its state per
    // subresource and moved only its own (the city's 256-layer BC3 arrays the game streams into
    // every few seconds: ~5000 barriers in that frame, CP 11 -> 24 ms). ISS_UPLOAD_SAMPLED=0 off.
    static const bool upload_sampled = [] {
        const char* p = std::getenv("ISS_UPLOAD_SAMPLED");
        return !p || p[0] != '0';
    }();
    // (Images sharing a backing: the uploaded one may not be the one bound as a texture.)
    if (upload_sampled && !dst->usage.storage && !dst->usage.render_target &&
        !dst->usage.depth_target && !dst->binding.is_target && !dst->binding.force_general &&
        !dst->info.props.is_depth &&
        dst->info.resources.layers * dst->info.resources.levels > 1) {
        // The barrier of this transition is only queued. The first draw sampling the texture finds the tracked
        // layout already SHADER_READ_ONLY, requests no flush and was recorded before the queued barrier, so it
        // sampled the image while it was still TRANSFER_DST (VUID-vkCmdDraw-imageLayout-00344). Rendering has
        // already ended here: recording the batch now costs one barrier command.
        // ISS_UPLOAD_SAMPLED_FLUSH=0 restores the old order (A/B rollback only).
        static const bool flush_now = [] {
            const char* p = std::getenv("ISS_UPLOAD_SAMPLED_FLUSH");
            return !p || p[0] != '0';
        }();
        if (Transit(dst, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead) &&
            flush_now) {
            FlushBarriers();
        }
    }

    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                            std::span<const vk::BufferImageCopy> download_copies) {
    AssertCpRecordingLane();
    SetBackingSamples(src, src->info.num_samples);
    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    for (const auto& copy : download_copies) {
        const auto copy_size = BufferImageCopySize(copy, src->info.pixel_format);
        needs_flush |= IsBufferAccessed(dst, copy.bufferOffset, copy_size, true);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyImageToBuffer(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->Handle(),
                             download_copies);

    for (const auto& copy : download_copies) {
        const auto copy_size = BufferImageCopySize(copy, src->info.pixel_format);
        AccessBuffer(dst, copy.bufferOffset, copy_size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferWrite);
    }
}

void Runtime::CopyImage(VideoCore::Image* src, VideoCore::Image* dst) {
    AssertCpRecordingLane();
    const u32 num_mips = std::min(src->info.resources.levels, dst->info.resources.levels);

    // Format mismatch warning (safe but useful)
    if (src->info.pixel_format != dst->info.pixel_format) {
        LOG_DEBUG(Render_Vulkan,
                  "Copy between different formats: src={}, dst={}. "
                  "Result may be undefined.",
                  vk::to_string(src->info.pixel_format), vk::to_string(dst->info.pixel_format));
    }

    // The region both images have (the destination may be smaller: shrunk render targets).
    const u32 base_width = std::min(src->info.size.width, dst->info.size.width);
    const u32 base_height = std::min(src->info.size.height, dst->info.size.height);
    const u32 base_depth =
        dst->info.type == AmdGpu::ImageType::Color3D ? dst->info.size.depth : src->info.size.depth;

    // Match sample count before copying
    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    boost::container::small_vector<vk::ImageCopy, 8> regions;

    const vk::ImageAspectFlags src_aspect = src->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;
    const vk::ImageAspectFlags dst_aspect = dst->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;

    const bool src_is_2d = ConvertImageType(src->info.type) == vk::ImageType::e2D;
    const bool src_is_3d = ConvertImageType(src->info.type) == vk::ImageType::e3D;

    const bool dst_is_2d = ConvertImageType(dst->info.type) == vk::ImageType::e2D;
    const bool dst_is_3d = ConvertImageType(dst->info.type) == vk::ImageType::e3D;

    const bool is_2d_to_3d = src_is_2d && dst_is_3d;
    const bool is_3d_to_2d = src_is_3d && dst_is_2d;
    const bool is_same_type = !is_2d_to_3d && !is_3d_to_2d;

    for (u32 mip = 0; mip < num_mips; ++mip) {
        const u32 mip_w = std::max(base_width >> mip, 1u);
        const u32 mip_h = std::max(base_height >> mip, 1u);
        const u32 mip_d = std::max(base_depth >> mip, 1u);

        const auto [src_layers, dst_layers] = SanitizeCopyLayers(src->info, dst->info, mip_d);

        vk::ImageCopy region{};
        region.srcSubresource.aspectMask = src_aspect;
        region.srcSubresource.mipLevel = mip;
        region.srcSubresource.baseArrayLayer = 0;
        region.dstSubresource.aspectMask = dst_aspect;
        region.dstSubresource.mipLevel = mip;
        region.dstSubresource.baseArrayLayer = 0;

        if (is_same_type) {
            // 2D->2D OR 3D->3D
            if (src_is_3d) {
                // 3D images must use layerCount=1
                region.srcSubresource.layerCount = 1;
                region.dstSubresource.layerCount = 1;
                region.extent = vk::Extent3D(mip_w, mip_h, mip_d);
            } else {
                // Array images
                const u32 copy_layers = std::min(src_layers, dst_layers);
                region.srcSubresource.layerCount = copy_layers;
                region.dstSubresource.layerCount = copy_layers;
                region.extent = vk::Extent3D(mip_w, mip_h, 1);
            }
        } else if (is_2d_to_3d) {
            // 2D array -> 3D volume
            region.srcSubresource.layerCount = src_layers;
            region.dstSubresource.layerCount = 1;
            region.extent = vk::Extent3D(mip_w, mip_h, src_layers);
        } else if (is_3d_to_2d) {
            // 3D volume -> 2D array
            region.srcSubresource.layerCount = 1;
            region.dstSubresource.layerCount = dst_layers;
            region.extent = vk::Extent3D(mip_w, mip_h, dst_layers);
        }

        regions.push_back(region);
    }

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyImage(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->GetImage(),
                     vk::ImageLayout::eTransferDstOptimal, regions);

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                                  const VideoCore::Buffer* buffer, u64 offset) {
    AssertCpRecordingLane();
    const u32 num_mips = std::min(src->info.resources.levels, dst->info.resources.levels);
    const u32 num_layers = std::min(src->info.resources.layers, dst->info.resources.layers);
    ASSERT(src->info.resources.layers == dst->info.resources.layers && num_mips == 1);

    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    vk::BufferImageCopy buffer_copy = {
        .bufferOffset = offset,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource{
            .aspectMask = src->aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
            .mipLevel = 0u,
            .baseArrayLayer = 0,
            .layerCount = num_layers,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {src->info.size.width, src->info.size.height, src->info.size.depth},
    };
    const auto copy_size = BufferImageCopySize(buffer_copy, src->info.pixel_format);

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    needs_flush |= IsBufferAccessed(buffer, offset, copy_size);
    if (needs_flush) {
        FlushBarriers();
    }

    auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyImageToBuffer(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal,
                             buffer->Handle(), buffer_copy);

    const vk::MemoryBarrier2 post_copy_barrier = {
        .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
        .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .dependencyFlags = vk::DependencyFlagBits::eByRegion,
        .memoryBarrierCount = 1u,
        .pMemoryBarriers = &post_copy_barrier,
    });

    buffer_copy.imageSubresource.aspectMask = dst->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;
    cmdbuf.copyBufferToImage(buffer->Handle(), dst->GetImage(),
                             vk::ImageLayout::eTransferDstOptimal, buffer_copy);

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice) {
    AssertCpRecordingLane();
    const auto dst_dim = dst->info.props.is_block ? 2 : 0;
    const auto mip_block_w = std::max(dst->info.size.width >> (mip + dst_dim), 1u);
    const auto mip_block_h = std::max(dst->info.size.height >> (mip + dst_dim), 1u);
    const auto mip_block_p = std::max(dst->info.mips_layout[mip].pitch >> dst_dim, 1u);

    const auto src_dim = src->info.props.is_block ? 2 : 0;
    ASSERT(mip_block_w == (src->info.size.width >> src_dim));
    ASSERT(mip_block_h == (src->info.size.height >> src_dim));
    ASSERT(mip_block_p == (src->info.pitch >> src_dim));

    const auto [src_layers, dst_layers] =
        SanitizeCopyLayers(src->info, dst->info, src->info.size.depth);

    const vk::ImageCopy image_copy{
        .srcSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = src_layers,
        },
        .dstSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = mip,
            .baseArrayLayer = slice,
            .layerCount = dst_layers,
        },
        .extent = {src->info.size.width, src->info.size.height, src->info.size.depth},
    };

    SetBackingSamples(dst, dst->info.num_samples);
    SetBackingSamples(src, src->info.num_samples);

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyImage(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->GetImage(),
                     vk::ImageLayout::eTransferDstOptimal, image_copy);

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst) {
    AssertCpRecordingLane();
    if (src->info.num_samples == 1 && dst->info.num_samples == 1) {
        if (instance.IsMaintenance8Supported() ||
            src->info.props.is_depth == dst->info.props.is_depth) {
            CopyImage(src, dst);
        } else {
            // Perform depth from/to color copy using the intermediate copy buffer.
            static constexpr size_t COPY_BUFFER_SIZE = 128_MB;
            const auto copy_ref =
                staging_pool.Request(COPY_BUFFER_SIZE, VideoCore::MemoryType::DeviceLocal);
            CopyImageWithBuffer(src, dst, copy_ref.buffer, copy_ref.offset);
        }
    } else if (src->info.num_samples == 1 && dst->info.num_samples > 1 &&
               dst->info.props.is_depth) {
        // Perform a rendering pass to transfer the channels of source as samples in dest.
        bool needs_flush =
            Transit(src, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
        needs_flush |= Transit(dst, vk::ImageLayout::eDepthStencilAttachmentOptimal,
                               vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                   vk::PipelineStageFlagBits2::eLateFragmentTests,
                               vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
        if (needs_flush) {
            FlushBarriers();
        }

        blit_helper->ReinterpretColorAsMsDepth(
            dst->info.size.width, dst->info.size.height, dst->info.num_samples,
            src->info.pixel_format, dst->info.pixel_format, src->GetImage(), dst->GetImage());
    } else {
        LOG_WARNING(Render_Vulkan, "Unimplemented depth overlap copy");
    }
}

void Runtime::CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                               const VideoCore::SubresourceRange& sub_range) {
    AssertCpRecordingLane();
    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto aspect_mask = src->aspect_mask & dst->aspect_mask;

    const vk::ImageCopy region = {
        .srcSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .srcOffset = {0, 0, 0},
        .dstSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .dstOffset = {0, 0, 0},
        .extent = {dst->info.size.width, dst->info.size.height, 1},
    };

    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.copyImage(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->GetImage(),
                     vk::ImageLayout::eTransferDstOptimal, region);

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                           const VideoCore::SubresourceRange& src_range,
                           const VideoCore::SubresourceRange& dst_range) {
    AssertCpRecordingLane();
    SetBackingSamples(dst, 1, false);
    scheduler.EndRendering();

    const bool needs_resolve = src->backing->num_samples != 1;
    const auto dst_stage =
        needs_resolve ? vk::PipelineStageFlagBits2::eResolve : vk::PipelineStageFlagBits2::eCopy;

    bool needs_flush = Transit(src, vk::ImageLayout::eTransferSrcOptimal, dst_stage,
                               vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal, dst_stage,
                           vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto cmdbuf = scheduler.Recorder();
    const auto [src_layers, dst_layers] = SanitizeCopyLayers(src->info, dst->info, 1);
    if (!needs_resolve) {
        const vk::ImageCopy region = {
            .srcSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->info.size.width, src->info.size.height, 1},
        };
        cmdbuf.copyImage(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->GetImage(),
                         vk::ImageLayout::eTransferDstOptimal, region);
    } else {
        const vk::ImageResolve region = {
            .srcSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->info.size.width, src->info.size.height, 1},
        };
        cmdbuf.resolveImage(src->GetImage(), vk::ImageLayout::eTransferSrcOptimal, dst->GetImage(),
                            vk::ImageLayout::eTransferDstOptimal, region);
    }

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                         const vk::ClearValue& clear_value) {
    AssertCpRecordingLane();
    scheduler.EndRendering();

    const bool needs_flush =
        Transit(dst, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eClear,
                vk::AccessFlagBits2::eTransferWrite, range);
    if (needs_flush) {
        FlushBarriers();
    }

    const vk::ImageSubresourceRange vk_range = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = range.base.level,
        .levelCount = range.extent.levels,
        .baseArrayLayer = range.base.layer,
        .layerCount = range.extent.layers,
    };
    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.clearColorImage(dst->GetImage(), vk::ImageLayout::eTransferDstOptimal, clear_value.color,
                           vk_range);

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing) {
    AssertCpRecordingLane();
    auto& backing = image->backing;
    auto& backing_images = image->backing_images;
    const auto& info = image->info;
    if (!backing || backing->num_samples == num_samples) {
        return;
    }
    ++hazard_seq;
    ASSERT_MSG(!image->info.props.is_depth, "Swapping samples is only valid for color images");
    VideoCore::Image::BackingImage* new_backing;
    auto it = std::ranges::find(backing_images, num_samples,
                                &VideoCore::Image::BackingImage::num_samples);
    if (it == backing_images.end()) {
        auto new_image_ci = backing->image.image_ci;
        new_image_ci.samples = LiverpoolToVK::NumSamples(num_samples, image->supported_samples);

        new_backing = &backing_images.emplace_back();
        new_backing->num_samples = num_samples;
        new_backing->image = VideoCore::UniqueImage{instance.GetDevice(), instance.GetAllocator()};
        new_backing->image.Create(new_image_ci);

        Vulkan::SetObjectName(instance.GetDevice(), new_backing->image.image,
                              "Image {}x{}x{} {} {} {:#x}:{:#x} L:{} M:{} S:{} (backing)",
                              info.size.width, info.size.height, info.size.depth,
                              AmdGpu::NameOf(info.tile_mode), vk::to_string(info.pixel_format),
                              info.guest_address, info.guest_size, info.resources.layers,
                              info.resources.levels, num_samples);
    } else {
        new_backing = std::addressof(*it);
    }

    if (copy_backing) {
        scheduler.EndRendering();
        ASSERT(image->info.resources.levels == 1 && image->info.resources.layers == 1);

        // Transition current backing to shader read layout
        Transit(image, vk::ImageLayout::eShaderReadOnlyOptimal,
                vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);

        // Transition dest backing to color attachment layout, not caring of previous contents
        constexpr auto dst_stage = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        constexpr auto dst_access =
            vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
        constexpr auto dst_layout = vk::ImageLayout::eColorAttachmentOptimal;
        if (iss::phase::g_owner.load(std::memory_order_relaxed) == this) {
            iss::phase::g_foreign.store(true, std::memory_order_relaxed);
        }
        image_barriers.push_back(vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = new_backing->image,
            .subresourceRange{
                .aspectMask = image->aspect_mask,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = image->info.resources.layers,
            },
        });
        FlushBarriers();

        // Copy between ms and non ms backing images
        blit_helper->CopyBetweenMsImages(
            info.size.width, info.size.height, new_backing->num_samples, info.pixel_format,
            backing->num_samples > 1, backing->image, new_backing->image);

        // Update current layout in tracker to new backings layout
        new_backing->state.layout = dst_layout;
        new_backing->state.access_mask = dst_access;
        new_backing->state.pl_stage = dst_stage;
    }

    backing = new_backing;
}

bool Runtime::IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                               bool check_read_access) {
    if (handle == untracked_reads && check_read_access && handle) {
        // ISS_UNIFIED_MEMORY: its reads are not recorded; a write orders after all of them.
        if (BarrierTraceEnabled()) {
            barrier_trace.pending_unified = true;
        }
        return true;
    }
    MakeCurrent(handle);
    bool has_access = resource->write_ranges.Overlaps(offset, offset + size);
    if (check_read_access && !has_access) {
        has_access |= resource->read_ranges.Overlaps(offset, offset + size);
    }
    return has_access;
}

namespace {
/// UploadOverlapProbe state: last use tick per (buffer, 1 MB block), command processor thread.
struct UploadOverlap {
    static constexpr u64 BlockShift = 16; // 64 KB blocks (a 1 MB first run gave the same split)
    std::unordered_map<u64, u64> last_use;
    // Bytes and uploads by when the destination was last used: never, finished, submitted and
    // still running, in the session being recorded (before or since the last barrier).
    std::array<u64, 5> bytes{}, uploads{};
    u64 report_ns{};
    static u64 Key(const VideoCore::Buffer* handle, u64 block) {
        return reinterpret_cast<u64>(handle) * 0x9E3779B97F4A7C15ull ^ block;
    }
};
UploadOverlap& Overlap() {
    static UploadOverlap state;
    return state;
}
} // namespace

bool Runtime::UploadOverlapProbe() {
    static const bool enabled = [] {
        const char* p = std::getenv("ISS_UPLOAD_OVERLAP_PROBE");
        return p && p[0] == '1';
    }();
    return enabled;
}

u64 Runtime::LastUseTick(const VideoCore::Buffer* handle, u64 offset, u64 size) const {
    auto& o = Overlap();
    u64 tick = 0;
    if (size == 0) return 0;
    for (u64 b = offset >> UploadOverlap::BlockShift; b <= (offset + size - 1) >> UploadOverlap::BlockShift; ++b) {
        if (const auto it = o.last_use.find(UploadOverlap::Key(handle, b)); it != o.last_use.end()) {
            tick = std::max(tick, it->second);
        }
    }
    return tick;
}

void Runtime::NoteUploadOverlap(const VideoCore::Buffer* handle, u64 offset, u64 size) {
    auto& o = Overlap();
    const u64 tick = LastUseTick(handle, offset, size);
    const u64 current = scheduler.CurrentTick();
    size_t kind;
    if (tick == 0) kind = 0;
    else if (tick >= current) kind = IsBufferAccessed(handle, offset, size, true) ? 4 : 3;
    else if (scheduler.IsFree(tick)) kind = 1;
    else kind = 2;
    o.bytes[kind] += size;
    ++o.uploads[kind];
    const u64 now = Common::Perf::NowNs();
    if (now - o.report_ns >= 5'000'000'000ULL) {
        const double seconds = o.report_ns ? double(now - o.report_ns) / 1e9 : 5.0;
        const auto mb = [&](size_t k) { return o.bytes[k] / 1048576.0 / seconds; };
        const auto n = [&](size_t k) { return o.uploads[k] / seconds; };
        std::fprintf(stderr,
                     "UPLOAD_OVERLAP MB/s (uploads/s): never_used %.1f (%.0f) finished %.1f (%.0f) "
                     "in_flight %.1f (%.0f) this_session_before_barrier %.1f (%.0f) "
                     "since_last_barrier %.1f (%.0f) blocks %zu\n",
                     mb(0), n(0), mb(1), n(1), mb(2), n(2), mb(3), n(3), mb(4), n(4),
                     o.last_use.size());
        o.bytes = {};
        o.uploads = {};
        o.report_ns = now;
    }
}

void Runtime::AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                           vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access) {
    AssertCpRecordingLane();
    if (UploadOverlapProbe() && handle && size != 0 &&
        !(src_access & vk::AccessFlagBits2::eTransferWrite)) {
        // A GPU use of the range (read, or a GPU write other than the upload copies themselves).
        auto& o = Overlap();
        const u64 tick = scheduler.CurrentTick();
        const u64 last = std::min(offset + size - 1, offset + (u64{4} << 30));
        for (u64 b = offset >> UploadOverlap::BlockShift; b <= last >> UploadOverlap::BlockShift; ++b) {
            o.last_use[UploadOverlap::Key(handle, b)] = tick;
        }
    }
    if (handle == untracked_reads && handle &&
        !(src_access & (vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite |
                        vk::AccessFlagBits2::eMemoryWrite |
                        vk::AccessFlagBits2::eColorAttachmentWrite |
                        vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
                        vk::AccessFlagBits2::eTransformFeedbackWriteEXT))) {
        // ISS_UNIFIED_MEMORY: reads of the imported heap are not kept as ranges (thousands per
        // frame); the next barrier still waits for their stages.
        memory_barrier.srcStageMask |= src_stage;
        return;
    }
    MakeCurrent(handle);
    if (!iss::phase::g_run_access.load(std::memory_order_relaxed) &&
        iss::phase::g_owner.load(std::memory_order_relaxed) == this) {
        // Compute phases: recorded by something else than a dispatch of the open run.
        iss::phase::g_foreign.store(true, std::memory_order_relaxed);
    }

    const Interval range = {
        .start = offset,
        .end = offset + size,
    };

    constexpr static vk::AccessFlags2 READ_MASK =
        vk::AccessFlagBits2::eIndexRead | vk::AccessFlagBits2::eVertexAttributeRead |
        vk::AccessFlagBits2::eUniformRead | vk::AccessFlagBits2::eShaderRead |
        vk::AccessFlagBits2::eColorAttachmentRead |
        vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eTransferRead |
        vk::AccessFlagBits2::eMemoryRead;

    constexpr static vk::AccessFlags2 WRITE_MASK =
        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eColorAttachmentWrite |
        vk::AccessFlagBits2::eDepthStencilAttachmentWrite | vk::AccessFlagBits2::eTransferWrite |
        vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eTransformFeedbackWriteEXT;

    if (src_access & WRITE_MASK) {
        resource->write_ranges.Add(range);
        ++hazard_seq;
    }
    if (src_access & READ_MASK) {
        resource->read_ranges.Add(range);
    }

    memory_barrier.srcStageMask |= src_stage;
    memory_barrier.srcAccessMask |= src_access & WRITE_MASK;
}

void Runtime::FlushHazards() {
    if (!GuestSyncBarriers()) {
        FlushBarriers();
        return;
    }
    // The port's own transfers (uploads, copies, readbacks, fills) and image layout transitions
    // are not covered by the guest's synchronization: they always flush as before.
    constexpr vk::PipelineStageFlags2 transfer_stages =
        vk::PipelineStageFlagBits2::eCopy | vk::PipelineStageFlagBits2::eClear |
        vk::PipelineStageFlagBits2::eResolve | vk::PipelineStageFlagBits2::eBlit |
        vk::PipelineStageFlagBits2::eAllTransfer | vk::PipelineStageFlagBits2::eHost;
    constexpr vk::AccessFlags2 transfer_writes = vk::AccessFlagBits2::eTransferWrite |
                                                 vk::AccessFlagBits2::eHostWrite |
                                                 vk::AccessFlagBits2::eMemoryWrite;
    auto& st = guest_sync_stats;
    ++st.calls;
    const bool image = !image_barriers.empty();
    const bool transfer = (memory_barrier.srcStageMask & transfer_stages) ||
                          (memory_barrier.srcAccessMask & transfer_writes);
    if (guest_sync_pending || image || transfer) {
        st.sync += guest_sync_pending;
        st.image += !guest_sync_pending && image;
        st.transfer += !guest_sync_pending && !image && transfer;
        FlushBarriers();
    } else {
        ++st.skipped;
    }
    const u64 now = Common::Perf::NowNs();
    if (now - st.report_ns >= 5'000'000'000ULL) {
        const double seconds = st.report_ns ? double(now - st.report_ns) / 1e9 : 5.0;
        std::fprintf(stderr,
                     "GUEST_SYNC hazards/s=%.0f flushed_after_sync/s=%.0f image/s=%.0f "
                     "transfer/s=%.0f skipped/s=%.0f images_folded/s=%.0f\n",
                     st.calls / seconds, st.sync / seconds, st.image / seconds,
                     st.transfer / seconds, st.skipped / seconds, guest_sync_folded / seconds);
        guest_sync_folded = 0;
        st = {};
        st.report_ns = now;
    }
}

bool Runtime::MergeRenderTargetBarriers() {
    static const bool enabled = [] {
        const char* p = std::getenv("ISS_MERGE_RT_BARRIERS");
        const bool on = p && p[0] == '1';
        std::fprintf(stderr, "PORT_TUNING merge_rt_barriers=%d\n", on);
        return on;
    }();
    return enabled;
}

bool Runtime::HasPendingImageBarrier(const VideoCore::Image* image) const {
    const vk::Image handle = const_cast<VideoCore::Image*>(image)->GetImage();
    for (const auto& b : image_barriers) {
        if (b.image == handle) return true;
    }
    return false;
}

[[gnu::noinline]] void Runtime::FlushBarriers() {
    AssertCpRecordingLane();
    if (BarrierTraceEnabled() && (memory_barrier.srcStageMask || !image_barriers.empty())) {
        auto& t = barrier_trace;
        ++t.flushes;
        if (memory_barrier.srcStageMask) {
            ++t.memory;
        } else {
            ++t.image_only;
        }
        if (std::exchange(t.pending_unified, false)) {
            ++t.unified_forced;
        }
        ++t.callers[reinterpret_cast<u64>(__builtin_return_address(0)) - TraceImageBase()];
        const u64 now = Common::Perf::NowNs();
        if (now - t.report_ns >= 5'000'000'000ULL) {
            const double seconds = t.report_ns ? double(now - t.report_ns) / 1e9 : 5.0;
            std::vector<std::pair<u64, u64>> top(t.callers.begin(), t.callers.end());
            std::sort(top.begin(), top.end(),
                      [](const auto& a, const auto& b) { return a.second > b.second; });
            std::fprintf(stderr,
                         "BARRIER_TRACE flushes/s=%.0f memory/s=%.0f image_only/s=%.0f "
                         "unified_forced/s=%.0f image_base=0x%llx\n",
                         t.flushes / seconds, t.memory / seconds, t.image_only / seconds,
                         t.unified_forced / seconds, (unsigned long long)TraceImageBase());
            for (size_t i = 0; i < top.size() && i < 12; ++i) {
                std::fprintf(stderr, "BARRIER_TRACE caller=+0x%llx %.0f/s\n",
                             (unsigned long long)top[i].first, top[i].second / seconds);
            }
            t.flushes = t.memory = t.image_only = t.unified_forced = 0;
            t.callers.clear();
            t.report_ns = now;
        }
    }
    vk::DependencyInfo dep_info{};

    if (memory_barrier.srcStageMask) {
        dep_info.pMemoryBarriers = &memory_barrier;
        dep_info.memoryBarrierCount = 1U;
    }
    if (!image_barriers.empty()) {
        dep_info.pImageMemoryBarriers = image_barriers.data();
        dep_info.imageMemoryBarrierCount = static_cast<u32>(image_barriers.size());
    }

    if (!dep_info.memoryBarrierCount && !dep_info.imageMemoryBarrierCount) {
        return;
    }
    ++flush_seq;
    guest_sync_pending = false;
    Common::Perf::Add(Common::Perf::BarrierFlushes);
    if (dep_info.memoryBarrierCount) {
        Common::Perf::Add(Common::Perf::BufferBarrierFlushes);
    }

    scheduler.EndRendering();
    const auto cmdbuf = scheduler.Recorder();
    cmdbuf.pipelineBarrier2(dep_info);
    if (iss::phase::g_owner.load(std::memory_order_relaxed) == this) {
        // Compute phases: nothing recorded since this flush is foreign yet.
        iss::phase::g_foreign.store(false, std::memory_order_relaxed);
    }

    memory_barrier.srcStageMask = vk::PipelineStageFlagBits2::eNone;
    memory_barrier.srcAccessMask = vk::AccessFlagBits2::eNone;

    image_barriers.clear();
    for (auto& resource : resources) {
        resource.read_ranges.Clear();
        resource.write_ranges.Clear();
        // Barrier pool (ISS_BARRIER_POOL=1): the entry stays, free, with the storage of its
        // range lists, instead of being destroyed and allocated again at the next access.
        resource.handle = nullptr;
    }
    if (!BarrierPool()) {
        resources.clear();
    }
    resource = nullptr;
}

void Runtime::MakeCurrent(const VideoCore::Buffer* handle) {
    if (resource && resource->handle == handle) {
        return;
    }
    auto& slot = resource_slots[(reinterpret_cast<uintptr_t>(handle) * 0x9E3779B97F4A7C15ULL) >>
                                58];
    if (slot != 0 && slot <= resources.size() && resources[slot - 1].handle == handle) {
        resource = &resources[slot - 1];
        return;
    }
    const auto remember = [&] {
        slot = static_cast<u32>(resource - resources.data()) + 1;
    };
    auto it = std::ranges::find(resources, handle, &BufferBarriers::handle);
    if (it != resources.end()) {
        resource = std::addressof(*it);
        remember();
        return;
    }
    if (BarrierPool()) {
        // A free entry left by the last flush (empty range lists, storage kept).
        const VideoCore::Buffer* const none = nullptr;
        auto free_it = std::ranges::find(resources, none, &BufferBarriers::handle);
        if (free_it != resources.end()) {
            free_it->handle = handle;
            resource = std::addressof(*free_it);
            remember();
            return;
        }
    }
    resource = &resources.emplace_back(handle);
    remember();
}

} // namespace Vulkan
