#include <assert.h>
#include "../src/runtime_gameplay.c"
static int ks,ps,ke,pe,kerr,perr,kt,pt,kl,pl,nested,load_in_power;
void runtime_power_wheel_tick(void){
 if(ps&&pe&&!perr)++pt;
 if(nested){nested=0;runtime_gameplay_tick();}
 if(load_in_power){load_in_power=0;runtime_gameplay_load_begin();}
}
void __attribute__((ms_abi)) runtime_karma_tick(void){if(ks&&ke&&!kerr)++kt;}
void runtime_power_wheel_load_begin(void){++pl;perr=0;}
void runtime_karma_load_begin(void){++kl;kerr=0;}
int main(void){
 const int matrix[][7]={{1,1,1,1,1,0,0},{1,0,1,1,1,0,0},{1,1,0,1,1,0,0},
 {1,1,1,0,1,0,0},{1,1,1,1,0,0,0},{1,1,1,0,0,0,0},{1,0,0,1,1,0,0},
 {1,1,1,1,1,1,0},{1,1,1,1,1,0,1},{0,1,1,1,1,0,0}};
 for(unsigned i=0;i<sizeof(matrix)/sizeof(matrix[0]);++i){
  const int *m=matrix[i];ks=m[1];ps=m[2];ke=m[3];pe=m[4];kerr=m[5];perr=m[6];pt=kt=0;
  runtime_gameplay_set_available(m[0]);runtime_gameplay_tick();
  assert(pt==!!(m[0]&&ps&&pe&&!perr));assert(kt==!!(m[0]&&ks&&ke&&!kerr));
 }
 runtime_gameplay_set_available(1);ks=ps=ke=pe=1;kerr=perr=0;pt=kt=0;nested=1;
 runtime_gameplay_tick();assert(pt==1&&kt==1); /* reentry cannot run either transaction */
 runtime_gameplay_load_begin();assert(pl==0&&kl==0); /* notification only */
 runtime_gameplay_tick();assert(pl==1&&kl==1&&pt==1&&kt==1);
 runtime_gameplay_tick();assert(pt==2&&kt==2); /* lock released after reset path */
 load_in_power=1;runtime_gameplay_tick();assert(pt==3&&kt==2);
 runtime_gameplay_tick();assert(pl==2&&kl==2&&pt==3&&kt==2);
 runtime_gameplay_tick();assert(pt==4&&kt==3);
 return 0;
}
