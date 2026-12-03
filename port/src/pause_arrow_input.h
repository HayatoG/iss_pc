#ifndef ISS_PAUSE_ARROW_INPUT_H
#define ISS_PAUSE_ARROW_INPUT_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
/* Read-only pause counters, verified against each supported game's pause-entry function.
 * The guard resolves the RIP-relative counter and checks its read/increment/store sequence. */
static inline uint32_t pause_arrow_counter_offset(const unsigned char *image,size_t size,int first_light){
    const uint32_t function=first_light?0x2e75a0u:0x27db10u;
    const uint32_t site=function+0x17u;
    const uint32_t counter=first_light?0x1f5e714u:0x1d1f7fcu;
    const unsigned char prologue[]={0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x89,0xfb};
    const unsigned char load[]={0x41,0x8b,0x06,0x85,0xc0};
    const unsigned char increment[]={0x41,0x8b,0x06,0xff,0xc0};
    const unsigned char store[]={0x41,0x89,0x06};
    if(!image || size<(size_t)counter+4 || size<(size_t)function+83)return 0;
    const unsigned char *s=image+site;int32_t displacement;memcpy(&displacement,s+3,4);
    if(memcmp(image+function,prologue,sizeof(prologue)) || s[0]!=0x4c || s[1]!=0x8d || s[2]!=0x35 ||
       (int64_t)site+7+displacement!=counter || memcmp(image+function+37,load,sizeof(load)) ||
       memcmp(image+function+65,increment,sizeof(increment)) || memcmp(image+function+77,store,sizeof(store)))return 0;
    return counter;
}
void runtime_pad_pause_attach(const unsigned char *image,size_t size,int first_light);
#endif
