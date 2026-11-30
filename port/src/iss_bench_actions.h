/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Benchmark actions on Delsin (CUSA00223 1.07, 2026-11-30): teleport him and make him walk a route
 * with the game's own navigation and animation, at fixed times of the benchmark route.
 *
 * ISS_BENCH_ACTIONS=<file>, lines (t = seconds of route game time; cm, Z up; yaw in degrees):
 *   teleport t x y z yaw [hold]  place Delsin (and reset his physics, navigation and cloth);
 *                          hold: seconds to keep him there (re-placed every frame) while the
 *                          area's collision loads, else he can fall through the world
 *   snap t                 put him on the ground below
 *   walk t x y z [yaw]     walk/run to the point along the navmesh; a walk waits for the previous
 *                          one to arrive (or to give up) even when its time has passed
 * Other lines (camera path points, "scene", comments) are ignored, so a camera path (.cam) can
 * carry its actions.
 *
 * Found by static analysis (eboot, 2026-11-30):
 *   hero (CHero, type 8) = *(image+0x1d0cfd8) (constructor 0x200930 stores it at 0x2009cf); its
 *   position is the float4 at +0x120; the hero skill controller = *(image+0x1d0cfe0) (0x204c40).
 *   Teleport: 0x5abee0(xo, xmm0 pos, xmm1 quaternion xyzw), what the TeleportToMark flag of the
 *   tandem skills calls (0x526b85), then 0x7d0a0(*(xo+0x3f0)) (secondary simulation reset).
 *   Snap to ground: the actor's vtable+0x220 (CHero: 0x4f3120).
 *   Walk: the hero script method MOVE_TO_POINT (stub 0x23130 -> 0x216a30) is SetState(hs, 0) then
 *   SetState(hs, 0x10, {pos, heading, flags}) with SetState = 0x201840; state 0x10 starts a
 *   CHeroMoveToPointSkill (navmesh path, normal locomotion); hs+0x17b8 is the current state and
 *   goes back to 1 on arrival. 0x216a30 itself is not called: it waits on a script thread.
 * Called from the pad sampling, on the game thread (inside scePadRead), so the game functions run
 * with the game's thread state, at the input step of the frame, not inside the skill update. */
#ifndef ISS_BENCH_ACTIONS_H
#define ISS_BENCH_ACTIONS_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

#define ISS_ACT_HERO 0x1d0cfd8u
#define ISS_ACT_HERO_SKILL 0x1d0cfe0u
#define ISS_ACT_TELEPORT 0x5abee0u
#define ISS_ACT_SET_STATE 0x201840u
#define ISS_ACT_SECONDARY_RESET 0x7d0a0u
#define ISS_ACT_STATE 0x17b8u
#define ISS_ACT_STATE_MOVE_TO 0x10

static const unsigned char iss_act_teleport_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48,
                                                        0x83, 0xec, 0x60, 0x4c, 0x8b, 0x35, 0x0e, 0x1f};
static const unsigned char iss_act_set_state_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                                         0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec};
static const unsigned char iss_act_secondary_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49,
                                                         0x89, 0xfe, 0x41, 0x83, 0x7e, 0x68, 0x00, 0x7e};

typedef void (__attribute__((sysv_abi)) *IssTeleportFn)(void *xo, __m128 pos, __m128 quat);
typedef void (__attribute__((sysv_abi)) *IssSetStateFn)(void *hs, int state, void *params);
typedef void (__attribute__((sysv_abi)) *IssVoidFn)(void *object);
typedef struct __attribute__((aligned(16))) { float pos[4]; float heading; uint32_t flags; uint64_t pad; } IssMoveParams;

enum { ISS_ACT_TELEPORT_CMD, ISS_ACT_SNAP_CMD, ISS_ACT_WALK_CMD };
typedef struct { int kind; float t, x, y, z, yaw, hold; } IssAction;
static IssAction *iss_actions;
static unsigned iss_action_count, iss_action_next;
static int iss_actions_state = -1; /* -1 unloaded, 0 off, 1 ready */
static int iss_action_walking;
static IssAction iss_action_held; /* a teleport kept in place until held_until (ms) */
static uint32_t iss_action_held_until;

static int iss_actions_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256], word[16];
    unsigned cap = 0;
    while (fgets(line, sizeof(line), f)) {
        IssAction a = {0, 0, 0, 0, 0, 0, 0};
        int n = sscanf(line, "%15s %f %f %f %f %f %f", word, &a.t, &a.x, &a.y, &a.z, &a.yaw, &a.hold);
        if (n < 2) continue;
        if (!strcmp(word, "teleport") && n >= 5) a.kind = ISS_ACT_TELEPORT_CMD;
        else if (!strcmp(word, "snap")) a.kind = ISS_ACT_SNAP_CMD;
        else if (!strcmp(word, "walk") && n >= 5) a.kind = ISS_ACT_WALK_CMD;
        else continue;
        if (iss_action_count == cap) {
            cap = cap ? cap * 2 : 32;
            IssAction *grown = realloc(iss_actions, cap * sizeof(*grown));
            if (!grown) break;
            iss_actions = grown;
        }
        iss_actions[iss_action_count++] = a;
    }
    fclose(f);
    return (int)iss_action_count;
}

static int iss_actions_code_ok(const unsigned char *image) {
    return !memcmp(image + ISS_ACT_TELEPORT, iss_act_teleport_code, 16) &&
           !memcmp(image + ISS_ACT_SET_STATE, iss_act_set_state_code, 16) &&
           !memcmp(image + ISS_ACT_SECONDARY_RESET, iss_act_secondary_code, 16);
}

static inline void *iss_act_ptr(unsigned char *image, uint32_t at) {
    uint64_t p;
    memcpy(&p, image + at, 8);
    return p >= 0x10000 ? (void *)(uintptr_t)p : NULL;
}

static void iss_act_run(unsigned char *image, const IssAction *a) {
    unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
    if (!hero) { printf("Benchmark actions: no hero yet\n"); return; }
    const float yaw = a->yaw * 3.14159265f / 180.0f;
    if (a->kind == ISS_ACT_TELEPORT_CMD) {
        const __m128 pos = _mm_setr_ps(a->x, a->y, a->z, 1.0f);
        const __m128 quat = _mm_setr_ps(0.0f, 0.0f, sinf(yaw * 0.5f), cosf(yaw * 0.5f));
        ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(hero, pos, quat);
        void *secondary = *(void **)(hero + 0x3f0);
        if (secondary) ((IssVoidFn)(uintptr_t)(image + ISS_ACT_SECONDARY_RESET))(secondary);
        iss_action_walking = 0;
    } else if (a->kind == ISS_ACT_SNAP_CMD) {
        void **vtable = *(void ***)hero;
        ((IssVoidFn)vtable[0x220 / 8])(hero);
    } else {
        void *hs = iss_act_ptr(image, ISS_ACT_HERO_SKILL);
        if (!hs) { printf("Benchmark actions: no hero skill controller\n"); return; }
        IssMoveParams p = {{a->x, a->y, a->z, 1.0f}, yaw, a->yaw != 0.0f ? 1u : 0u, 0};
        IssSetStateFn set_state = (IssSetStateFn)(uintptr_t)(image + ISS_ACT_SET_STATE);
        set_state(hs, 0, NULL);
        set_state(hs, ISS_ACT_STATE_MOVE_TO, &p);
        iss_action_walking = 1;
    }
    const float *at = (const float *)(hero + 0x120);
    printf("Benchmark actions: %s at %.1f s -> Delsin at %.0f %.0f %.0f\n",
           a->kind == ISS_ACT_TELEPORT_CMD ? "teleport" : a->kind == ISS_ACT_SNAP_CMD ? "snap" : "walk",
           a->t, at[0], at[1], at[2]);
    fflush(stdout);
}

/* Every pad sample while the route plays (ms = route game time). */
static void iss_bench_actions_tick(unsigned char *image, uint32_t ms) {
    if (iss_actions_state < 0) {
        const char *path = getenv("ISS_BENCH_ACTIONS");
        iss_actions_state = 0;
        if (path && *path && image) {
            if (!iss_actions_code_ok(image)) printf("Benchmark actions: disabled (code differs)\n");
            else if (iss_actions_load(path)) iss_actions_state = 1;
            printf("Benchmark actions: %u from %s\n", iss_action_count, path);
            fflush(stdout);
        }
    }
    if (iss_actions_state != 1) return;
    if (ms < iss_action_held_until) {
        /* hold: re-place him every sample, quietly, until the time is up */
        unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (hero) {
            const float yaw = iss_action_held.yaw * 3.14159265f / 180.0f;
            ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(hero, _mm_setr_ps(iss_action_held.x, iss_action_held.y, iss_action_held.z, 1.0f),
                                                                   _mm_setr_ps(0.0f, 0.0f, sinf(yaw * 0.5f), cosf(yaw * 0.5f)));
        }
        return;
    }
    if (iss_action_next >= iss_action_count) return;
    const IssAction *a = &iss_actions[iss_action_next];
    if (ms < (uint32_t)(a->t * 1000.0f)) return;
    if (a->kind == ISS_ACT_WALK_CMD && iss_action_walking) {
        /* the previous walk still going: wait for the hero skill to leave the move-to state */
        unsigned char *hs = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO_SKILL);
        if (hs && *(int *)(hs + ISS_ACT_STATE) == ISS_ACT_STATE_MOVE_TO) return;
    }
    iss_act_run(image, a);
    if (a->kind == ISS_ACT_TELEPORT_CMD && a->hold > 0.0f) {
        iss_action_held = *a;
        iss_action_held_until = ms + (uint32_t)(a->hold * 1000.0f);
    }
    ++iss_action_next;
}
#endif
