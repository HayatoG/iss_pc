/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Unlimited Smoke Dash, part 2 (inFAMOUS Second Son 1.07, Windows): hold the dash button to keep travelling as Smoke.
 * Part 1 (unlimited air dashes) is iss_smoke_dash.h / runtime_smoke_dash.c; both follow the one F1 setting
 * "Unlimited Smoke Dash" (runtime_smoke_dash_status()==2, read every update). Off, or not 1.07: the original game.
 *
 * What it does: when the player still holds the dash button at the moment an ordinary Smoke Dash would complete its
 * path, the same native Smoke task is kept in its travel phase (5) by running the game's own path planner again
 * (a runtime clone, iss_smoke_native_plan.h) and re-arming only the verified path-completion byte task+0x194. The
 * game keeps its speed, steering, collision planner, start animation, effects, sound, energy and missiles.
 * Smoke effect cycle: an original dash ends phase 5 one authored Smoke cycle after its start signal (925-943 clock
 * units of 1440/s in every observed dash). While held, the phase setter's own start signal is sent again once per
 * cycle, at the boundary (never per frame, never while the running cycle still plays). On release the running cycle
 * completes and the dash ends through the native phase 6 at its boundary, so Delsin reforms cleanly.
 * No duration limit: every clock comparison is a wrapping 32-bit difference against one cycle (930 units).
 * The extension ends on release, on the game's own collision/context exit, when the planner finds no safe forward
 * path, or at once when the gameplay context is lost (focus, F1 capture, stale input, non-gameplay camera, pause,
 * power switch, load/death/checkpoint, setting switched off). Host ownership is bound to the load generation, the
 * skill controller, the hero, the task and its birth stamp; no guest call is made after that identity is lost.
 *
 * Data addresses (same build, shared with existing modules): 0x1d0cfd8 hero (iss_bench_actions.h), 0x1d0cfe0 skill
 * controller and 0xefacf8 attributes (iss_smoke_dash.h), 0x1d1f7fc pause counter (pause_arrow_input.h), 0xe16294 /
 * 0xe16298 game clock and frame delta (operands of the pinned mover). Task/controller fields and the vtables
 * 0xcdc198 (Smoke task) and 0xcca678 (Smoke travel child) were verified by read-only runtime observation on the
 * pinned build; the vtables are re-checked on every update, every read is checked, and a failed check never writes. */
#include "iss_smoke_dash_api.h"
#include <stdint.h>
#ifdef _WIN32
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "iss_smoke_native_plan.h"
typedef void (__attribute__((sysv_abi)) *BpPlan)(void*);
typedef void (__attribute__((sysv_abi)) *BpPhase)(void*,int);
typedef void (__attribute__((sysv_abi)) *BpSignal)(void*,uint64_t);
enum { BC_CYCLE=930u };   /* authored Smoke cycle: phase-5 start signal to native phase 6, clock units (1440/s) */
#define BC_SMOKE_START 0x75F0D93008EAC943ull /* the phase setter's phase 2-5 entry signal */
static unsigned char *bc_image;
static BpPlan bc_plan;
static volatile LONG bc_ready,bc_generation,bc_input_ok;
static volatile LONG64 bc_input,bc_input_clock;
static uint64_t bc_owner,bc_hs,bc_hero;
static uint64_t bc_skip_task;
static uint32_t bc_skip_birth;
static uint32_t bc_birth,bc_start_clock;
static uint32_t bc_cycle;                  /* clock of the running Smoke cycle's start signal */
static int bc_runout;                      /* released: no new cycle, end at the running cycle's boundary */
static unsigned bc_sends;
static LONG bc_owner_generation;
static unsigned bc_events;
static int bc_read(uint64_t p,void *v,size_t n){SIZE_T got=0;return p&&ReadProcessMemory(GetCurrentProcess(),(void*)(uintptr_t)p,v,n,&got)&&got==n;}
static int bc_guest(uint64_t p){return p>=0x1000000000ull&&p<0x10000000000ull;}
/* Bounded log: the first 48 events, then every 100th. */
static void bc_note(const char *s,uint32_t clock){
    const unsigned n=++bc_events;
    if(n>48&&n%100)return;
    if(bc_start_clock)printf("Unlimited Smoke Dash: held traversal %s (%.2f s, %u cycles)\n",s,(double)(uint32_t)(clock-bc_start_clock)/1440.0,bc_sends);
    else printf("Unlimited Smoke Dash: held traversal %s\n",s);
    fflush(stdout);
}
static void bc_drop(void){bc_owner=bc_hs=bc_hero=0;bc_birth=bc_start_clock=bc_cycle=0;bc_runout=0;bc_sends=0;}
static void bc_end(const char *s,uint32_t clock){bc_note(s,clock);bc_drop();}
typedef struct {uint64_t hs,hero,task,vt,child,child_vt,actor,collision_owner;uint32_t state,subtype,family,pause,phase,birth,clock,finish;int32_t collision;float position[3],end[3],direction[3],dt,energy,maximum;int32_t missiles;} BcSnapshot;
static int bc_snapshot(BcSnapshot *s){
    memset(s,0,sizeof(*s));uint64_t b=(uintptr_t)bc_image;
    if(!bc_read(b+0x1d0cfe0,&s->hs,8)||!bc_read(b+0x1d0cfd8,&s->hero,8)||!bc_guest(s->hs)||!bc_guest(s->hero)||
       !bc_read(b+0xefacf8+0xe4,&s->family,4)||!bc_read(b+0x1d1f7fc,&s->pause,4)||!bc_read(b+0xe16294,&s->clock,4)||!bc_read(b+0xe16298,&s->dt,4)||
       !bc_read(s->hs+0x17b8,&s->state,4)||!bc_read(s->hs+0x1914,&s->subtype,4)||!bc_read(s->hs+0x48,&s->task,8)||
       !bc_read(s->hs+0x1a1e8,&s->energy,4)||!bc_read(s->hs+0x1a1f0,&s->maximum,4)||!bc_read(b+0xefacf8+0xdc,&s->missiles,4))return 0;
    if(s->family!=1||s->state!=9||s->subtype!=0x146||!bc_guest(s->task)||!bc_read(s->task,&s->vt,8)||s->vt!=b+0xcdc198)return 0;
    if(!isfinite(s->energy)||!isfinite(s->maximum)||s->maximum<=0||s->energy<0||s->energy>s->maximum+0.01f||s->missiles<0||s->missiles>1000)return 0;
    uint8_t finish=0;
    if(!bc_read(s->task+0xe8,&s->phase,4)||!bc_read(s->task+0xd0,&s->birth,4)||!bc_read(s->task+0x194,&finish,1)||
       !bc_read(s->task+0x38,&s->actor,8)||!bc_read(s->task+0xd8,&s->child,8)||!bc_read(s->task+0x120,&s->collision,4)||!bc_read(s->task+0x128,&s->collision_owner,8)||
       !bc_read(s->hero+0x120,s->position,12)||!bc_read(s->task+0x170,s->end,12)||!bc_read(s->task+0x180,s->direction,12))return 0;
    s->finish=finish;
    if(s->actor!=s->hero)return 0; /* this implementation uses the verified hero position for the same actor */
    if(s->child&&(!bc_guest(s->child)||!bc_read(s->child,&s->child_vt,8)))return 0;
    return 1;
}
/* Same path/time criterion as the native mover (0x226E20-0x22715F); this is eligibility, never the engine's exit
 * replacement. */
static int bc_due(const BcSnapshot *s){
    uint32_t entered=0;if(!bc_read(s->task+0xf0,&entered,4))return 0;
    float remaining=0;for(unsigned i=0;i<3;i++){if(!isfinite(s->end[i])||!isfinite(s->position[i])||!isfinite(s->direction[i]))return 0;remaining+=(s->end[i]-s->position[i])*s->direction[i];}
    float seconds=0.25f-(float)(uint32_t)(s->clock-entered)/1440.0f;
    float horizon=fmaxf(fabsf(remaining)*(1.0f/1500.0f),seconds);
    return isfinite(s->dt)&&s->dt>0&&s->dt<0.1f&&horizon<=s->dt;
}
static int bc_owned(const BcSnapshot *s){return bc_owner&&s->task==bc_owner&&s->hs==bc_hs&&s->hero==bc_hero&&s->birth==bc_birth&&bc_owner_generation==bc_generation;}
/* Native end: the game's own phase setter (0x227640-0x22789F) with phase 6. */
static void bc_cancel(const BcSnapshot *s,const char *why){
    if(!s->pause&&s->phase==5&&bc_owned(s))((BpPhase)(bc_image+0x227640))((void*)(uintptr_t)s->task,6);
    bc_end(why,s->clock);
}
static uint64_t bc_receiver(const BcSnapshot *s){uint64_t r=0;return bc_read(s->task+0xe0,&r,8)&&bc_guest(r)?r:0;}
extern int runtime_mouse_aim_camera_live(void);
void runtime_smoke_traversal_tick(void){
    if(!bc_ready)return;
    const int camera_live=runtime_mouse_aim_camera_live();
    if(bc_owner&&bc_owner_generation!=bc_generation){bc_skip_task=bc_owner;bc_skip_birth=bc_birth;bc_drop();bc_note("ended: load or restart",0);return;}
    BcSnapshot s;if(!bc_snapshot(&s)){if(bc_owner){bc_drop();bc_note("ended: power or state changed",0);}return;}
    if(s.task==bc_skip_task&&s.birth==bc_skip_birth)return;
    bc_skip_task=0;
    if(bc_owner&&!bc_owned(&s)){bc_end("ended: task changed",s.clock);return;}
    if(s.pause)return; /* stop extending; existing native cleanup resumes with the world */
    LARGE_INTEGER q,f;QueryPerformanceCounter(&q);QueryPerformanceFrequency(&f);
    int fresh=q.QuadPart-InterlockedCompareExchange64(&bc_input_clock,0,0)<f.QuadPart/4;
    int held=((uint32_t)InterlockedCompareExchange64(&bc_input,0,0)&0x2000u)!=0;
    /* the setting is on, focus, no overlay capture, fresh input, gameplay camera */
    int live=runtime_smoke_dash_status()==2&&bc_input_ok&&fresh&&camera_live;
    int wants=live&&held;
    if(bc_owner){
        /* Losing the gameplay context (or switching the setting off) ends at once through native phase 6. */
        if(!live){bc_cancel(&s,"ended: gameplay context lost or setting off");return;}
        /* A release starts the run-out: no new cycle; the running cycle completes. */
        if(!held&&!bc_runout)bc_runout=1;
        if(bc_runout&&(uint32_t)(s.clock-bc_cycle)>=BC_CYCLE){bc_cancel(&s,"ended: released (cycle-aligned native end)");return;}
    }else if(!wants)return;
    if(s.phase!=5||!s.child||s.child_vt!=(uintptr_t)bc_image+0xcca678)return;
    /* Respect the native collision/context exit rather than clearing its result. */
    if(s.collision!=-1&&s.collision_owner){if(bc_owner)bc_end("ended: native collision exit",s.clock);return;}
    if(!bc_owner&&(!s.finish||!bc_due(&s)))return; /* native ordinary dash has reached its own completion */
    if(!bc_owner){
        uint32_t entry=0;if(!bc_read(s.task+0xec,&entry,4))return; /* phase-5 entry = the native start signal */
        bc_owner=s.task;bc_hs=s.hs;bc_hero=s.hero;bc_birth=s.birth;bc_start_clock=s.clock;bc_owner_generation=bc_generation;
        bc_cycle=entry;bc_runout=0;bc_sends=0;bc_note("began",s.clock);
    }
    bc_plan((void*)(uintptr_t)s.task);
    BcSnapshot after;
    if(!bc_snapshot(&after)||!bc_owned(&after)||after.phase!=5){bc_end("ended: native takeover",s.clock);return;}
    if(after.collision!=-1&&after.collision_owner){bc_end("ended: native collision exit",after.clock);return;}
    float remaining=0;for(unsigned i=0;i<3;i++)remaining+=(after.end[i]-after.position[i])*after.direction[i];
    if(!isfinite(remaining)||remaining<=1500.0f*after.dt){bc_cancel(&after,"ended: no safe forward path");return;}
    /* Only the verified path-completion byte is re-armed AFTER a successful native replan.
     * No phase freeze, clock rewrite, generic state forcing or refill. */
    if(after.finish){uint8_t zero=0;memcpy((void*)(uintptr_t)(after.task+0x194),&zero,1);}
    /* Smoke cycle boundary while held: one native start signal per authored cycle, the phase setter's own call
     * (signal send 0x0AA910-0x0AA986 on *(task+0xE0) with the start hash). */
    if(!bc_runout&&(uint32_t)(after.clock-bc_cycle)>=BC_CYCLE){
        const uint64_t rcv=bc_receiver(&after);
        if(!rcv){bc_cancel(&after,"ended: signal receiver missing");return;}
        ((BpSignal)(bc_image+0xaa910))((void*)(uintptr_t)rcv,BC_SMOKE_START);
        ++bc_sends;bc_cycle=after.clock;
        BcSnapshot post;if(!bc_snapshot(&post)||!bc_owned(&post)||post.phase!=5)bc_end("ended: native takeover after cycle start",after.clock);
    }
}
void runtime_smoke_traversal_attach(unsigned char *image,uint64_t size){
    if(ZydisGetVersion()!=ZYDIS_VERSION){puts("Unlimited Smoke Dash: held traversal unavailable (decoder ABI mismatch)");return;}
    if(size<0x1d1f800||bp_fnv(image+0x227640,608)!=BP_SETTER_FNV||bp_fnv(image+0x226e20,832)!=BP_MOVER_FNV||
       bp_fnv(image+0xaa910,119)!=BP_SIGNAL_FNV){puts("Unlimited Smoke Dash: held traversal unavailable (code differs from the verified 1.07 executable)");return;}
    bc_plan=(BpPlan)bp_plan_clone(image);if(!bc_plan){puts("Unlimited Smoke Dash: held traversal unavailable (planner clone rejected)");return;}
    bc_image=image;bc_ready=1;
    puts("Unlimited Smoke Dash: held traversal available (follows the Unlimited Smoke Dash setting)");
    fflush(stdout);
}
void runtime_smoke_traversal_pad(uint32_t buttons,int allowed){
    if(!bc_ready)return;LARGE_INTEGER q;QueryPerformanceCounter(&q);
    InterlockedExchange64(&bc_input,(LONG64)buttons);InterlockedExchange64(&bc_input_clock,q.QuadPart);InterlockedExchange(&bc_input_ok,allowed);
}
void runtime_smoke_traversal_invalidate(void){InterlockedIncrement(&bc_generation);}
#else
/* Second Son gameplay hooks are Windows-only; elsewhere the original Smoke Dash is kept. */
void runtime_smoke_traversal_attach(unsigned char *image,uint64_t size){(void)image;(void)size;}
void runtime_smoke_traversal_pad(uint32_t buttons,int allowed){(void)buttons;(void)allowed;}
void runtime_smoke_traversal_tick(void){}
void runtime_smoke_traversal_invalidate(void){}
#endif
