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
#include "iss_bench_navmesh.h"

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

/* Enemies (2026-11-30): the game creates an object from its data template with
 * SpawnLoFromData(data, instance, parent) = 0x2768d0 (free-standing with instance = parent = 0, as
 * CREATE_TRAIN and the time of day do). A D.U.P. soldier is a clone of a live hostile character:
 * the world's STEP list (world 0x7f111e0 + 0x18058 + 7 * 0x10, next at +0x88) holds CStep objects
 * (vtable image+0xd6f2c0), template at +0x28 with class 0x207 at data+0x10, faction at +0x1714,
 * hostility bits at +0x1720 (bit 0: hostile to the hero). The clone is placed with the teleport and
 * snapped to the ground, then EscalateToHostile(step, 0 = the hero's faction) = 0x4f8830. */
#define ISS_ACT_SPAWN_FROM_DATA 0x2768d0u
#define ISS_ACT_ESCALATE 0x4f8830u
#define ISS_ACT_STEP_VTABLE 0xd6f2c0u
#define ISS_ACT_STEP_LIST (0x7f111e0u + 0x18058u + 7u * 0x10u)
static const unsigned char iss_act_spawn_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                     0x53, 0x48, 0x81, 0xec, 0x88, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x2d, 0x15};
static const unsigned char iss_act_escalate_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x41, 0x89,
                                                        0xf6, 0x48, 0x89, 0xfb, 0x44, 0x89, 0xf7, 0xe8, 0xb8, 0xd5, 0xb3, 0xff};
/* SpawnLoFromData (0x2768d0) crashed with no instance (it asks to register the object in one);
 * the spawn is built by hand as it does, with that flag off: placement record (0x48 bytes,
 * constructor 0x3e1e30: +0 pointer to a slot holding the template, +0xc short = data+0x50,
 * +0x14 position, +0x20 quaternion xyzw, +0x30 scale = data+0x60), context (0x30 bytes: +0
 * placement, +8 register-in-instance = 0, +0x10 package = data[0]), CreateLo(data, 0, 0, ctx, 1)
 * = 0x2762b0 (creates, inits, links into the world), the template's script (data+0x40) through
 * 0x275fc0, then the object's vtable+0x50. */
#define ISS_ACT_CREATE_LO 0x2762b0u
#define ISS_ACT_PLACEMENT_CTOR 0x3e1e30u
#define ISS_ACT_RUN_SCRIPT 0x275fc0u
static const unsigned char iss_act_create_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                      0x53, 0x50, 0x48, 0x89, 0xcb, 0x49, 0x89, 0xf7, 0x44, 0x89, 0x45, 0xd4};
static const unsigned char iss_act_placement_code[16] = {0x48, 0xc7, 0x07, 0x00, 0x00, 0x00, 0x00, 0xc7,
                                                         0x47, 0x08, 0xff, 0xff, 0xff, 0xff, 0x48, 0xb8};
static const unsigned char iss_act_script_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                      0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x0d, 0x28, 0x7e, 0xb2, 0x00};
typedef void *(__attribute__((sysv_abi)) *IssCreateLoFn)(void *data, void *instance, void *parent, void *ctx, int add);
typedef void (__attribute__((sysv_abi)) *IssScriptFn)(void *lo, void *instance, void *script);
typedef void *(__attribute__((sysv_abi)) *IssSpawnFn)(void *data, void *instance, void *parent);
typedef void (__attribute__((sysv_abi)) *IssEscalateFn)(void *step, int faction);
#define ISS_ACT_ADD_TO_WORLD 0x276750u
static const unsigned char iss_act_add_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89,
                                                   0xfb, 0x80, 0xbb, 0xe4, 0x00, 0x00, 0x00, 0x00};
#define ISS_ACT_SEARCH_TARGET 0x4f61e0u
static const unsigned char iss_act_search_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48,
                                                      0x89, 0xfb, 0x49, 0x89, 0xf6, 0x48, 0x8b, 0x83};
typedef void (__attribute__((sysv_abi)) *IssSearchFn)(void *step, void *target, __m128 position);

typedef void (__attribute__((sysv_abi)) *IssTeleportFn)(void *xo, __m128 pos, __m128 quat);
typedef void (__attribute__((sysv_abi)) *IssSetStateFn)(void *hs, int state, void *params);
typedef void (__attribute__((sysv_abi)) *IssVoidFn)(void *object);
typedef struct __attribute__((aligned(16))) { float pos[4]; float heading; uint32_t flags; uint64_t pad; } IssMoveParams;

enum { ISS_ACT_TELEPORT_CMD, ISS_ACT_SNAP_CMD, ISS_ACT_WALK_CMD, ISS_ACT_SPAWN_CMD, ISS_ACT_CENSUS_CMD, ISS_ACT_WHERE_CMD,
       ISS_ACT_WARP_CMD, ISS_ACT_NAVMAP_CMD, ISS_ACT_INCURSION_CMD, ISS_ACT_REDZONE_CMD, ISS_ACT_ZONE_CMD,
       ISS_ACT_WARPZONE_CMD, ISS_ACT_SQUAD_CMD, ISS_ACT_SPAWNSITES_CMD, ISS_ACT_HOSTILE_CMD,
       ISS_ACT_WARPHOSTILE_CMD, ISS_ACT_PULLHOSTILE_CMD, ISS_ACT_PROPS_CMD };
static float iss_hostile_near[3]; static int iss_hostile_have;
/* A red zone's instance holds PROXY_SITE objects (class 0x77; 35 of 75 in the early save's zone)
 * and RECRUITERs (0x66): its soldiers come from those inner sites. "spawnsites t" spawns every inner
 * site that has no instance yet (0x3e5cf0 = the "spawn" script method: the site's Spawn, vtable
 * +0x158). */
#define ISS_ACT_SITE_SPAWN 0x3e5cf0u
static const unsigned char iss_act_site_spawn_code[16] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x07, 0xff,
                                                          0x90, 0x58, 0x01, 0x00, 0x00, 0x48, 0x89, 0xc1};
/* Where a red zone is (2026-11-30): a territory has no position of its own; its location is the
 * streaming map tiles it covers: d = *(t+0x28), tile ids u64 at *(d+0x70) (count *(d+0x78), -1 =
 * none); each id resolves through the tile hash (buckets *(image+0xe13ca8), count *(image+0xe13ca0);
 * node: +0 u32 hash = hi^lo, +8 id, +0x10 index, +0x18 next) to a 0x40-byte record at
 * *(*(image+0xe13c70)+0x2c8) + index*0x40 whose first float4 is its reference point. The zone's
 * squad only spawns when its tiles are loaded (Delsin nearby). After the spawn the soldiers are in
 * the site's newest prefab instance (*(site+0x138)); 0x5acc80(obj) is the engine's world position.
 *   zone t      logs every zone's centre (mean of its tiles) and keeps the nearest enabled one
 *   warpzone t  warps Delsin to that zone (over walkable ground)
 *   redzone t   enables it (0x516400 if disabled) and puts it in state 2 (spawn + start event)
 *   squad t     logs its soldiers' world positions and the census */
#define ISS_ACT_TERRITORY_ENABLE 0x516400u
#define ISS_ACT_WORLD_POS 0x5acc80u
static const unsigned char iss_act_enable_code[16] = {0x83, 0xbf, 0x18, 0x01, 0x00, 0x00, 0xff, 0x74,
                                                      0x01, 0xc3, 0x31, 0xf6, 0xe9, 0x0f, 0x00, 0x00};
static const unsigned char iss_act_worldpos_code[16] = {0x48, 0x8b, 0x47, 0x38, 0x48, 0x85, 0xc0, 0x74,
                                                        0x56, 0x80, 0xbf, 0xf0, 0x00, 0x00, 0x00, 0x00};
typedef __m128 (__attribute__((sysv_abi)) *IssWorldPosFn)(void *object);
typedef int (__attribute__((sysv_abi)) *IssClassIdFn)(void *object);
static unsigned char *iss_zone;  /* the chosen territory */
static float iss_zone_centre[3];

/* The mean of a territory's tile reference points; 0 when it has none resolvable. */
static int iss_act_zone_centre(unsigned char *image, unsigned char *t, float out[3]) {
    unsigned char *d = *(unsigned char **)(t + 0x28);
    if (!d) return 0;
    const uint64_t *ids = *(const uint64_t **)(d + 0x70);
    const int n = *(int *)(d + 0x78);
    void **buckets = *(void ***)(image + 0xe13ca8);
    const uint32_t nb = *(uint32_t *)(image + 0xe13ca0);
    unsigned char *tiles = *(unsigned char **)(image + 0xe13c70);
    if (!ids || n <= 0 || n > 4096 || !buckets || !nb || !tiles) return 0;
    unsigned char *records = *(unsigned char **)(tiles + 0x2c8);
    if (!records) return 0;
    double sum[3] = {0, 0, 0};
    int got = 0;
    for (int i = 0; i < n; ++i) {
        const uint64_t id = ids[i];
        if (id == ~0ull) continue;
        const uint32_t h = (uint32_t)(id >> 32) ^ (uint32_t)id;
        unsigned char *node = (unsigned char *)buckets[h % nb];
        for (int g = 0; node && g < 256; ++g, node = *(unsigned char **)(node + 0x18)) {
            if (*(uint32_t *)node != h || *(uint64_t *)(node + 8) != id) continue;
            const int idx = *(int *)(node + 0x10);
            if (idx >= 0) {
                const float *rec = (const float *)(records + (size_t)idx * 0x40);
                sum[0] += rec[0]; sum[1] += rec[1]; sum[2] += rec[2];
                ++got;
            }
            break;
        }
    }
    if (!got) return 0;
    for (int c = 0; c < 3; ++c) out[c] = (float)(sum[c] / got);
    return got;
}
/* D.U.P. red zones (2026-11-30): ENEMY_TERRITORY objects, the world's class-0xfc list (next +0x88):
 * +0x118 state (-1 disabled, 0 idle, 1 armed, 2 active), +0x120 its proxy site. SetState(t, 2) =
 * 0x516420 unspawns the site, spawns its squad prefab (the site's Spawn) and sends the prefab root
 * the start event 0x5bfd05f03ad66f3b that its mission script handles: real D.U.P. soldiers with
 * their faction and behaviour (what our prefab copies lacked). "redzone t" activates the nearest
 * territory whose site exists; the squad appears at the zone. */
#define ISS_ACT_TERRITORY_SET_STATE 0x516420u
#define ISS_ACT_TERRITORY_LIST (0x7f111e0u + 0x18058u + 0xfcu * 0x10u)
static const unsigned char iss_act_territory_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                         0x53, 0x48, 0x83, 0xec, 0x48, 0x4c, 0x8b, 0x25, 0xc8, 0x79, 0x88, 0x00};
/* D.U.P. incursions (2026-11-30): the game's own squads sent after Delsin, configured by their
 * mission scripts (what the prefab copies lack). TRY_SPAWN_INCURSION(manager) = 0x517e70: counts
 * the active incursions against MAX_ACTIVE_INCURSIONS (manager+0x150), is blocked until the global
 * countdown at image+0x7f777b0 reaches 0 (and image+0x7f777a0 == 0), picks a random incursion task
 * at least MIN_SPAWN_DISTANCE (manager+0x118, cm) from Delsin, loads its package and fires its event.
 * The manager is the INCURSION_MANAGER object (class 0x100) in the world's class lists.
 * "incursion t [count]": zero the countdown, allow count active, bring the distance down to 30 m,
 * and ask. */
#define ISS_ACT_TRY_INCURSION 0x517e70u
#define ISS_ACT_INCURSION_COUNTDOWN 0x7f777b0u
#define ISS_ACT_INCURSION_BLOCK 0x7f777a0u
#define ISS_ACT_INCURSION_LIST (0x7f111e0u + 0x18058u + 0x100u * 0x10u)
static const unsigned char iss_act_incursion_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                         0x53, 0x48, 0x81, 0xec, 0x98, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x05, 0x75};
typedef uint64_t (__attribute__((sysv_abi)) *IssTryIncursionFn)(void *manager);
/* warp t x y z yaw: a long teleport in hops of ISS_WARP_STEP cm every ISS_WARP_HOP_MS, each held
 * until the next, then a ground snap. One jump of 80 m dropped Delsin through the collision that
 * had not streamed in yet (he fell to z -3228 and the game respawned him: the washed-out blue
 * frame was that death transition); hops of 10 m every 0.75 s keep him on the ground. */
#define ISS_WARP_STEP 1000.0f
#define ISS_WARP_HOP_MS 750u
static struct { int active, hops, done; float from[3], to[3], yaw; uint32_t next_ms; } iss_warp;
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
        else if (!strcmp(word, "spawn") && n >= 4) a.kind = ISS_ACT_SPAWN_CMD;   /* spawn t count radius */
        else if (!strcmp(word, "census")) a.kind = ISS_ACT_CENSUS_CMD;
        else if (!strcmp(word, "where")) a.kind = ISS_ACT_WHERE_CMD;
        else if (!strcmp(word, "warp") && n >= 5) a.kind = ISS_ACT_WARP_CMD;
        else if (!strcmp(word, "navmap")) a.kind = ISS_ACT_NAVMAP_CMD;   /* navmap t: export the navmesh */
        else if (!strcmp(word, "incursion")) a.kind = ISS_ACT_INCURSION_CMD;   /* incursion t [count] */
        else if (!strcmp(word, "redzone")) a.kind = ISS_ACT_REDZONE_CMD;       /* redzone t */
        else if (!strcmp(word, "zone")) a.kind = ISS_ACT_ZONE_CMD;             /* zone t */
        else if (!strcmp(word, "warpzone")) a.kind = ISS_ACT_WARPZONE_CMD;     /* warpzone t */
        else if (!strcmp(word, "squad")) a.kind = ISS_ACT_SQUAD_CMD;           /* squad t */
        else if (!strcmp(word, "spawnsites")) a.kind = ISS_ACT_SPAWNSITES_CMD; /* spawnsites t */
        else if (!strcmp(word, "hostile")) a.kind = ISS_ACT_HOSTILE_CMD;       /* hostile t */
        else if (!strcmp(word, "warphostile")) a.kind = ISS_ACT_WARPHOSTILE_CMD; /* warphostile t */
        else if (!strcmp(word, "pullhostile")) a.kind = ISS_ACT_PULLHOSTILE_CMD; /* pullhostile t radius */
        else if (!strcmp(word, "props")) a.kind = ISS_ACT_PROPS_CMD;           /* props t: health-like script properties */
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

/* The world's characters: counts them and their factions, and picks a template to clone
 * (a hostile one first; 0 when there is none). */
static void *iss_act_census(unsigned char *image, int print) {
    uint64_t node;
    memcpy(&node, image + ISS_ACT_STEP_LIST, 8);
    const uint64_t vtable = (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE);
    int steps = 0, hostile = 0, factions[16] = {0};
    void *pick = NULL, *fallback = NULL;
    for (int guard = 0; node >= 0x10000 && guard < 4096; ++guard) {
        unsigned char *s = (unsigned char *)(uintptr_t)node;
        if (*(uint64_t *)s == vtable) {
            ++steps;
            const uint32_t faction = *(uint32_t *)(s + 0x1714);
            if (faction < 16) ++factions[faction];
            const uint64_t data = *(uint64_t *)(s + 0x28);
            /* a template character that came from a prefab (its group at +0x30 lets the template
             * script of a clone run) */
            const int usable = data >= 0x10000 && *(int *)(uintptr_t)(data + 0x10) == 0x207 && *(uint64_t *)(s + 0x30);
            if (*(uint32_t *)(s + 0x1720) & 1) {
                ++hostile;
                if (usable && !pick) pick = s;
            }
            /* not a pedestrian; police (7, the D.U.P. soldiers most likely) first */
            if (usable && faction != 3 && (!fallback || (faction == 7 && *(uint32_t *)((unsigned char *)fallback + 0x1714) != 7)))
                fallback = s;
        }
        node = *(uint64_t *)(s + 0x88);
    }
    if (print) {
        printf("Benchmark actions: %d characters, %d hostile to Delsin; by faction (0 hero, 1 bud, 2 thug, 3 ped, "
               "4 conduit, 5 glass, 6 concrete, 7 police, 8 tv, 9 russian):", steps, hostile);
        for (int f = 0; f < 16; ++f) if (factions[f]) printf(" %d=%d", f, factions[f]);
        printf("\n");
        fflush(stdout);
    }
    return pick ? pick : fallback;
}

/* Fix 2: a fresh copy of the source's whole prefab (the soldier, his squad and props) through the
 * game's own proxy-site spawn, 0x3e55f0 (what a site's Spawn, vtable+0x158, and FORCE_SPAWN call):
 * group g = *(s+0x30), prefab instance = *(g+0x38): +0x18 prefab file, +0x90 the site that spawned
 * it (template +0x28: +0xc4 byte, +0x90 block), +0x68/+0x70 its objects. The local matrix is
 * relative to the site's world matrix (vtable+0x100, struct return; rows axis0..2, position):
 * identity rotation and (want - site position) x site rotation^T, so the prefab lands at `want`
 * with the site's orientation. Returns the new instance's characters (CStep), made hostile. */
#define ISS_ACT_PREFAB_SPAWN 0x3e55f0u
static const unsigned char iss_act_prefab_code[24] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                                                      0x53, 0x48, 0x81, 0xec, 0xa8, 0x01, 0x00, 0x00, 0x4c, 0x8b, 0x3d, 0xf5};
typedef void (__attribute__((sysv_abi)) *IssPrefabSpawnFn)(void **out, void *prefab, long index, uint8_t flag, long id,
                                                          uint8_t flags, void *site, void *site_block, float *local);
typedef void (__attribute__((sysv_abi)) *IssMatrixFn)(float *out, void *object);
/* Characters of the spawned copies, checked a few frames later: their onspawn script runs as a
 * coroutine, so faction, brain and visibility may only appear after a while. */
/* Recruiting the copies (2026-11-30): a prefab character's faction, preset, behaviour tree and
 * awareness come from script (an outside mission/encounter configures them; nothing native writes
 * the faction but the constructor), so the copy takes them from its counterpart (same index) in
 * the source's live instance, through the game's setters: preset 0x4f8630(step, preset <= 12)
 * (reloads the hostility mask and recomputes it), behaviour tree get 0x4ee930(step) / set
 * 0x4f5520(step, tree), awareness CONFIG_AWARENESS_STATE 0x4f55a0(step, state, level, asset)
 * (slots step+0x5c0+state*0x20+level*8). Then, once, the combat manager (object at image
 * +0x1d208e0) takes Delsin as a threat (ON_HERO_FIRED 0x2f3c20(mgr, hero)) and a noise at his
 * position alerts the agents around (TRIGGER_NOISE 0xa7a30(image+0xe13108, instigator, a, b,
 * radius)). */
#define ISS_ACT_SET_PRESET 0x4f8630u
#define ISS_ACT_GET_TREE 0x4ee930u
#define ISS_ACT_SET_TREE 0x4f5520u
#define ISS_ACT_CONFIG_AWARENESS 0x4f55a0u
#define ISS_ACT_ON_HERO_FIRED 0x2f3c20u
#define ISS_ACT_TRIGGER_NOISE 0xa7a30u
#define ISS_ACT_COMBAT_MANAGER 0x1d208e0u
#define ISS_ACT_NOISE_MANAGER 0xe13108u
static const unsigned char iss_act_recruit_code[6][16] = {
    {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x83, 0xfe, 0x0c, 0x76, 0x07, 0x48, 0x83},
    {0x48, 0x8b, 0x8f, 0xb8, 0x05, 0x00, 0x00, 0x31, 0xc0, 0x48, 0x85, 0xc9, 0x74, 0x07, 0x48, 0x8b},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xff, 0x49, 0x89, 0xf6},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x63, 0xc6, 0x48, 0x89, 0xcb, 0x48, 0x63, 0xca},
    {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x49, 0x89},
    {0xc5, 0xf8, 0x28, 0xda, 0xc5, 0xf8, 0x28, 0xd1, 0xe9, 0x63, 0x16, 0x00, 0x00, 0x90, 0x90, 0x90}};
static const uint32_t iss_act_recruit_sites[6] = {ISS_ACT_SET_PRESET, ISS_ACT_GET_TREE, ISS_ACT_SET_TREE,
                                                  ISS_ACT_CONFIG_AWARENESS, ISS_ACT_ON_HERO_FIRED, ISS_ACT_TRIGGER_NOISE};
typedef void (__attribute__((sysv_abi)) *IssSetIntFn)(void *step, int value);
typedef void *(__attribute__((sysv_abi)) *IssGetPtrFn)(void *step);
typedef void (__attribute__((sysv_abi)) *IssSetPtrFn)(void *step, void *value);
typedef void (__attribute__((sysv_abi)) *IssAwarenessFn)(void *step, int state, int level, void *asset);
typedef void (__attribute__((sysv_abi)) *IssHeroFiredFn)(void *manager, void *hero);
typedef void (__attribute__((sysv_abi)) *IssNoiseFn)(void *manager, void *instigator, __m128 a, __m128 b, float radius);
static unsigned char *iss_act_counterpart[64]; /* the source instance's member at the copy's index */

static unsigned char *iss_act_spawned[64], *iss_act_spawn_source;
static int iss_act_spawned_count;
static uint32_t iss_act_spawned_ms, iss_act_check_stage;
static void iss_act_dump(const char *what, unsigned char *c) {
    const float *p = (const float *)(c + 0x120);
    printf("Benchmark actions: %s %p: dormant %u, invisible %d, faction %d, preset %u, hostility %#x, script %p, "
           "ai %p, parent %p, at %.0f %.0f %.0f\n", what, (void *)c, c[0xe4], *(int *)(c + 0x5a8),
           *(int *)(c + 0x1714), *(uint32_t *)(c + 0x171c), *(uint32_t *)(c + 0x1720), *(void **)(c + 0x20),
           *(void **)(c + 0x5b8), *(void **)(c + 0x38), p[0], p[1], p[2]);
}
/* Every tick: 1 s after a spawn dump the state, 5 s after dump it again and apply the overrides
 * (visible, the source's faction and preset when still unset, hostile, target Delsin). */
static void iss_act_check_spawned(unsigned char *image, uint32_t ms) {
    if (!iss_act_spawned_count || iss_act_check_stage >= 2) return;
    const uint32_t due = iss_act_spawned_ms + (iss_act_check_stage ? 5000u : 1000u);
    if (ms < due) return;
    const int fix = iss_act_check_stage == 1;
    unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
    printf("Benchmark actions: spawned characters %u ms after the spawn%s\n", ms - iss_act_spawned_ms,
           fix ? " (now applying visibility / faction / hostility)" : "");
    if (iss_act_spawn_source) iss_act_dump("source", iss_act_spawn_source);
    int recruit = 1;
    for (int k = 0; k < 6; ++k)
        if (memcmp(image + iss_act_recruit_sites[k], iss_act_recruit_code[k], 16)) recruit = 0;
    for (int i = 0; i < iss_act_spawned_count; ++i) {
        unsigned char *c = iss_act_spawned[i];
        if (i < 2) iss_act_dump("copy", c);
        if (i < 2 && iss_act_counterpart[i]) iss_act_dump("counterpart", iss_act_counterpart[i]);
        if (!fix || !hero) continue;
        if (*(int *)(c + 0x5a8) > 0) *(int *)(c + 0x5a8) = 0;
        unsigned char *s = iss_act_counterpart[i] ? iss_act_counterpart[i] : iss_act_spawn_source;
        if (s && *(int *)(c + 0x1714) == -1) {
            memcpy(c + 0x1714, s + 0x1714, 4);
            const int preset = *(int *)(s + 0x171c);
            if (recruit && preset >= 0 && preset <= 12) ((IssSetIntFn)(uintptr_t)(image + ISS_ACT_SET_PRESET))(c, preset);
            else memcpy(c + 0x171c, s + 0x171c, 4);
        }
        /* The source's behaviour tree and awareness assets expect its encounter/squad context: with
         * them the copy's AI update crashed (0xadc4a, null+0x578, via the skill update 0x4693bb)
         * a few frames later (2026-11-30). Not copied until that context is understood. */
        if (s && recruit && getenv("ISS_BENCH_COPY_AI")) {
            void *tree = ((IssGetPtrFn)(uintptr_t)(image + ISS_ACT_GET_TREE))(s);
            if (tree && tree != ((IssGetPtrFn)(uintptr_t)(image + ISS_ACT_GET_TREE))(c))
                ((IssSetPtrFn)(uintptr_t)(image + ISS_ACT_SET_TREE))(c, tree);
            for (int state = 0; state < 7; ++state)
                for (int level = 0; level < 4; ++level) {
                    const int off = 0x5c0 + state * 0x20 + level * 8;
                    void *asset = *(void **)(s + off);
                    /* the 7x4 slot layout is a guess: some slots hold other data (0x500000013
                     * crashed 0x5f7d80); only real pointers (image or heap, aligned) are copied */
                    const uint64_t v = (uint64_t)(uintptr_t)asset;
                    if (!((v >= 0x800000000ull && v < 0x2000000000ull) && !(v & 7))) continue;
                    if (asset != *(void **)(c + off))
                        ((IssAwarenessFn)(uintptr_t)(image + ISS_ACT_CONFIG_AWARENESS))(c, state, level, asset);
                }
        }
        ((IssEscalateFn)(uintptr_t)(image + ISS_ACT_ESCALATE))(c, 0);
        const float *at = (const float *)(hero + 0x120);
        if (!memcmp(image + ISS_ACT_SEARCH_TARGET, iss_act_search_code, 16))
            ((IssSearchFn)(uintptr_t)(image + ISS_ACT_SEARCH_TARGET))(c, hero, _mm_setr_ps(at[0], at[1], at[2], 1.0f));
    }
    if (fix && hero && recruit) {
        /* Delsin as the combat manager's threat, and a noise at him for the agents around */
        const float *p = (const float *)(hero + 0x120);
        const __m128 at = _mm_setr_ps(p[0], p[1], p[2], 1.0f);
        ((IssHeroFiredFn)(uintptr_t)(image + ISS_ACT_ON_HERO_FIRED))(image + ISS_ACT_COMBAT_MANAGER, hero);
        /* TRIGGER_NOISE (0xa7a30) crashed in the agents walk (0x38920 with a null agent part) on our
         * copies, so no noise: only the combat manager's threat */
        (void)at;
        printf("Benchmark actions: recruited %d copies (setters, behaviour tree, awareness), Delsin as the threat\n",
               iss_act_spawned_count);
    } else if (fix) {
        printf("Benchmark actions: recruiting skipped (code differs: %d)\n", recruit);
    }
    if (fix) for (int i = 0; i < iss_act_spawned_count && i < 2; ++i) iss_act_dump("copy after", iss_act_spawned[i]);
    fflush(stdout);
    ++iss_act_check_stage;
}

static int iss_act_spawn_prefab(unsigned char *image, unsigned char *hero, unsigned char *source, const float want[3]) {
    unsigned char *g = *(unsigned char **)(source + 0x30);
    unsigned char *inst = g ? *(unsigned char **)(g + 0x38) : NULL;
    void *prefab = inst ? *(void **)(inst + 0x18) : NULL;
    unsigned char *site = inst ? *(unsigned char **)(inst + 0x90) : NULL;
    unsigned char *site_data = site ? *(unsigned char **)(site + 0x28) : NULL;
    if (!prefab || !site || !site_data || memcmp(image + ISS_ACT_PREFAB_SPAWN, iss_act_prefab_code, 24)) return -1;
    _Alignas(16) float S[16];
    ((IssMatrixFn)(*(void ***)site)[0x100 / 8])(S, site);
    /* local = identity rotation, position (want - site position) x site rotation transposed */
    const float d[3] = {want[0] - S[12], want[1] - S[13], want[2] - S[14]};
    _Alignas(16) float local[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (int c = 0; c < 3; ++c) local[12 + c] = d[0] * S[4 * c] + d[1] * S[4 * c + 1] + d[2] * S[4 * c + 2];
    void *out = NULL;
    ((IssPrefabSpawnFn)(uintptr_t)(image + ISS_ACT_PREFAB_SPAWN))(&out, prefab, -1, site_data[0xc4], *(long *)(site + 0x140),
                                                                  0, site, site_data + 0x90, local);
    if (!out) return 0;
    /* the reference the spawn returns is kept (a small leak; nothing is freed under the game) */
    unsigned char *o = (unsigned char *)out;
    void **objects = *(void ***)(o + 0x68);
    const int count = *(int *)(o + 0x70);
    const uint64_t vtable = (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE);
    (void)hero;
    int steps = 0;
    for (int i = 0; objects && i < count && i < 256; ++i) {
        unsigned char *c = (unsigned char *)objects[i];
        if (!c || *(uint64_t *)c != vtable) continue;
        /* +0xe4 is the dormant flag (1 = dormant, list code 0x310b80..0x310e10); 0x276750 wakes a
         * dormant object. The copy's scripts already ran (the prefab spawn's pass 2: onspawn);
         * faction / visibility are checked and fixed a few frames later (iss_act_check_spawned). */
        if (c[0xe4] == 1 && !memcmp(image + ISS_ACT_ADD_TO_WORLD, iss_act_add_code, 16))
            ((IssVoidFn)(uintptr_t)(image + ISS_ACT_ADD_TO_WORLD))(c);
        if (iss_act_spawned_count < 64) {
            /* its counterpart: the source instance's member at the same index */
            unsigned char *counterpart = NULL;
            void **source_objects = *(void ***)(inst + 0x68);
            if (source_objects && i < *(int *)(inst + 0x70) && source_objects[i] &&
                *(uint64_t *)source_objects[i] == vtable)
                counterpart = (unsigned char *)source_objects[i];
            iss_act_counterpart[iss_act_spawned_count] = counterpart;
            iss_act_spawned[iss_act_spawned_count++] = c;
        }
        if (!steps)
            printf("Benchmark actions: prefab copy %p: %d objects; character %p faction %u hostility %#x in world %d at %.0f %.0f %.0f\n",
                   out, count, (void *)c, *(uint32_t *)(c + 0x1714), *(uint32_t *)(c + 0x1720), c[0xe4],
                   ((float *)(c + 0x120))[0], ((float *)(c + 0x120))[1], ((float *)(c + 0x120))[2]);
        ++steps;
    }
    return steps;
}

static int iss_act_spawn(unsigned char *image, unsigned char *hero, int count, float radius) {
    if (memcmp(image + ISS_ACT_SPAWN_FROM_DATA, iss_act_spawn_code, 24) ||
        memcmp(image + ISS_ACT_ESCALATE, iss_act_escalate_code, 24) ||
        memcmp(image + ISS_ACT_CREATE_LO, iss_act_create_code, 24) ||
        memcmp(image + ISS_ACT_PLACEMENT_CTOR, iss_act_placement_code, 16) ||
        memcmp(image + ISS_ACT_RUN_SCRIPT, iss_act_script_code, 24)) {
        printf("Benchmark actions: spawn disabled (code differs)\n");
        return 0;
    }
    unsigned char *source = (unsigned char *)iss_act_census(image, 1);
    if (!source) { printf("Benchmark actions: no character to clone nearby\n"); return 0; }
    iss_act_spawn_source = source;
    iss_act_check_stage = 0;
    void *data = *(void **)(source + 0x28);
    const float *at = (const float *)(hero + 0x120);
    printf("Benchmark actions: cloning %p (faction %u, hostile %u)\n", (void *)source,
           *(uint32_t *)(source + 0x1714), *(uint32_t *)(source + 0x1720) & 1);
    int made = 0;
    static void *template_slot[64]; /* the placement points at a slot holding the template */
    for (int i = 0; i < count && i < 64; ++i) {
        const float angle = 6.2831853f * (float)i / (float)count;
        const float pos3[3] = {at[0] + radius * cosf(angle), at[1] + radius * sinf(angle), at[2] + 150.0f};
        const float face = angle + 3.14159265f;  /* towards Delsin */
        const float quat[4] = {0.0f, 0.0f, sinf(face * 0.5f), cosf(face * 0.5f)};
        /* Fix 2 first: the game's own prefab spawn through the source's site */
        const int prefab_steps = iss_act_spawn_prefab(image, hero, source, pos3);
        if (prefab_steps >= 0) {
            made += prefab_steps;
            continue;
        }
        template_slot[i] = data;
        _Alignas(16) unsigned char placement[0x48];
        ((IssVoidFn)(uintptr_t)(image + ISS_ACT_PLACEMENT_CTOR))(placement);
        *(void **)placement = &template_slot[i];
        memcpy(placement + 0xc, (unsigned char *)data + 0x50, 2);
        memcpy(placement + 0x14, pos3, 12);
        memcpy(placement + 0x20, quat, 16);
        memcpy(placement + 0x30, (unsigned char *)data + 0x60, 12);
        _Alignas(16) unsigned char ctx[0x30];
        memset(ctx, 0, sizeof(ctx));
        *(void **)ctx = placement;
        *(void **)(ctx + 0x10) = *(void **)data;
        /* The template's script (data+0x40, run by 0x275fc0) resolves the prefab's other objects
         * (squad, gun, route) through the object's group (+0x30: refcount +8, package +0x28, prefab
         * instance +0x38): with no group it read [0+0x38] at 0x3e2a70 and crashed. The clone borrows
         * the source's group (CreateLo takes a reference and lists it in the package). */
        void *group = *(void **)(source + 0x30);
        void *lo = ((IssCreateLoFn)(uintptr_t)(image + ISS_ACT_CREATE_LO))(data, group, NULL, ctx, 1);
        if (!lo) continue;
        void *script = *(void **)((unsigned char *)data + 0x40);
        void *instance = *(void **)((unsigned char *)lo + 0x30);
        if (script && instance)
            ((IssScriptFn)(uintptr_t)(image + ISS_ACT_RUN_SCRIPT))(lo, instance, *(void **)((unsigned char *)script + 8));
        ((IssVoidFn)(*(void ***)lo)[0x50 / 8])(lo);
        const __m128 pos = _mm_setr_ps(pos3[0], pos3[1], pos3[2], 1.0f);
        ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(lo, pos, _mm_setr_ps(quat[0], quat[1], quat[2], quat[3]));
        void *secondary = *(void **)((unsigned char *)lo + 0x3f0);
        if (secondary) ((IssVoidFn)(uintptr_t)(image + ISS_ACT_SECONDARY_RESET))(secondary);
        void **vtable = *(void ***)lo;
        ((IssVoidFn)vtable[0x220 / 8])(lo);                               /* snap to ground */
        unsigned char *c = (unsigned char *)lo;
        /* The template script (skipped: no instance) is what sets the faction (+0x1714, 0xffffffff
         * in a bare clone) and the hostility preset (+0x171c, 0): copy them from the source, so
         * EscalateToHostile, which checks the preset, can act. */
        if (*(uint32_t *)(c + 0x1714) == 0xffffffffu) {
            memcpy(c + 0x1714, source + 0x1714, 4);
            memcpy(c + 0x171c, source + 0x171c, 4);
        }
        /* visible (+0x5a8: invisibility counter, PUSH/POP_INVISIBLE) and in the world (+0xe4,
         * added with 0x276750) */
        const int hidden = *(int *)(c + 0x5a8), in_world = c[0xe4];
        if (hidden > 0) *(int *)(c + 0x5a8) = 0;
        if (!in_world && !memcmp(image + ISS_ACT_ADD_TO_WORLD, iss_act_add_code, 16)) {
            ((IssVoidFn)(uintptr_t)(image + ISS_ACT_ADD_TO_WORLD))(lo);
            /* adding it to the world may restore the prefab placement: place it again */
            ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(lo, pos, _mm_setr_ps(quat[0], quat[1], quat[2], quat[3]));
            ((IssVoidFn)vtable[0x220 / 8])(lo);
        }
        const uint32_t before = *(uint32_t *)(c + 0x1720);
        ((IssEscalateFn)(uintptr_t)(image + ISS_ACT_ESCALATE))(lo, 0);   /* hostile to the hero */
        /* REQUEST_SEARCH_FOR_TARGET (script method -> 0x4f61e0(step, target, xmm0 target position)):
         * point the clone at Delsin, so its combat AI engages. */
        if (!memcmp(image + ISS_ACT_SEARCH_TARGET, iss_act_search_code, 16))
            ((IssSearchFn)(uintptr_t)(image + ISS_ACT_SEARCH_TARGET))(lo, hero, _mm_setr_ps(at[0], at[1], at[2], 1.0f));
        if (i == 0)
            printf("Benchmark actions: clone %p vtable %s: faction %u (source %u), preset %u (source %u), "
                   "hostility %#x -> %#x (source %#x), group %p, invisible %d, in world %d\n", lo,
                   *(uint64_t *)c == (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE) ? "CStep" : "other",
                   *(uint32_t *)(c + 0x1714), *(uint32_t *)(source + 0x1714), *(uint32_t *)(c + 0x171c),
                   *(uint32_t *)(source + 0x171c), before, *(uint32_t *)(c + 0x1720), *(uint32_t *)(source + 0x1720),
                   *(void **)(c + 0x30), hidden, in_world);
        ++made;
    }
    return made;
}

static void iss_act_run(unsigned char *image, const IssAction *a) {
    unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
    if (!hero) { printf("Benchmark actions: no hero yet\n"); return; }
    if (a->kind == ISS_ACT_CENSUS_CMD) { iss_act_census(image, 1); return; }
    if (a->kind == ISS_ACT_ZONE_CMD) {
        uint64_t node;
        memcpy(&node, image + ISS_ACT_TERRITORY_LIST, 8);
        const float *h = (const float *)(hero + 0x120);
        float best_d = 1e30f;
        iss_zone = NULL;
        for (int guard = 0; node >= 0x10000 && guard < 512; ++guard) {
            unsigned char *t = (unsigned char *)(uintptr_t)node;
            float c[3];
            const int tiles = iss_act_zone_centre(image, t, c);
            const int state = *(int *)(t + 0x118);
            const float d = tiles ? sqrtf((c[0] - h[0]) * (c[0] - h[0]) + (c[1] - h[1]) * (c[1] - h[1])) : -1.0f;
            printf("Benchmark actions: zone %p state %d: %d tiles, centre %.0f %.0f %.0f, %.0f m from Delsin\n",
                   (void *)t, state, tiles, tiles ? c[0] : 0, tiles ? c[1] : 0, tiles ? c[2] : 0, d / 100.0f);
            /* "zone t 1" also takes disabled (completed) zones: redzone enables them first */
            if (tiles && (state >= 0 || a->x >= 1.0f) && d < best_d) { best_d = d; iss_zone = t; memcpy(iss_zone_centre, c, 12); }
            node = *(uint64_t *)(t + 0x88);
        }
        if (iss_zone)
            printf("Benchmark actions: zone at %.1f s: nearest enabled %p, %.0f m away\n", a->t, (void *)iss_zone, best_d / 100.0f);
        else
            printf("Benchmark actions: zone at %.1f s: no enabled zone with tiles\n", a->t);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_WARPZONE_CMD) {
        if (!iss_zone) { printf("Benchmark actions: warpzone: no zone chosen (zone t first)\n"); return; }
        IssAction w = {ISS_ACT_WARP_CMD, a->t, iss_zone_centre[0], iss_zone_centre[1], iss_zone_centre[2] + 300.0f, 0, 0};
        iss_act_run(image, &w);
        return;
    }
    if (a->kind == ISS_ACT_PROPS_CMD) {
        /* the script property table (image+0xd10e40, 3301 entries of 0x60 bytes: +8 type, +0xc kind,
         * +0x10 handler, +0x18 field offset, +0x50 name), names relocated at load: the ones about
         * health, to find Delsin's (for an invulnerable benchmark hero) */
        static const char *const keys[] = {"HEALTH", "INVULN", "INVINC", "VULNERAB", "HIT_POINT", "_HP", "GOD", "IMMORTAL"};
        for (int i = 0; i < 3301; ++i) {
            const unsigned char *e = image + 0xd10e40 + (size_t)i * 0x60;
            const char *name = *(const char *const *)(e + 0x50);
            if ((uintptr_t)name < 0x10000) continue;
            for (unsigned k = 0; k < sizeof(keys) / sizeof(*keys); ++k)
                if (strstr(name, keys[k])) {
                    printf("Benchmark actions: prop %s type %#x kind %u offset %#llx handler %#llx\n", name, *(uint32_t *)(e + 8),
                           *(uint32_t *)(e + 0xc), (unsigned long long)*(uint64_t *)(e + 0x18),
                           (unsigned long long)(*(uint64_t *)(e + 0x10) - (uint64_t)(uintptr_t)image));
                    break;
                }
        }
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_PULLHOSTILE_CMD) {
        /* the hostiles come to Delsin instead (warping him out of a mission area fails the
         * mission): each hostile character is teleported onto walkable open ground on a ring
         * around him (radius x cm, default 15 m), facing him, then snapped to the ground */
        const float radius = a->x > 0.0f ? a->x : 1500.0f;
        const float *h = (const float *)(hero + 0x120);
        uint64_t node;
        memcpy(&node, image + ISS_ACT_STEP_LIST, 8);
        const uint64_t vtable = (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE);
        unsigned char *list[64];
        int n = 0;
        for (int guard = 0; node >= 0x10000 && guard < 4096 && n < 64; ++guard) {
            unsigned char *c = (unsigned char *)(uintptr_t)node;
            if (*(uint64_t *)c == vtable && (*(uint32_t *)(c + 0x1720) & 1)) list[n++] = c;
            node = *(uint64_t *)(c + 0x88);
        }
        int placed = 0;
        for (int i = 0; i < n; ++i) {
            const float ang = 6.2831853f * (float)i / (float)n;
            const float probe[3] = {h[0] + radius * cosf(ang), h[1] + radius * sinf(ang), h[2] + 300.0f};
            float g[3];
            if (!iss_nav_open_walkable(image, probe, 900.0f, g)) continue;
            const float face = ang + 3.14159265f;
            ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(list[i], _mm_setr_ps(g[0], g[1], g[2] + 60.0f, 1.0f),
                                                                    _mm_setr_ps(0.0f, 0.0f, sinf(face * 0.5f), cosf(face * 0.5f)));
            void *secondary = *(void **)(list[i] + 0x3f0);
            if (secondary) ((IssVoidFn)(uintptr_t)(image + ISS_ACT_SECONDARY_RESET))(secondary);
            ((IssVoidFn)(*(void ***)list[i])[0x220 / 8])(list[i]);
            ++placed;
        }
        if (!memcmp(image + ISS_ACT_ON_HERO_FIRED, iss_act_recruit_code[4], 16))
            ((IssHeroFiredFn)(uintptr_t)(image + ISS_ACT_ON_HERO_FIRED))(image + ISS_ACT_COMBAT_MANAGER, hero);
        printf("Benchmark actions: pullhostile at %.1f s: %d of %d hostiles placed %.0f m around Delsin\n", a->t, placed, n,
               radius / 100.0f);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_WARPHOSTILE_CMD) {
        if (!iss_hostile_have) { printf("Benchmark actions: warphostile: no hostile known (hostile t first)\n"); return; }
        /* to walkable open ground 12 m short of the nearest hostile, on Delsin's side */
        const float *h = (const float *)(hero + 0x120);
        float dx = h[0] - iss_hostile_near[0], dy = h[1] - iss_hostile_near[1];
        const float len = sqrtf(dx * dx + dy * dy);
        if (len > 1.0f) { dx /= len; dy /= len; }
        IssAction w = {ISS_ACT_WARP_CMD, a->t, iss_hostile_near[0] + 1200.0f * dx, iss_hostile_near[1] + 1200.0f * dy,
                       iss_hostile_near[2] + 300.0f, 0, 0};
        iss_act_run(image, &w);
        return;
    }
    if (a->kind == ISS_ACT_HOSTILE_CMD) {
        /* every non-pedestrian character with a faction becomes hostile to Delsin
         * (EscalateToHostile, faction 0), and the combat manager takes him as a threat */
        uint64_t node;
        memcpy(&node, image + ISS_ACT_STEP_LIST, 8);
        const uint64_t vtable = (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE);
        int made = 0;
        for (int guard = 0; node >= 0x10000 && guard < 4096; ++guard) {
            unsigned char *c = (unsigned char *)(uintptr_t)node;
            const int faction = *(int *)(c + 0x1714);
            if (*(uint64_t *)c == vtable && faction > 0 && faction != 3) {
                ((IssEscalateFn)(uintptr_t)(image + ISS_ACT_ESCALATE))(c, 0);
                if (*(uint32_t *)(c + 0x1720) & 1) ++made;
                if (!memcmp(image + ISS_ACT_WORLD_POS, iss_act_worldpos_code, 16)) {
                    float p[4];
                    _mm_storeu_ps(p, ((IssWorldPosFn)(uintptr_t)(image + ISS_ACT_WORLD_POS))(c));
                    const float *h = (const float *)(hero + 0x120);
                    /* the nearest hostile, for warphostile */
                    const float dd = (p[0] - h[0]) * (p[0] - h[0]) + (p[1] - h[1]) * (p[1] - h[1]);
                    static float best;
                    if (!iss_hostile_have || dd < best) { best = dd; memcpy(iss_hostile_near, p, 12); iss_hostile_have = 1; }
                    if (made <= 6)
                    printf("Benchmark actions: hostile faction %d at %.0f %.0f %.0f, %.0f m from Delsin, visible %d\n", faction,
                           p[0], p[1], p[2], sqrtf((p[0] - h[0]) * (p[0] - h[0]) + (p[1] - h[1]) * (p[1] - h[1])) / 100.0f,
                           *(int *)(c + 0x5a8) <= 0);
                }
            }
            node = *(uint64_t *)(c + 0x88);
        }
        if (!memcmp(image + ISS_ACT_ON_HERO_FIRED, iss_act_recruit_code[4], 16))
            ((IssHeroFiredFn)(uintptr_t)(image + ISS_ACT_ON_HERO_FIRED))(image + ISS_ACT_COMBAT_MANAGER, hero);
        printf("Benchmark actions: hostile at %.1f s: %d characters now hostile to Delsin\n", a->t, made);
        iss_act_census(image, 1);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_SPAWNSITES_CMD) {
        unsigned char *site = iss_zone ? *(unsigned char **)(iss_zone + 0x120) : NULL;
        unsigned char *inst = site ? *(unsigned char **)(site + 0x138) : NULL;
        if (!inst || memcmp(image + ISS_ACT_SITE_SPAWN, iss_act_site_spawn_code, 16)) {
            printf("Benchmark actions: spawnsites: no zone instance (redzone first) or code differs\n");
            return;
        }
        void **objects = *(void ***)(inst + 0x68);
        const int count = *(int *)(inst + 0x70);
        int sites = 0, spawned = 0;
        for (int i = 0; objects && i < count && i < 256; ++i) {
            unsigned char *o = (unsigned char *)objects[i];
            if (!o || ((IssClassIdFn)(*(void ***)o)[0x28 / 8])(o) != 0x77) continue;
            ++sites;
            if (*(void **)(o + 0x130)) continue;   /* already has an instance */
            if (((IssGetPtrFn)(uintptr_t)(image + ISS_ACT_SITE_SPAWN))(o)) ++spawned;
        }
        printf("Benchmark actions: spawnsites at %.1f s: %d inner sites, %d spawned now\n", a->t, sites, spawned);
        iss_act_census(image, 1);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_SQUAD_CMD) {
        unsigned char *t = iss_zone;
        unsigned char *site = t ? *(unsigned char **)(t + 0x120) : NULL;
        unsigned char *inst = site ? *(unsigned char **)(site + 0x138) : NULL;
        printf("Benchmark actions: squad at %.1f s: zone %p state %d, site %p, instance %p\n", a->t, (void *)t,
               t ? *(int *)(t + 0x118) : -9, (void *)site, (void *)inst);
        if (inst && !memcmp(image + ISS_ACT_WORLD_POS, iss_act_worldpos_code, 16)) {
            void **objects = *(void ***)(inst + 0x68);
            const int count = *(int *)(inst + 0x70);
            const uint64_t vtable = (uint64_t)(uintptr_t)(image + ISS_ACT_STEP_VTABLE);
            const float *h = (const float *)(hero + 0x120);
            int soldiers = 0;
            for (int i = 0; objects && i < count && i < 256; ++i) {
                unsigned char *c = (unsigned char *)objects[i];
                if (!c || *(uint64_t *)c != vtable) continue;
                float p[4];
                _mm_storeu_ps(p, ((IssWorldPosFn)(uintptr_t)(image + ISS_ACT_WORLD_POS))(c));
                if (soldiers < 8)
                    printf("Benchmark actions: soldier %p at %.0f %.0f %.0f (%.0f m from Delsin), faction %d, hostility %#x\n",
                           (void *)c, p[0], p[1], p[2], sqrtf((p[0] - h[0]) * (p[0] - h[0]) + (p[1] - h[1]) * (p[1] - h[1])) / 100.0f,
                           *(int *)(c + 0x1714), *(uint32_t *)(c + 0x1720));
                ++soldiers;
            }
            printf("Benchmark actions: squad: %d soldiers of %d objects\n", soldiers, count);
            /* the classes of the instance's objects (vtable+0x28 returns the type id: CStep 7,
             * CHero 8), to find the squad's spawners */
            int hist[512] = {0};
            for (int i = 0; objects && i < count && i < 256; ++i) {
                unsigned char *o = (unsigned char *)objects[i];
                if (!o) continue;
                const int id = ((IssClassIdFn)(*(void ***)o)[0x28 / 8])(o);
                if (id >= 0 && id < 512) ++hist[id];
            }
            printf("Benchmark actions: squad classes (id=count):");
            for (int id = 0; id < 512; ++id) if (hist[id]) printf(" %#x=%d", id, hist[id]);
            printf("\n");
        }
        iss_act_census(image, 1);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_REDZONE_CMD) {
        if (memcmp(image + ISS_ACT_TERRITORY_SET_STATE, iss_act_territory_code, 24)) {
            printf("Benchmark actions: redzone disabled (code differs)\n");
            return;
        }
        if (iss_zone) {
            /* the zone chosen by "zone": enable it if disabled, then activate */
            if (*(int *)(iss_zone + 0x118) == -1 && !memcmp(image + ISS_ACT_TERRITORY_ENABLE, iss_act_enable_code, 16))
                ((IssVoidFn)(uintptr_t)(image + ISS_ACT_TERRITORY_ENABLE))(iss_zone);
            ((IssSetIntFn)(uintptr_t)(image + ISS_ACT_TERRITORY_SET_STATE))(iss_zone, 2);
            unsigned char *site = *(unsigned char **)(iss_zone + 0x120);
            printf("Benchmark actions: redzone at %.1f s: zone %p state now %d, site instances %p\n", a->t, (void *)iss_zone,
                   *(int *)(iss_zone + 0x118), site ? *(void **)(site + 0x130) : NULL);
            fflush(stdout);
            return;
        }
        uint64_t node;
        memcpy(&node, image + ISS_ACT_TERRITORY_LIST, 8);
        const float *h = (const float *)(hero + 0x120);
        unsigned char *best = NULL;
        float best_d = 1e30f;
        int total = 0;
        for (int guard = 0; node >= 0x10000 && guard < 512; ++guard) {
            unsigned char *t = (unsigned char *)(uintptr_t)node;
            unsigned char *site = *(unsigned char **)(t + 0x120);
            const int state = *(int *)(t + 0x118);
            float d = -1.0f;
            if (site) {
                /* the site's world matrix (vtable+0x100, struct return; position in row 3) */
                _Alignas(16) float S[16];
                ((IssMatrixFn)(*(void ***)site)[0x100 / 8])(S, site);
                d = sqrtf((S[12] - h[0]) * (S[12] - h[0]) + (S[13] - h[1]) * (S[13] - h[1]));
                /* the site's matrix gave the same point for every zone (733 / 788 m), so it is not
                 * the zone's position: for now the first enabled (state 0) zone is taken */
                if (state == 0 && !best) { best_d = d; best = t; }
            }
            if (total < 24) printf("Benchmark actions: territory %p state %d site %p at %.0f m\n", (void *)t, state,
                                   (void *)site, d / 100.0f);
            ++total;
            node = *(uint64_t *)(t + 0x88);
        }
        printf("Benchmark actions: %d territories\n", total);
        if (best) {
            ((IssSetIntFn)(uintptr_t)(image + ISS_ACT_TERRITORY_SET_STATE))(best, 2);
            printf("Benchmark actions: redzone at %.1f s: activated %p, %.0f m from Delsin (state now %d)\n", a->t,
                   (void *)best, best_d / 100.0f, *(int *)(best + 0x118));
        }
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_INCURSION_CMD) {
        if (memcmp(image + ISS_ACT_TRY_INCURSION, iss_act_incursion_code, 24)) {
            printf("Benchmark actions: incursion disabled (code differs)\n");
            return;
        }
        uint64_t node;
        memcpy(&node, image + ISS_ACT_INCURSION_LIST, 8);
        if (node < 0x10000) { printf("Benchmark actions: no incursion manager in the world\n"); return; }
        unsigned char *mgr = (unsigned char *)(uintptr_t)node;
        const int count = a->x >= 1.0f ? (int)a->x : 1;
        int block;
        memcpy(&block, image + ISS_ACT_INCURSION_BLOCK, 4);
        float countdown;
        memcpy(&countdown, image + ISS_ACT_INCURSION_COUNTDOWN, 4);
        printf("Benchmark actions: incursion manager %p: active cap %d, min distance %.0f, countdown %.1f, block %d, "
               "tasks %d\n", (void *)mgr, *(int *)(mgr + 0x150), *(float *)(mgr + 0x118), countdown, block,
               *(int *)(mgr + 0x108));
        /* the other gates of 0x517e70: a current mission (*(image+0x7f10da8)) must be in state
         * 3 or 4 (+0x11c), and the "first time" byte at image+0xdf9de8 makes it draw a new
         * countdown (overwriting ours) */
        uint64_t mission;
        memcpy(&mission, image + 0x7f10da8, 8);
        printf("Benchmark actions: incursion gates: mission %#llx state %d, first-time byte %d, block2 %#llx\n",
               (unsigned long long)mission, mission >= 0x10000 ? *(int *)(uintptr_t)(mission + 0x11c) : -1,
               image[0xdf9de8], (unsigned long long)*(uint64_t *)(image + 0x7f777a0));
        image[0xdf9de8] = 0;
        const float zero = 0.0f, near_ = 3000.0f;
        memcpy(image + ISS_ACT_INCURSION_COUNTDOWN, &zero, 4);
        if (*(int *)(mgr + 0x150) < count) *(int *)(mgr + 0x150) = count;
        memcpy(mgr + 0x118, &near_, 4);
        int made = 0;
        for (int i = 0; i < count; ++i) {
            memcpy(image + ISS_ACT_INCURSION_COUNTDOWN, &zero, 4);
            const uint64_t r = ((IssTryIncursionFn)(uintptr_t)(image + ISS_ACT_TRY_INCURSION))(mgr);
            if (r & 0xff) ++made;
        }
        printf("Benchmark actions: incursion at %.1f s: %d of %d requests accepted\n", a->t, made, count);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_NAVMAP_CMD) {
        /* the first navmap of a run writes the file, later ones append (a map of several places:
         * warp + navmap at each, then navroute.py merges them) */
        static int calls;
        const char *path = getenv("ISS_BENCH_NAVMAP");
        const int polys = iss_nav_export(image, path && *path ? path : "navmesh.txt", calls++ > 0);
        printf("Benchmark actions: navmap at %.1f s: %d walkable polygons written to %s\n", a->t, polys,
               path && *path ? path : "navmesh.txt");
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_WARP_CMD) {
        const float *p = (const float *)(hero + 0x120);
        const float dx = a->x - p[0], dy = a->y - p[1], dz = a->z - p[2];
        const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
        iss_warp.active = 1;
        iss_warp.done = 0;
        iss_warp.hops = (int)(distance / ISS_WARP_STEP) + 1;
        memcpy(iss_warp.from, p, sizeof(iss_warp.from));
        iss_warp.to[0] = a->x; iss_warp.to[1] = a->y; iss_warp.to[2] = a->z;
        iss_warp.yaw = a->yaw;
        iss_warp.next_ms = 0;
        printf("Benchmark actions: warp at %.1f s: %.0f m in %d hops\n", a->t, distance / 100.0f, iss_warp.hops);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_WHERE_CMD) {
        unsigned char *hs = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO_SKILL);
        const float *p = (const float *)(hero + 0x120);
        float w[4] = {0, 0, 0, 0};
        if (!memcmp(image + ISS_ACT_WORLD_POS, iss_act_worldpos_code, 16))
            _mm_storeu_ps(w, ((IssWorldPosFn)(uintptr_t)(image + ISS_ACT_WORLD_POS))(hero));
        printf("Benchmark actions: where at %.1f s: Delsin at %.0f %.0f %.0f (world position %.0f %.0f %.0f), hero skill state %d\n",
               a->t, p[0], p[1], p[2], w[0], w[1], w[2], hs ? *(int *)(hs + ISS_ACT_STATE) : -1);
        fflush(stdout);
        return;
    }
    if (a->kind == ISS_ACT_SPAWN_CMD) {
        /* spawn t count radius: the fields after t are count (x) and radius (y, cm) */
        iss_act_spawned_ms = (uint32_t)(a->t * 1000.0f);
        const int made = iss_act_spawn(image, hero, (int)a->x, a->y > 0.0f ? a->y : 800.0f);
        printf("Benchmark actions: spawn at %.1f s -> %d enemies around Delsin\n", a->t, made);
        iss_act_census(image, 1);
        fflush(stdout);
        return;
    }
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
    /* ISS_BENCH_GOD=1: Delsin keeps full health (script properties MAX_HIT_POINTS +0xc00 and
     * CURRENT_HIT_POINTS +0xc04, floats, on the character), so a fight benchmark is not cut short
     * by his death (which reloads the checkpoint and removes the squad) */
    static int god = -1;
    if (god < 0) { const char *g = getenv("ISS_BENCH_GOD"); god = g && g[0] == '1'; }
    if (god && image) {
        unsigned char *h = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (h) {
            const float max_hp = *(float *)(h + 0xc00);
            if (max_hp > 0.0f && max_hp < 1.0e6f && *(float *)(h + 0xc04) < max_hp) *(float *)(h + 0xc04) = max_hp;
        }
    }
    /* ISS_BENCH_CARRY=1: Delsin is kept 6 m behind the rails camera, at its height, out of the
     * picture: the game streams textures and spawns pedestrians and traffic around him, so a camera
     * flight far from his start saw low-resolution textures and empty streets */
    static int carry = -1;
    if (carry < 0) { const char *c = getenv("ISS_BENCH_CARRY"); carry = c && c[0] == '1' && image && iss_actions_code_ok(image); }
    if (carry) {
        extern volatile float runtime_bench_cam[6];
        unsigned char *h = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (h && runtime_bench_cam[5] != 0.0f) {
            float fx = runtime_bench_cam[3], fy = runtime_bench_cam[4];
            const float fl = sqrtf(fx * fx + fy * fy);
            if (fl > 1e-3f) { fx /= fl; fy /= fl; } else { fx = 1.0f; fy = 0.0f; }
            const float yaw = atan2f(fy, fx);
            ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(
                h, _mm_setr_ps(runtime_bench_cam[0] - fx * 600.0f, runtime_bench_cam[1] - fy * 600.0f, runtime_bench_cam[2], 1.0f),
                _mm_setr_ps(0.0f, 0.0f, sinf(yaw * 0.5f), cosf(yaw * 0.5f)));
        }
    }
    if (iss_actions_state != 1) return;
    iss_act_check_spawned(image, ms);
    if (iss_warp.active) {
        /* a warp in progress: the next hop when due, then the snap; other actions wait */
        if (ms < iss_warp.next_ms) goto hold;
        unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (!hero) return;
        if (iss_warp.done < iss_warp.hops) {
            ++iss_warp.done;
            const float u = (float)iss_warp.done / (float)iss_warp.hops;
            IssAction hop = {ISS_ACT_TELEPORT_CMD, ms / 1000.0f, iss_warp.from[0] + (iss_warp.to[0] - iss_warp.from[0]) * u,
                             iss_warp.from[1] + (iss_warp.to[1] - iss_warp.from[1]) * u,
                             iss_warp.from[2] + (iss_warp.to[2] - iss_warp.from[2]) * u, iss_warp.yaw, 0};
            /* on walkable ground: the navmesh surface under the hop (looked for from 3 m above), else
             * the nearest navmesh point within 15 m; a hop with neither is skipped (straight hops
             * landed inside buildings and Delsin fell into the void) */
            const float probe[3] = {hop.x, hop.y, hop.z + 300.0f};
            float ground[3];
            /* walkable and open to the sky: interiors are on the navmesh too (a warp ended on a
             * building's inside floor) */
            if (!iss_nav_open_walkable(image, probe, 2100.0f, ground)) {
                iss_warp.next_ms = ms + ISS_WARP_HOP_MS;
                return;
            }
            hop.x = ground[0]; hop.y = ground[1]; hop.z = ground[2] + 60.0f;
            const float yaw = hop.yaw * 3.14159265f / 180.0f;
            ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(hero, _mm_setr_ps(hop.x, hop.y, hop.z, 1.0f),
                                                                   _mm_setr_ps(0.0f, 0.0f, sinf(yaw * 0.5f), cosf(yaw * 0.5f)));
            void *secondary = *(void **)(hero + 0x3f0);
            if (secondary) ((IssVoidFn)(uintptr_t)(image + ISS_ACT_SECONDARY_RESET))(secondary);
            iss_action_held = hop;
            /* the last hop is held longer (1.5 s more) before the snap, as the manual test that
             * kept Delsin on the ground (an immediate snap put him on a ledge and he fell) */
            const uint32_t wait = ISS_WARP_HOP_MS + (iss_warp.done == iss_warp.hops ? 1500u : 0u);
            iss_action_held_until = ms + wait - 50u;
            iss_warp.next_ms = ms + wait;
            return;
        }
        void **vtable = *(void ***)hero;
        ((IssVoidFn)vtable[0x220 / 8])(hero);   /* on the ground */
        const float *at = (const float *)(hero + 0x120);
        printf("Benchmark actions: warp done in %d hops -> Delsin at %.0f %.0f %.0f\n", iss_warp.hops, at[0], at[1], at[2]);
        fflush(stdout);
        iss_warp.active = 0;
        return;
    }
hold:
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
    if (iss_warp.active) return;   /* between hops: the next actions wait for the warp's end */
    if (iss_action_next >= iss_action_count) return;
    const IssAction *a = &iss_actions[iss_action_next];
    if (ms < (uint32_t)(a->t * 1000.0f)) return;
    if (a->kind == ISS_ACT_WALK_CMD && iss_action_walking) {
        /* the previous walk still going: wait for the hero skill to leave the move-to state */
        unsigned char *hs = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO_SKILL);
        unsigned char *hero = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (hs && hero && iss_action_next > 0 && iss_actions[iss_action_next - 1].kind == ISS_ACT_WALK_CMD &&
            *(int *)(hs + ISS_ACT_STATE) == ISS_ACT_STATE_MOVE_TO) {
            /* stuck guard: still in move-to but under 1 m of progress in 6 s -> the next walk */
            static float last[2];
            static uint32_t since;
            const float *p = (const float *)(hero + 0x120);
            /* within 3 m of the target: arrived (he sometimes stays in move-to there) */
            const IssAction *cur = &iss_actions[iss_action_next - 1];
            const float tx = p[0] - cur->x, ty = p[1] - cur->y;
            if (tx * tx + ty * ty < 300.0f * 300.0f) { since = 0; goto arrived; }
            const float dx = p[0] - last[0], dy = p[1] - last[1];
            if (dx * dx + dy * dy > 100.0f * 100.0f || !since) { last[0] = p[0]; last[1] = p[1]; since = ms; return; }
            if (ms - since < 6000u) return;
            /* the obstacle (a ledge the run cannot climb) stays between him and the next points
             * too: put him on open walkable ground at the stuck walk's target, then go on */
            const IssAction *stuck = &iss_actions[iss_action_next - 1];
            const float probe[3] = {stuck->x, stuck->y, stuck->z + 300.0f};
            float g[3];
            if (iss_nav_open_walkable(image, probe, 1500.0f, g)) {
                ((IssTeleportFn)(uintptr_t)(image + ISS_ACT_TELEPORT))(hero, _mm_setr_ps(g[0], g[1], g[2] + 60.0f, 1.0f),
                                                                       _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
                void *secondary = *(void **)(hero + 0x3f0);
                if (secondary) ((IssVoidFn)(uintptr_t)(image + ISS_ACT_SECONDARY_RESET))(secondary);
                ((IssVoidFn)(*(void ***)hero)[0x220 / 8])(hero);
            }
            printf("Benchmark actions: walk stuck at %.0f %.0f for 6 s, hopped to its target %.0f %.0f\n", p[0], p[1],
                   stuck->x, stuck->y);
            since = 0;
        }
    }
arrived:
    iss_act_run(image, a);
    if (a->kind == ISS_ACT_WALK_CMD) {
        /* the chase camera looks toward the walk after this one (smoother than the current target) */
        {
            extern volatile float runtime_chase_target[4];
            const IssAction *look = a;
            for (unsigned j = iss_action_next + 1; j < iss_action_count; ++j)
                if (iss_actions[j].kind == ISS_ACT_WALK_CMD) { look = &iss_actions[j]; break; }
            runtime_chase_target[0] = look->x; runtime_chase_target[1] = look->y; runtime_chase_target[2] = look->z;
            runtime_chase_target[3] = 1.0f;
        }
        printf("Benchmark actions: walk %u issued at route %.1f s\n", iss_action_next, ms / 1000.0f);
        fflush(stdout);
        /* ISS_BENCH_VIEWSCAN=<file>: the view around Delsin at every walk point (walls, trees,
         * open sea, city), for navroute.py / viewmap.py */
        static FILE *scan;
        static int scan_state;
        if (!scan_state) {
            const char *sp = getenv("ISS_BENCH_VIEWSCAN");
            scan_state = 1;
            if (sp && *sp) scan = fopen(sp, "w");
        }
        unsigned char *h = (unsigned char *)iss_act_ptr(image, ISS_ACT_HERO);
        if (scan && h) {
            iss_nav_viewscan(image, (const float *)(h + 0x120), scan);
            fflush(scan);
        }
    }
    if (a->kind == ISS_ACT_TELEPORT_CMD && a->hold > 0.0f) {
        iss_action_held = *a;
        iss_action_held_until = ms + (uint32_t)(a->hold * 1000.0f);
    }
    ++iss_action_next;
}
#endif
