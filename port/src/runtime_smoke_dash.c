/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional Unlimited Smoke Dash: see iss_smoke_dash.h for the evidence and the exact behaviour.
 * Runs as its own peer in the shared gameplay batch (runtime_gameplay.c); independent of the Power Wheel and
 * the Karma switcher, never the Concrete extra callback. Attached only for Second Son 1.07 (probe.c,
 * install_iss_gameplay), never for First Light. Default off: the saved F1 setting (tlg.ini iss_unlimited_smoke_dash)
 * decides; ISS_UNLIMITED_SMOKE_DASH=1/0 overrides it at startup. The held traversal (runtime_smoke_traversal.c)
 * follows the same setting through runtime_smoke_dash_status(). */
#include "iss_smoke_dash.h"
#include "power_wheel_gameplay.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned char *sd_image;
static atomic_int sd_supported;
/* 0 pending startup configuration, 1 off, 2 on. One atomic prevents load/UI races. */
static atomic_int sd_choice;
extern int tlggpu_smoke_dash_preference(void); /* -1 until settings Load completes */
static void sd_try_preference(void){
    if(atomic_load(&sd_choice))return;
    const int pref=tlggpu_smoke_dash_preference();
    int pending=0;
    if(pref>=0 && atomic_compare_exchange_strong(&sd_choice,&pending,pref?2:1) && atomic_load(&sd_supported))
        printf("Unlimited Smoke Dash: saved preference %s\n",pref?"on":"off");
}
void runtime_smoke_dash_set_enabled(int enabled){atomic_store(&sd_choice,enabled?2:1);}
static atomic_uint sd_resets;

void runtime_smoke_dash_attach(unsigned char *image, uint64_t size) {
    const char *opt = getenv("ISS_UNLIMITED_SMOKE_DASH");
    const int want = opt && !strcmp(opt, "1");
    const int ok = sd_signatures(image, size) && pw_pause_signature(image, (size_t)size);
    sd_image = ok ? image : NULL;
    atomic_store(&sd_supported, ok);
    int pending=0;
    if(opt)atomic_compare_exchange_strong(&sd_choice,&pending,want?2:1);
    else sd_try_preference();
    printf("Unlimited Smoke Dash: %s\n", !ok ? "unavailable (code differs from the verified 1.07 executable)"
                                       : atomic_load(&sd_choice)==2 ? "on (air-dash budget kept at the first dash while Smoke is active)"
                                              : atomic_load(&sd_choice)==0 ? "available, configuration pending" : "available, off");
}
int runtime_smoke_dash_status(void) {
    return !atomic_load(&sd_supported) ? 0 : atomic_load(&sd_choice)==2 ? 2 : 1;
}
void runtime_smoke_dash_tick(void) {
    if (!sd_image) return;
    sd_try_preference();
    if (atomic_load(&sd_choice)!=2) return;
    uint64_t hs = 0; uint32_t family = 0, paused = 1, count = 0;
    memcpy(&hs, sd_image + SD_HERO_SKILL, 8);
    memcpy(&family, sd_image + SD_ATTRIBUTES + 0xe4, 4);
    memcpy(&paused, sd_image + PW_PAUSE_COUNTER, 4);
    if (!sd_guest_pointer(hs)) return;
    volatile uint32_t *slot = (volatile uint32_t *)(uintptr_t)(hs + SD_AIR_COUNT);
    count = *slot;
    if (!sd_should_reset(1, 1, hs, family, paused, count)) return;
    *slot = 0; /* aligned 32-bit store: the value the landing code itself writes */
    const unsigned n = atomic_fetch_add(&sd_resets, 1) + 1;
    if (n <= 3 || n % 100 == 0) printf("Unlimited Smoke Dash: air-dash budget restored (%u)\n", n);
}
