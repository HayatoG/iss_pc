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

/* At load (the image is still writable): the character cap. Returns 1 when patched. */
static inline int iss_bench_density_patch(unsigned char *image, uint64_t size) {
    if (ISS_DENSITY_CAP_SITE + 5 > size || memcmp(image + ISS_DENSITY_CAP_SITE, iss_density_cap_code, 5)) return 0;
    const uint32_t cap = ISS_DENSITY_CAP;
    memcpy(image + ISS_DENSITY_CAP_SITE + 1, &cap, 4);
    return 1;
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
        int live = 0;
        for (int i = 0; i < 9; ++i) {
            iss_density_scale((int *)(t + 0xf0 + 0x20 * i), &iss_density_scheme[i], traffic_m);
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
