/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Benchmark stress: more pedestrians, traffic and parked cars (CUSA00223 1.07, 2026-11-29).
 * TLG_BENCH_DENSITY=<multiplier> (e.g. 2 or 3). Found by static analysis of the eboot (the
 * script property table at 0xd10e40, entries of 0x60 bytes: hash, type, field offset, name):
 *
 *   Pedestrians, CPedSpawner, instance qword at image+0x7d43f60. Its per-frame update (0x40d460)
 *   wants round(pedMax[level] * ratio) peds, ratio = the float at +0xec or +0xf0 (both 1.0; the
 *   script's SET_PED_MAX_RATIO writes them), clamped to 80 - the other characters (mov ecx,0x50 at
 *   0x40da9a) and to its 128-slot pool (+0x290, 0x40 bytes each; live: non-null +0x2c8+i*0x40).
 *   pedMax is level data at (spawner+0x28)+0x90 (7 ints; level 1 normally, 6 with a flag).
 *   Traffic, CTrafficManager, instance qword at image+0x7f78ed8: 9 vehicle schemes at +0xf0+i*0x20,
 *   int max at +0 (set by the script's SET_VEHICLE_SCHEME) and int live at +4; the target is the
 *   sum of the maxes. Its vehicle array grows on demand.
 *   Parked cars, CParkedAutoManager, instance qword at image+0x7d43f48: AUTO_MAX int at +0x1c8.
 *
 * The 80-character cap becomes 192 (a code patch at load, iss_bench_density_patch). Every frame
 * (iss_bench_density_frame, from the pad sampling on the game thread) the ratios are set, capped so
 * the wanted peds fit the pool, and the traffic and parked maxima are multiplied: a value the game
 * changed since our last write is its new base. */
#ifndef ISS_BENCH_DENSITY_H
#define ISS_BENCH_DENSITY_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ISS_DENSITY_PED_SPAWNER 0x7d43f60u
#define ISS_DENSITY_TRAFFIC 0x7f78ed8u
#define ISS_DENSITY_PARKED 0x7d43f48u
#define ISS_DENSITY_CAP_SITE 0x40da9au /* b9 50 00 00 00: mov ecx, 80 */
#define ISS_DENSITY_CAP 0xc0u          /* 192 characters */

static const unsigned char iss_density_cap_code[5] = {0xb9, 0x50, 0x00, 0x00, 0x00};

/* The spawn job (0x398c20) places new sidewalk peds from an area budget of only half the wanted
 * count: vmulss xmm0, [0xaab534] (0.5) at 0x40df2d, stored to +0x6400. A NOP makes it the whole
 * count (0xaab534 is a shared constant, so the instruction is patched, not the constant). */
#define ISS_DENSITY_HALF_SITE 0x40df2du
static const unsigned char iss_density_half_code[8] = {0xc5, 0xfa, 0x59, 0x05, 0xff, 0xd5, 0x69, 0x00};
static const unsigned char iss_density_nop8[8] = {0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00};
/* Each sidewalk area holds at most (int)(k * its visible weight) peds, k the float at image
 * +0x1d37090 (0.005, set by the static initializer 0x399bd0, read only at 0x398fcd). */
#define ISS_DENSITY_AREA_K 0x1d37090u
#define ISS_DENSITY_AREA_K_DEFAULT 0.005f

/* At load (the image is still writable): the character cap and the half budget. Returns how many
 * of the two were patched. */
static inline int iss_bench_density_patch(unsigned char *image, uint64_t size) {
    int done = 0;
    if (ISS_DENSITY_CAP_SITE + 5 <= size && !memcmp(image + ISS_DENSITY_CAP_SITE, iss_density_cap_code, 5)) {
        const uint32_t cap = ISS_DENSITY_CAP;
        memcpy(image + ISS_DENSITY_CAP_SITE + 1, &cap, 4);
        ++done;
    }
    if (ISS_DENSITY_HALF_SITE + 8 <= size && !memcmp(image + ISS_DENSITY_HALF_SITE, iss_density_half_code, 8)) {
        memcpy(image + ISS_DENSITY_HALF_SITE, iss_density_nop8, 8);
        ++done;
    }
    return done;
}

/* Traffic room (2026-11-30): the traffic manager's activation (0x545080) sums the nine scheme
 * maxima into r14d (0x5450a7..0x5450e7) and sizes its vehicle array (+0x2c0, capacity +0x2d0) and
 * the +0x2d8 list from it once. Raising the maxima later made the spawn path grow the array while
 * the per-frame traffic job kept the old pointer (crash at 0x5501f2). The stub multiplies that sum
 * by K (at least 64) at activation, so the array never has to grow: it replaces
 * add r14d,[r12+0x1f0] + cmp dword [r12+0x270],0x1f (17 bytes) with an absolute jump, replays both
 * (the cmp last, for the jg at 0x5450f8) and jumps back. */
#define ISS_DENSITY_TRAFFIC_SITE 0x5450e7u
#define ISS_DENSITY_TRAFFIC_STOLEN 17u
static const unsigned char iss_density_traffic_code[17] = {0x45, 0x03, 0xb4, 0x24, 0xf0, 0x01, 0x00, 0x00, 0x41,
                                                           0x83, 0xbc, 0x24, 0x70, 0x02, 0x00, 0x00, 0x1f};
static inline int iss_bench_traffic_signature(const unsigned char *image, uint64_t size) {
    return ISS_DENSITY_TRAFFIC_SITE + 17 <= size && !memcmp(image + ISS_DENSITY_TRAFFIC_SITE, iss_density_traffic_code, 17);
}
static inline unsigned iss_bench_traffic_stub(unsigned char *out, uint32_t k, uintptr_t resume) {
    unsigned n = 0;
    memcpy(out + n, iss_density_traffic_code, 8); n += 8;                 /* add r14d, [r12+0x1f0] */
    out[n++] = 0x45; out[n++] = 0x69; out[n++] = 0xf6;                    /* imul r14d, r14d, k */
    memcpy(out + n, &k, 4); n += 4;
    static const unsigned char at_least[] = {0x41, 0x83, 0xfe, 0x40,      /* cmp r14d, 64 */
                                             0x7d, 0x06,                  /* jge +6 */
                                             0x41, 0xbe, 0x40, 0, 0, 0};  /* mov r14d, 64 */
    memcpy(out + n, at_least, sizeof(at_least)); n += sizeof(at_least);
    memcpy(out + n, iss_density_traffic_code + 8, 9); n += 9;             /* cmp dword [r12+0x270], 0x1f */
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};         /* jmp [rip+0] (flags kept) */
    memcpy(out + n, jump, 6); n += 6;
    memcpy(out + n, &resume, 8); n += 8;
    return n;
}
static inline void iss_bench_traffic_jump(unsigned char *site, uintptr_t stub) {
    static const unsigned char jump[] = {0xff, 0x25, 0, 0, 0, 0};
    memcpy(site, jump, 6);
    memcpy(site + 6, &stub, 8);
    memset(site + 14, 0x90, ISS_DENSITY_TRAFFIC_STOLEN - 14);
}

typedef struct { int base, written; } IssDensityValue;
static IssDensityValue iss_density_scheme[9] __attribute__((unused)), iss_density_parked __attribute__((unused));
static int iss_density_peds __attribute__((unused)), iss_density_cars __attribute__((unused)),
    iss_density_wanted __attribute__((unused));

static inline uint64_t iss_density_ptr(unsigned char *image, uint32_t at) {
    uint64_t p;
    memcpy(&p, image + at, 8);
    return p >= 0x10000 ? p : 0;
}
/* A game value scaled by m; the game's own changes become the new base. */
static inline void iss_density_scale(int *field, IssDensityValue *v, float m) {
    if (*field != v->written) v->base = *field;
    const int want = (int)((float)v->base * m + 0.5f);
    *field = want;
    v->written = want;
}

/* m: pedestrians and parked cars; traffic: the moving traffic schemes (separate: scaling them
 * crashed the traffic code at 0x5501f2 on 2026-11-29, still under investigation; 0 leaves them). */
static inline void iss_bench_density_frame(unsigned char *image, float m, float traffic_m) {
    if (!image) return;
    const uint64_t peds = m > 0.0f ? iss_density_ptr(image, ISS_DENSITY_PED_SPAWNER) : 0;
    if (peds) {
        unsigned char *s = (unsigned char *)(uintptr_t)peds;
        float ratio = m;
        const uint64_t data = *(uint64_t *)(s + 0x28);
        if (data >= 0x10000) {
            /* The level the update uses (0x40d460): 6 when the int at image+0x1d208e0+0x50 is set,
             * else 1, lowered by the current mission's PED_DENSITY (mission+0x160, if >= 0; the
             * mission is the qword at image+0x7f10da0+8). The heavy save's table is 0 20 0 20 40 60
             * 80: level 1 wants 20, so 3x wants 60. Capped so the wanted peds fit the 128 slots. */
            int level = *(int *)(image + 0x1d208e0 + 0x50) ? 6 : 1;
            const uint64_t mission = *(uint64_t *)(image + 0x7f10da0 + 8);
            if (mission >= 0x10000) {
                const int d = *(int *)(uintptr_t)(mission + 0x160);
                if (d >= 0 && d < level) level = d;
            }
            const int base = *(int *)(uintptr_t)(data + 0x90 + 4 * level);
            if (base > 0 && base < 1000 && ratio * (float)base > 128.0f) ratio = 128.0f / (float)base;
        }
        memcpy(s + 0xec, &ratio, 4);
        memcpy(s + 0xf0, &ratio, 4);
        /* the per-area cap, scaled with the ratio (only over the game's own value) */
        float k;
        memcpy(&k, image + ISS_DENSITY_AREA_K, 4);
        if (k > 0.0f && k < 1.0f) {
            k = ISS_DENSITY_AREA_K_DEFAULT * (m > 1.0f ? m : 1.0f);
            memcpy(image + ISS_DENSITY_AREA_K, &k, 4);
        }
        int live = 0;
        for (int i = 0; i < 128; ++i) if (*(uint64_t *)(s + 0x2c8 + 0x40 * i)) ++live;
        iss_density_peds = live;
        iss_density_wanted = *(int *)(s + 0x63fc);
        static unsigned calls;
        if (calls++ % 300 == 0 && data >= 0x10000) {
            const int *t = (const int *)(uintptr_t)(data + 0x90);
            printf("Benchmark density: peds live %d, wanted %d, others %d, ramp %d, ratio %.2f, "
                   "table %d %d %d %d %d %d %d\n", live, iss_density_wanted, *(int *)(s + 0x6328),
                   *(int *)(s + 0x632c), ratio, t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
            fflush(stdout);
        }
    }
    const uint64_t traffic = traffic_m > 0.0f ? iss_density_ptr(image, ISS_DENSITY_TRAFFIC) : 0;
    if (traffic) {
        unsigned char *t = (unsigned char *)(uintptr_t)traffic;
        /* the scaled maxima must fit the vehicle array reserved at activation (capacity +0x2d0,
         * K times the game's sum with the activation stub): growing it crashes the traffic job */
        const int capacity = *(int *)(t + 0x2d0);
        int base_sum = 0;
        for (int i = 0; i < 9; ++i) {
            int *field = (int *)(t + 0xf0 + 0x20 * i);
            if (*field != iss_density_scheme[i].written) iss_density_scheme[i].base = *field;
            base_sum += iss_density_scheme[i].base;
        }
        float scale = traffic_m;
        if (capacity > 0 && base_sum > 0 && (float)base_sum * scale > (float)capacity)
            scale = (float)capacity / (float)base_sum;
        if (scale < 1.0f) scale = 1.0f;
        int live = 0;
        for (int i = 0; i < 9; ++i) {
            int *field = (int *)(t + 0xf0 + 0x20 * i);
            const int want = (int)((float)iss_density_scheme[i].base * scale);
            *field = want;
            iss_density_scheme[i].written = want;
            live += *(int *)(t + 0xf4 + 0x20 * i);
        }
        iss_density_cars = live;
    }
    const uint64_t parked = m > 0.0f ? iss_density_ptr(image, ISS_DENSITY_PARKED) : 0;
    if (parked) iss_density_scale((int *)(uintptr_t)(parked + 0x1c8), &iss_density_parked, m);
}

/* Live counts for the benchmark panel (also without TLG_BENCH_DENSITY). */
static inline void iss_bench_density_counts(unsigned char *image, char *out, size_t size) {
    out[0] = 0;
    if (!image) return;
    const uint64_t peds = iss_density_ptr(image, ISS_DENSITY_PED_SPAWNER);
    const uint64_t traffic = iss_density_ptr(image, ISS_DENSITY_TRAFFIC);
    int p = 0, c = 0;
    if (peds) {
        unsigned char *s = (unsigned char *)(uintptr_t)peds;
        for (int i = 0; i < 128; ++i) if (*(uint64_t *)(s + 0x2c8 + 0x40 * i)) ++p;
    }
    if (traffic)
        for (int i = 0; i < 9; ++i) c += *(int *)(uintptr_t)(traffic + 0xf4 + 0x20 * i);
    snprintf(out, size, "pedestrians %d, cars %d", p, c);
}
#endif
