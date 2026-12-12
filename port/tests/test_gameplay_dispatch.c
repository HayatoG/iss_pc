#include <assert.h>
#include "../src/runtime_gameplay.c"
static int ks,ps,ke,pe,kerr,perr,kt,pt,kl,pl,nested,load_in_power,st,tt,ti,order[8],no;
void runtime_power_wheel_tick(void){
 if(no<8)order[no++]='P';
 if(ps&&pe&&!perr)++pt;
 if(nested){nested=0;runtime_gameplay_tick();}
 if(load_in_power){load_in_power=0;runtime_gameplay_load_begin();}
}
/* Unlimited Smoke Dash peer: called on every normal update whatever the Wheel/Karma states are. */
void runtime_smoke_dash_tick(void){if(no<8)order[no++]='S';++st;}
/* Held Smoke traversal: last in a normal update, never in the update that applies a save reset; loads invalidate it. */
void runtime_smoke_traversal_tick(void){if(no<8)order[no++]='T';++tt;}
void runtime_smoke_traversal_invalidate(void){++ti;}
void __attribute__((ms_abi)) runtime_karma_tick(void){if(no<8)order[no++]='K';if(ks&&ke&&!kerr)++kt;}
void runtime_power_wheel_load_begin(void){++pl;perr=0;}
void runtime_karma_load_begin(void){++kl;kerr=0;}
int main(void){
 const int matrix[][7]={{1,1,1,1,1,0,0},{1,0,1,1,1,0,0},{1,1,0,1,1,0,0},
 {1,1,1,0,1,0,0},{1,1,1,1,0,0,0},{1,1,1,0,0,0,0},{1,0,0,1,1,0,0},
 {1,1,1,1,1,1,0},{1,1,1,1,1,0,1},{0,1,1,1,1,0,0}};
 for(unsigned i=0;i<sizeof(matrix)/sizeof(matrix[0]);++i){
  const int *m=matrix[i];ks=m[1];ps=m[2];ke=m[3];pe=m[4];kerr=m[5];perr=m[6];pt=kt=st=tt=0;
  runtime_gameplay_set_available(m[0]);runtime_gameplay_tick();
  assert(pt==!!(m[0]&&ps&&pe&&!perr));assert(kt==!!(m[0]&&ks&&ke&&!kerr));
  assert(st==!!m[0]&&tt==!!m[0]); /* independent of every Wheel/Karma preference and error */
 }
 no=0;runtime_gameplay_set_available(1);ks=ps=ke=pe=1;kerr=perr=0;pt=kt=st=tt=0;
 runtime_gameplay_tick();assert(no==4&&order[0]=='P'&&order[1]=='S'&&order[2]=='K'&&order[3]=='T'); /* peer order */
 pt=kt=st=tt=0;nested=1;
 runtime_gameplay_tick();assert(pt==1&&kt==1&&st==1&&tt==1); /* reentry cannot run either transaction */
 runtime_gameplay_load_begin();assert(pl==0&&kl==0&&ti==1); /* notification only; traversal ownership invalidated */
 runtime_gameplay_tick();assert(pl==1&&kl==1&&pt==1&&kt==1&&st==1&&tt==1); /* reset path: no Smoke update */
 runtime_gameplay_tick();assert(pt==2&&kt==2&&st==2&&tt==2); /* lock released after reset path */
 load_in_power=1;runtime_gameplay_tick();assert(pt==3&&kt==2&&st==2&&tt==2&&ti==2); /* a load during the batch stops the rest */
 runtime_gameplay_tick();assert(pl==2&&kl==2&&pt==3&&kt==2&&st==2&&tt==2);
 runtime_gameplay_tick();assert(pt==4&&kt==3&&st==3&&tt==3);
 return 0;
}