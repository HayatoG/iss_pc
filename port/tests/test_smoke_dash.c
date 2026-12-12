/* Unlimited Smoke Dash (runtime_smoke_dash.c): policy, admission and the store itself on a fake controller.
 * No game code: the admission test only checks rejections; the store test bypasses admission explicitly. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
static int smoke_test_preference=-1;
int tlggpu_smoke_dash_preference(void){return smoke_test_preference;}
#include "../src/runtime_smoke_dash.c"
static void *map_at(uint64_t address, size_t size) {
#ifdef _WIN32
    return VirtualAlloc((void *)(uintptr_t)address, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void *p = mmap((void *)(uintptr_t)address, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if ((uintptr_t)p != address) { munmap(p, size); return NULL; } /* hint not honoured: skip the store test */
    return p;
#endif
}
int main(void) {
    const uint64_t hs = 0x1000000000ull;
    atomic_store(&sd_choice,0);sd_try_preference();assert(atomic_load(&sd_choice)==0);
    smoke_test_preference=1;sd_try_preference();assert(atomic_load(&sd_choice)==2);
    runtime_smoke_dash_set_enabled(0);sd_try_preference();assert(atomic_load(&sd_choice)==1);
    atomic_store(&sd_choice,0);smoke_test_preference=-1;
    /* policy truth table */
    for (int e = 0; e < 2; ++e) for (int s = 0; s < 2; ++s) for (uint32_t fam = 0; fam < 5; ++fam)
        for (uint32_t paused = 0; paused < 2; ++paused) for (uint32_t c = 0; c < 12; ++c) {
            const int want = e && s && fam == SD_SMOKE && !paused && c >= 1 && c <= 8;
            assert(sd_should_reset(e, s, hs, fam, paused, c) == want);
        }
    assert(!sd_should_reset(1, 1, 0, SD_SMOKE, 0, 1));                 /* no controller */
    assert(!sd_should_reset(1, 1, 0x7ff000000000ull, SD_SMOKE, 0, 1)); /* not a guest pointer */
    /* admission rejects: no image, image too small, different bytes */
    assert(!sd_signatures(NULL, 0));
    static unsigned char small[0x100];
    assert(!sd_signatures(small, sizeof small));
    const size_t size = PW_PAUSE_COUNTER + 16;
    unsigned char *image = calloc(1, size);
    assert(image && !sd_signatures(image, size));
    assert(sd_fnv((const unsigned char *)"", 0) == 14695981039346656037ull);
    /* attach on non-matching code: unavailable, and the tick never writes */
    runtime_smoke_dash_attach(image, size);
    assert(runtime_smoke_dash_status() == 0);
    unsigned char *g = map_at(hs, 0x2000);
    if (!g) { puts("SKIP store test: guest-range address unavailable"); return 0; }
    memcpy(image + SD_HERO_SKILL, &hs, 8);
    uint32_t smoke = SD_SMOKE, neon = 0, not_paused = 0, paused = 1, two = 2, nine = 9;
    memcpy(image + SD_ATTRIBUTES + 0xe4, &smoke, 4); memcpy(image + PW_PAUSE_COUNTER, &not_paused, 4);
    memcpy(g + SD_AIR_COUNT, &two, 4);
    runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 2);  /* unavailable: untouched */
    /* store path (admission bypassed for the test only) */
    sd_image = image; atomic_store(&sd_supported, 1);
    runtime_smoke_dash_set_enabled(0); runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 2); /* off */
    assert(runtime_smoke_dash_status() == 1);
    runtime_smoke_dash_set_enabled(1); assert(runtime_smoke_dash_status() == 2);
    runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 0);   /* Smoke: budget restored */
    memcpy(g + SD_AIR_COUNT, &two, 4); memcpy(image + SD_ATTRIBUTES + 0xe4, &neon, 4);
    runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 2);   /* Neon: never touched */
    memcpy(image + SD_ATTRIBUTES + 0xe4, &smoke, 4); memcpy(image + PW_PAUSE_COUNTER, &paused, 4);
    runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 2);   /* paused: untouched */
    memcpy(image + PW_PAUSE_COUNTER, &not_paused, 4); memcpy(g + SD_AIR_COUNT, &nine, 4);
    runtime_smoke_dash_tick(); assert(*(uint32_t *)(g + SD_AIR_COUNT) == 9);   /* not a sane counter: untouched */
    for (unsigned i = 0; i < 0x2000; i += 4) if (i != SD_AIR_COUNT) assert(*(uint32_t *)(g + i) == 0); /* one field only */
    puts("test_smoke_dash: PASSED");
    return 0;
}
