/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Benchmark: fixed random seeds (CUSA00223 1.07, 2026-11-29), so a benchmark run repeats what the
 * game decides at random (TLG_BENCH_SEED=<number>, applied when the route starts at gameplay).
 *
 * The game's own code has no random generator; all its randomness (the script VM's random pick,
 * array picks and shuffles: 7 call sites) goes through the game's libc.prx rand(), a 64-bit LCG
 * (s = s * 0x5851f42d4c957f2d + 1, result (s >> 32) & 0x3fffffff) whose state is one u64 at image
 * +0x808cdb0 (libc linked at +0x7fb0000: out/link.json). srand() is only called once, by the UUID
 * generator (eboot 0x4780), from the wall clock, guarded by the byte at image+0xe0b592: setting it
 * keeps a later first UUID from reseeding. Audio (Wwise) has its own LCG (s * 214013 + 2531011),
 * state u32 at image+0x7fa3ee0, seeded with time() when the audio thread starts (eboot 0x8571b9).
 * Found by static analysis of the eboot and libc.prx (see the benchmark README). Every write is
 * guarded by the bytes of the code that uses that state, so another build is left alone. */
#ifndef ISS_BENCH_SEED_H
#define ISS_BENCH_SEED_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ISS_SEED_LIBC_RAND 0x7ffbba0u   /* rand() in the linked libc.prx */
#define ISS_SEED_LIBC_SRAND 0x7ffbc20u  /* srand() */
#define ISS_SEED_LIBC_STATE 0x808cdb0u  /* u64 state of rand() */
#define ISS_SEED_UUID_ONCE 0xe0b592u    /* byte: the UUID generator already called srand() */
#define ISS_SEED_WWISE_SITE 0x8571b9u   /* xor edi,edi; call time; lea rcx,[state]; mov [rcx],eax */
#define ISS_SEED_WWISE_STATE 0x7fa3ee0u /* u32 state of Wwise's LCG */

static const unsigned char iss_seed_rand_code[17] = {
    0x48, 0x8d, 0x0d, 0x09, 0x12, 0x09, 0x00,                        /* lea rcx, [state] */
    0x48, 0xb8, 0x2d, 0x7f, 0x95, 0x4c, 0x2d, 0xf4, 0x51, 0x58};     /* movabs rax, multiplier */
static const unsigned char iss_seed_srand_code[12] = {
    0x48, 0x8d, 0x0d, 0x89, 0x11, 0x09, 0x00, 0x89, 0xf8, 0x48, 0x89, 0x01};
static const unsigned char iss_seed_wwise_code[16] = {
    0x31, 0xff, 0xe8, 0xd0, 0xed, 0x12, 0x00, 0x48, 0x8d, 0x0d, 0x19, 0xcd, 0x74, 0x07, 0x89, 0x01};

/* Applies the seed; returns how many generators were seeded (0: the code did not match). */
static int iss_bench_seed(unsigned char *image, uint64_t seed) {
    if (!image) return 0;
    int done = 0;
    if (!memcmp(image + ISS_SEED_LIBC_RAND, iss_seed_rand_code, sizeof(iss_seed_rand_code)) &&
        !memcmp(image + ISS_SEED_LIBC_SRAND, iss_seed_srand_code, sizeof(iss_seed_srand_code))) {
        const uint64_t state = (uint32_t)seed; /* as srand(seed) stores it */
        memcpy(image + ISS_SEED_LIBC_STATE, &state, 8);
        image[ISS_SEED_UUID_ONCE] = 1;
        ++done;
    }
    if (!memcmp(image + ISS_SEED_WWISE_SITE, iss_seed_wwise_code, sizeof(iss_seed_wwise_code))) {
        const uint32_t state = (uint32_t)(seed * 2654435761u);
        memcpy(image + ISS_SEED_WWISE_STATE, &state, 4);
        ++done;
    }
    printf("Benchmark seed: %llu applied to %d of 2 random generators (game libc rand, Wwise audio)\n",
           (unsigned long long)seed, done);
    fflush(stdout);
    return done;
}
#endif
