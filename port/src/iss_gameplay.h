#ifndef ISS_GAMEPLAY_H
#define ISS_GAMEPLAY_H
#include <stdint.h>
#include <string.h>
#define ISS_GAMEPLAY_SITE 0x14d6f0u
#define ISS_GAMEPLAY_STOLEN 17u
#ifdef __cplusplus
extern "C" {
#endif
void runtime_gameplay_set_available(int available);
const char *runtime_gameplay_problem(void);
void __attribute__((ms_abi)) runtime_gameplay_tick(void);
void runtime_gameplay_load_begin(void);
extern void (*volatile runtime_gameplay_extra_tick)(void);
#ifdef __cplusplus
}
#endif
static inline int iss_gameplay_signature(const unsigned char *p,uint64_t size){
 if(!p||size<ISS_GAMEPLAY_SITE+ISS_GAMEPLAY_STOLEN)return 0;
 uint32_t h=2166136261u;
 for(unsigned i=0;i<ISS_GAMEPLAY_STOLEN;i++)h=(h^p[ISS_GAMEPLAY_SITE+i])*16777619u;
 return h==0xbc9fa80eu;
}
static inline void iss_gameplay_jump(unsigned char *p, uintptr_t target) {
    const unsigned char op[]={0xff,0x25,0,0,0,0};memcpy(p,op,6);memcpy(p+6,&target,8);
}
/* Called at a game function entry. Preserve all GPRs, flags, x87/SSE state and
 * all 16 full YMM registers across the host and guest calls. The stack is aligned
 * to 32 bytes and includes the Windows ABI's shadow space on both hosts. */
static inline unsigned iss_gameplay_bridge_ex(unsigned char *p, uintptr_t helper,
                                        const unsigned char *original, uintptr_t resume,unsigned stolen,int shard_args) {
    unsigned n=0;
    const unsigned char push[]={0x9c,0x50,0x51,0x52,0x53,0x55,0x56,0x57,
        0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
        0x48,0x89,0xe3,0x48,0x83,0xe4,0xe0,0x48,0x81,0xec,0x20,0x04,0,0};
    memcpy(p+n,push,sizeof(push));n+=sizeof(push);
    for(unsigned i=0;i<16;++i){
        const unsigned char op[]={0xc4,(unsigned char)(i<8?0xe1:0x61),0x7e,0x7f,
            (unsigned char)(0x84+8*(i%8)),0x24};
        memcpy(p+n,op,6);n+=6;uint32_t d=32+32*i;memcpy(p+n,&d,4);n+=4;
    }
    if(shard_args==4){
        /* Direct camera: editable saved YMM0, camera-data R12, context from
         * original RSP+0x50. Other lanes and all other registers are restored. */
        const unsigned char args[]={0x48,0x8d,0x4c,0x24,0x20,0x4c,0x89,0xe2,
            0x4c,0x8b,0x83,0xd0,0,0,0};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args==7){
        /* Direct camera, First Light 1.04: editable saved YMM0, camera-data original RBX,
         * context R12 (still live here). */
        const unsigned char args[]={0x48,0x8d,0x4c,0x24,0x20,0x48,0x8b,0x53,0x58,0x4d,0x89,0xe0};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args==6){
        /* Native dimension stores: original R13 and editable saved GPRs. */
        const unsigned char args[]={0x48,0x8b,0x4b,0x10,0x48,0x89,0xda};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args==5){
        /* Native renderer safe point: original R13 is the renderer object. */
        const unsigned char args[]={0x48,0x8b,0x4b,0x10};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args==3){
        /* UI completed-layout observer: saved RBX widget and R14 output matrix. */
        const unsigned char args[]={0x48,0x8b,0x4b,0x58,0x48,0x8b,0x53,0x08};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args==2){
        /* UI observer: RSI widget, RDI matrix destination, original return PC. */
        const unsigned char args[]={0x48,0x89,0xf1,0x48,0x89,0xfa,0x4c,0x8b,0x83,0x80,0,0,0};
        memcpy(p+n,args,sizeof(args));n+=sizeof(args);
    }else if(shard_args){const unsigned char args[]={0x49,0x89,0xd0,0x89,0xf2,0x48,0x89,0xf9};memcpy(p+n,args,sizeof(args));n+=sizeof(args);}
    const unsigned char fxsave[]={0x48,0x0f,0xae,0x84,0x24,0x20,0x02,0,0,0x48,0xb8};
    memcpy(p+n,fxsave,sizeof(fxsave));n+=sizeof(fxsave);memcpy(p+n,&helper,8);n+=8;
    p[n++]=0xff;p[n++]=0xd0;
    const unsigned char fxrestore[]={0x48,0x0f,0xae,0x8c,0x24,0x20,0x02,0,0};
    memcpy(p+n,fxrestore,sizeof(fxrestore));n+=sizeof(fxrestore);
    for(unsigned i=0;i<16;++i){
        const unsigned char op[]={0xc4,(unsigned char)(i<8?0xe1:0x61),0x7e,0x6f,
            (unsigned char)(0x84+8*(i%8)),0x24};
        memcpy(p+n,op,6);n+=6;uint32_t d=32+32*i;memcpy(p+n,&d,4);n+=4;
    }
    const unsigned char pop[]={0x48,0x89,0xdc,0x41,0x5f,0x41,0x5e,0x41,0x5d,0x41,0x5c,
        0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5f,0x5e,0x5d,0x5b,0x5a,0x59,0x58,0x9d};
    memcpy(p+n,pop,sizeof(pop));n+=sizeof(pop);
    memcpy(p+n,original,stolen);n+=stolen;
    iss_gameplay_jump(p+n,resume);return n+14;
}
static inline unsigned iss_gameplay_bridge(unsigned char *p,uintptr_t helper,const unsigned char *original,uintptr_t resume){return iss_gameplay_bridge_ex(p,helper,original,resume,ISS_GAMEPLAY_STOLEN,0);}

#endif
