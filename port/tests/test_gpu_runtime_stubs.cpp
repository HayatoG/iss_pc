// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <setjmp.h>
// Renderer tests have no guest process. Clock/host-thread services work; guest accesses abort.
extern "C" {
thread_local sigjmp_buf* runtime_fault_recover = nullptr;
uint32_t runtime_disabled_optimizations = 0;
uint64_t runtime_tsc_frequency() { return 1000000000; }
int runtime_file_translate(const char*, char*, size_t) { std::abort(); }
uint64_t runtime_memory_clamp(uintptr_t, uint64_t) { std::abort(); }
uint64_t runtime_process_time_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
int runtime_memory_region(uintptr_t, uintptr_t*, uintptr_t*, int*) { std::abort(); }
void runtime_memory_set_gpu_hooks(void (*)(uintptr_t, uint64_t),
    void (*)(uintptr_t, uint64_t), void (*)(uintptr_t, uint64_t)) { std::abort(); }
void runtime_thread_attach_host(const char*) {}
void runtime_memory_gpu_protect(uintptr_t, uint64_t, int, int) { std::abort(); }
void runtime_restart() { std::abort(); }
uint64_t runtime_process_time_counter() { return runtime_process_time_us() * 1000; }
uint64_t runtime_read_tsc() { return runtime_process_time_counter(); }
int32_t* runtime_errno() { std::abort(); }
int runtime_memory_write_backing(uintptr_t, const void*, uint64_t) { std::abort(); }
int runtime_memory_fill_backing(uintptr_t, int, uint64_t) { std::abort(); }
int runtime_memory_read_backing(uintptr_t, void*, uint64_t) { std::abort(); }
void* runtime_memory_backing_view(uintptr_t, uint64_t) { return nullptr; } // TLG_UNIFIED_MEMORY off
void runtime_report() {}
// Karma and save services (libtlggpu's karma shims); renderer tests never reach them.
const char* runtime_file_user_dir() { return "."; }
struct IssKarmaStatus;
void runtime_karma_status(IssKarmaStatus*) { std::abort(); }
const char* runtime_karma_compatibility_reason() { return ""; }
void runtime_gameplay_load_begin() {}
void runtime_karma_request(int) { std::abort(); }
void runtime_karma_set_enabled(int) {}
int runtime_mouse_aim_installed() { return 0; }
int runtime_pad_set_key_binds(const char*) { std::abort(); }
int runtime_pad_key_binding(const char*, int, char*, size_t) { std::abort(); }
// The shared overlay now links trophy callbacks; these tests still have no guest/save session.
struct IssTrophyBackend;
// The overlay registers its callback table at library load, before any guest exists.
// Accept registration only; actual save/guest operations below must still abort.
void runtime_trophy_set_backend(const IssTrophyBackend*) {}
void runtime_trophy_save_open(int,int,uint64_t) { std::abort(); }
void runtime_trophy_save_part(int,const void*,int64_t,int64_t,int) { std::abort(); }
void runtime_trophy_save_close(int) { std::abort(); }
int runtime_trophy_save_mode_ready() { return 0; }
}


extern "C" const char* runtime_gameplay_problem(){return "";}
extern "C" const char* runtime_power_wheel_diagnostic_reason(){return "not-attached";}

// Built-in Smoke UI: renderer tests have no guest runtime.
extern "C" int runtime_smoke_dash_status(void){return 0;}
extern "C" void runtime_smoke_dash_set_enabled(int){std::abort();}
