// SPDX-License-Identifier: GPL-2.0-or-later
// ISS_FRAME_LOG=<csv> (diagnostics, off by default): one row per shown frame with the time since the
// previous one and what the renderer and the game's file layer did in between. Rows are buffered and
// written by their own thread twice a second (the game ends through _Exit: the last half second is
// lost). F2 marks a moment (a stutter or pop-in the player saw). Times in ns are summed over all
// threads, so a column can exceed the frame time. GPU time arrives when submissions complete, a few
// frames later than the work. Called by the presenting thread only.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "common/perf_stats.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

// port/src/runtime_file.c: opens, reads, bytes read, ns spent reading, since the start.
extern "C" void runtime_file_stats(uint64_t out[4]);
extern "C" void tlggpu_overlay_notice(const char* text, float seconds);

namespace iss::frame_log {

inline const char* Path() {
    static const char* const path = [] {
        const char* p = std::getenv("ISS_FRAME_LOG");
        return p && *p ? p : nullptr;
    }();
    return path;
}

inline bool Enabled() {
    return Path() != nullptr;
}

namespace detail {

namespace Perf = Common::Perf;

#define ISS_FRAME_COUNTERS(X)                                                                     \
    X(PipelineCreates) X(PipelineCreateNs) X(PipelineStallNs) X(PipelineSkips) X(ShaderCompiles)  \
    X(ShaderCompileNs) X(GpuProfileBusyNs) X(GpuWaitNs) X(GpuLagWaitNs) X(CpIdleNs)               \
    X(RecorderSyncNs) X(ReadbackReads) X(ReadbackStallNs) X(ReadbackSyncNs) X(FaultWrites)        \
    X(FaultReads) X(ProtectCalls) X(RenderPasses) X(RenderPassRestarts) X(BarrierFlushes)         \
    X(CopyBarrierFlushes) X(BufferUploadBytes) X(AsyncUploadBusyNs) X(AsyncUploadWaitNs)          \
    X(ImageCreates) X(ImageDeletes) X(ImageRefreshes) X(ImageUploadBytes) X(ImageCreateNs)        \
    X(ImageRefreshNs) X(BufferUploadNs)

inline constexpr Perf::Counter Counters[] = {
#define ISS_ENTRY(name) Perf::name,
    ISS_FRAME_COUNTERS(ISS_ENTRY)
#undef ISS_ENTRY
};
inline constexpr size_t NumCounters = sizeof(Counters) / sizeof(Counters[0]);

struct Writer {
    std::mutex mutex;
    std::string pending;
    FILE* file{};

    explicit Writer(const char* path) {
        file = std::fopen(path, "w");
        if (!file) {
            std::fprintf(stderr, "FRAME_LOG cannot write %s\n", path);
            return;
        }
        std::fputs("frame,unix_ms,t_us,interval_us,mark", file);
#define ISS_NAME(name) std::fputs("," #name, file);
        ISS_FRAME_COUNTERS(ISS_NAME)
#undef ISS_NAME
        std::fputs(",file_opens,file_reads,file_bytes,file_read_ns,ram_ws_mb,ram_private_mb,vram_mb\n",
                   file);
        std::thread([this] {
            std::string out;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds{500});
                {
                    std::scoped_lock lock{mutex};
                    out.swap(pending);
                }
                std::fwrite(out.data(), 1, out.size(), file);
                std::fflush(file);
                out.clear();
            }
        }).detach();
        std::fprintf(stderr, "FRAME_LOG writing %s (F2 marks a moment)\n", path);
    }
};

} // namespace detail

/// now_ns: the steady clock at this shown frame. vram: bytes of device memory in use, asked once a
/// second.
template <typename VramFunc>
void Frame(uint64_t now_ns, VramFunc&& vram) {
    if (!Enabled()) {
        return;
    }
    using namespace detail;
    static Writer* const writer = new Writer(Path()); // lives for the process
    if (!writer->file) {
        return;
    }
    static uint64_t frame, last_ns, last_memory_ns, last_values[NumCounters], last_files[4];
    static uint64_t ws_mb, private_mb, vram_mb;
    static bool mark_was_down;

    uint64_t values[NumCounters];
    for (size_t i = 0; i < NumCounters; ++i) {
        values[i] = Common::Perf::Total(Counters[i]);
    }
    uint64_t files[4];
    runtime_file_stats(files);

    int mark = 0;
#ifdef _WIN32
    const bool down = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    mark = down && !mark_was_down;
    mark_was_down = down;
#endif
    if (mark) {
        tlggpu_overlay_notice("Stutter marked", 1.5f);
    }
    if (now_ns - last_memory_ns >= 1'000'000'000ull) {
        last_memory_ns = now_ns;
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX memory{};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                    reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                                    sizeof(memory))) {
            ws_mb = memory.WorkingSetSize >> 20;
            private_mb = memory.PrivateUsage >> 20;
        }
#endif
        vram_mb = vram() >> 20;
    }
    if (last_ns) { // The first frame only takes the starting values.
        const auto unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
        char row[1024];
        int n = std::snprintf(row, sizeof(row), "%llu,%lld,%llu,%llu,%d", (unsigned long long)frame,
                              (long long)unix_ms, (unsigned long long)(now_ns / 1000),
                              (unsigned long long)((now_ns - last_ns) / 1000), mark);
        for (size_t i = 0; i < NumCounters && n < int(sizeof(row)); ++i) {
            n += std::snprintf(row + n, sizeof(row) - n, ",%llu",
                               (unsigned long long)(values[i] - last_values[i]));
        }
        if (n < int(sizeof(row))) {
            n += std::snprintf(row + n, sizeof(row) - n, ",%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                               (unsigned long long)(files[0] - last_files[0]),
                               (unsigned long long)(files[1] - last_files[1]),
                               (unsigned long long)(files[2] - last_files[2]),
                               (unsigned long long)(files[3] - last_files[3]),
                               (unsigned long long)ws_mb, (unsigned long long)private_mb,
                               (unsigned long long)vram_mb);
        }
        if (n > 0 && n < int(sizeof(row))) {
            std::scoped_lock lock{writer->mutex};
            writer->pending.append(row, size_t(n));
        }
    }
    ++frame;
    last_ns = now_ns;
    for (size_t i = 0; i < NumCounters; ++i) {
        last_values[i] = values[i];
    }
    for (int i = 0; i < 4; ++i) {
        last_files[i] = files[i];
    }
}

/// The game's own frame boundaries (iss_frame_boundary.h), written to <csv>.guest.csv: kind 0 = the
/// game thread asked for a flip, kind 1 = the command processor reached that flip. Counter columns
/// of kind 1 rows are the changes between two flips in the command stream, i.e. one game frame of
/// translation work (passes, barriers, uploads are exact; GPU time and readbacks still arrive late).
/// Each kind is called by one thread.
inline void BoundaryImpl(int kind) {
    if (!Enabled() || kind < 0 || kind > 1) {
        return;
    }
    using namespace detail;
    static const std::string path = std::string{Path()} + ".guest.csv";
    static std::mutex mutex;
    static FILE* const file = [] {
        FILE* f = std::fopen(path.c_str(), "w");
        if (f) {
            std::fputs("kind,t_us,interval_us", f);
#define ISS_NAME(name) std::fputs("," #name, f);
            ISS_FRAME_COUNTERS(ISS_NAME)
#undef ISS_NAME
            std::fputc('\n', f);
        }
        return f;
    }();
    if (!file) {
        return;
    }
    static uint64_t last_us[2], last_values[NumCounters], rows;
    const uint64_t now = Common::Perf::NowNs() / 1000;
    char row[1024];
    int n = std::snprintf(row, sizeof(row), "%d,%llu,%llu", kind, (unsigned long long)now,
                          (unsigned long long)(last_us[kind] ? now - last_us[kind] : 0));
    last_us[kind] = now;
    for (size_t i = 0; i < NumCounters && n < int(sizeof(row)); ++i) {
        uint64_t delta = 0;
        if (kind == 1) {
            const uint64_t value = Common::Perf::Total(Counters[i]);
            delta = value - last_values[i];
            last_values[i] = value;
        }
        n += std::snprintf(row + n, sizeof(row) - n, ",%llu", (unsigned long long)delta);
    }
    if (n <= 0 || n >= int(sizeof(row)) - 1) {
        return;
    }
    row[n++] = '\n';
    std::scoped_lock lock{mutex};
    std::fwrite(row, 1, size_t(n), file); // buffered by the C library
    if (++rows % 256 == 0) {
        std::fflush(file);
    }
}

} // namespace iss::frame_log
