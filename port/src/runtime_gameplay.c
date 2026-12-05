#include "iss_gameplay.h"
#include "iss_karma.h"
#include "iss_power_wheel.h"
#include <stdatomic.h>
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
 if(atomic_exchange(&reset_pending,0)){
  runtime_power_wheel_load_begin();
  runtime_karma_load_begin();
  goto done; /* publish fresh observations on the next game update */
 }
 runtime_power_wheel_tick();
 if(atomic_load(&reset_pending))goto done;
 if(runtime_gameplay_extra_tick)runtime_gameplay_extra_tick();
 if(atomic_load(&reset_pending))goto done;
 runtime_karma_tick();
 done: atomic_flag_clear(&dispatching);
}
void runtime_gameplay_load_begin(void){
 /* Save I/O can be on another thread or nested inside a guest transaction.
  * Do not reset a resource bank or wait for a guest transaction from that context. */
 atomic_store(&reset_pending,1);
}
