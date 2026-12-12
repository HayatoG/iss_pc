/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include "runtime.h"
#include "cpu_check.h"
#include "isa_rewrite.h"
#include "orb_hook.h"
#include "cheat_hook.h"
#include "actor_hook.h"
#include "damage_hook.h"
#include "view_hook.h"
#include "iss_temporal_hook.h"
#include "iss_camera_hook.h"
#include "iss_mouse_aim.h"
#include "pause_arrow_input.h"
#include "iss_trophies.h"
#include "trophy_query_hook.h"
#include "iss_live_mods.h"
#include "iss_gameplay_live.h"
static IssLiveMods iss_live_mods;
#define ISS_PITCH_LIVE_ENABLED() __atomic_load_n(&iss_live_mods.camera_enabled,__ATOMIC_RELAXED)
#include "iss_camera_pitch_hook.h"
#include "gpu/tlggpu.h"
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static unsigned char *native_live_cells;
static uint32_t *native_minimap_cells;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
static unsigned cpu_missing_sets; /* CPU_SET_* the host lacks; the guest code needs them rewritten */
static IsaTable *isa_table; /* rewritten sites (--isa-rewrite); the fault handlers and the report read it */
#ifndef _WIN32
static uintptr_t guest_code_end; /* end of the image and its stub areas (emulation, red zone); TLG_CLOBBER_RED_ZONE */
#endif
static void isa_report_hook(void) { isa_rewrite_report(isa_table, stdout); }
int vulkan_smoke(void);

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
#include "controller_event_trace.h"
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
/* TLG_IMPORT_TRACE=<n>: each import the host runtime resolves goes through a stub that logs the
 * call (name, first four integer arguments, caller offset) for its first n calls, then jumps to
 * the implementation. Shows which system call precedes a guest fault during bring-up. */
static unsigned char *trace_stubs;
static uintptr_t *trace_made;
static uint32_t *trace_counts, trace_limit;
#define TRACE_STUB_SIZE 192
static ABI void trace_import(uint32_t index, const uint64_t *regs) {
    /* regs: rax, r9, r8, rcx, rdx, rsi, rdi, return address */
    if (__atomic_fetch_add(&trace_counts[index], 1, __ATOMIC_RELAXED) >= trace_limit) return;
    fprintf(stderr, "IMPORT %s(%#" PRIx64 ", %#" PRIx64 ", %#" PRIx64 ", %#" PRIx64 ") from +%#" PRIxPTR "\n",
            runtime_import_name(names[index]), regs[6], regs[5], regs[4], regs[3], (uintptr_t)regs[7] - (uintptr_t)image);
}
static uintptr_t trace_stub(uint64_t index, uintptr_t target) {
    if (trace_made[index]) return trace_made[index];
    unsigned char *t = trace_stubs + index * TRACE_STUB_SIZE, *p = t;
    static const unsigned char save[] = {0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x50, 0x48,0x81,0xec,0x80,0,0,0};
    memcpy(p, save, sizeof(save)); p += sizeof(save);
    for (int x = 0; x < 8; ++x) { unsigned char m[] = {0xf3,0x0f,0x7f,(unsigned char)(0x44|(x<<3)),0x24,(unsigned char)(x*16)}; memcpy(p, m, 6); p += 6; }
    uint32_t id = (uint32_t)index;
    *p++ = 0xbf; memcpy(p, &id, 4); p += 4;
    static const unsigned char lea[] = {0x48,0x8d,0xb4,0x24,0x80,0,0,0};
    memcpy(p, lea, sizeof(lea)); p += sizeof(lea);
    uintptr_t logger = (uintptr_t)trace_import;
    *p++ = 0x48; *p++ = 0xb8; memcpy(p, &logger, 8); p += 8;
    *p++ = 0xff; *p++ = 0xd0;
    for (int x = 0; x < 8; ++x) { unsigned char m[] = {0xf3,0x0f,0x6f,(unsigned char)(0x44|(x<<3)),0x24,(unsigned char)(x*16)}; memcpy(p, m, 6); p += 6; }
    static const unsigned char restore[] = {0x48,0x81,0xc4,0x80,0,0,0, 0x58,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f};
    memcpy(p, restore, sizeof(restore)); p += sizeof(restore);
    *p++ = 0x49; *p++ = 0xbb; memcpy(p, &target, 8); p += 8;
    *p++ = 0x41; *p++ = 0xff; *p++ = 0xe3;
    if (p - t > TRACE_STUB_SIZE) fail("trace stub too large");
    return trace_made[index] = (uintptr_t)t;
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    int site=isa_table ? isa_rewrite_site_of_stub(isa_table,address) : -1;
    uint64_t rz_site=0;
    int rz=isa_red_zone_site_of_stub(isa_table,address,&rz_site);
    if (site>=0 || (image && address-(uintptr_t)image<0x20000000)) {
        int n=snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image);
        if (site>=0 && n>=0 && (size_t)n<size)
            snprintf(out+n,size-n," While emulating site 0x%" PRIx64 " (%s)",isa_table->sites[site].offset,isa_kind_name(isa_table->sites[site].kind));
        else if (rz && n>=0 && (size_t)n<size)
            snprintf(out+n,size-n," (red-zone stub of 0x%" PRIx64 ")",rz_site);
        return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
/* Crash dumps (TLG_CRASH_DUMP=0 turns them off): a fatal exception, abort(), std::terminate or a
 * CRT invalid parameter writes <user>\crashes\crash-<date>-<time>.dmp, a small minidump (thread
 * stacks, registers, module list; no game memory) a player can send. Nothing runs before a crash
 * but the folder and exe names made at start. The dump is written by a second copy of this exe
 * (--write-crash-dump, crash_dump_helper) reading the crashed process from outside: written in the
 * process itself, dbghelp suspends every other thread and hung whenever one of them held a heap or
 * loader lock (2026-11-26, a forced fault). Newest 5 kept. After driveclub-recomp src/probe.c
 * (GPL-2.0-or-later); out of process as WER and Crashpad do. */
typedef BOOL (WINAPI *CrashDumpWriteFn)(HANDLE, DWORD, HANDLE, int, void *, void *, void *);
static char crash_dump_dir[MAX_PATH], crash_dump_self[MAX_PATH];
static volatile LONG crash_dump_taken;
/* MINIDUMP_EXCEPTION_INFORMATION: <dbghelp.h> declares it with 4-byte packing (pointer at 4). */
#pragma pack(push,4)
typedef struct { DWORD thread; EXCEPTION_POINTERS *info; BOOL client; } CrashDumpException;
#pragma pack(pop)
_Static_assert(sizeof(CrashDumpException)==16,"MINIDUMP_EXCEPTION_INFORMATION layout");
static int crash_dump_name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
/* --write-crash-dump <pid> <thread> <exception pointers address, 0 = none> <file> */
static int crash_dump_helper(char **argv) {
    const DWORD pid=(DWORD)strtoul(argv[2],NULL,10), thread=(DWORD)strtoul(argv[3],NULL,10);
    const unsigned long long pointers=strtoull(argv[4],NULL,10);
    HMODULE dbghelp=LoadLibraryA("dbghelp.dll");
    CrashDumpWriteFn write=dbghelp ? (CrashDumpWriteFn)(void *)GetProcAddress(dbghelp,"MiniDumpWriteDump") : NULL;
    HANDLE process=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ|PROCESS_DUP_HANDLE,FALSE,pid);
    if (!write || !process) return 2;
    HANDLE file=CreateFileA(argv[5],GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return 3;
    CrashDumpException exception={thread,(EXCEPTION_POINTERS *)(uintptr_t)pointers,TRUE};
    /* MiniDumpNormal 0x0 | MiniDumpWithUnloadedModules 0x20 | MiniDumpWithThreadInfo 0x1000 */
    const BOOL ok=write(process,pid,file,0x20|0x1000,pointers ? &exception : NULL,NULL,NULL);
    CloseHandle(file);
    if (!ok) { DeleteFileA(argv[5]); return 4; }
    return 0;
}
static void crash_dump_prepare(const char *user_dir) {
    const char *off=getenv("TLG_CRASH_DUMP");
    if (off && off[0]=='0') return;
    if (!GetModuleFileNameA(NULL,crash_dump_self,sizeof(crash_dump_self)) || GetLastError()==ERROR_INSUFFICIENT_BUFFER) {
        crash_dump_self[0]=0; return;
    }
    char full[MAX_PATH];
    if (!GetFullPathNameA(user_dir ? user_dir : "user",sizeof(full),full,NULL)) { crash_dump_self[0]=0; return; }
    snprintf(crash_dump_dir,sizeof(crash_dump_dir),"%s\\crashes",full);
    /* Keep room for one more: the newest 4 old dumps stay (names sort by date and time). */
    static char names[64][64];
    int count=0;
    char pattern[MAX_PATH+16];
    snprintf(pattern,sizeof(pattern),"%s\\crash-*.dmp",crash_dump_dir);
    WIN32_FIND_DATAA found;
    HANDLE find=FindFirstFileA(pattern,&found);
    if (find!=INVALID_HANDLE_VALUE) {
        do { if (count<64 && strlen(found.cFileName)<64) strcpy(names[count++],found.cFileName); } while (FindNextFileA(find,&found));
        FindClose(find);
    }
    qsort(names,(size_t)count,sizeof(names[0]),crash_dump_name_cmp);
    for (int i=0;i+4<count;++i) {
        char old[MAX_PATH+80];
        snprintf(old,sizeof(old),"%s\\%s",crash_dump_dir,names[i]);
        DeleteFileA(old);
    }
}
/* Also called by the renderer's abort/terminate hook (gpu_v2/gpu/host_hooks.cpp), info NULL there:
 * the dump then shows every thread as it was, the aborting one inside abort(). */
void runtime_crash_dump(const char *why, void *info) {
    if (!crash_dump_self[0] || InterlockedExchange(&crash_dump_taken,1)) return;
    CreateDirectoryA(crash_dump_dir,NULL);
    SYSTEMTIME t; GetLocalTime(&t);
    char path[MAX_PATH+64], command[3*MAX_PATH+160];
    snprintf(path,sizeof(path),"%s\\crash-%04u%02u%02u-%02u%02u%02u.dmp",crash_dump_dir,
             t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    snprintf(command,sizeof(command),"\"%s\" --write-crash-dump %lu %lu %llu \"%s\"",crash_dump_self,
             GetCurrentProcessId(),GetCurrentThreadId(),(unsigned long long)(uintptr_t)info,path);
    STARTUPINFOA startup={0}; startup.cb=sizeof(startup);
    PROCESS_INFORMATION helper={0};
    DWORD result=1;
    if (CreateProcessA(NULL,command,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&startup,&helper)) {
        if (WaitForSingleObject(helper.hProcess,30000)!=WAIT_OBJECT_0) TerminateProcess(helper.hProcess,5);
        GetExitCodeProcess(helper.hProcess,&result);
        CloseHandle(helper.hThread); CloseHandle(helper.hProcess);
    }
    if (result==0) fprintf(stderr,"Crash dump: %s (%s)\n",path,why);
    else fprintf(stderr,"Crash dump: not written (%lu)\n",result);
    fflush(stderr);
}
static DWORD WINAPI crash_test_thread(LPVOID what) {
    Sleep(20000);
    fprintf(stderr,"TLG_CRASH_TEST: %s now\n",(const char *)what); fflush(stderr);
    if (!strcmp((const char *)what,"abort")) abort();
    *(volatile int *)(uintptr_t)8=1;
    return 0;
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (thread %lu)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,GetCurrentThreadId());
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (thread %lu)\n",record->ExceptionCode,where,GetCurrentThreadId());
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    fprintf(stderr,"  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
            c->R12,c->R13,c->R14,c->R15);
    /* x64 unwind from the faulting context through code without frame pointers (the GPU driver,
     * the C/C++ runtime), using the modules' unwind tables: shows which host call reached the
     * fault. Code without unwind information (guest code) is treated as a leaf. */
    {
        CONTEXT u=*c;
        for (int depth=0; depth<32 && u.Rip; ++depth) {
            describe_address(where,sizeof(where),(uintptr_t)u.Rip);
            fprintf(stderr,"  unwind #%d %s\n",depth,where);
            DWORD64 base=0;
            PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(u.Rip,&base,NULL);
            if (fn) {
                void *handler_data=NULL; DWORD64 frame=0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,u.Rip,fn,&u,&handler_data,&frame,NULL);
            } else {
                DWORD64 ret=0; SIZE_T got=0;
                if (!ReadProcessMemory(GetCurrentProcess(),(void *)u.Rsp,&ret,sizeof(ret),&got) || got!=sizeof(ret)) break;
                u.Rip=ret; u.Rsp+=8;
            }
        }
        fflush(stderr);
    }
    if (gpu_enabled) tlggpu_dump_guest_writes(info);
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    if (isa_table) isa_rewrite_report(isa_table,stderr);
    fflush(NULL);
    runtime_crash_dump("exception",info);
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* CONTEXT <-> IsaRegs (gpr in x86 numbering). */
static void isa_context_regs(CONTEXT *c, IsaRegs *regs, int to_context) {
    DWORD64 *g[16]={&c->Rax,&c->Rcx,&c->Rdx,&c->Rbx,&c->Rsp,&c->Rbp,&c->Rsi,&c->Rdi,
                    &c->R8,&c->R9,&c->R10,&c->R11,&c->R12,&c->R13,&c->R14,&c->R15};
    for (int i=0;i<16;++i) { if (to_context) *g[i]=regs->gpr[i]; else regs->gpr[i]=*g[i]; }
    if (to_context) c->EFlags=(DWORD)regs->rflags; else regs->rflags=c->EFlags;
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_BREAKPOINT && isa_table) {
        /* An int3 ISA site: emulated here; any other breakpoint goes on to the report below. */
        IsaRegs regs;
        uintptr_t rip;
        isa_context_regs(info->ContextRecord,&regs,0);
        if (isa_rewrite_trap(isa_table,(uintptr_t)record->ExceptionAddress,&regs,
                             &info->ContextRecord->FltSave.XmmRegisters[0],&rip)) {
            isa_context_regs(info->ContextRecord,&regs,1);
            info->ContextRecord->Rip=(DWORD64)rip;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation, shader capture) faulted: the
             * thread resumes in tlg_longjmp, outside the exception dispatcher, back at its
             * recovery point. This comes before the GPU page tracking, as on Linux: with precise
             * readbacks the page may be read-protected because the GPU wrote it, and its readback
             * waits on the GPU thread, which can be waiting on this worker (a shared lock on the
             * pipeline cache): the freeze "inside GPU page fault handler" (tlg_pc #37, gr2_pc #48). */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)tlg_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        /* GPU page tracking (write-protected guest pages). */
        if (gpu_enabled && tlggpu_handle_fault(info,(void *)record->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) return fatal_exception(info);
    }
    /* TLG_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov reg, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    /* gs, REX.W (48/4c), 8b, ModRM mod=00 rm=100 (any register), SIB 25, disp32 0. */
    static const unsigned char zero[4]={0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<9) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-9;
        for (; at<=end; ++at)
            if (at[0]==0x65 && (at[1]==0x48 || at[1]==0x4c) && at[2]==0x8b && (at[3]&0xc7)==0x04 && at[4]==0x25 &&
                !memcmp(at+5,zero,4)) { memcpy(at+5,&displacement,4); ++patched; at+=8; }
    }
    return patched;
}
#endif
#ifndef _WIN32
/* ucontext gregs of IsaRegs.gpr (x86 numbering). */
static const int isa_gregs[16]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,
                                REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
/* TLG_CLOBBER_RED_ZONE=<bytes> (test, Linux): after each guest fault the handler resolved (GPU page
 * tracking, int3 ISA sites), zero that many bytes below the interrupted rsp, as Windows' exception
 * dispatch overwrites them: reproduces the Windows-only corruption here ("1" = the 128-byte red
 * zone). Over 128 bytes the handler needs an alternate signal stack (the kernel's frame starts 128
 * bytes below rsp): each guest thread gets one; elsewhere the clobber stays at 128. The first
 * distinct guest RIPs are logged. */
static unsigned clobber_red_zone;
static void clobber_thread_init(void) {
    if (clobber_red_zone <= 128) return;
    stack_t ss = {0};
    ss.ss_size = 256 * 1024;
    ss.ss_sp = mmap(NULL, ss.ss_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ss.ss_sp != MAP_FAILED) sigaltstack(&ss, NULL);
}
static void clobber_below(ucontext_t *uc) {
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rsp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
    if (!clobber_red_zone || rip < (uintptr_t)image || rip >= guest_code_end) return;
    unsigned bytes = clobber_red_zone;
    stack_t current;
    if (bytes > 128 && (sigaltstack(NULL, &current) || !(current.ss_flags & SS_ONSTACK))) bytes = 128;
    memset((void *)(rsp - bytes), 0, bytes);
    static uintptr_t seen[32];
    static unsigned seen_count;
    for (unsigned i = 0; i < seen_count && i < 32; ++i) if (seen[i] == rip) return;
    unsigned slot = __atomic_fetch_add(&seen_count, 1, __ATOMIC_RELAXED);
    if (slot >= 32) return;
    seen[slot] = rip;
    char line[96];
    uint64_t site = 0;
    int in_stub = isa_red_zone_site_of_stub(isa_table, rip, &site);
    int n = snprintf(line, sizeof line, "Test: red zone clobbered (%u bytes) at guest offset 0x%lx%s%lx\n", bytes,
                     (unsigned long)(rip - (uintptr_t)image), in_stub ? ", red-zone stub of 0x" : "", in_stub ? (unsigned long)site : 0ul);
    if (!in_stub) n = snprintf(line, sizeof line, "Test: red zone clobbered (%u bytes) at guest offset 0x%lx\n", bytes,
                               (unsigned long)(rip - (uintptr_t)image));
    if (n > 0) { ssize_t written_ = write(2, line, (size_t)n); (void)written_; }
}
static void fault(int sig, siginfo_t *info, void *context) {
    if (sig == SIGTRAP && isa_table) {
        /* An int3 ISA site (RIP is past the CC byte); any other trap ends in the report below. */
        greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
        IsaRegs regs;
        uintptr_t rip;
        for (int i = 0; i < 16; ++i) regs.gpr[i] = (uint64_t)g[isa_gregs[i]];
        regs.rflags = (uint64_t)g[REG_EFL];
        /* XMM0-15 of the signal frame (FXSAVE layout at 160): an SSE4A site changes one of them,
         * and the kernel restores them on return. */
        unsigned char *fpu = (unsigned char *)((ucontext_t *)context)->uc_mcontext.fpregs;
        if (isa_rewrite_trap(isa_table, (uintptr_t)g[REG_RIP] - 1, &regs, fpu ? fpu + 160 : NULL, &rip)) {
            /* XSAVE frame (FP_XSTATE_MAGIC1): XSTATE_BV bit 1 (SSE) set, or XRSTOR would reset the
             * XMM registers instead of loading the changed ones. XSAVE wrote their real values. */
            uint32_t magic;
            if (fpu && (memcpy(&magic, fpu + 464, 4), magic == 0x46505853u)) fpu[512] |= 2;
            for (int i = 0; i < 16; ++i) g[isa_gregs[i]] = (greg_t)regs.gpr[i];
            g[REG_EFL] = (greg_t)regs.rflags;
            g[REG_RIP] = (greg_t)rip;
            clobber_below(context);
            return;
        }
    }
    /* A speculative guest memory read (GPU draw-preparation workers) failed: resume its recovery
     * point before any readback. With precise readbacks the page may be read-protected because
     * the GPU wrote it; flushing it from a GPU worker waits on that worker's own pipeline
     * (deadlock), while giving up leaves the draw to the GPU thread, which reads it safely. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* GPU page tracking (write-protected guest pages) is resolved next. */
    if (gpu_enabled && sig == SIGSEGV && tlggpu_handle_fault(context, info->si_addr)) {
        clobber_below(context);
        return;
    }
    /* The process is terminating: dladdr/snprintf are acceptable here. */
    ucontext_t *uc = context;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    char line[512];
    Dl_info where;
    int site = isa_table ? isa_rewrite_site_of_stub(isa_table, rip) : -1;
    char emulating[64] = "";
    uint64_t rz_site = 0;
    if (site >= 0)
        snprintf(emulating, sizeof(emulating), " While emulating site 0x%" PRIx64 " (%s)",
                 isa_table->sites[site].offset, isa_kind_name(isa_table->sites[site].kind));
    else if (isa_red_zone_site_of_stub(isa_table, rip, &rz_site))
        snprintf(emulating, sizeof(emulating), " (red-zone stub of 0x%" PRIx64 ")", rz_site);
    if (site >= 0 || rip - (uintptr_t)image < 0x10000000)
        snprintf(line, sizeof(line), "Guest fault (signal %d) at guest offset 0x%lx, address %p%s\n",
                 sig, (unsigned long)(rip - (uintptr_t)image), info->si_addr, emulating);
    else if (dladdr((void *)rip, &where) && where.dli_fname)
        snprintf(line, sizeof(line), "Host fault (signal %d) in %s+0x%lx (%s), address %p\n", sig, where.dli_fname,
                 (unsigned long)(rip - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof(line), "Fault (signal %d) at RIP %p, address %p\n", sig, (void *)rip, info->si_addr);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    if (gpu_enabled) tlggpu_dump_guest_writes(context);
    /* Engine ASSERT (int 0x41): the formatted "file(line): func() ASSERT(cond)" message sits in a
     * stack buffer of the asserting frame; its logger may be null, so print it from here. */
    if (rip - (uintptr_t)image < 0x10000000) {
        unsigned char op[2] = {0};
        struct iovec lo = {op, 2}, ro = {(void *)rip, 2};
        if (process_vm_readv(getpid(), &lo, 1, &ro, 1, 0) == 2 && op[0] == 0xcd && op[1] == 0x41) {
            static char stack[0x4000];
            uintptr_t rsp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
            struct iovec ls = {stack, sizeof(stack) - 1}, rs = {(void *)rsp, sizeof(stack) - 1};
            ssize_t got = process_vm_readv(getpid(), &ls, 1, &rs, 1, 0);
            for (ssize_t i = 0; got > 0 && i + 8 < got; ++i) {
                if (!memcmp(stack + i, "D:\\trico", 8) || !memcmp(stack + i, "C:\\", 3)) {
                    stack[got] = 0;
                    const char *msg = stack + i;
                    if (strstr(msg, "ASSERT")) {
                        snprintf(line, sizeof(line), "  engine assert: %.400s\n", msg);
                        ssize_t written_=write(2, line, strlen(line)); (void)written_;
                        break;
                    }
                }
            }
        }
    }
    /* Guest call chain: the eboot keeps frame pointers, so follow rbp (reads cannot fault). */
    if (rip - (uintptr_t)image < 0x10000000) {
        uintptr_t rbp = (uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
        static const char *regs[] = {"rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp"};
        const int ids[] = {REG_RAX,REG_RBX,REG_RCX,REG_RDX,REG_RSI,REG_RDI,REG_RBP,REG_RSP};
        for (int r = 0; r < 8; ++r) {
            snprintf(line, sizeof(line), "  %s=%016llx%s", regs[r], (unsigned long long)uc->uc_mcontext.gregs[ids[r]], r == 3 || r == 7 ? "\n" : " ");
            ssize_t written_=write(2, line, strlen(line)); (void)written_;
        }
        for (int depth = 0; depth < 24 && rbp; ++depth) {
            uintptr_t frame[2];
            struct iovec local = {frame, sizeof(frame)}, remote = {(void *)rbp, sizeof(frame)};
            if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != (ssize_t)sizeof(frame) || frame[0] <= rbp) break;
            if (frame[1] - (uintptr_t)image < 0x10000000)
                snprintf(line, sizeof(line), "  guest #%d return 0x%lx\n", depth, (unsigned long)(frame[1] - (uintptr_t)image));
            else
                snprintf(line, sizeof(line), "  guest #%d return %p (host)\n", depth, (void *)frame[1]);
            ssize_t written_=write(2, line, strlen(line)); (void)written_;
            rbp = frame[0];
        }
    }
    /* Host call chain (frames with unwind info; guest frames end it). */
    void *frames[32];
    int depth = backtrace(frames, 32);
    for (int i = 2; i < depth; ++i) {
        if (dladdr(frames[i], &where) && where.dli_fname)
            snprintf(line, sizeof(line), "  #%d %s+0x%lx (%s)\n", i, where.dli_fname,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "  #%d %p\n", i, frames[i]);
        ssize_t written_=write(2, line, strlen(line)); (void)written_;
    }
    if (isa_table) { isa_rewrite_report(isa_table, stderr); fflush(stderr); }
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    {   /* Thread name (the process is terminating: stdio-free reads are enough). */
        char path[64], name[32]={0};
        snprintf(path,sizeof(path),"/proc/self/task/%lu/comm",(unsigned long)tid);
        int fd=open(path,O_RDONLY);
        if (fd>=0) { ssize_t got=read(fd,name,sizeof(name)-1); (void)got; close(fd); }
        char head[96]; snprintf(head,sizeof(head),"  tid=%lu name=%s",(unsigned long)tid,name[0] ? name : "?\n");
        { ssize_t written_=write(2,head,strlen(head)); (void)written_; }
    }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        Dl_info where;
        if (rip-(uintptr_t)image>=0x10000000 && dladdr((void *)rip,&where) && where.dli_fname) {
            char sym[320];
            const char *file=strrchr(where.dli_fname,'/');
            snprintf(sym,sizeof(sym),"      = %s+0x%lx (%s)\n",file ? file+1 : where.dli_fname,
                     (unsigned long)(rip-(uintptr_t)where.dli_fbase),where.dli_sname ? where.dli_sname : "?");
            ssize_t written_=write(2,sym,strlen(sym)); (void)written_;
        }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void dump_all_threads(void *context, const char *head) {
    { ssize_t written_=write(2,head,strlen(head)); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    if (dir>=0) close(dir);
    usleep(100000);
}
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    dump_all_threads(context, "STOP: watchdog timeout; thread stacks:\n");
    _exit(128 + sig);
}
/* kill -USR1 <pid>: dump every thread's stack into the log and keep running (diagnose hangs). */
static void dump_request(int sig, siginfo_t *info, void *context) {
    (void)sig; (void)info;
    dump_all_threads(context, "DUMP: thread stacks on request (SIGUSR1); the game keeps running\n");
    const char tail[]="DUMP: end\n";
    ssize_t written_=write(2,tail,sizeof(tail)-1); (void)written_;
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
/* EU 1.07 (CUSA00004) runs the very same executable as US 1.07 (CUSA00223) (the launcher's camera
 * check and the GoldHEN cheats rely on that too). iss_us_code is set before relocations, mods and
 * CPU rewrites: 1 when the executable segments hash to the US 1.07 value. Feature setups then read
 * an EU 1.07 title as CUSA00223 (iss_feature_title); each still checks its own code signatures.
 * The save folder, crash report and window title keep the real title ID. */
#define ISS_US107_CODE_FNV 0xff63c6e059cc595cull   /* US 1.07 executable segments, measured 2026-11-06 */
static int iss_us_code;
static void iss_feature_title(const char *path, char *serial, size_t size) {
    sfo_value(path, "TITLE_ID", serial, size, NULL);
    if (!strcmp(serial, "CUSA00004") && iss_us_code) snprintf(serial, size, "%s", "CUSA00223");
}
/* The version label likewise: EU dumps often carry the base game's param.sfo (APP_VER 01.00)
 * beside the 1.07 eboot. The fingerprint, not the label, says the code is 1.07. */
static void iss_feature_version(const char *path, char *version, size_t size) {
    sfo_value(path, "APP_VER", version, size, NULL);
    if (iss_us_code) snprintf(version, size, "%s", "01.07");
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
extern ABI float tlg_orbs_gain(void *player, float requested);
extern void tlg_orbs_status(int supported);
extern uintptr_t tlg_cheat_flag(unsigned id);
extern uintptr_t tlg_actor_slots_address(void);
extern void tlg_actor_status(int supported);
extern void tlg_cheat_status(unsigned id);
extern uintptr_t tlg_damage_multiplier(int taken);
extern uintptr_t tlg_orb_pickup_multiplier(unsigned kind);
extern void tlg_stat_multipliers_status(int damage, int orb_pickup);
extern void tlg_karma_set_save_title(const char *title);   /* gpu/shim/tlg_karma.cpp */

static void install_cheats(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    sfo_value(path, "TITLE_ID", serial, sizeof(serial), NULL);
    sfo_value(path, "APP_VER", version, sizeof(version), NULL);
    if (strcmp(serial, "CUSA01623") || strcmp(version, "01.02")) return;
    const char *names[] = {"health", "magic", "item meter", "Rage of Sparta", "red orbs",
                           "Very Hard unlock", "infinite double jumps"};
    for (unsigned id = 0; id < TLG_CHEAT_COUNT; ++id) {
        int valid = 1;
        for (unsigned i = 0; i < TLG_CHEAT_HOOK_COUNT; ++i) {
            const TlgCheatHook *hook = &tlg_cheat_hooks[i];
            if (hook->id != id) continue;
            if (hook->offset > size || hook->length > size - hook->offset ||
                !mapped(segments, count, hook->offset, hook->length) ||
                !tlg_cheat_signature_match(hook, image + hook->offset, size - hook->offset)) valid = 0;
        }
        if (!valid) {
            printf("Cheats: %s unavailable (code signature mismatch)\n", names[id]);
            continue;
        }
        unsigned char *stubs = allocate(page_size);
        int32_t relative[TLG_CHEAT_HOOK_COUNT] = {0};
        for (unsigned i = 0; i < TLG_CHEAT_HOOK_COUNT; ++i) {
            const TlgCheatHook *hook = &tlg_cheat_hooks[i];
            if (hook->id != id) continue;
            unsigned char *stub = stubs + i * 256;
            int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + hook->offset + 5);
            if (delta < INT32_MIN || delta > INT32_MAX) { valid = 0; break; }
            relative[i] = (int32_t)delta;
            tlg_cheat_build_stub(stub, hook, tlg_cheat_flag(id),
                                 (uintptr_t)(image + hook->offset + hook->length));
        }
        if (!valid) {
            printf("Cheats: %s unavailable (hook outside relative-jump range)\n", names[id]);
            continue;
        }
        protect(stubs, page_size, 5);
        for (unsigned i = 0; i < TLG_CHEAT_HOOK_COUNT; ++i) {
            const TlgCheatHook *hook = &tlg_cheat_hooks[i];
            if (hook->id != id) continue;
            image[hook->offset] = 0xe9;
            memcpy(image + hook->offset + 1, &relative[i], 4);
            memset(image + hook->offset + 5, 0x90, hook->length - 5);
        }
        tlg_cheat_status(id);
        printf("Cheats: %s ready (live toggle, initially disabled unless saved)\n", names[id]);
    }
}

/* Damage hook for the enemy health bar (src/actor_hook.h). Always
 * installed when the code matches: it only records values; the overlay decides what to show. */
static void install_actor_watch(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    const uint64_t at = TLG_ACTOR_HOOK_OFFSET;
    if (strcmp(serial, "CUSA01623") || strcmp(version, "01.02") || at > size ||
        !mapped(segments, count, at, TLG_ACTOR_HOOK_LENGTH) ||
        !tlg_actor_signature_match(image + at, size - at)) {
        printf("Health display: unavailable (game version or code signature mismatch)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        printf("Health display: unavailable (hook outside relative-jump range)\n");
        return;
    }
    tlg_actor_build_stub(stub, tlg_actor_slots_address(), (uintptr_t)(image + at + TLG_ACTOR_HOOK_LENGTH));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, TLG_ACTOR_HOOK_LENGTH - 5);
    tlg_actor_status(1);
    printf("Health display: damage hook ready (enemy health bar in the menu)\n");
}

static void install_orb_multiplier(const char *app0, Segment *segments, uint64_t count,
                                   uint64_t size) {
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    if (strcmp(serial, "CUSA01623") || strcmp(version, "01.02") ||
        !tlg_orb_signatures_match(image, size)) {
        printf("Red orbs: multiplier unavailable (game version or gain signatures mismatch)\n");
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (!mapped(segments, count, tlg_orb_calls[i], 5)) return;
    }
    /* SysV call sites: preserve the receiver across the helper, then tail-call the original
     * setter. Its cap and upgrade notifications remain in the game's own code. */
    unsigned char *stub = allocate(page_size);
    uintptr_t helper = (uintptr_t)tlg_orbs_gain, setter = (uintptr_t)(image + 0x6a9f0);
    unsigned char code[26];
    tlg_orb_build_stub(code, helper, setter);
    int32_t displacements[3];
    for (unsigned i = 0; i < 3; ++i) {
        int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + tlg_orb_calls[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Red orbs: multiplier unavailable (hook outside relative-call range)\n");
            return;
        }
        displacements[i] = (int32_t)delta;
    }
    memcpy(stub, code, sizeof(code));
    protect(stub, page_size, 5);
    for (unsigned i = 0; i < 3; ++i)
        memcpy(image + tlg_orb_calls[i] + 1, &displacements[i], 4);
    tlg_orbs_status(1);
    printf("Red orbs: live multiplier ready (3 validated gain paths, 0.1x to 100x)\n");
}
/* Writes a jump from image+at to `stub`; the rest of the replaced bytes become nops (the stub
 * replays them). 0 when the stub is out of relative-jump range. */
static int install_jump(uint64_t at, unsigned length, unsigned char *stub) {
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) return 0;
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, length - 5);
    return 1;
}

/* Damage dealt/taken and green/blue/gold orb multipliers (src/damage_hook.h, src/orb_hook.h):
 * the stubs read the menu's floats directly, so changes apply on the next hit or pickup. */
static void install_stat_multipliers(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    const int game = !strcmp(serial, "CUSA01623") && !strcmp(version, "01.02");
    const uint64_t damage_at = TLG_DAMAGE_HOOK_OFFSET, pickup_at = TLG_ORB_PICKUP_OFFSET;
    int damage = game && damage_at < size && mapped(segments, count, damage_at, TLG_DAMAGE_HOOK_LENGTH) &&
                 tlg_damage_signature_match(image + damage_at, size - damage_at);
    int pickup = game && pickup_at < size && mapped(segments, count, pickup_at, TLG_ORB_PICKUP_LENGTH) &&
                 tlg_orb_pickup_signature_match(image + pickup_at, size - pickup_at);
    unsigned char *stubs = damage || pickup ? allocate(page_size) : NULL;
    if (damage) {
        tlg_damage_build_stub(stubs, tlg_damage_multiplier(1), tlg_damage_multiplier(0),
                               (uintptr_t)(image + damage_at + TLG_DAMAGE_HOOK_LENGTH));
    }
    if (pickup) {
        tlg_orb_pickup_build_stub(stubs + 256, tlg_orb_pickup_multiplier(0), tlg_orb_pickup_multiplier(1),
                                   tlg_orb_pickup_multiplier(2),
                                   (uintptr_t)(image + pickup_at + TLG_ORB_PICKUP_LENGTH));
    }
    if (stubs) protect(stubs, page_size, 5);
    damage = damage && install_jump(damage_at, TLG_DAMAGE_HOOK_LENGTH, stubs);
    pickup = pickup && install_jump(pickup_at, TLG_ORB_PICKUP_LENGTH, stubs + 256);
    tlg_stat_multipliers_status(damage, pickup);
    printf("Multipliers: damage %s, green/blue/gold orbs %s\n", damage ? "ready" : "unavailable",
           pickup ? "ready" : "unavailable");
}
extern uintptr_t tlg_view_region_params(void);
extern uintptr_t tlg_view_fade_inverse(void);
extern uintptr_t tlg_view_floor_address(void);
extern void tlg_view_attach(unsigned char *guest_image);
extern void tlg_view_start(void);

/* Draw distance, LOD and clip planes (src/view_hook.h): the menu's values reach the game's data
 * through tlg_view_attach; the regions' LOD_ADJUST and FADE_DISTANCE go through four stubs. */
static void install_view_tuning(Segment *segments, uint64_t count, uint64_t size) {
    if (!mapped(segments, count, TLG_VIEW_LOD_TABLE, TLG_VIEW_LOD_ROWS * TLG_VIEW_LOD_STRIDE) ||
        !mapped(segments, count, TLG_VIEW_BANDS, 4 * TLG_VIEW_BAND_COUNT) ||
        !mapped(segments, count, TLG_VIEW_NEAR_CLIP, 8) ||
        size < TLG_VIEW_LEVEL + 4 || /* the level word is in the bss: inside the image, past the file-backed segments */
        !mapped(segments, count, tlg_view_budget_at[0], tlg_view_budget_at[TLG_VIEW_BUDGET_SITES - 1] + 4 - tlg_view_budget_at[0]) ||
        !mapped(segments, count, tlg_view_region_sites[1], sizeof(tlg_view_region_code)) ||
        !mapped(segments, count, TLG_VIEW_LOWER_SITE, TLG_VIEW_LOWER_LENGTH) ||
        !tlg_view_signature_match(image, size)) {
        return; /* another game or build: silent, like the other hooks of other games */
    }
    unsigned char *stubs = allocate(page_size);
    const uint32_t *sites[2] = {tlg_view_region_sites, tlg_view_fade_sites};
    for (unsigned kind = 0; kind < 2; ++kind) {
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t at = sites[kind][i];
            unsigned char *stub = stubs + (kind * 2 + i) * 128;
            const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
            if (delta < INT32_MIN || delta > INT32_MAX) {
                printf("Draw distance: unavailable (hook outside relative-jump range)\n");
                return;
            }
            const uintptr_t resume = (uintptr_t)(image + at + TLG_VIEW_SITE_LENGTH);
            if (kind == 0) tlg_view_build_region_stub(stub, tlg_view_region_params(), resume);
            else tlg_view_build_fade_stub(stub, tlg_view_fade_inverse(), resume);
        }
    }
    /* Quality floor (view_hook.h): the stub that stops the game from lowering its dynamic quality level
     * under the floor. Optional: without it the floor still raises the level, only not for long. */
    unsigned char *lower_stub = stubs + 4 * 128;
    const int64_t lower_delta = (int64_t)(uintptr_t)lower_stub - (int64_t)(uintptr_t)(image + TLG_VIEW_LOWER_SITE + 5);
    const int lower = tlg_view_lower_signature(image, size) && lower_delta >= INT32_MIN && lower_delta <= INT32_MAX;
    if (lower)
        tlg_view_build_lower_stub(lower_stub, tlg_view_floor_address(),
                                  (uintptr_t)(image + TLG_VIEW_LOWER_SITE + TLG_VIEW_LOWER_LENGTH));
    protect(stubs, page_size, 5);
    for (unsigned kind = 0; kind < 2; ++kind)
        for (unsigned i = 0; i < 2; ++i)
            install_jump(sites[kind][i], TLG_VIEW_SITE_LENGTH, stubs + (kind * 2 + i) * 128);
    if (lower) install_jump(TLG_VIEW_LOWER_SITE, TLG_VIEW_LOWER_LENGTH, lower_stub);
    else puts("Quality floor: unavailable (code differs)");
    tlg_view_attach(image);
    printf("Draw distance: ready (LOD scale, LOD bands, region LOD_ADJUST and FADE_DISTANCE, near/far clip)\n");
}

/* Temporal upscaling, game side (src/iss_temporal.h, iss_temporal_hook.h). Off unless
 * iss_temporal=1 in tlg.ini (or TLG_ISS_TEMPORAL=1); then the image keeps its bytes. */
static int iss_temporal_requested(void) {
    const char *env = getenv("TLG_ISS_TEMPORAL");
    if (env && *env) return env[0] == '1' && !env[1];
    const char *config_path = getenv("TLG_CONFIG");
    FILE *f = fopen(config_path && *config_path ? config_path : "tlg.ini", "r");
    if (!f) return 0;
    char line[1024];
    int on = 0;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "iss_temporal=", 13)) on = line[13] == '1' && (line[14] == 0 || line[14] == '\r' || line[14] == '\n');
    fclose(f);
    return on;
}
static void install_iss_temporal(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    if (!iss_temporal_requested()) return;
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    if (strcmp(serial, "CUSA00223") || strcmp(version, "01.07")) {
        printf("Temporal upscaling: unavailable (title '%s', version '%s'; needs CUSA00223 01.07)\n", serial, version);
        return;
    }
    if (!mapped(segments, count, ISS_TEMPORAL_JITTER_SITE, ISS_TEMPORAL_JITTER_LENGTH) ||
        !mapped(segments, count, ISS_TEMPORAL_AA_SITE, ISS_TEMPORAL_AA_LENGTH) ||
        !mapped(segments, count, ISS_TEMPORAL_DONE_SITE, ISS_TEMPORAL_DONE_LENGTH)) {
        puts("Temporal upscaling: unavailable (hook outside the executable segments)");
        return;
    }
    unsigned char *stubs = allocate(page_size);
    if (!iss_temporal_install_hooks(image, size, stubs)) {
        puts("Temporal upscaling: unavailable (code differs, or the stubs are out of reach of the image)");
        return;
    }
    protect(stubs, page_size, 5);
    puts("Temporal upscaling: game hooks ready (they run the game's own code until the renderer reports ready)");
}
/* The renderer's side of src/iss_temporal.h. */
int iss_temporal_installed(void) { return iss_temporal_state.installed; }
void iss_temporal_set_renderer_ready(int ready) {
    iss_temporal_state.ready = ready ? 1 : 0;
    iss_temporal_update_active();
}
void iss_temporal_set_phases(uint32_t phases) {
    iss_temporal_state.phases = phases < 1 ? 1 : phases > ISS_TEMPORAL_MAX_PHASES ? ISS_TEMPORAL_MAX_PHASES : phases;
}
uint32_t iss_temporal_latest_seq(void) { return iss_temporal_state.seq; }
int iss_temporal_get_frame(uint32_t seq, IssTemporalFrame *out) { return iss_temporal_copy_frame(seq, out); }

#include "iss_karma.h"
#include "iss_power_wheel.h"
#include "iss_smoke_dash_api.h"
#include "iss_karma_signatures.h"
#include "iss_gameplay.h"
#include "iss_native_resolution.h"
#include "iss_native_live.h"
#include "iss_native_minimap.h"
#include "iss_native_mapview.h"
#include "iss_native_aspect.h"
#include "iss_hud_trace.h"
#include "iss_energy_watch.h"
#include "iss_tod_watch.h"
#include "iss_camera_scan.h"
#include "iss_bench_camera.h"
#include "iss_bench_density.h"
#include "iss_hud_corners.h"
static void install_iss_hud_corners(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    const char *enable=getenv("ISS_EXPERIMENTAL_HUD_CORNERS");
    if(!enable || strcmp(enable,"1"))return;
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    int executable=0;
    for(uint64_t i=0;i<count;i++)if((segments[i].flags&1) && ISS_HUD_TRACE_SITE>=segments[i].address &&
        ISS_HUD_CORNER_SITE+sizeof(iss_hud_corner_tail)<=segments[i].address+segments[i].size)executable=1;
    int valid=!strcmp(serial,"CUSA00223")&&!strcmp(version,"01.07")&&executable&&iss_hud_trace_signature(image,size);
    if(valid)valid=!memcmp(image+ISS_HUD_CORNER_SITE,iss_hud_corner_tail,sizeof(iss_hud_corner_tail));
    const uint32_t vtables[]={0xd74668,0xd795d0,0xcdb7d0};
    const uint32_t methods[]={0x563710,0x5a7d50,0x2009e0};
    for(unsigned i=0;i<3&&valid;i++){
        uintptr_t method=0;
        if(vtables[i]+24u>size){valid=0;break;}
        memcpy(&method,image+vtables[i]+16,8);
        if(method!=(uintptr_t)image+methods[i])valid=0;
    }
    if(!valid){puts("HUD corners: refused incompatible game code/types; no writes");return;}
    unsigned char *bridge=allocate(page_size);
    unsigned n=iss_karma_bridge_ex(bridge,(uintptr_t)runtime_hud_corner_node,image+ISS_HUD_CORNER_SITE,
        (uintptr_t)image+ISS_HUD_CORNER_SITE+sizeof(iss_hud_corner_tail),sizeof(iss_hud_corner_tail),3);
    if(n>page_size)fail("HUD corner bridge overflow");
    protect(bridge,page_size,5);runtime_hud_corner_attach((uintptr_t)image);
    memset(image+ISS_HUD_CORNER_SITE,0x90,sizeof(iss_hud_corner_tail));
    iss_karma_jump(image+ISS_HUD_CORNER_SITE,(uintptr_t)bridge);
    puts("HUD corners: guarded gameplay-root transform candidate active");
}
static void install_iss_hud_trace(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    const char *trigger=getenv("ISS_HUD_LAYOUT_TRACE_TRIGGER");
    if(!trigger || !*trigger)return;
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    int executable=0;
    for(uint64_t i=0;i<count;i++)if((segments[i].flags&1) && ISS_HUD_TRACE_SITE>=segments[i].address &&
        ISS_HUD_TRACE_SITE+0x4b4u<=segments[i].address+segments[i].size)executable=1;
    if(strcmp(serial,"CUSA00223") || strcmp(version,"01.07") || !executable || !iss_hud_trace_signature(image,size)){
        puts("HUD layout observer: refused incompatible title/code; no writes");return;
    }
    unsigned char *bridge=allocate(page_size);
    unsigned n=iss_karma_bridge_ex(bridge,(uintptr_t)runtime_hud_trace_node,image+ISS_HUD_TRACE_SITE,
        (uintptr_t)image+ISS_HUD_TRACE_SITE+ISS_HUD_TRACE_STOLEN,ISS_HUD_TRACE_STOLEN,2);
    if(n>page_size)fail("HUD observer bridge overflow");
    protect(bridge,page_size,5);runtime_hud_trace_attach((uintptr_t)image);
    memset(image+ISS_HUD_TRACE_SITE,0x90,ISS_HUD_TRACE_STOLEN);
    iss_karma_jump(image+ISS_HUD_TRACE_SITE,(uintptr_t)bridge);
    puts("HUD layout observer: guarded US 1.07 hook active; widget values unchanged");
}
static void install_iss_native_live_trace(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    const char *option=getenv("ISS_NATIVE_LIVE_TRACE"),*live_resize=getenv("ISS_NATIVE_LIVE_RESIZE");
    const int trace_requested=option&&!strcmp(option,"1");
    if(!trace_requested&&runtime_native_status()!=1)return;
    if(!trace_requested&&!iss_native_live_option(live_resize))return;
    char path[4096],title[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0?app0:".");
    iss_feature_title(path,title,sizeof(title));iss_feature_version(path,version,sizeof(version));
    /* Second Son 1.07 or First Light 1.04 (2026-11-12): the verified layout of this game's code. */
    const IssNativeLiveLayout *layout=iss_native_live_layout_for(image,size,title,version);
    if(!layout){puts("Native live observer: incompatible code; no hooks installed");return;}
    const uint32_t sites[]={layout->frame_site,layout->target_site,layout->safe_site,layout->dim_site};
    const unsigned lengths[]={ISS_NATIVE_FRAME_STOLEN,ISS_NATIVE_TARGET_STOLEN,ISS_NATIVE_SAFE_STOLEN,ISS_NATIVE_DIM_STOLEN};
    int valid=1;
    for(unsigned k=0;k<4;k++){
        int executable=0;for(uint64_t i=0;i<count;i++)if((segments[i].flags&1)&&sites[k]>=segments[i].address&&
            sites[k]-segments[i].address<=segments[i].size&&lengths[k]<=segments[i].size-(sites[k]-segments[i].address))executable=1;
        valid&=executable;
    }
    if(!valid){puts("Native live observer: incompatible code; no hooks installed");return;}
    uintptr_t helpers[]={(uintptr_t)runtime_native_frame_observer,(uintptr_t)runtime_native_target_observer,(uintptr_t)runtime_native_safe_resize,(uintptr_t)runtime_native_dimension_resize};
    unsigned char *bridges[4];
    for(unsigned k=0;k<4;k++){
        bridges[k]=allocate(page_size);unsigned n=iss_karma_bridge_ex(bridges[k],helpers[k],image+sites[k],(uintptr_t)image+sites[k]+lengths[k],lengths[k],k==3?6:k==2?5:1);
        if(n>page_size)fail("Native observer bridge overflow");
        protect(bridges[k],page_size,5);
    }
    runtime_native_live_attach_layout((uintptr_t)image,layout);
    if(native_live_cells&&runtime_native_status()==1){
        IssNativePlan startup=*runtime_native_plan();
        /* Wide UI canvas (ui_16_9=0, 2026-11-07): the two camera LEAs still hold their original
         * displacement (the UI canvas size, same shape as the output); redirecting them to the live
         * cells (render size, same shape at startup) changes nothing now and lets later changes apply live. */
        if((startup.ui_16_9==1||startup.ui_16_9==0)&&iss_native_live_projection_redirect_for(layout->native,image,size,&startup,(uintptr_t)native_live_cells)){
            runtime_native_live_enable((uint32_t*)native_live_cells,&startup);
            printf("Native live resize: guarded mutable projection cells; allocation ceiling %ux%u / %u lighting entries\n",startup.width,startup.height,startup.light_entries);
        }else puts("Native live resize: projection/UI check failed; startup dimensions retained");
    }
    for(unsigned k=0;k<4;k++){memset(image+sites[k],0x90,lengths[k]);iss_karma_jump(image+sites[k],(uintptr_t)bridges[k]);}
    const char *aspect=getenv("ISS_NATIVE_LIVE_ASPECT");
    if(iss_native_live_option(aspect)&&runtime_native_live_enabled()){
        int executable=0;const uint32_t aspect_site=layout->aspect->site;
        for(uint64_t i=0;i<count;i++)if((segments[i].flags&1)&&aspect_site>=segments[i].address&&
            aspect_site-segments[i].address<=segments[i].size&&
            ISS_NATIVE_ASPECT_STOLEN<=segments[i].size-(aspect_site-segments[i].address))executable=1;
        if(executable&&iss_native_aspect_signature_for(layout->aspect,image,size)){
            unsigned char *bridge=allocate(page_size);
            unsigned n=iss_karma_bridge_ex(bridge,(uintptr_t)runtime_native_live_aspect_camera,image+aspect_site,
                (uintptr_t)image+aspect_site+ISS_NATIVE_ASPECT_STOLEN,ISS_NATIVE_ASPECT_STOLEN,1);
            if(n>page_size)fail("Native aspect bridge overflow");
            protect(bridge,page_size,5);
            memset(image+aspect_site,0x90,ISS_NATIVE_ASPECT_STOLEN);
            iss_karma_jump(image+aspect_site,(uintptr_t)bridge);
            runtime_native_live_aspect_enable();puts("Native live aspect: guarded main-camera projection refresh enabled");
            /* 16:9 secondary cameras (2026-11-13): every camera is created with the shape in these two
             * cells, so the minimap camera (and other off-screen cameras) became ultrawide too and drew a
             * smaller minimap into its 16:9 box. With the main camera kept at the screen shape by the
             * refresh above (cutscenes use it too), the cells the constructor reads go back to the 16:9
             * pair the game was made for. Tested in play 2026-11-13: works as designed (main camera
             * refreshed 1.778 -> 2.389) but the minimap did not change, so it is opt-in only:
             * ISS_NATIVE_CAMERA_16_9=1. */
            const char *cam169=getenv("ISS_NATIVE_CAMERA_16_9");
            if(!cam169||strcmp(cam169,"1"))puts("Secondary cameras: screen shape (ISS_NATIVE_CAMERA_16_9=1 creates them at 16:9)");
            else{
                int ok=1;
                for(unsigned i=0;i<2;i++){
                    const IssNativeSite *s=&layout->native->sites[16+i];int32_t d;memcpy(&d,image+s->offset+3,4);
                    if(image+s->offset+7+d!=native_live_cells+i*4)ok=0;
                }
                if(ok){
                    native_minimap_cells[2]=1920;native_minimap_cells[3]=1080;
                    for(unsigned i=0;i<2;i++){
                        const IssNativeSite *s=&layout->native->sites[16+i];
                        int32_t d=(int32_t)((intptr_t)&native_minimap_cells[2+i]-(intptr_t)(image+s->offset+7));
                        memcpy(image+s->offset+3,&d,4);
                    }
                    puts("Secondary cameras: created at 16:9 (minimap), main camera follows the screen");
                }else puts("Secondary cameras: camera cells not as expected; unchanged");
            }
        }else puts("Native live aspect: code check failed; different aspect ratios require restarting");
    }
    puts("Native live observer: verified frame/target hooks active; dimensions unchanged");
}
static void install_iss_native_resolution(const char *app0,Segment *segments,uint64_t count,uint64_t size) {
    const char *config_path=getenv("TLG_CONFIG");
    FILE *f=fopen(config_path && *config_path ? config_path : "tlg.ini","r");
    IssNativeConfig config;int valid=iss_native_config(f,&config);if(f)fclose(f);
    if(!valid){runtime_native_publish(-1,"Invalid native setting; no native patch applied",NULL);return;}
    /* The temporal mode picks the scene size (iss_temporal_mode, or TLG_ISS_TEMPORAL_MODE) when the
     * temporal upscaler is on; the output preset must be chosen, the mode only sets the percent. */
    if(iss_temporal_requested()){
        int mode=config.temporal_mode;const char *env=getenv("TLG_ISS_TEMPORAL_MODE");
        if(env && *env){int m;if(iss_native_integer(env,0,ISS_TEMPORAL_MODES-1,&m))mode=m;else printf("Temporal upscaling: TLG_ISS_TEMPORAL_MODE=%s is not 0..%d, ignored\n",env,ISS_TEMPORAL_MODES-1);}
        if(mode>0){
            if(iss_native_apply_temporal_mode(&config,mode))
                printf("Temporal upscaling: mode %d renders at %d%% of the output\n",mode,config.percent);
            else printf("Temporal upscaling: mode %d ignored, it needs a native output (iss_native_output)\n",mode);
        }
    }
    if(!config.output)return;
    IssNativePlan plan;
    if(!iss_native_plan(config,&plan)){
        runtime_native_publish(-1,"Requested scale exceeds the 4K pixel budget; no native patch applied",NULL);
        puts("Native rendering: refused dimensions/scale; original game dimensions retained");return;
    }
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    const int grow_exposure=iss_native_exposure_entries(plan.width,plan.height)>ISS_EXPOSURE_ORIGINAL_ENTRIES;
    /* Second Son US/EU 1.07 or First Light 1.04 (2026-11-12): each has its own code addresses. */
    const IssNativeLayout *layout=iss_native_layout_for(serial,version);
    if(!layout)valid=0;
    for(unsigned s=0;valid&&s<ISS_NATIVE_SITE_COUNT+2+(grow_exposure?ISS_EXPOSURE_SITE_COUNT:0);s++) {
        uint32_t at=s<ISS_NATIVE_SITE_COUNT ? layout->sites[s].offset : s==ISS_NATIVE_SITE_COUNT ? layout->projection_at : layout->aspect_at;
        unsigned length=s<ISS_NATIVE_SITE_COUNT ? layout->sites[s].length : s==ISS_NATIVE_SITE_COUNT ? sizeof(iss_native_projection) : sizeof(iss_native_aspect_width);
        if(s>=ISS_NATIVE_SITE_COUNT+2){at=layout->exposure[s-ISS_NATIVE_SITE_COUNT-2].offset;length=5;}
        int executable=0;
        for(uint64_t i=0;i<count;i++)if((segments[i].flags&1) && at>=segments[i].address &&
            at-segments[i].address<=segments[i].size && length<=segments[i].size-(at-segments[i].address))executable=1;
        if(!executable){valid=0;break;}
    }
    if(!valid || !iss_native_apply(image,size,serial,version,config)) {
        runtime_native_publish(-1,"Game code check failed (Second Son 1.07 / First Light 1.04 only) or another resolution patch conflicts; no native writes",NULL);
        printf("Native rendering: refused title=%s version=%s (signature/segment mismatch); no writes\n",serial,version);return;
    }
    const char *capacity_test=getenv("ISS_NATIVE_LIGHT_CAPACITY_TEST");
    if(capacity_test){
        int entries=0;
        if(iss_native_integer(capacity_test,0x320000,0x400000,&entries)&&
            iss_native_raise_light_capacity_for(layout,image,size,&plan,(uint32_t)entries)){
            plan.light_entries=(uint32_t)entries;
            printf("Native lighting capacity-only test: %u entries; scene remains %ux%u\n",plan.light_entries,plan.width,plan.height);
        }else puts("Native lighting capacity-only test: override refused; verified native plan retained");
    }
    runtime_native_publish(1,"Experimental native startup rendering active",&plan);
    printf("Native exposure metering: required=%u floats, ping-pong capacity=%u floats (%u bytes each)\n",
        ((plan.width+127)/128)*((plan.height+71)/72),iss_native_exposure_entries(plan.width,plan.height),
        iss_native_exposure_entries(plan.width,plan.height)*4);
    printf("Native rendering: output selection %ux%u, scale %d%%, scene/output surface %ux%u, logical HUD %ux%u, light entries %u; Hor+ vertical FOV preserved\n",
        plan.output_width,plan.output_height,plan.percent,plan.width,plan.height,plan.ui_width,plan.ui_height,plan.light_entries);
    /* Wide UI canvas: 16:9 correction of one HUD picture (2026-11-12). Tested in play 2026-11-13: it is
     * NOT the minimap (no visible change), so it is opt-in only: ISS_NATIVE_MINIMAP_FIT=1. */
    if(plan.ui_16_9==0){
        const char *fit=getenv("ISS_NATIVE_MINIMAP_FIT");
        if(!fit||strcmp(fit,"1"))puts("Minimap fit: off (ISS_NATIVE_MINIMAP_FIT=1 turns the experiment on)");
        else if(iss_minimap_fit(image,size,serial,version,native_minimap_cells))puts("Minimap fit: 16:9 minimap on the wide HUD canvas");
        else puts("Minimap fit: refused incompatible game code; no writes");
        /* Pause map: its view size and zoom use a 16:9 canvas, so the map fills its frame without
         * blurry stretched bands (iss_native_mapview.h; confirmed in play 2026-11-20). */
        if(iss_mapview_fit(image,size,serial,version,&native_minimap_cells[4]))puts("Pause map fit: 16:9 map view on the wide HUD canvas");
        else puts("Pause map fit: refused incompatible game code; no writes");
    }
}
static void gameplay_shard_provenance(const char *stage,uint64_t size){
    if(size<0x1e2270u+0x19du){printf("Gameplay shard provenance: stage=%s range-unavailable\n",stage);return;}
    printf("Gameplay shard provenance: stage=%s offset=1e2270 length=19d hash=%08x\n",stage,karma_hash(image+0x1e2270u,0x19du));
}
static void install_iss_gameplay(const char *app0,Segment *segments,uint64_t count,uint64_t size,int before_rewrites){
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    sfo_value(path,"TITLE_ID",serial,sizeof(serial),NULL);iss_feature_version(path,version,sizeof(version));
    if(!strcmp(serial,"CUSA00004") && iss_us_code){
        /* EU 1.07 runs the US code: the switcher's game functions are the same. Its backups,
         * recovery and state folders follow this game's own save folder (the same rule as the
         * runtime's savedata: INSTALL_DIR_SAVEDATA, else TITLE_ID). */
        char saves[32]="";
        if(!sfo_value(path,"INSTALL_DIR_SAVEDATA",saves,sizeof(saves),NULL) || !saves[0])snprintf(saves,sizeof(saves),"%s",serial);
        tlg_karma_set_save_title(saves);
        printf("Karma switcher: EU 1.07 (US code); saves, backups and recovery use savedata/1/%s\n",saves);
        snprintf(serial,sizeof(serial),"%s","CUSA00223");
        snprintf(version,sizeof(version),"%s","01.07");
    }
    if(strcmp(serial,"CUSA00223")){
        runtime_karma_compatibility_failure(1);printf("Karma switcher: unavailable: TITLE_ID='%s', expected CUSA00223\n",serial);return;
    }
    if(strcmp(version,"01.07")){
        runtime_karma_compatibility_failure(2);printf("Karma switcher: unavailable: APP_VER='%s', expected 01.07\n",version);return;
    }
    int executable=0;
    for(uint64_t i=0;i<count;++i)if((segments[i].flags&1) && ISS_KARMA_SITE>=segments[i].address && ISS_KARMA_SITE+ISS_KARMA_STOLEN<=segments[i].address+segments[i].size)executable=1;
    if(!executable){runtime_karma_compatibility_failure(3);puts("Karma switcher: unavailable: hook outside executable segments");return;}
    uint32_t karma_actual[sizeof(iss_karma_code_checks)/sizeof(iss_karma_code_checks[0])];
    for(unsigned i=0;i<sizeof(iss_karma_code_checks)/sizeof(iss_karma_code_checks[0]);++i){
        const IssKarmaCodeCheck *c=&iss_karma_code_checks[i];
        karma_actual[i]=(c->offset<=size && c->length<=size-c->offset)?karma_hash(image+c->offset,c->length):0;
    }
    const int karma_compatible=iss_karma_signatures(image,size);
    if(!iss_gameplay_signature(image,size)){
        runtime_karma_compatibility_failure(before_rewrites?5:4);
        puts("Gameplay infrastructure: shared update signature rejected; Karma and Power Wheel not initialized");
        return;
    }
    unsigned char *bridge=allocate(page_size);
    unsigned n=iss_gameplay_bridge(bridge,(uintptr_t)runtime_gameplay_tick,image+ISS_GAMEPLAY_SITE,
                                  (uintptr_t)image+ISS_GAMEPLAY_SITE+ISS_GAMEPLAY_STOLEN);
    if(n>page_size)fail("gameplay bridge overflow");
    protect(bridge,page_size,5);
    memset(image+ISS_GAMEPLAY_SITE,0x90,ISS_GAMEPLAY_STOLEN);
    iss_gameplay_jump(image+ISS_GAMEPLAY_SITE,(uintptr_t)bridge);
    runtime_gameplay_set_available(1);
    puts("Gameplay infrastructure: verified shared update installed (one hook)");
    runtime_power_wheel_attach(image,size);
    runtime_smoke_traversal_attach(image,size);
    runtime_smoke_dash_attach(image,size); /* Second Son 1.07 only (title/version checked above) */
    if(!karma_compatible){
        runtime_karma_compatibility_failure(before_rewrites?5:4);
        printf("Karma switcher: unavailable: code signatures differ; title=%s version=%s matched_before_cpu_rewrites=%d\n",serial,version,before_rewrites);
        for(unsigned i=0;i<sizeof(iss_karma_code_checks)/sizeof(iss_karma_code_checks[0]);++i){
            const IssKarmaCodeCheck *c=&iss_karma_code_checks[i];
            if(c->offset>size || c->length>size-c->offset){printf("Karma compatibility: eboot+0x%x outside image\n",c->offset);continue;}
            uint32_t actual=karma_actual[i];
            if(actual!=c->expected)printf("Karma compatibility: eboot+0x%x length=0x%x expected=%08x actual=%08x\n",c->offset,c->length,c->expected,actual);
        }
        return;
    }
    unsigned char *karma_bridges=allocate(page_size);
    unsigned char *shard_bridge=karma_bridges;
    unsigned sn=iss_karma_bridge_ex(shard_bridge,(uintptr_t)runtime_karma_shard_event,image+0x1e2270,(uintptr_t)image+0x1e2284,20,1);
    if(sn>2048)fail("shard bridge overflow");
    unsigned char *purchase_bridge=karma_bridges+2048;
    unsigned pn=iss_karma_bridge_ex(purchase_bridge,(uintptr_t)runtime_karma_purchase_event,image+0x231350,(uintptr_t)image+0x231364,20,1);
    if(pn>1024)fail("purchase bridge overflow");
    protect(karma_bridges,page_size,5);memset(image+0x231350,0x90,20);
    iss_karma_jump(image+0x231350,(uintptr_t)purchase_bridge);
    memset(image+0x1e2270,0x90,20);
    iss_karma_jump(image+0x1e2270,(uintptr_t)shard_bridge);
    runtime_karma_attach(image);
    puts("Karma switcher: supported CUSA00223 01.07 (normal game functions, game-thread queue)");
}

/* Opt-in, build/signature-guarded inFAMOUS camera angular-speed limits.
 * Installation runs after ISA/red-zone rewriting, before guest threads start. */
static void install_iss_camera_speed(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    float pan, tilt;
    if (!iss_camera_scale(getenv("ISS_CAMERA_PAN_SCALE"), &pan) ||
        !iss_camera_scale(getenv("ISS_CAMERA_TILT_SCALE"), &tilt)) {
        puts("Camera speed: disabled (scale must be a finite number from 0.25 to 4)");
        return;
    }
    char path[4096], serial[32] = "", version[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    int executable = 0;
    for (uint64_t i=0; i<count; ++i)
        if ((segments[i].flags & 1) && segments[i].address <= ISS_CAMERA_SITE &&
            ISS_CAMERA_SITE-segments[i].address <= segments[i].size &&
            ISS_CAMERA_LENGTH <= segments[i].size-(ISS_CAMERA_SITE-segments[i].address)) executable = 1;
    if (!iss_camera_title_supported(serial,version) || !executable ||
        !iss_camera_signature_match(image,size)) {
        puts("Camera speed: disabled (title/version or original-code signature mismatch)");
        return;
    }
    unsigned char *stub = allocate(page_size * 2);
    iss_camera_build_stub(stub,(uintptr_t)(image+ISS_CAMERA_SITE+ISS_CAMERA_LENGTH),pan,tilt);
    int32_t pan_disp=(int32_t)page_size-8,tilt_disp=(int32_t)page_size+4-41;
    memcpy(stub+4,&pan_disp,4);memcpy(stub+37,&tilt_disp,4);
    uint64_t *scales=(uint64_t*)(stub+page_size);
    *scales=iss_live_camera_pack(pan,tilt);
    protect(stub,page_size,5);
    protect(stub+page_size,page_size,3);
    iss_live_mods.camera_data=scales;iss_live_mods.camera_ready=1;
    iss_live_mods.camera_enabled=pan!=1.f||tilt!=1.f;
    iss_camera_build_jump(image+ISS_CAMERA_SITE,(uintptr_t)stub);
    printf("Camera speed: horizontal %.3gx, vertical %.3gx (angular limits; adaptive gain unchanged)\n",pan,tilt);
}

static void install_iss_trophies(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    const char *opt=getenv("ISS_TROPHIES_PER_SAVE");if(!opt||strcmp(opt,"1"))return;
    char path[4096],title[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0?app0:".");
    iss_feature_title(path,title,sizeof(title));iss_feature_version(path,version,sizeof(version));
    int executable=0;
    for(uint64_t i=0;i<count;i++)if((segments[i].flags&1)&&segments[i].address<=ISS_TROPHY_QUERY_SITE&&
        ISS_TROPHY_QUERY_SITE+sizeof(iss_trophy_query_signature)<=segments[i].address+segments[i].size)executable=1;
    int reset_executable=0;
    for(uint64_t i=0;i<count;i++)if((segments[i].flags&1)&&segments[i].address<=ISS_TROPHY_RESET_SITE&&
        ISS_TROPHY_RESET_SITE+sizeof(iss_trophy_reset_signature)<=segments[i].address+segments[i].size)reset_executable=1;
    if(!executable||!reset_executable||!iss_trophy_query_valid(image,size,title,version)||!iss_trophy_reset_valid(image,size)){
        puts("Trophies: save-specific query disabled (title/version/code guard mismatch); no game writes");return;
    }
    // The verified original function only reads the platform trophy cache under
    // its mutex. Replace that query with the save-bound backend; do not write
    // cached guest data, story flags, or the user's save.
    unsigned char *original_reset=allocate(page_size);
    iss_trophy_reset_trampoline(original_reset,(uintptr_t)image);protect(original_reset,page_size,5);
    runtime_trophy_attach_reset((uintptr_t)image+ISS_TROPHY_PROGRESS_OBJECT,(uintptr_t)original_reset);
    iss_karma_jump(image+ISS_TROPHY_RESET_SITE,(uintptr_t)runtime_trophy_progress_reset);
    iss_karma_jump(image+ISS_TROPHY_QUERY_SITE,(uintptr_t)runtime_trophy_query);
    runtime_trophy_set_save_mode_ready(1);
    puts("Trophies: guarded US 1.07 save-specific query and player-progression reset observer active");
}
static void install_iss_mouse_aim(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    /* This build uses direct mouse aiming exclusively. Legacy launchers or
     * inherited ISS_DIRECT_MOUSE_AIM=0 must not select stick emulation. */
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    int executable=0,writable=0;
    if(!strcmp(serial,"CUSA00575") && !strcmp(version,"01.04")){
        runtime_pad_pause_attach(image,size,1);
        /* First Light 1.04: the same hook at its own site (iss_mouse_aim.h). */
        for(uint64_t i=0;i<count;i++){
            if((segments[i].flags&1) && segments[i].address<=0x16cf6eu &&
                0x173689u+17<=segments[i].address+segments[i].size)executable=1;
            if((segments[i].flags&2) && segments[i].address<=ISS_MOUSE_FL_FOLLOW &&
                ISS_MOUSE_FL_FOLLOW<segments[i].address+segments[i].size)writable=1;
        }
        if(!executable || !writable || !iss_mouse_signature_first_light(image,size)){
            puts("Direct mouse: First Light code/mapping mismatch; mouse camera disabled; controller unchanged");return;
        }
        unsigned char *bridge=allocate(page_size);
        unsigned n=iss_karma_bridge_ex(bridge,(uintptr_t)runtime_mouse_aim_camera,image+ISS_MOUSE_FL_SITE,
            (uintptr_t)image+ISS_MOUSE_FL_SITE+ISS_MOUSE_STOLEN,ISS_MOUSE_STOLEN,7);
        if(n>page_size)fail("Direct mouse bridge overflow");
        protect(bridge,page_size,5);
        memset(image+ISS_MOUSE_FL_SITE,0x90,ISS_MOUSE_STOLEN);
        iss_karma_jump(image+ISS_MOUSE_FL_SITE,(uintptr_t)bridge);
        runtime_mouse_aim_attach_at((uintptr_t)image+ISS_MOUSE_FL_FOLLOW,0x1c0,0x1d0);
        puts("Direct mouse: guarded First Light 1.04 angle input enabled; Controls sensitivity/invert apply; controller unchanged");
        return;
    }
    for(uint64_t i=0;i<count;i++){
        if((segments[i].flags&1) && segments[i].address<=0x14936eu &&
            ISS_MOUSE_SITE+ISS_MOUSE_STOLEN<=segments[i].address+segments[i].size)executable=1;
        if((segments[i].flags&2) && segments[i].address<=0xe16c40u &&
            0xe16c40u<segments[i].address+segments[i].size)writable=1;
    }
    if(strcmp(serial,"CUSA00223") || strcmp(version,"01.07") || !executable || !writable ||
        !iss_mouse_signature(image,size)){
        puts("Direct mouse: incompatible title/code/mapping; mouse camera disabled; controller unchanged");return;
    }
    unsigned char *bridge=allocate(page_size);
    unsigned n=iss_karma_bridge_ex(bridge,(uintptr_t)runtime_mouse_aim_camera,image+ISS_MOUSE_SITE,
        (uintptr_t)image+ISS_MOUSE_SITE+ISS_MOUSE_STOLEN,ISS_MOUSE_STOLEN,4);
    if(n>page_size)fail("Direct mouse bridge overflow");
    protect(bridge,page_size,5);
    memset(image+ISS_MOUSE_SITE,0x90,ISS_MOUSE_STOLEN);
    iss_karma_jump(image+ISS_MOUSE_SITE,(uintptr_t)bridge);
    runtime_pad_pause_attach(image,size,0);
    runtime_mouse_aim_attach((uintptr_t)image);
    puts("Direct mouse: guarded US 1.07 angle input enabled; Controls sensitivity/invert apply; controller unchanged");
}

/* Benchmark camera on rails (iss_bench_camera.h): only with ISS_BENCH_CAMERA or
 * ISS_BENCH_CAMERA_RECORD; the game is unchanged otherwise. */
static void install_iss_bench_camera(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    const char *path = getenv("ISS_BENCH_CAMERA"), *record = getenv("ISS_BENCH_CAMERA_RECORD"),
               *chase = getenv("ISS_BENCH_CHASE");
    if ((!path || !*path) && (!record || !*record) && !(chase && chase[0] == '1')) return;
    iss_bench_chase = chase && chase[0] == '1';
    char sfo[4096], serial[32] = "", version[32] = "";
    snprintf(sfo, sizeof(sfo), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    iss_feature_title(sfo, serial, sizeof(serial));
    iss_feature_version(sfo, version, sizeof(version));
    int executable = 0;
    for (uint64_t i = 0; i < count; ++i)
        if ((segments[i].flags & 1) && segments[i].address <= ISS_BENCH_SITE &&
            ISS_BENCH_SITE + ISS_BENCH_STOLEN <= segments[i].address + segments[i].size) executable = 1;
    if (!iss_camera_title_supported(serial, version) || !executable || !iss_bench_signature(image, size)) {
        puts("Benchmark camera: disabled (title/version or signature mismatch)");
        return;
    }
    if (path && *path && !iss_bench_load(path)) {
        printf("Benchmark camera: cannot read a path from %s\n", path);
        return;
    }
    if (record && *record && !(iss_bench_record = fopen(record, "w")))
        printf("Benchmark camera: cannot write %s\n", record);
    if (iss_bench_record)
        fprintf(iss_bench_record, "# inFAMOUS benchmark camera, recorded: t x y z look_x look_y look_z (s, cm, Z up)\n");
    iss_bench_image = image;
    const char *stream = getenv("ISS_BENCH_STREAM");
    if (stream && stream[0] == '1')
        puts(iss_bench_focus_install(image, size) ? "Benchmark camera: the world streams around the camera (ISS_BENCH_STREAM)"
                                                  : "Benchmark camera: streaming centre hook signature mismatch");
    unsigned char *stub = allocate(page_size);
    const unsigned length = iss_bench_build_stub(stub, (uintptr_t)&iss_bench_world,
                                                 (uintptr_t)(image + ISS_BENCH_SITE + ISS_BENCH_STOLEN));
    if (length > page_size) fail("benchmark camera stub overflow");
    protect(stub, page_size, 5);
    iss_bench_build_jump(image + ISS_BENCH_SITE, (uintptr_t)stub);
    atexit(iss_bench_report);
    printf("Benchmark camera: on (%u path points, %u scenes, %.1f s%s)\n", iss_bench_key_count,
           iss_bench_scene_count, iss_bench_duration_ms() / 1000.0, iss_bench_record ? ", recording" : "");
}

static void report_iss_pitch(void) {
    printf("Camera pitch safeguard: calls=%" PRIu64 " changes=%" PRIu64
           " last input=%.4g,%.4g pitch=%.4g zoom=%.4g cap=%.4g->%.4g\n",
           iss_pitch_stats.calls,iss_pitch_stats.changed,iss_pitch_stats.last_x,
           iss_pitch_stats.last_y,iss_pitch_stats.last_pitch,iss_pitch_stats.last_zoom,
           iss_pitch_stats.last_cap,iss_pitch_stats.last_result);
}
static void install_iss_pitch_safeguard(const char *app0, Segment *segments, uint64_t count, uint64_t size) {
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));
    iss_feature_version(path,version,sizeof(version));
    int executable=0;
    for (uint64_t i=0;i<count;++i)
        if ((segments[i].flags&1) && segments[i].address<=ISS_PITCH_SITE &&
            ISS_PITCH_SITE-segments[i].address<=segments[i].size &&
            ISS_PITCH_LENGTH<=segments[i].size-(ISS_PITCH_SITE-segments[i].address)) executable=1;
    if (!iss_camera_title_supported(serial,version) || !executable ||
        !iss_pitch_signature(image,size)) {
        puts("Camera pitch safeguard: disabled (title/version or signature mismatch)");return;
    }
    unsigned char *stub=allocate(page_size);
    unsigned length=iss_pitch_build_stub(stub,(uintptr_t)&iss_pitch_cap,
                                        (uintptr_t)(image+ISS_PITCH_SITE+ISS_PITCH_LENGTH));
    if (length>ISS_PITCH_MAX_STUB || length>page_size) fail("camera pitch stub overflow");
    protect(stub,page_size,5);
    iss_pitch_build_jump(image+ISS_PITCH_SITE,(uintptr_t)stub);
    iss_live_mods.pitch_ready=1;
    atexit(report_iss_pitch);
    puts("Camera pitch safeguard: enabled (unzoomed full diagonal at pitch limit only)");
}

/* Black city fix (2026-11-20, Second Son 1.07). The game installs from the disc in PlayGo stages;
 * its world sections are one per chunk (71), and a section whose chunk belongs to a later stage
 * also waits for that stage's "install package" before it counts as ready (section +0x3C from the
 * world data, +0x46 = still loading). The time of day "dismal" lives in chunk 50, pgc_i2, gated
 * on the package install_i2, which a PS4 loads once the Blu-ray install has finished. Here every
 * chunk is installed from the start (PlayGo reports them all local) and nothing ever loads
 * install_i2, so dismal never streams in, no time of day is in use and Seattle stays pitch black
 * (saves that want dismal). Verified in play: clearing that wait on the player's black save lit
 * the city with the grey dismal sky. The section setup (eboot 0x3c3b10) takes the wait from the
 * data at 0x3c3bf5 (sar ax,8; cwde); "xor eax,eax" there makes it 0, as on a fully installed PS4.
 * Liondarkz/issn_pc 0.3.7 found the stuck section and works around it by asking for another time of day after 30 s.
 *
 * ISS_INSTALL_GATE_FIX (2026-12-02): the xor above clears the wait for EVERY section. In 11-22 and later it kept the intro hatch closed (the
 * opening animation and its sound ran, the hatch stayed shut; logged "Black city fix" in every hatch-bad build, in none of the good ones) and
 * is the suspect for other environmental objects. Modes:
 *   unset / "wanted" (default, Windows): code NOT patched, sections wait for their install package as on the original game; only the section of the
 *                      time of day the game WANTS gets its wait cleared, by the iss_tod_watch.h thread (needs the same code check);
 *   "all" or "1":      the old global patch (kept for comparison and for a save the narrow mode does not light);
 *   "0":               nothing (the city stays black on saves that want dismal). */
static int iss_install_gate_mode(void){
    const char *v=getenv("ISS_INSTALL_GATE_FIX");
#ifdef _WIN32   /* the narrow mode needs the Windows watcher thread of iss_tod_watch.h; elsewhere the default stays the old global patch */
    if(!v||!*v||!strcmp(v,"wanted"))return 2;
#else
    if(!v||!*v||!strcmp(v,"wanted"))return 1;
#endif
    if(!strcmp(v,"0"))return 0;
    return 1;
}
enum { ISS_INSTALL_GATE_SITE=0x3c3bf0 };
static const unsigned char iss_install_gate_before[]={0x66,0x41,0x8b,0x46,0x24, 0x66,0xc1,0xf8,0x08, 0x98,
    0x89,0x43,0x3c, 0x49,0x8b,0x4e,0x20, 0x89,0x4b,0x40, 0x48,0xc1,0xe9,0x31, 0x80,0xe1,0x01, 0x66,0x85,0xc0,
    0x88,0x4b,0x48, 0x0f,0x95,0x43,0x46};
static void install_iss_install_gate(const char *app0,uint64_t size){
    const int mode=iss_install_gate_mode();
    if(mode==0){puts("Black city fix: off (ISS_INSTALL_GATE_FIX=0)");return;}
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    if(strcmp(serial,"CUSA00223")||strcmp(version,"01.07"))return;
    if(size<ISS_INSTALL_GATE_SITE+sizeof(iss_install_gate_before)||
       memcmp(image+ISS_INSTALL_GATE_SITE,iss_install_gate_before,sizeof(iss_install_gate_before))){
        puts("Black city fix: refused (game code not as expected); no writes");return;
    }
    if(mode==2){   /* the code was checked above: the thread of iss_tod_watch.h may read this game's time-of-day and section tables */
        iss_wanted_gate_enabled=1;
        puts("Black city fix: wanted time of day section only (all other world sections wait for their install packages as on the original game)");
        return;
    }
    static const unsigned char after[]={0x31,0xc0,0x0f,0x1f,0x00}; /* xor eax,eax; nop dword [rax] */
    memcpy(image+ISS_INSTALL_GATE_SITE+5,after,sizeof(after));
    puts("Black city fix: installed world sections do not wait for the Blu-ray install packages (dismal sky streams in) [ISS_INSTALL_GATE_FIX=all]");
}

/* ISS_EXPOSURE_PAGE_ALIGN=1 (test, 2026-11-20: the bright flash after unpausing at ultrawide). The
 * exposure meter's two ping-pong result buffers (the GPU writes one while the CPU sums the other,
 * eboot 0x171610) are 2500-byte pool allocations aligned to 4 bytes: they share a page, and at
 * 3440x1440 (540 tiles) one of them crosses into the next page. Here each is allocated as its own
 * whole page(s) (size rounded up to 4 KB, alignment 4 KB) at the four allocation sites. */
static void install_iss_exposure_page_align(const char *app0,uint64_t size){
    const char *on=getenv("ISS_EXPOSURE_PAGE_ALIGN");
    if(!on||on[0]!='1')return;
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    if(strcmp(serial,"CUSA00223")||strcmp(version,"01.07"))return;
    static const uint32_t sites[]={0x17132a,0x171374,0x172340,0x172387};
    for(unsigned i=0;i<4;i++){
        const unsigned char *p=image+sites[i];
        if(size<sites[i]+10||p[0]!=0xbe||p[5]!=0xba||p[6]!=4||p[7]||p[8]||p[9]){
            puts("Exposure page align: refused (game code not as expected); no writes");return;
        }
    }
    for(unsigned i=0;i<4;i++){
        unsigned char *p=image+sites[i];
        uint32_t bytes;memcpy(&bytes,p+1,4);
        bytes=(bytes+4095u)&~4095u;
        const uint32_t align=4096;
        memcpy(p+1,&bytes,4);memcpy(p+6,&align,4);
    }
    puts("Exposure page align: the exposure meter's result buffers each get their own page(s) (test)");
}

/* G3PATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
int runtime_overlay_mod_available(int id){return iss_live_mod_available(&iss_live_mods,id);}
int runtime_overlay_mod_get(int id){return iss_live_mod_get(&iss_live_mods,id);}
int runtime_overlay_mod_set(int id,int enabled){return iss_live_mod_set(&iss_live_mods,id,enabled);}
static void install_live_blur(const char* app0,Segment*segments,uint64_t count,uint64_t size){
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0?app0:".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    if(!iss_camera_title_supported(serial,version))return;
    uint64_t site,flag;if(!iss_live_blur_find(image,size,&site,&flag))return;
    int executable=0,writable=0;
    for(uint64_t i=0;i<count;i++){
        if((segments[i].flags&1)&&site>=segments[i].address&&site+22<=segments[i].address+segments[i].size)executable=1;
        if((segments[i].flags&2)&&flag>=segments[i].address&&flag<segments[i].address+segments[i].size)writable=1;
    }
    if(!executable||!writable)return;
    const unsigned char original[]={0x0f,0x85,0x8a,0x04,0,0};
    const int enabled=image[site]==0xe9;
    /* Startup only, before ISA rewriting or guest execution. Live toggles write
       the engine's own boolean, never executable instructions. */
    if(enabled)memcpy(image+site,original,sizeof(original));
    iss_live_mods.blur_flag=image+flag;iss_live_mods.blur_original=image[flag];
    iss_live_mod_set(&iss_live_mods,1,enabled);
    puts("Overlay mods: verified live motion-blur control ready");
}
/* Every mutation here happens before ISA rewriting and before guest threads.
 * Unknown/partial XML patches leave the entire adapter unavailable. */
static void install_live_gameplay(const char *app0,Segment *segments,uint64_t count,uint64_t size){
    char path[4096],serial[32]="",version[32]="";
    snprintf(path,sizeof(path),"%s/sce_sys/param.sfo",app0?app0:".");
    iss_feature_title(path,serial,sizeof(serial));iss_feature_version(path,version,sizeof(version));
    if(strcmp(serial,"CUSA00223")||strcmp(version,"01.07"))return;
    for(int id=2;id<6;id++){
        int valid=1,selected=-1;unsigned hooks=0;
        for(unsigned i=0;i<sizeof(iss_mod_hooks)/sizeof(iss_mod_hooks[0]);i++){
            const IssModHook *h=&iss_mod_hooks[i];if(h->id!=id)continue;++hooks;
            if(h->length<5||h->off_length>448||h->on_length>448||h->at>size||h->length>size-h->at||!mapped(segments,count,h->at,h->length)){valid=0;break;}
            int executable=0;for(uint64_t j=0;j<count;j++)if((segments[j].flags&1)&&h->at>=segments[j].address&&h->at+h->length<=segments[j].address+segments[j].size)executable=1;
            if(!executable){valid=0;break;}
            int off=!memcmp(image+h->at,h->off,h->length),on=!memcmp(image+h->at,h->on,h->length);
            if(!off&&!on){valid=0;break;}
            if(off!=on){int current=on;if(selected>=0&&selected!=current){valid=0;break;}selected=current;}
        }
        if(id==5){
            if(0xae29a0u>size||sizeof(iss_dash_table_off)>size-0xae29a0u||!mapped(segments,count,0xae29a0,sizeof(iss_dash_table_off)))valid=0;
            else {
                int off=!memcmp(image+0xae29a0,iss_dash_table_off,sizeof(iss_dash_table_off));
                int on=!memcmp(image+0xae29a0,iss_dash_table_on,sizeof(iss_dash_table_on));
                if((!off&&!on)||(selected>=0&&selected!=on))valid=0;
            }
            for(unsigned r=0;r<sizeof(iss_dash_refs)/sizeof(iss_dash_refs[0]);r++){
                const IssDashRef *ref=&iss_dash_refs[r];
                if(ref->at>size||ref->length>size-ref->at||memcmp(image+ref->at,ref->code,ref->length))valid=0;
            }
        }
        if(!valid||!hooks){printf("Overlay mods: adapter %d unavailable (signature/selection mismatch)\n",id);continue;}
        size_t code_size=round_page(hooks*1024);unsigned char *code=allocate(code_size+page_size),*data=code+code_size;
        *data=(unsigned char)(selected>0);unsigned slot=0;
        unsigned char jumps[16][5],references[sizeof(iss_dash_refs)/sizeof(iss_dash_refs[0])][15];
        if(hooks>16)continue;
        for(unsigned i=0;i<sizeof(iss_mod_hooks)/sizeof(iss_mod_hooks[0]);i++){
            const IssModHook *h=&iss_mod_hooks[i];if(h->id!=id)continue;
            unsigned char *gate=code+slot*1024,*off=gate+64,*on=gate+512;
            jumps[slot][0]=0xe9;
            if(!iss_mod_relative(jumps[slot]+1,(uintptr_t)image+h->at+5,(uintptr_t)gate)||
               !iss_mod_block(off,h->off_code,h->off_length,h->off_fix,h->off_count,(uintptr_t)image)||
               !iss_mod_block(on,h->on_code,h->on_length,h->on_fix,h->on_count,(uintptr_t)image)||
               !iss_mod_gate(gate,(uintptr_t)data,(uintptr_t)off,(uintptr_t)on))valid=0;
            ++slot;
        }
        if(id==5){
            memcpy(data+64,selected>0?iss_dash_table_on:iss_dash_table_off,sizeof(iss_dash_table_off));
            for(unsigned r=0;r<sizeof(iss_dash_refs)/sizeof(iss_dash_refs[0]);r++){
                const IssDashRef *ref=&iss_dash_refs[r];memcpy(references[r],ref->code,ref->length);
                if(!iss_mod_relative(references[r]+ref->disp,(uintptr_t)image+ref->at+ref->length,(uintptr_t)data+64+ref->offset))valid=0;
            }
        }
        if(!valid){printf("Overlay mods: adapter %d unavailable (relative address range)\n",id);continue;}
        protect(code,code_size,5); /* Flag and optional speed table stay in separate RW data. */
        slot=0;
        for(unsigned i=0;i<sizeof(iss_mod_hooks)/sizeof(iss_mod_hooks[0]);i++){
            const IssModHook *h=&iss_mod_hooks[i];if(h->id!=id)continue;
            memcpy(image+h->at,jumps[slot++],5);memset(image+h->at+5,0x90,h->length-5);
        }
        if(id==5){
            memcpy(image+0xae29a0,iss_dash_table_off,sizeof(iss_dash_table_off));
            for(unsigned r=0;r<sizeof(iss_dash_refs)/sizeof(iss_dash_refs[0]);r++)memcpy(image+iss_dash_refs[r].at,references[r],iss_dash_refs[r].length);
            iss_live_mods.dash_table=(uint32_t*)(data+64);
            memcpy(iss_live_mods.dash_off,iss_dash_table_off,sizeof(iss_dash_table_off));
            memcpy(iss_live_mods.dash_on,iss_dash_table_on,sizeof(iss_dash_table_on));
        }
        iss_live_mods.gameplay_flag[id-2]=data;iss_live_mods.gameplay_ready[id-2]=1;
        printf("Overlay mods: adapter %d ready (%u guarded hooks, initially %s)\n",id,hooks,selected>0?"enabled":"disabled");
    }
}
/* Power-wheel signature validation sees the verified original missile setter,
 * and its resource handling reads the live state instead of caching startup bytes. */
unsigned char runtime_overlay_mod_original_byte(unsigned long long at,unsigned char current){
    if(!iss_live_mod_available(&iss_live_mods,4))return current;
    for(unsigned i=0;i<sizeof(iss_mod_hooks)/sizeof(iss_mod_hooks[0]);i++){
        const IssModHook *h=&iss_mod_hooks[i];if(h->id==4&&at>=h->at&&at-h->at<h->length)return h->off[at-h->at];
    }
    return current;
}

static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"G3PATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* Restarts the game through run.sh (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed first so the old GPU device and its memory are
 * released before the new process opens its own. */
void runtime_restart(void) {
    fflush(NULL);
#ifdef _WIN32
    /* run.py sets TLG_RESTART_COMMAND: the launch command line, started again (new patches). */
    const char *command=getenv("TLG_RESTART_COMMAND");
    puts("Runtime: restarting through run.py");
    if (!command || !*command) { fputs("runtime_restart: TLG_RESTART_COMMAND is not set\n",stderr); _exit(1); }
    char *line=_strdup(command);
    /* Same output handles: a launcher reading the game's log keeps reading the new launch. */
    STARTUPINFOA startup={.cb=sizeof(startup),.dwFlags=STARTF_USESTDHANDLES,
                          .hStdInput=GetStdHandle(STD_INPUT_HANDLE),.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE),
                          .hStdError=GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION process;
    if (!line || !CreateProcessA(NULL,line,NULL,NULL,TRUE,0,NULL,NULL,&startup,&process)) {
        fprintf(stderr,"runtime_restart: CreateProcess failed (%lu)\n",GetLastError()); _exit(1);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    /* The new launch waits for this process's GPU device to go away (run.py --after). */
    TerminateProcess(GetCurrentProcess(),0);
#else
    puts("Runtime: restarting through run.sh");
    syscall(SYS_close_range, 3u, ~0u, 0u);
    execlp("bash", "bash", "run.sh", (char *)NULL);
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

/* The guest code needs the PS4's instruction sets (#33, #66); TLG_CPU_CHECK=0 skips this. A
 * missing fatal set prints STOP and returns 0; the rewritable ones go to cpu_missing_sets, named
 * in missing. */
static int cpu_supported(char *missing, size_t size) {
    missing[0] = 0;
    const char *check = getenv("TLG_CPU_CHECK");
    if (check && !strcmp(check, "0")) return 1;
    const CpuFeatureWords words = cpu_feature_words();
    if (cpu_missing_fatal(words, missing, size)) {
        printf("STOP: this CPU lacks instruction sets the game's code uses: %s "
               "(Intel Sandy Bridge 2011 or newer, or AMD FX or newer, is needed)\n", missing);
        return 0;
    }
    cpu_missing_sets = cpu_missing_rewritable(words, missing, size);
    return 1;
}

/* Per-game environment prefix (inFAMOUS: ISS_). The core still reads TLG_* (renamed to a shared
 * prefix once every port uses ps4_core), so each ISS_X is copied to TLG_X at start, unless
 * TLG_X is set too. */
#ifndef PORT_ENV_PREFIX
#define PORT_ENV_PREFIX "ISS_"
#endif
#ifdef _WIN32
#define environ _environ
#else
extern char **environ;
#endif
static void alias_port_environment(void) {
    const size_t prefix = strlen(PORT_ENV_PREFIX);
    size_t count = 0;
    while (environ && environ[count]) ++count;
    char **copy = calloc(count + 1, sizeof(*copy)); /* setenv may reallocate environ */
    if (!copy) return;
    for (size_t i = 0; i < count; ++i) copy[i] = strdup(environ[i]);
    for (size_t i = 0; i < count; ++i) {
        char *entry = copy[i], *equals = entry ? strchr(entry, '=') : NULL;
        if (!equals || strncmp(entry, PORT_ENV_PREFIX, prefix) || equals == entry + prefix) continue;
        char name[256];
        const size_t length = (size_t)(equals - entry - prefix);
        if (length + 5 > sizeof(name)) continue;
        memcpy(name, "TLG_", 4);
        memcpy(name + 4, entry + prefix, length);
        name[4 + length] = 0;
        if (getenv(name)) continue;
#ifdef _WIN32
        _putenv_s(name, equals + 1);
#else
        setenv(name, equals + 1, 0);
#endif
    }
    for (size_t i = 0; i < count; ++i) free(copy[i]);
    free(copy);
}

/* Detailed log mode (ISS_VERBOSE_LOG=1 or 2, copied to TLG_VERBOSE_LOG above): turns on the
 * bounded trace switches that are safe together and asks the GPU log for debug (1) or trace (2).
 * A variable the player already set is never overwritten. Switches left off on purpose, because
 * they change behavior or are heavy single-subsystem debugging: TLG_IMPORT_TRACE (reroutes every
 * import call through a stub), TLG_WRITE_LOG (ring buffer plus scans on every GPU write),
 * TLG_REGION_TRACE (writes a file), TLG_DEBUG_MOTION (draws a debug overlay), TLG_SCENE_DEBUG
 * (dumps frames and deletes the trigger file). */
static void verbose_default(const char *name, const char *value, char *list, size_t size) {
    if (getenv(name)) return;
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
    size_t used = strlen(list);
    snprintf(list + used, size - used, "%s%s=%s", used ? ", " : "", name, value);
}
static void apply_verbose_log(void) {
    const char *mode = getenv("TLG_VERBOSE_LOG");
    const int level = mode ? atoi(mode) : 0;
    if (level <= 0) return;
    char list[512] = "";
    verbose_default("TLG_GPU_LOG", level >= 2 ? "trace" : "debug", list, sizeof list);
    verbose_default("TLG_AUDIO_TRACE", "1", list, sizeof list);        /* 400 lines: sound opens, Ajm */
    verbose_default("TLG_MOD_TRACE", "1", list, sizeof list);          /* 32 lines, only with TLG_MODS_DIR */
    verbose_default("TLG_OCCLUSION_LOG", "1", list, sizeof list);      /* first 48 events, then 1 in 2000 */
    verbose_default("TLG_MOTION_SELECT_LOG", "1", list, sizeof list);  /* one line per G-buffer shader */
    verbose_default("TLG_PIPELINE_LOG", "1", list, sizeof list);       /* one line per pipeline built */
    if (level >= 2) {
        verbose_default("TLG_TRACE_SEMA", "1", list, sizeof list);     /* capped at 2000 lines by the runtime */
        verbose_default("TLG_JSON_LOG", "1", list, sizeof list);       /* sce::Json serialize results */
        verbose_default("TLG_MOUSE_LOG", "1", list, sizeof list);      /* 4 lines/s while the mouse is used */
        verbose_default("TLG_RECORDER_TRACE", "1", list, sizeof list); /* top callers every 2000 recordings */
    }
    printf("Verbose log: on (level %d); switches: %s\n", level, list[0] ? list : "(all already set by the user)");
}
/* Detailed log mode: boot step with the time since the first one (ms). */
static void boot_step(const char *what) {
    if (!runtime_verbose()) return;
    static struct timespec start;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!start.tv_sec && !start.tv_nsec) start = now;
    printf("Verbose: boot step '%s' at +%ld ms\n", what,
           (long)((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000));
#ifdef _WIN32
    {   /* Which step commits the memory (RAM cap work, 2026-11-26). */
        PROCESS_MEMORY_COUNTERS_EX pm = {.cb = sizeof(pm)};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof(pm)))
            printf("Verbose: boot step '%s' committed=%llu MB in_ram=%llu MB\n", what,
                   (unsigned long long)(pm.PrivateUsage >> 20), (unsigned long long)(pm.WorkingSetSize >> 20));
    }
#endif
}

#ifndef TLG_BUILD_COMMIT
#define TLG_BUILD_COMMIT "unknown"
#endif
int main(int argc, char **argv) {
#ifdef _WIN32
    if (argc==6 && !strcmp(argv[1],"--write-crash-dump")) return crash_dump_helper(argv);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    alias_port_environment();
    apply_verbose_log();
    boot_step("start");
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
    char missing[128];
    if (argc == 2 && !strcmp(argv[1], "--cpu-features")) {
        if (!cpu_supported(missing, sizeof missing)) return 20;
        if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
        else puts("CPU: complete");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--gamepad")) {
        /* Before the memory reservation: this only asks SDL, nothing of the game is set up yet. */
        runtime_pad_describe();
        return 0;
    }
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, check_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL, *isa_file=NULL;
    const char *mounts[256]; int mount_count=0;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--check-imports")) check_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--isa-rewrite") && i+1<argc) isa_file=argv[++i];
        else if (!strcmp(argv[i], "--mount") && i+1<argc) {
            /* guest=host; the guest part never has '=', so the first one splits */
            const char *spec=argv[++i], *eq=strchr(spec,'=');
            if (mount_count==256 || !eq || eq==spec || !eq[1]) { fprintf(stderr, "Bad --mount (guest=host, at most 256): %s\n", spec); return 1; }
            mounts[mount_count++]=spec;
        }
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--check-imports] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--isa-rewrite file] [--mount guest=host]... [--timeout seconds] | --vulkan-only | --cpu-features | --gamepad\n", argv[0]);
        return 1;
    }
    {
        /* The first log line says which build and which game this is (players often can't tell
         * which zip they ran, or which dump: only CUSA00223 1.07 is supported). */
        char path[4096], serial[32] = "?", version[32] = "?";
        snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
        sfo_value(path, "TITLE_ID", serial, sizeof(serial), NULL);
        sfo_value(path, "APP_VER", version, sizeof(version), NULL);
        printf("Build: %s (built %s %s); game %s %s; threads inherit the creator's MXCSR/x87 control\n",
               TLG_BUILD_COMMIT, __DATE__, __TIME__, serial, version);
    }
#ifdef _WIN32
    // Windows 11 power throttling (EcoQoS): a process whose window is not in front may run its
    // threads on efficient clocks. The benchmark's second and later runs of a batch start without
    // the foreground (Windows' focus-stealing rule) and measured 25 FPS instead of 29 on
    // city-flight (2026-11-30). ISOLATED to the benchmark (2026-12-01, integration of PR #928): the
    // opt-out is applied only while the benchmark runs (TLG_BENCH=1) or when ISS_POWER_THROTTLING=0 asks
    // for it; ISS_POWER_THROTTLING=1 keeps Windows' default even in a benchmark. A normal launch is not
    // changed until its wider effect (frame pacing, power use) has been measured.
    {
        const char *p = getenv("ISS_POWER_THROTTLING"), *bench = getenv("TLG_BENCH");
        const int benchmark = bench && bench[0] == '1';
        if ((benchmark && !(p && p[0] == '1')) || (p && p[0] == '0')) {
            struct { ULONG Version, ControlMask, StateMask; } state = {1u, 0x1u | 0x4u, 0u};
            typedef BOOL (WINAPI *set_info_fn)(HANDLE, int, LPVOID, DWORD);
            set_info_fn set = (set_info_fn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
                                                                 "SetProcessInformation");
            BOOL ok = set && set(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &state, sizeof state);
            printf("Power throttling: off for this process (%s)\n", ok ? "ok" : "failed");
        }
    }
#endif
    if (!cpu_supported(missing, sizeof missing)) return 20;
    if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
    boot_step("cpu check done");
    /* TLG_ISA_REWRITE=0 never rewrites, =1 rewrites every emulated site (MOVBE, BMI1, LZCNT, F16C, SSE4A:
     * a test on a complete CPU), a list such as "sse4a", "f16c" or "movbe,bmi1" rewrites those sets; by
     * default the sets the CPU lacks. */
    const char *policy = getenv("TLG_ISA_REWRITE");
    int policy_valid;
    const unsigned isa_forced = cpu_sets_named(policy, &policy_valid);
    if (!policy_valid) printf("ISA: TLG_ISA_REWRITE=%s ignored (use 0, 1 or a list of movbe, bmi1, lzcnt, f16c, sse4a)\n", policy);
    const int forced = isa_forced != 0;
    unsigned isa_sets = forced ? isa_forced | cpu_missing_sets : policy && !strcmp(policy, "0") ? 0 : cpu_missing_sets;
    if (cpu_missing_sets && !isa_sets) {
        printf("STOP: this CPU lacks %s and the rewrite is disabled (TLG_ISA_REWRITE=0)\n", missing);
        return 20;
    }
    if (cpu_missing_sets && !isa_file) {
        printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
        return 20;
    }
    /* Red-zone protection (scripts/red_zone.py, the table's G3RZONE1 section): guest code keeps data
     * below rsp (SysV red zone) and Windows' exception dispatch overwrites it on every fault (#29,
     * #41). On by default on Windows; TLG_RED_ZONE_REWRITE=1 forces it (Linux tests, with
     * TLG_CLOBBER_RED_ZONE), =0 turns it off. */
    const char *red_zone_policy = getenv("TLG_RED_ZONE_REWRITE");
#ifdef _WIN32
    int red_zone_on = !(red_zone_policy && !strcmp(red_zone_policy, "0"));
#else
    int red_zone_on = red_zone_policy && !strcmp(red_zone_policy, "1");
#endif
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"G3CONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        for (int i = 0; i < mount_count; ++i) {
            const char *eq = strchr(mounts[i], '=');
            char guest[64];
            size_t glen = (size_t)(eq - mounts[i]);
            if (glen >= sizeof(guest)) { fprintf(stderr, "Cannot mount %s: guest path longer than 63 characters\n", mounts[i]); return 1; }
            memcpy(guest, mounts[i], glen); guest[glen] = 0;
            if (runtime_file_mount(guest, eq + 1)) { fprintf(stderr, "Cannot mount %s: too many mounts or host path longer than 511 characters\n", mounts[i]); return 1; }
            printf("Runtime: mount %s -> %s\n", guest, eq + 1);
        }
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
    }
    boot_step("content mounted");
    tlggpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    crash_dump_prepare(user_dir);
    {   /* TLG_CRASH_TEST=fault|abort (testing the crash report): crashes 20 s after start. */
        static const char *crash_test;
        crash_test=getenv("TLG_CRASH_TEST");
        if (crash_test && (!strcmp(crash_test,"fault") || !strcmp(crash_test,"abort"))) {
            HANDLE h=CreateThread(NULL,0,(LPTHREAD_START_ROUTINE)(void *)crash_test_thread,(void *)crash_test,0,NULL);
            if (h) CloseHandle(h);
        }
    }
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("TLG_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"TLG_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    {
        const char *clobber = getenv("TLG_CLOBBER_RED_ZONE");
        long bytes = clobber ? strtol(clobber, NULL, 0) : 0;
        clobber_red_zone = bytes == 1 ? 128 : bytes > 0 && bytes <= 65536 ? (unsigned)bytes : 0;
        if (clobber_red_zone) {
            printf("Test: fault handler zeroes %u bytes below the guest rsp (TLG_CLOBBER_RED_ZONE)\n", clobber_red_zone);
            runtime_set_thread_start_hook(clobber_thread_init);
        }
    }
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO | (clobber_red_zone > 128 ? SA_ONSTACK : 0);
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL); /* int3 ISA sites */
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction request = {0}; request.sa_sigaction = dump_request; request.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&request.sa_mask); sigaction(SIGUSR1, &request, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "G3PROBE1", 8) && memcmp(magic, "G3PROBE2", 8) && memcmp(magic,"G3PROBE3",8) && memcmp(magic,"G3PROBE4",8) && memcmp(magic,"G3PROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "G3PROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    boot_step("boot file read, starting runtime");
    runtime_start(strict_imports ? 0 : capabilities);
    boot_step("runtime started");
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"G3PROBE5",8);
    int linked=!memcmp(magic,"G3PROBE3",8) || !memcmp(magic,"G3PROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* G3PROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"G3PROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    isa_table = (isa_sets || red_zone_on) && isa_file ? isa_table_load(isa_file) : NULL;
    if (!isa_table && cpu_missing_sets) { printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing); return 20; }
    /* The stubs follow the image in the same low mapping (rel32 jmps reach them): the emulation
     * stubs, then the red-zone stub code at the offset scripts/red_zone.py encoded it for. */
    size_t stub_area = isa_table ? round_page(isa_stub_area_size(isa_table)) : 0;
    size_t red_zone_area = 0;
    if (red_zone_on) {
        if (!isa_table || !isa_table->rz) printf("Red zone: protection unavailable (no red-zone section in the rewrite table)\n");
        else if (isa_table->rz_code_offset != round_page(size) + stub_area) printf("Red zone: protection unavailable (stub offset does not match this page size)\n");
        else red_zone_area = round_page(isa_red_zone_code_size(isa_table));
        if (!red_zone_area) red_zone_on = 0;
    }
    const char *live_option=getenv("ISS_NATIVE_LIVE_RESIZE");
    /* One data page after the code: live resize cells at its start (when enabled) and the fixed
     * minimap cells at +0x800 (2026-11-12, always). */
    size_t live_data_size=page_size;
    image = allocate(round_page(size) + stub_area + red_zone_area + live_data_size);
    if(iss_native_live_option(live_option))native_live_cells=image+round_page(size)+stub_area+red_zone_area;
    native_minimap_cells=(uint32_t*)(image+round_page(size)+stub_area+red_zone_area+0x800);
    unsigned char *stubs = image + round_page(size);
#ifndef _WIN32
    guest_code_end = (uintptr_t)image + round_page(size) + stub_area + red_zone_area;
#endif
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    if (isa_table && isa_table_matches(isa_table, image, size)) {
        if (cpu_missing_sets) {
            printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
            return 20;
        }
        printf("Red zone: protection unavailable (the rewrite table is for another image)\n");
        isa_table = NULL;
        red_zone_on = 0;
    }
    if (!cpu_only) {
        char title[128]="inFAMOUS Second Son", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        TlgGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        boot_step("initializing GPU");
        if (tlggpu_init(&gpu)) fail("GPU initialization failed");
        boot_step("GPU ready");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,tlggpu_symbol_count());
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    const char *import_trace = getenv("TLG_IMPORT_TRACE");
    if (import_trace && *import_trace) {
        trace_limit = atoi(import_trace) > 0 ? (uint32_t)atoi(import_trace) : 50;
        trace_stubs = allocate(round_page((import_count + 1) * TRACE_STUB_SIZE));
        trace_made = calloc(import_count + 1, sizeof(*trace_made));
        trace_counts = calloc(import_count + 1, sizeof(*trace_counts));
        if (!trace_made || !trace_counts) fail("allocation failed");
    }
    {   /* Game code fingerprint (FNV-1a of the executable segments, untouched: before relocations,
         * mods and CPU rewrites). Lets EU 1.07 use the US 1.07 features (iss_feature_title). */
        uint64_t h = 1469598103934665603ull;
        for (uint64_t s = 0; s < ns; ++s)
            if (segments[s].flags & 1)
                for (uint64_t k = 0; k < segments[s].size; ++k) { h ^= image[segments[s].address + k]; h *= 1099511628211ull; }
        iss_us_code = ISS_US107_CODE_FNV && h == ISS_US107_CODE_FNV;
        printf("Game code fingerprint: %016llx%s\n", (unsigned long long)h, iss_us_code ? " (US 1.07 executable)" : "");
        if (iss_us_code) {
            /* The first log line shows param.sfo's APP_VER, which EU dumps keep at 01.00 after the
             * 1.07 update (2026-11-20: a player read "01.00" while the launcher said 1.07). */
            char path[4096], app_ver[32] = "";
            snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
            sfo_value(path, "APP_VER", app_ver, sizeof(app_ver), NULL);
            if (strcmp(app_ver, "01.07"))
                printf("Game version: the game code is 1.07 (all 1.07 features apply); the game folder's "
                       "param.sfo says APP_VER %s, which EU dumps keep after the 1.07 update\n",
                       app_ver[0] ? app_ver : "?");
        }
    }
    gameplay_shard_provenance("pre-relocations",size);
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) {
                value = resolved + relocs[i].addend;
                if (trace_stubs && relocs[i].kind == 1 && !relocs[i].addend) value = trace_stub(relocs[i].value, resolved);
            } else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    gameplay_shard_provenance("post-relocations",size);
    if (check_imports) {
        /* Lists every import the game would stop at, without running it (needs the GPU
         * library: without --cpu-only its symbols are registered above). */
        unsigned char *checked=calloc(import_count ? import_count : 1,1);
        if (!checked) fail("allocation failed");
        uint64_t missing=0;
        for (uint64_t i=0;i<nr;++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || checked[index]) continue;
            checked[index]=1;
            if (runtime_resolve(names[index],relocs[i].kind==2) || (native_libc && bindings[index])) continue;
            printf("MISSING: %s (%s)\n",names[index],runtime_import_name(names[index]));
            ++missing;
        }
        printf("Imports: %" PRIu64 " missing\n",missing);
        fflush(NULL);
        _exit(missing ? 1 : 0); /* no destructors: GPU threads are running */
    }
    /* ISS_VANILLA=1 (diagnosis, 2026-11-20: the black world after the Space Needle): none of the
     * port's game-code features or patch files are applied, only what the game needs to run. */
    const char *vanilla_env = getenv("ISS_VANILLA");
    const int vanilla = vanilla_env && vanilla_env[0] == '1';
    if (vanilla) puts("VANILLA: game-code features and patch files off (ISS_VANILLA=1)");
    if (patch_file && !vanilla) apply_patches(patch_file, segments, ns, relocs, nr);
    gameplay_shard_provenance("post-patches",size);
    const int karma_before_runtime_rewrites=iss_karma_signatures(image,size);
    const int features = gpu_enabled && !vanilla;
    if(features)install_live_blur(app0,segments,ns,size);
    if(features)install_live_gameplay(app0,segments,ns,size);
    if (features) install_orb_multiplier(app0, segments, ns, size);
    if (features) install_cheats(app0, segments, ns, size);
    if (features) install_actor_watch(app0, segments, ns, size);
    if (features) install_stat_multipliers(app0, segments, ns, size);
    if (features) install_view_tuning(segments, ns, size);
    if (features) install_iss_temporal(app0, segments, ns, size);
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    if (isa_table) {
        isa_table->protect_red_zone = red_zone_on;
        IsaReport r = isa_rewrite_apply(isa_table, image, stubs, isa_sets);
        if (r.unsupported_needed) {
            printf("STOP: this CPU lacks %s and %u sites use encodings the rewrite cannot emulate\n", missing, r.unsupported_needed);
            fflush(NULL);
            _exit(20); /* no destructors: GPU threads are running */
        }
        if (forced) printf("ISA: forced rewrite of %u sites (TLG_ISA_REWRITE=%s; %u jmp, %u relocated, %u int3), %u skipped\n",
                           r.rewritten, policy, r.jmp, r.relocated, r.int3, r.skipped);
        else if (isa_sets) printf("ISA: CPU lacks %s: %u sites rewritten (%u jmp, %u relocated, %u int3), %u skipped\n",
                                  missing, r.rewritten, r.jmp, r.relocated, r.int3, r.skipped);
        if (red_zone_on) {
            const uint32_t *st = isa_table->rz_stats;   /* scripts/red_zone.py STATS_FIELDS */
            IsaRedZoneReport z = isa_red_zone_apply(isa_table, image, stubs + stub_area);
            printf("Red zone: %u instructions protected in %u patches (%u short-jump relays), %u patches skipped; "
                   "%u red-zone functions of %u (%u conservative); not protected: %u use rsp, %u control flow, "
                   "%u unrelocatable\n",
                   z.protected_instructions, z.groups, z.short_relays, z.skipped, st[1], st[0], st[2], st[7], st[8],
                   st[10]);
            if (r.int3) printf("Red zone: %u int3 ISA sites trap through the exception handler (not protected)\n", r.int3);
        }
        runtime_set_report_hook(isa_report_hook);
        protect(stubs, stub_area + red_zone_area, 5);
    }
    if (gpu_enabled) install_iss_native_resolution(app0, segments, ns, size);
    if (features) install_iss_native_live_trace(app0, segments, ns, size);
    if (features) install_iss_hud_corners(app0, segments, ns, size);
    if (features) install_iss_hud_trace(app0, segments, ns, size);
    if (features) install_iss_camera_speed(app0, segments, ns, size);
    if (features) install_iss_pitch_safeguard(app0, segments, ns, size);
    install_iss_bench_camera(app0, segments, ns, size);
    {   /* TLG_BENCH_DENSITY (iss_bench_density.h): the 80-character cap becomes 192 */
        const char *density = getenv("TLG_BENCH_DENSITY");
        if (density && atof(density) > 0)
            printf("Benchmark density: %d of 2 spawn limits lifted (character cap 80 -> 192, half spawn budget)\n",
                   iss_bench_density_patch(image, size));
        /* TLG_BENCH_TRAFFIC: room for K times the traffic at the manager's activation */
        const char *traffic = getenv("TLG_BENCH_TRAFFIC");
        const double traffic_m = traffic ? atof(traffic) : 0.0;
        if (traffic_m > 0 && iss_bench_traffic_signature(image, size)) {
            const uint32_t k = (uint32_t)(traffic_m + 0.999);
            unsigned char *stub = allocate(page_size);
            const unsigned length = iss_bench_traffic_stub(stub, k < 1 ? 1 : k,
                                                           (uintptr_t)(image + ISS_DENSITY_TRAFFIC_SITE + ISS_DENSITY_TRAFFIC_STOLEN));
            if (length > page_size) fail("benchmark traffic stub overflow");
            protect(stub, page_size, 5);
            iss_bench_traffic_jump(image + ISS_DENSITY_TRAFFIC_SITE, (uintptr_t)stub);
            printf("Benchmark traffic: vehicle room x%u at the traffic manager's activation\n", k);
        } else if (traffic_m > 0) {
            puts("Benchmark traffic: activation patch skipped (code differs); traffic scaling may crash");
        }
    }
    if (features) install_iss_mouse_aim(app0, segments, ns, size);
    if (features) install_iss_trophies(app0, segments, ns, size);
    gameplay_shard_provenance("post-runtime-isa-redzone",size);
    if (features) install_iss_gameplay(app0, segments, ns, size, karma_before_runtime_rewrites);
    /* Not a feature: the game cannot light the city without it, so it stays on with ISS_VANILLA. */
    if (gpu_enabled) install_iss_install_gate(app0, size);
    if (gpu_enabled) install_iss_exposure_page_align(app0, size); /* after the native exposure sizes */
    if (!vanilla) install_controller_event_trace(size);
    protect(traps, round_page((import_count + 1) * 32), 5);
    if (trace_stubs) protect(trace_stubs, round_page((import_count + 1) * TRACE_STUB_SIZE), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    boot_step("image mapped and relocated");
    if (gpu_enabled) tlg_view_start(); /* its thread reads the image: only now that it is mapped again */
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    {   /* TLG_FREEZE_REPORT_SECONDS (default 10, 0 = off): no new frame for that long writes
         * every thread's wait, RIP and frames to the log (runtime_freeze.c). Needs the GPU. */
        const char *freeze = getenv("TLG_FREEZE_REPORT_SECONDS");
        unsigned seconds = freeze && *freeze ? (unsigned)strtoul(freeze, NULL, 10) : 10;
        runtime_freeze_start((uintptr_t)image, round_page(size) + stub_area + red_zone_area, gpu_enabled ? seconds : 0);
    }
    tlggpu_set_guest_image((uintptr_t)image, round_page(size));
    iss_energy_watch_start(image);
    iss_tod_watch_start(image);
    iss_camera_scan_start(image, round_page(size));
    { extern unsigned char *runtime_bench_image; runtime_bench_image = image; }
    boot_step("entering the game");
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
#ifdef _WIN32
    /* The guest main thread starts with the PS4's (FreeBSD's) x87 control word: 64-bit
     * precision (0x037F, as on Linux). Windows' default is 53-bit (0x027F). Threads the game
     * creates copy the creator's x87 and SSE control words (runtime_thread.c host_start). */
    { const uint16_t cw = 0x037F; __asm__ volatile("fldcw %0" : : "m"(cw)); }
#endif
    entered_game=1;
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    clobber_thread_init();
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
