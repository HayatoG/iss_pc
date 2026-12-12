#include "iss_gameplay.h"
#include "iss_karma.h"
#include "iss_power_wheel.h"
#include "iss_smoke_dash_api.h"
#include <stdatomic.h>
/* Held Smoke traversal (runtime_smoke_traversal.c): weak, so unit tests that link only this dispatcher run without it. */
extern void runtime_smoke_traversal_tick(void) __attribute__((weak));
extern void runtime_smoke_traversal_invalidate(void) __attribute__((weak));
static atomic_int available,reset_pending;
static atomic_flag dispatching=ATOMIC_FLAG_INIT;
void (*volatile runtime_gameplay_extra_tick)(void);
void runtime_gameplay_set_available(int value){atomic_store(&available,!!value);}
const char *runtime_gameplay_problem(void){
 if(!atomic_load(&available))return "Shared verified gameplay hook unavailable; see startup log.";
 return atomic_load(&reset_pending)?"Save reload pending on the game thread.":"";
}
void __attribute__((ms_abi)) runtime_gameplay_tick(void){
 if(!atomic_load(&available)||atomic_flag_test_and_set(&dispatching))return;
 int resets_applied=0;
 if(atomic_exchange(&reset_pending,0)){
  runtime_power_wheel_load_begin();
  runtime_karma_load_begin();
  resets_applied=1;
  goto done; /* publish fresh observations on the next game update */
 }
 runtime_power_wheel_tick();
 if(atomic_load(&reset_pending))goto done;
 runtime_smoke_dash_tick(); /* own peer: independent of the Wheel, Karma and the Concrete callback */
 if(atomic_load(&reset_pending))goto done;
 if(runtime_gameplay_extra_tick)runtime_gameplay_extra_tick();
 if(atomic_load(&reset_pending))goto done;
 runtime_karma_tick();
 done:
 /* held Smoke traversal last, never in the update that applies a save reset */
 if(!resets_applied&&!atomic_load(&reset_pending)&&runtime_smoke_traversal_tick)runtime_smoke_traversal_tick();
 atomic_flag_clear(&dispatching);
}
void runtime_gameplay_load_begin(void){
 /* Save I/O can be on another thread or nested inside a guest transaction.
  * Do not reset a resource bank or wait for a guest transaction from that context. */
 if(runtime_smoke_traversal_invalidate)runtime_smoke_traversal_invalidate();
 atomic_store(&reset_pending,1);
}
