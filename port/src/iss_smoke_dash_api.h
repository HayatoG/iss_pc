/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional Unlimited Smoke Dash: the entry points (air dashes: iss_smoke_dash.h, runtime_smoke_dash.c; held
 * traversal: runtime_smoke_traversal.c, iss_smoke_native_plan.h). */
#ifndef ISS_SMOKE_DASH_API_H
#define ISS_SMOKE_DASH_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void runtime_smoke_dash_attach(unsigned char *image, uint64_t size);
void runtime_smoke_dash_tick(void);
/* 0 unavailable (not Second Son 1.07 / code differs), 1 available and off, 2 on. */
int runtime_smoke_dash_status(void);
/* Live preference only; no guest calls or writes on the UI thread. */
void runtime_smoke_dash_set_enabled(int enabled);
/* Held traversal: attach after the gameplay hooks are verified (Second Son 1.07 only); fails closed. */
void runtime_smoke_traversal_attach(unsigned char *image, uint64_t size);
#ifdef __cplusplus
}
#endif
#endif
