/* Actual FDT and recorded configuration policy checks, never emulated MMIO. */
#include "display_readprobe.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t be32(const uint8_t *p) {return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static void set32(uint8_t *p,uint32_t v) {for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(24-8*i));}
static uint8_t *load(const char *name,unsigned *n) {
    FILE *f=fopen(name,"rb");assert(f);assert(!fseek(f,0,SEEK_END));long s=ftell(f);assert(s>0 && s<0x100000);
    rewind(f);uint8_t *p=malloc((size_t)s);assert(p);assert(fread(p,1,(size_t)s,f)==(size_t)s);fclose(f);*n=(unsigned)s;return p;
}
/* Locate a property in the real fixture, retaining its token/length/name header.
 * Mutations below change existing graph properties, not synthetic device data. */
static uint8_t *property(uint8_t *d,const char *node,const char *key) {
    unsigned off=be32(d+8),end=off+be32(d+36),str=be32(d+12),depth=0;const char *stack[32];
    while(off<end) {
        unsigned at=off,t=be32(d+off);off+=4;
        if(t==1){stack[depth++]=(char *)d+off;off+=(unsigned)(strlen((char *)d+off)+4)&~3u;}
        else if(t==2)depth--;
        else if(t==3){unsigned n=be32(d+off),no=be32(d+off+4);off+=8;
            if(!strcmp(stack[depth-1],node) && !strcmp((char *)d+str+no,key))return d+at;
            off+=(n+3)&~3u;
        } else if(t==9)break;
    }
    assert(!"fixture property not found");return NULL;
}
static void reject_cell(uint8_t *d,unsigned size,const char *node,const char *key,unsigned cell) {
    uint8_t *p=property(d,node,key);assert(be32(p+4)>cell*4);uint32_t old=be32(p+12+cell*4);
    set32(p+12+cell*4,old^1u);assert(!display_readprobe_profile_valid(d,size));set32(p+12+cell*4,old);
}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[3]<<24|(uint32_t)p[2]<<16|(uint32_t)p[1]<<8|p[0];}
static void fingerprint(const uint8_t *p,unsigned n,unsigned mode) {
    display_readprobe_fingerprint_reset();
    for(unsigned i=0;i<n;i+=8) {
        uintptr_t a=le32(p+i);uint32_t v=le32(p+i+4);
        if(mode==1 && a==0x14402f40u)v^=4;
        if(mode==2 && (a&0xfff)==0xc0)v^=0x1230000;
        if(mode==3 && i==n-8)continue;
        if(mode==4 && a==0x1440302cu)v=1;
        display_readprobe_observe(a,v);
    }
    if(mode==5)display_readprobe_observe(0x1440202c,3);
}
int main(int argc,char **argv) {
    assert(argc==3);unsigned size,n;uint8_t *d=load(argv[1],&size),*p=load(argv[2],&n);
    assert(n==191*8);assert(display_readprobe_profile_valid(d,size));
    assert(!display_readprobe_profile_valid(NULL,0));
    for(unsigned i=0;i<40;i++)assert(!display_readprobe_profile_valid(d,i));
    assert(!display_readprobe_profile_valid(d,size-1));
    const char larbs[4][32]={"smi-larb0@1440c000","smi-larb1@1440d000","smi-larb20@1460c000","smi-larb21@1460d000"};
    for(unsigned i=0;i<4;i++) {
        reject_cell(d,size,larbs[i],"reg",1);reject_cell(d,size,larbs[i],"mediatek,larb-id",0);
        reject_cell(d,size,larbs[i],"power-domains",1);reject_cell(d,size,larbs[i],"clocks",1);
    }
    reject_cell(d,size,"disp-ovl0@14402000","mediatek,larb",0);
    reject_cell(d,size,"disp1-ovl0@14602000","iommus",0);
    reject_cell(d,size,"syscon@14400000","#clock-cells",0);
    reject_cell(d,size,"power-controller@1c001000","#power-domain-cells",0);
    reject_cell(d,size,"iommu@1e802000","reg",1);
    /* Provider identities are resolved through the graph, not fixed numbers. */
    uint8_t *ph=property(d,larbs[0],"phandle")+12,*link=property(d,"disp-ovl0@14402000","mediatek,larb")+12;
    uint32_t old=be32(ph);set32(ph,0xf1234567);set32(link,0xf1234567);
    assert(display_readprobe_profile_valid(d,size));set32(ph,old);set32(link,old);
    uint8_t *other=property(d,"syscon@14200000","phandle")+12;uint32_t otherold=be32(other);
    set32(other,old);assert(!display_readprobe_profile_valid(d,size));set32(other,otherold);
    uint8_t *cl=property(d,larbs[0],"clocks"),*reg=property(d,larbs[0],"reg");uint32_t no=be32(cl+8);
    set32(cl+8,be32(reg+8));assert(!display_readprobe_profile_valid(d,size));set32(cl+8,no);
    assert(display_readprobe_profile_valid(d,size));puts("real FDT graph accepted; changed resources/providers, duplicates and truncation rejected");
    fingerprint(p,n,0);assert(display_readprobe_fingerprint_valid());
    fingerprint(p,n,1);assert(!display_readprobe_fingerprint_valid());
    fingerprint(p,n,2);assert(display_readprobe_fingerprint_valid());
    for(unsigned mode=3;mode<=5;mode++){fingerprint(p,n,mode);assert(!display_readprobe_fingerprint_valid());}
    puts("recorded 184-word fingerprint accepts FIFO changes, refuses address/route changes and missing/duplicate words");
    unsigned count=0;
    for(uintptr_t a=0x14400000;a<0x1460e000;a+=4)if(display_readprobe_mmio_allowed(a))count++;
    for(uintptr_t a=0x1c001000;a<0x1c002000;a+=4)if(display_readprobe_mmio_allowed(a))count++;
    assert(count==207);
    for(unsigned side=0;side<2;side++) {
        uintptr_t b=0x14402000u+side*0x200000u;
        assert(display_readprobe_mmio_allowed(b+0x8f0));assert(display_readprobe_mmio_allowed(b+0x244));
        assert(!display_readprobe_mmio_allowed(b+4));assert(!display_readprobe_mmio_allowed(b+8));
        assert(!display_readprobe_mmio_allowed(b+0x14));assert(!display_readprobe_mmio_allowed(b+0x241));
        assert(!display_readprobe_mmio_allowed(b+0x1000+0x8f0));
    }
    assert(!display_readprobe_mmio_allowed(0x1440c380));assert(!display_readprobe_mmio_allowed(0x1460d384));
    assert(!display_readprobe_mmio_allowed(0xfc16f000));assert(!display_readprobe_mmio_allowed(0x1e802000));
    assert(!display_readprobe_mmio_allowed(0x14400104));assert(!display_readprobe_mmio_allowed(0x14400108));
    assert(display_readprobe_larb_clock_on(0));
    assert(!display_readprobe_larb_clock_on(1));assert(!display_readprobe_larb_clock_on(1u<<4));
    assert(!display_readprobe_larb_clock_on(1u<<24));puts("exact 207-address whitelist and independent SMI clock guard pass");
    uint8_t log[DISPLAY_LOG_CAP+16];memset(log,0xa5,sizeof log);display_snapshot_set_fdt(d);
    assert(DISPLAY_READPROBE_MAX_READS==244 && DISPLAY_READPROBE_LOG_BOUND==9464);
    assert(!display_readprobe_capacity(DISPLAY_LOG_CAP-1));assert(display_readprobe_capacity(DISPLAY_LOG_CAP));
    assert(!display_readprobe_log(log,DISPLAY_LOG_CAP-1));assert(log[0]==0xa5);
    unsigned used=display_readprobe_log(log,DISPLAY_LOG_CAP);assert(used>0 && used<DISPLAY_READPROBE_LOG_BOUND);
    for(unsigned i=used;i<sizeof log;i++)assert(log[i]==0xa5);
    log[used]=0;assert(strstr((char *)log,"display-readprobe: skipped platform-no-physical-mmio reads=0"));
    assert(!strstr((char *)log,"display-readprobe-round:"));
    assert(display_readprobe_profile_valid(d,size));puts("capacity refusal precedes access; native formatter is bounded and explicitly skips MMIO");
    free(p);free(d);return 0;
}
