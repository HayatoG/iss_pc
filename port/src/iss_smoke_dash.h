/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional Unlimited Smoke Dash, part 1: unlimited air dashes (inFAMOUS Second Son 1.07). Off by default.
 *
 * Runtime evidence (read-only observer, manual and scripted runs on legitimate 13/44/100 % saves):
 * a Smoke Dash is the hero skill controller's state 9, started by the script binding 0x1c500 through the
 * controller's dash-start method (wrapper 0x214790: SetState 0 then 9). The behaviour script lets a dash that
 * starts IN THE AIR happen only while script counter slot 25 of the controller (hs+0xa78+25*4 = hs+0xadc) is
 * below 2; it raises the slot through the generic setter 0x31a4e0 (called from the script VM at 0x1b2636) right
 * before each air dash, and the state code zeroes it on landing (0x202294). Ground dashes do not use it. The
 * separate ~0.65 s re-dash lockout after any dash ends is not this counter and is kept.
 *
 * The mod: while Smoke is the active power and the game is not paused, a slot-25 value of 1..8 is put back to 0
 * on the next game update, so every air dash is taken as the first one. Dash start/end, speed, duration,
 * effects, collision, the lockout, landing, energy, missiles and upgrades stay the game's own; Neon, Video and
 * Concrete are never touched (the store only happens with Smoke active). */
#ifndef ISS_SMOKE_DASH_H
#define ISS_SMOKE_DASH_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SD_HERO_SKILL 0x1d0cfe0u   /* hero skill controller pointer (iss_bench_actions.h, power wheel) */
#define SD_ATTRIBUTES 0xefacf8u    /* +0xe4: active power's native family (Smoke 1, Neon 0, Video 3, Concrete 4) */
#define SD_AIR_COUNT 0xadcu        /* script counter slot 25: hs + 0xa78 + 25 * 4 */
#define SD_SMOKE 1u
#define SD_MAX_SANE 8u

typedef struct { uint32_t start, size; uint64_t fnv; } SdPin;
/* FNV-1a 64 of the exact US 1.07 code the decision depends on (ELF b3afd173...). EU 1.07 runs the same code. */
static const SdPin sd_pins[] = {
    {0x31a4cau, 64u, 0x0d3118a7342cf4e5ull}, /* counter setter: mov [rdi+rax*4+0xa78],edx */
    {0x1b2616u, 64u, 0x858394b9349c9530ull}, /* script VM native call that raises the counter */
    {0x202274u, 64u, 0x5e40afa27eb31b46ull}, /* state code that zeroes it on landing */
    {0x214790u, 64u, 0x185b27b259613c35ull}, /* dash-start wrapper (SetState 0, 9) */
    {0x1c500u, 78u, 0x22844c0948834449ull},  /* script binding calling the dash start */
};

static inline uint64_t sd_fnv(const unsigned char *p, size_t n) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
/* 1 when every pinned range is inside the image and byte-identical to the analysed code. */
static inline int sd_signatures(const unsigned char *image, uint64_t size) {
    if (!image) return 0;
    for (size_t i = 0; i < sizeof(sd_pins) / sizeof(sd_pins[0]); ++i) {
        const SdPin *p = &sd_pins[i];
        if (p->start > size || p->size > size - p->start || sd_fnv(image + p->start, p->size) != p->fnv) return 0;
    }
    return 1;
}
static inline int sd_guest_pointer(uint64_t p) { return p >= 0x1000000000ull && p < 0x10000000000ull; }
/* The whole policy: reset only a sane, non-zero counter, only with Smoke active, only when not paused. */
static inline int sd_should_reset(int enabled, int supported, uint64_t hs, uint32_t family, uint32_t paused, uint32_t count) {
    return enabled && supported && sd_guest_pointer(hs) && family == SD_SMOKE && !paused && count >= 1 && count <= SD_MAX_SANE;
}

#include "iss_smoke_dash_api.h"
#endif
