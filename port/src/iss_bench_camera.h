/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Benchmark camera on rails (CUSA00223 1.07, 2026-11-29): GTA V style flythroughs.
 *
 * Every game camera sets its world transform through one function, eboot 0x581a80
 * (Camera::SetWorldMatrix(rdi = camera, rsi = 4x4 matrix)): it copies the matrix to camera+0x100
 * and camera+0x6c0, then tail-calls the camera's vtable+0x128, which derives the view, frustum
 * and LOD from it. The matrix rows are: view direction, left, up, position (w 0 0 0 1); the world
 * has Z up, in centimetres. The main camera is the one the renderer's view (image+0x7f36890,
 * written by 0x588420 from camera+0x6c0) copies. Found 2026-11-29 with ISS_CAMERA_SCAN
 * (iss_camera_scan.h: the transforms orbiting the player while the route turns the camera, then
 * hardware write watchpoints on them).
 *
 * The hook replaces the first three instructions (17 bytes) with a jump to a stub that asks
 * iss_bench_world() which matrix to use and replays them with that one in rsi.
 *
 *   ISS_BENCH_CAMERA=<path file>: while a route plays (runtime_route_ms, game time), the main
 *     camera follows the path. Lines: "t x y z lx ly lz" (seconds, camera position, the point it
 *     looks at), Catmull-Rom between them; "scene <name>" names the stretch that follows.
 *   ISS_BENCH_CAMERA_RECORD=<file>: writes the main camera every 0.5 s of play as path lines
 *     (look point 10 m ahead), to build paths from places reached in game.
 */
#ifndef ISS_BENCH_CAMERA_H
#define ISS_BENCH_CAMERA_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ISS_BENCH_SITE 0x581a80u
#define ISS_BENCH_STOLEN 17u
#define ISS_BENCH_VIEW 0x7f36890u /* the renderer's copy of the main camera (matrix first) */
static const unsigned char iss_bench_original[] = {
    0xc5,0xf8,0x10,0x06, 0xc5,0xf8,0x11,0x87,0x00,0x01,0x00,0x00, 0xc5,0xf8,0x10,0x46,0x10,
    0xc5,0xf8,0x11,0x87,0x10,0x01,0x00,0x00, 0xc5,0xf8,0x10,0x46,0x20, 0xc5,0xf8,0x11,0x87,0x20,0x01,0x00,0x00,
    0xc5,0xf8,0x10,0x46,0x30, 0xc5,0xf8,0x11,0x87,0x30,0x01,0x00,0x00, 0xc5,0xf8,0x10,0x06,
    0xc5,0xf8,0x11,0x87,0xc0,0x06,0x00,0x00, 0xc5,0xf8,0x10,0x46,0x10, 0xc5,0xf8,0x11,0x87,0xd0,0x06,0x00,0x00,
    0xc5,0xf8,0x10,0x46,0x20, 0xc5,0xf8,0x11,0x87,0xe0,0x06,0x00,0x00, 0xc5,0xf8,0x10,0x46,0x30,
    0xc5,0xf8,0x11,0x87,0xf0,0x06,0x00,0x00, 0x48,0x8b,0x07, 0xff,0xa0,0x28,0x01,0x00,0x00};

static inline int iss_bench_signature(const unsigned char *image, uint64_t size) {
    return ISS_BENCH_SITE + sizeof(iss_bench_original) <= size &&
           !memcmp(image + ISS_BENCH_SITE, iss_bench_original, sizeof(iss_bench_original));
}

extern volatile uint32_t runtime_route_ms;
extern const char *volatile runtime_bench_scene;

typedef struct { float t, p[3], l[3]; int scene; } IssBenchKey;
static IssBenchKey *iss_bench_keys;
static unsigned iss_bench_key_count;
static char iss_bench_scenes[32][48];
static unsigned iss_bench_scene_count;
static unsigned char *iss_bench_image;
static void *volatile iss_bench_main;      /* the main camera object, once seen */
static float iss_bench_matrix[16];
static FILE *iss_bench_record;
static uint32_t iss_bench_record_next;
static uint64_t iss_bench_calls, iss_bench_overrides;

/* The path's duration in ms (the benchmark makes an idle route that long). */
static inline uint32_t iss_bench_duration_ms(void) {
    return iss_bench_key_count ? (uint32_t)(iss_bench_keys[iss_bench_key_count - 1].t * 1000.0f) : 0;
}

static int iss_bench_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    unsigned cap = 0;
    int scene = -1;
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') ++s;
        if (*s == '#' || *s == '\n' || *s == '\r' || !*s) continue;
        if (!strncmp(s, "scene ", 6)) {
            if (iss_bench_scene_count < 32) {
                snprintf(iss_bench_scenes[iss_bench_scene_count], sizeof(iss_bench_scenes[0]), "%s", s + 6);
                iss_bench_scenes[iss_bench_scene_count][strcspn(iss_bench_scenes[iss_bench_scene_count], "\r\n")] = 0;
                scene = (int)iss_bench_scene_count++;
            }
            continue;
        }
        IssBenchKey k;
        if (sscanf(s, "%f %f %f %f %f %f %f", &k.t, &k.p[0], &k.p[1], &k.p[2], &k.l[0], &k.l[1], &k.l[2]) != 7) continue;
        k.scene = scene;
        if (iss_bench_key_count == cap) {
            cap = cap ? cap * 2 : 64;
            IssBenchKey *grown = realloc(iss_bench_keys, cap * sizeof(*grown));
            if (!grown) break;
            iss_bench_keys = grown;
        }
        iss_bench_keys[iss_bench_key_count++] = k;
    }
    fclose(f);
    return iss_bench_key_count >= 2;
}

static inline float iss_bench_cr(float p0, float p1, float p2, float p3, float u) {
    /* Catmull-Rom, uniform */
    return 0.5f * (2.0f * p1 + (-p0 + p2) * u + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * u * u +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * u * u * u);
}

/* The path's camera at time t (s) as the game's matrix layout. */
static void iss_bench_eval(float t, float out[16]) {
    const IssBenchKey *k = iss_bench_keys;
    const unsigned n = iss_bench_key_count;
    unsigned i = 0;
    while (i + 2 < n && t >= k[i + 1].t) ++i;
    const float span = k[i + 1].t - k[i].t;
    float u = span > 0.0f ? (t - k[i].t) / span : 0.0f;
    u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
    const IssBenchKey *a = &k[i ? i - 1 : 0], *b = &k[i], *c = &k[i + 1], *d = &k[i + 2 < n ? i + 2 : n - 1];
    float p[3], l[3];
    for (int j = 0; j < 3; ++j) {
        p[j] = iss_bench_cr(a->p[j], b->p[j], c->p[j], d->p[j], u);
        l[j] = iss_bench_cr(a->l[j], b->l[j], c->l[j], d->l[j], u);
    }
    runtime_bench_scene = b->scene >= 0 ? iss_bench_scenes[b->scene] : "";
    float f[3] = {l[0] - p[0], l[1] - p[1], l[2] - p[2]};
    float len = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (len < 1e-3f) { f[0] = 1; f[1] = 0; f[2] = 0; len = 1; }
    for (int j = 0; j < 3; ++j) f[j] /= len;
    /* left = up_world x f, up = f x left (rows: forward, left, up; Z up) */
    float left[3] = {-f[1], f[0], 0.0f};
    float ll = sqrtf(left[0] * left[0] + left[1] * left[1]);
    if (ll < 1e-4f) { left[0] = 0; left[1] = 1; ll = 1; }
    left[0] /= ll; left[1] /= ll;
    const float up[3] = {f[1] * left[2] - f[2] * left[1], f[2] * left[0] - f[0] * left[2], f[0] * left[1] - f[1] * left[0]};
    const float m[16] = {f[0], f[1], f[2], 0, left[0], left[1], left[2], 0, up[0], up[1], up[2], 0, p[0], p[1], p[2], 1};
    memcpy(out, m, sizeof(m));
}

/* Chase camera (ISS_BENCH_CHASE=1): behind and above Delsin, looking along where he runs (the
 * walk target the actions publish), pulled in front of any wall between him and the camera (a ray
 * from his head), heading and position smoothed. */
#include "iss_bench_navmesh.h"
extern volatile float runtime_chase_target[4];
extern volatile float runtime_bench_cam[6];   /* rails camera x y z, forward x y, set flag */
static int iss_bench_chase;
#define ISS_CHASE_HERO 0x1d0cfd8u
#define ISS_CHASE_BACK 650.0f
#define ISS_CHASE_UP 300.0f
static int iss_bench_chase_eval(float out[16]) {
    uint64_t hp;
    memcpy(&hp, iss_bench_image + ISS_CHASE_HERO, 8);
    if (hp < 0x10000 || runtime_chase_target[3] == 0.0f) return 0;
    const float *h = (const float *)(uintptr_t)(hp + 0x120);
    static float heading, cam[3];
    static int init;
    /* the direction he actually moves (a next point behind a corner made the camera face the
     * building); the target's direction only while he stands */
    static float prev[2], vel[2];
    const float vx = h[0] - prev[0], vy = h[1] - prev[1];
    prev[0] = h[0]; prev[1] = h[1];
    if (init && vx * vx + vy * vy < 100.0f * 100.0f) {   /* ignore teleports */
        vel[0] += (vx - vel[0]) * 0.1f;
        vel[1] += (vy - vel[1]) * 0.1f;
    }
    const int moving = vel[0] * vel[0] + vel[1] * vel[1] > 4.0f * 4.0f;   /* over ~2.4 m/s at 60 Hz */
    const float want = moving ? atan2f(vel[1], vel[0])
                              : atan2f(runtime_chase_target[1] - h[1], runtime_chase_target[0] - h[0]);
    float d = want - heading;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    if (!init) heading = want;
    else heading += d * 0.04f;
    const float c = cosf(heading), s = sinf(heading);
    const float head[3] = {h[0], h[1], h[2] + 170.0f};
    float goal[3] = {h[0] - c * ISS_CHASE_BACK, h[1] - s * ISS_CHASE_BACK, h[2] + ISS_CHASE_UP};
    const float full = sqrtf(ISS_CHASE_BACK * ISS_CHASE_BACK + (ISS_CHASE_UP - 170.0f) * (ISS_CHASE_UP - 170.0f));
    const float hit = iss_nav_ray(iss_bench_image, head, goal);
    if (hit >= 0.0f && hit < full) {
        const float u = (hit - 40.0f > 60.0f ? hit - 40.0f : 60.0f) / full;
        for (int j = 0; j < 3; ++j) goal[j] = head[j] + (goal[j] - head[j]) * u;
    }
    if (!init) { memcpy(cam, goal, sizeof(cam)); init = 1; }
    for (int j = 0; j < 3; ++j) cam[j] += (goal[j] - cam[j]) * 0.15f;
    const float look[3] = {h[0] + c * 1500.0f, h[1] + s * 1500.0f, h[2] + 120.0f};
    float f[3] = {look[0] - cam[0], look[1] - cam[1], look[2] - cam[2]};
    float len = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (len < 1e-3f) return 0;
    for (int j = 0; j < 3; ++j) f[j] /= len;
    float left[3] = {-f[1], f[0], 0.0f};
    const float ll = sqrtf(left[0] * left[0] + left[1] * left[1]);
    if (ll < 1e-4f) return 0;
    left[0] /= ll; left[1] /= ll;
    const float up[3] = {f[1] * left[2] - f[2] * left[1], f[2] * left[0] - f[0] * left[2], f[0] * left[1] - f[1] * left[0]};
    const float m[16] = {f[0], f[1], f[2], 0, left[0], left[1], left[2], 0, up[0], up[1], up[2], 0, cam[0], cam[1], cam[2], 1};
    memcpy(out, m, sizeof(m));
    return 1;
}

/* Called from the stub at every SetWorldMatrix (Windows x64 ABI on both hosts). */
static __attribute__((ms_abi, noinline)) const float *iss_bench_world(void *camera, const float *matrix, void *r13,
                                                                      uint64_t ret) {
    ++iss_bench_calls;
    unsigned char *cam = (unsigned char *)camera;
    /* The main camera: its current transform is the one the renderer's view holds. */
    if (iss_bench_main != camera && !memcmp(cam + 0x6c0, iss_bench_image + ISS_BENCH_VIEW, 64))
        iss_bench_main = camera;
    if (camera != iss_bench_main) return matrix;
    const uint32_t ms = runtime_route_ms;
    if (iss_bench_record && ms != ~0u && ms >= iss_bench_record_next) {
        iss_bench_record_next = ms + 500;
        fprintf(iss_bench_record, "%.2f %.1f %.1f %.1f %.1f %.1f %.1f\n", ms / 1000.0f, matrix[12], matrix[13],
                matrix[14], matrix[12] + 1000.0f * matrix[0], matrix[13] + 1000.0f * matrix[1],
                matrix[14] + 1000.0f * matrix[2]);
        fflush(iss_bench_record);
    }
    if (iss_bench_chase && ms != ~0u) {
        if (!iss_bench_chase_eval(iss_bench_matrix)) return matrix;
        ++iss_bench_overrides;
        return iss_bench_matrix;
    }
    if (!iss_bench_key_count || ms == ~0u) return matrix;
    iss_bench_eval(ms / 1000.0f, iss_bench_matrix);
    /* (2026-11-30) The camera object's follow target (+0xb10 Delsin's head, +0xb20 under his feet,
     * copied into the renderer's view at image+0x7f36ce0 / +0x7f36cf0) is NOT the point textures and
     * detail props stream around: moving it to the rails camera changed nothing. */
    /* where the rails camera is (position, forward), for the streaming centre hook (iss_bench_focus) */
    runtime_bench_cam[0] = iss_bench_matrix[12]; runtime_bench_cam[1] = iss_bench_matrix[13];
    runtime_bench_cam[2] = iss_bench_matrix[14]; runtime_bench_cam[3] = iss_bench_matrix[0];
    runtime_bench_cam[4] = iss_bench_matrix[1]; runtime_bench_cam[5] = 1.0f;
    /* ISS_BENCH_CTRL=1: the game camera controller (FUN at 0x14f4xx, r13) keeps its own copy of the
     * matrix it computed (r13+0x4e0..+0x51f, position +0x510) before calling SetWorldMatrix from
     * image+0x14f4f8; replace it too (test: is that what textures stream around?) */
    static int ctrl = -1;
    if (ctrl < 0) { const char *c = getenv("ISS_BENCH_CTRL"); ctrl = c && c[0] == '1'; }
    if (ctrl && ret == (uint64_t)(uintptr_t)iss_bench_image + 0x14f4fdu && (uintptr_t)r13 >= (64ull << 30)) {
        memcpy((unsigned char *)r13 + 0x4e0, iss_bench_matrix, 64);
        static int told;
        if (!told++) printf("Benchmark camera: controller %p follows the path too\n", r13), fflush(stdout);
    }
    ++iss_bench_overrides;
    return iss_bench_matrix;
}

/* World streaming centre (found 2026-11-30). The sector streamer FUN_000fd890 asks
 * FUN_00503c10(&image+0x7f111e0) where to stream: that walks a list of focus providers
 * (object+0xa0, next at +0x10) and takes the first whose virtual +0x10 (GetPosition(out)) returns
 * true; Delsin is one. The result picks the map sectors (art/cache/aN/bN/cN/dN.xpps, a grid,
 * centre and radius per sector) within reach, and the 4 nearest get their .hires.xpps (the
 * high-resolution textures and detail props). A camera flight far from him therefore stayed
 * blurry. ISS_BENCH_STREAM=1 replaces FUN_00503c10: the same walk, then, while the rails camera
 * drives the view, the camera's position instead. */
#define ISS_BENCH_FOCUS_SITE 0x503c10u
#define ISS_BENCH_FOCUS_OBJECT 0x7f111e0u
static const unsigned char iss_bench_focus_original[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53,
                                                         0x48, 0x83, 0xec, 0x18, 0x4c, 0x8b, 0x3d};
typedef float IssV4 __attribute__((vector_size(16)));
typedef unsigned char (__attribute__((sysv_abi)) *IssFocusGet)(void *self, float *out);
static uint64_t iss_bench_focus_calls, iss_bench_focus_moved;
static __attribute__((sysv_abi, noinline)) IssV4 iss_bench_focus(unsigned char *object) {
    float r[4] __attribute__((aligned(16))) = {0, 0, 0, 0};
    for (unsigned char *p = *(unsigned char **)(object + 0xa0); p; p = *(unsigned char **)(p + 0x10)) {
        float out[4] __attribute__((aligned(16))) = {0, 0, 0, 0};
        void **vtable = *(void ***)p;
        if (((IssFocusGet)vtable[2])(p, out)) { memcpy(r, out, sizeof(r)); break; }
    }
    ++iss_bench_focus_calls;
    if (object == iss_bench_image + ISS_BENCH_FOCUS_OBJECT && runtime_bench_cam[5] != 0.0f && runtime_route_ms != ~0u) {
        r[0] = runtime_bench_cam[0]; r[1] = runtime_bench_cam[1]; r[2] = runtime_bench_cam[2];
        ++iss_bench_focus_moved;
    }
    return (IssV4){r[0], r[1], r[2], r[3]};
}
static int iss_bench_focus_install(unsigned char *image, uint64_t size) {
    if (ISS_BENCH_FOCUS_SITE + sizeof(iss_bench_focus_original) > size ||
        memcmp(image + ISS_BENCH_FOCUS_SITE, iss_bench_focus_original, sizeof(iss_bench_focus_original)))
        return 0;
    unsigned char *site = image + ISS_BENCH_FOCUS_SITE;
    const uintptr_t target = (uintptr_t)&iss_bench_focus;
    site[0] = 0x48; site[1] = 0xb8; memcpy(site + 2, &target, 8); /* mov rax, imm64 */
    site[10] = 0xff; site[11] = 0xe0;                               /* jmp rax */
    return 1;
}

/* Stub: entry rsp is 8 mod 16 (we arrive by jmp from a call). Save flags, the volatile GPRs and
 * xmm0-15; call the helper (rcx = camera, rdx = matrix); its result replaces the saved rsi; restore;
 * replay the 17 stolen bytes (they read [rsi], write [rdi]) and jump back. */
static unsigned iss_bench_build_stub(unsigned char *out, uintptr_t helper, uintptr_t resume) {
    unsigned n = 0;
    static const unsigned char save[] = {0x9c, 0x50, 0x51, 0x52, 0x56, 0x57, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,
                                         0x48, 0x81, 0xec, 0x28, 0x01, 0x00, 0x00}; /* sub rsp, 0x128 */
    memcpy(out + n, save, sizeof(save)); n += sizeof(save);
    for (unsigned i = 0; i < 16; ++i) { /* movdqu [rsp+0x20+16*i], xmm_i */
        out[n++] = 0xf3; if (i >= 8) out[n++] = 0x44;
        out[n++] = 0x0f; out[n++] = 0x7f; out[n++] = (unsigned char)(0x84 + 8 * (i % 8)); out[n++] = 0x24;
        const uint32_t disp = 0x20 + i * 16; memcpy(out + n, &disp, 4); n += 4;
    }
    /* mov rcx,rdi; mov rdx,rsi; mov r8,r13 (the caller's object, e.g. the camera controller);
     * mov r9,[rsp+0x178] (the return address into the caller); mov rax,imm64 */
    static const unsigned char args[] = {0x48, 0x89, 0xf9, 0x48, 0x89, 0xf2, 0x4d, 0x89, 0xe8,
                                         0x4c, 0x8b, 0x8c, 0x24, 0x78, 0x01, 0x00, 0x00, 0x48, 0xb8};
    memcpy(out + n, args, sizeof(args)); n += sizeof(args);
    memcpy(out + n, &helper, 8); n += 8;
    static const unsigned char call[] = {0xff, 0xd0, 0x48, 0x89, 0x84, 0x24, 0x50, 0x01, 0x00, 0x00}; /* call rax; mov [rsp+0x150], rax (saved rsi) */
    memcpy(out + n, call, sizeof(call)); n += sizeof(call);
    for (unsigned i = 0; i < 16; ++i) { /* movdqu xmm_i, [rsp+0x20+16*i] */
        out[n++] = 0xf3; if (i >= 8) out[n++] = 0x44;
        out[n++] = 0x0f; out[n++] = 0x6f; out[n++] = (unsigned char)(0x84 + 8 * (i % 8)); out[n++] = 0x24;
        const uint32_t disp = 0x20 + i * 16; memcpy(out + n, &disp, 4); n += 4;
    }
    static const unsigned char restore[] = {0x48, 0x81, 0xc4, 0x28, 0x01, 0x00, 0x00, 0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59,
                                            0x41, 0x58, 0x5f, 0x5e, 0x5a, 0x59, 0x58, 0x9d};
    memcpy(out + n, restore, sizeof(restore)); n += sizeof(restore);
    memcpy(out + n, iss_bench_original, ISS_BENCH_STOLEN); n += ISS_BENCH_STOLEN;
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(out + n, jump, 6); n += 6;
    memcpy(out + n, &resume, 8); n += 8;
    return n;
}
static void iss_bench_build_jump(unsigned char *site, uintptr_t stub) {
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(site, jump, 6);
    memcpy(site + 6, &stub, 8);
    memset(site + 14, 0x90, ISS_BENCH_STOLEN - 14);
}
static void iss_bench_report(void) {
    printf("Benchmark camera: %llu SetWorldMatrix calls, %llu replaced by the path\n",
           (unsigned long long)iss_bench_calls, (unsigned long long)iss_bench_overrides);
    if (iss_bench_focus_calls)
        printf("Benchmark camera: streaming centre asked %llu times, %llu moved to the camera\n",
               (unsigned long long)iss_bench_focus_calls, (unsigned long long)iss_bench_focus_moved);
}
#endif
