// SPDX-License-Identifier: GPL-2.0-or-later
// Preserve the driver's cache during long sessions and diagnostic termination.
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <xxhash.h>
#include "common/perf_stats.h"
#include "core/emulator_settings.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/driver_cache_data.h"

namespace Vulkan {
// Bumped after every pipeline creation or cache merge that can change the driver cache
// (vk_graphics_pipeline.cpp, vk_compute_pipeline.cpp, precompile_jobs.inl).
std::atomic<unsigned long long> g_iss_driver_cache_changes{0};

namespace {
bool EnvOn(const char* name){const char* v=std::getenv(name);return v&&v[0]=='1';}
double ThreadCpuMs(){
#ifdef _WIN32
    FILETIME created,exited,kernel,user;
    if(!GetThreadTimes(GetCurrentThread(),&created,&exited,&kernel,&user))return 0;
    const auto ticks=[](const FILETIME& t){return u64{t.dwHighDateTime}<<32|t.dwLowDateTime;};
    return double(ticks(kernel)+ticks(user))/1e4;
#else
    timespec ts;
    if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts)!=0)return 0;
    return double(ts.tv_sec)*1e3+double(ts.tv_nsec)/1e6;
#endif
}
}

bool PipelineCache::CheckpointDriverCache(bool force){
    // Vulkan internally synchronizes this cache (no EXTERNALLY_SYNCHRONIZED flag).
    // This mutex serializes our snapshot writers; no compiler or draw is skipped.
    static std::mutex mutex;
    static u64 previous_hash=0;
    static unsigned long long saved_changes=~0ull; // never saved: the first call reads the cache
    // ISS_PIPELINE_CHECKPOINT_DIRTY=1 (off by default): skip reading the cache out of the driver
    // when nothing was created or merged since the last saved snapshot.
    static const bool dirty_only=EnvOn("ISS_PIPELINE_CHECKPOINT_DIRTY");
    // ISS_PIPELINE_CHECKPOINT_STATS=1 (diagnostics, off by default): one line per call.
    static const bool report=EnvOn("ISS_PIPELINE_CHECKPOINT_STATS");
    std::scoped_lock guard{mutex};
    if(!EmulatorSettings.IsPipelineCacheEnabled()||!pipeline_cache)return false;
    const auto unix_ms=(unsigned long long)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto changes=g_iss_driver_cache_changes.load(std::memory_order_acquire);
    if(dirty_only&&!force&&changes==saved_changes){
        if(report)std::fprintf(stderr,"PIPELINE_CHECKPOINT_STATS unix_ms=%llu skipped=1 changes=%llu\n",unix_ms,changes);
        return true;
    }
    const auto started=Common::Perf::NowNs();
    const double cpu=report?ThreadCpuMs():0;
    const auto snapshot=instance.GetDevice().getPipelineCacheData(*pipeline_cache);
    if(snapshot.result!=vk::Result::eSuccess||snapshot.value.size()<32||snapshot.value.size()>256ULL*1024*1024-24){
        std::fprintf(stderr,"PIPELINE_CHECKPOINT unavailable result=%d\n",int(snapshot.result));return false;}
    const auto read=Common::Perf::NowNs();
    const u64 hash=XXH3_64bits(snapshot.value.data(),snapshot.value.size());
    const auto hashed=Common::Perf::NowNs();
    const auto note=[&](bool changed){
        if(report)std::fprintf(stderr,"PIPELINE_CHECKPOINT_STATS unix_ms=%llu skipped=0 changes=%llu bytes=%zu get_ms=%.1f hash_ms=%.1f total_ms=%.1f cpu_ms=%.1f written=%d\n",
            unix_ms,changes,snapshot.value.size(),double(read-started)/1e6,double(hashed-read)/1e6,
            double(Common::Perf::NowNs()-started)/1e6,ThreadCpuMs()-cpu,changed);
    };
    if(hash==previous_hash){saved_changes=changes;note(false);return true;}
    const auto bytes=PackDriverCache(snapshot.value);
    auto temporary=driver_cache_path;temporary+=L".pending-"+std::to_wstring(GetCurrentProcessId());
    HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE){std::fprintf(stderr,"PIPELINE_CHECKPOINT open error=%lu\n",GetLastError());return false;}
    DWORD written=0;bool ok=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr)&&written==bytes.size();
    if(ok)ok=FlushFileBuffers(file)!=0;const DWORD write_error=ok?0:GetLastError();CloseHandle(file);
    if(ok)ok=MoveFileExW(temporary.c_str(),driver_cache_path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
    if(ok){previous_hash=hash;saved_changes=changes;}
    note(ok);
    std::fprintf(stderr,"PIPELINE_CHECKPOINT ok=%d bytes=%zu elapsed_ms=%.3f error=%lu\n",ok,snapshot.value.size(),double(Common::Perf::NowNs()-started)/1e6,ok?0:write_error?write_error:GetLastError());
    return ok;
}
}
