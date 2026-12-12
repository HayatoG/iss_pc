/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unlimited Smoke Dash, held traversal: identity of the native code it uses and the runtime-local planner clone.
 *
 * Build: inFAMOUS Second Son US 1.07 (CUSA00223, eboot ELF b3afd173..., the build iss_smoke_dash.h pins).
 * Verification: FNV-1a 64 over the player's own mapped bytes at attach; any mismatch leaves the feature unavailable
 * (the game keeps its original Smoke Dash). Ranges are image offsets, inclusive:
 *   0x226940-0x226E1F (1248 bytes)  Smoke dash path planner (task method; called each update while phase 5)
 *   0x226E20-0x22715F  (832 bytes)  Smoke dash mover (path/time completion test that sets task+0x194)
 *   0x227640-0x22789F  (608 bytes)  Smoke dash phase setter (phase 6 = the native end, sends the phase signals)
 *   0x0AA910-0x0AA986  (119 bytes)  native signal send used by the phase setter for the Smoke start signal
 * No original instruction bytes are stored or distributed: only these digests. The clone below copies the player's
 * verified planner at runtime, relocates it with Zydis and changes exactly two 6-byte conditional jumps
 * (0x22696D-0x226972 and 0x22699B-0x2269A0, both checked to be `0F 87 rel32` first) to NOPs: they are the planner's
 * entry-only phase/initial-window tests. Every other branch of the routine is kept; RIP-relative references and
 * external calls keep their original targets; any displacement overflow rejects the clone. */
#ifndef ISS_SMOKE_NATIVE_PLAN_H
#define ISS_SMOKE_NATIVE_PLAN_H
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <Zydis/Zydis.h>
#define BP_PLANNER_FNV 0x3fec05553281f765ull /* 0x226940-0x226E1F */
#define BP_MOVER_FNV 0x3fafdc45787cfba4ull   /* 0x226E20-0x22715F */
#define BP_SETTER_FNV 0xd5ce57b1679ed138ull  /* 0x227640-0x22789F */
#define BP_SIGNAL_FNV 0x69326e4109c6bafdull  /* 0x0AA910-0x0AA986 */
static uint64_t bp_fnv(const unsigned char *p,size_t n){uint64_t h=14695981039346656037ull;for(size_t i=0;i<n;i++)h=(h^p[i])*1099511628211ull;return h;}
static int bp_relative(unsigned char *dst,unsigned bits,int64_t value){
    if(bits==8){if(value<INT8_MIN||value>INT8_MAX)return 0;int8_t v=(int8_t)value;memcpy(dst,&v,1);return 1;}
    if(bits==32){if(value<INT32_MIN||value>INT32_MAX)return 0;int32_t v=(int32_t)value;memcpy(dst,&v,4);return 1;}
    return 0;
}
static int bp_relocate(unsigned char *dst,const unsigned char *src,size_t size,uint64_t old,uint64_t next){
    ZydisDecoder decoder;if(!ZYAN_SUCCESS(ZydisDecoderInit(&decoder,ZYDIS_MACHINE_MODE_LONG_64,ZYDIS_STACK_WIDTH_64)))return 0;
    memcpy(dst,src,size);
    for(size_t at=0;at<size;){
        ZydisDecodedInstruction ins;ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        if(!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder,src+at,size-at,&ins,operands))||!ins.length||at+ins.length>size)return 0;
        for(unsigned i=0;i<ins.operand_count;i++)if(operands[i].type==ZYDIS_OPERAND_TYPE_MEMORY&&operands[i].mem.base==ZYDIS_REGISTER_RIP){
            uint64_t target=old+at+ins.length+ins.raw.disp.value;
            if(target>=old&&target-old<size)target=next+(target-old);
            if(!bp_relative(dst+at+ins.raw.disp.offset,ins.raw.disp.size,(int64_t)target-(int64_t)(next+at+ins.length)))return 0;
        }
        for(unsigned i=0;i<2;i++)if(ins.raw.imm[i].is_relative){
            uint64_t target=old+at+ins.length+ins.raw.imm[i].value.s;
            if(target>=old&&target-old<size)target=next+(target-old);
            if(!bp_relative(dst+at+ins.raw.imm[i].offset,ins.raw.imm[i].size,(int64_t)target-(int64_t)(next+at+ins.length)))return 0;
        }
        at+=ins.length;
    }return 1;
}
#include <windows.h>
static unsigned char *bp_near(uint64_t source,size_t length){
    SYSTEM_INFO info;GetSystemInfo(&info);uint64_t step=info.dwAllocationGranularity;
    uint64_t begin=(source+0x1000000+step-1)&~(step-1),end=source+0x60000000;
    for(uint64_t at=begin;at<end;){
        MEMORY_BASIC_INFORMATION m;if(!VirtualQuery((void*)(uintptr_t)at,&m,sizeof(m)))break;
        uint64_t region=(uintptr_t)m.BaseAddress+m.RegionSize;
        if(m.State==MEM_FREE&&region-at>=length){unsigned char *p=VirtualAlloc((void*)(uintptr_t)at,length,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);if(p)return p;}
        if(region<=at)break;at=(region+step-1)&~(step-1);
    }return NULL;
}
static unsigned char *bp_plan_clone(unsigned char *image){
    enum{START=0x226940,SIZE=1248};const unsigned char *src=image+START;
    if(bp_fnv(src,SIZE)!=BP_PLANNER_FNV)return NULL;
    /* Only these entry-only phase/initial-window branches are changed in the runtime clone. */
    const unsigned offsets[]={0x22696d-START,0x22699b-START};
    for(unsigned i=0;i<2;i++)if(src[offsets[i]]!=0x0f||src[offsets[i]+1]!=0x87)return NULL;
    unsigned char *clone=bp_near((uintptr_t)src,SIZE);if(!clone)return NULL;
    if(!bp_relocate(clone,src,SIZE,(uintptr_t)src,(uintptr_t)clone)){VirtualFree(clone,0,MEM_RELEASE);return NULL;}
    for(unsigned i=0;i<2;i++)memset(clone+offsets[i],0x90,6);
    DWORD old;if(!VirtualProtect(clone,SIZE,PAGE_EXECUTE_READ,&old)||!FlushInstructionCache(GetCurrentProcess(),clone,SIZE)){VirtualFree(clone,0,MEM_RELEASE);return NULL;}
    return clone;
}
#endif
