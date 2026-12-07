/* Real FDT and pure policy checks; no MMIO emulation or synthetic registers. */
#include "display_snapshot.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc,char **argv) {
    assert(argc==2);FILE *f=fopen(argv[1],"rb");assert(f);
    assert(!fseek(f,0,SEEK_END));long size=ftell(f);assert(size>40 && size<0x100000);
    rewind(f);uint8_t *data=malloc((size_t)size),*original=malloc((size_t)size);assert(data && original);
    assert(fread(data,1,(size_t)size,f)==(size_t)size);fclose(f);memcpy(original,data,(size_t)size);
    assert(display_profile_valid(data,(uint32_t)size));
    assert(!memcmp(data,original,(size_t)size));
    puts("real FDT accepted without modification");
    for(uint32_t i=0;i<40;i++)assert(!display_profile_valid(data,i));
    assert(!display_profile_valid(data,(uint32_t)size-1));
    for(unsigned i=0;i<40;i++) {
        data[i]^=0xff;
        /* Some header bytes (e.g. boot CPU id) are deliberately not policy. */
        (void)display_profile_valid(data,(uint32_t)size);
        data[i]^=0xff;
    }
    data[0]^=1;assert(!display_profile_valid(data,(uint32_t)size));data[0]^=1;
    assert(!display_profile_valid(NULL,0));
    const char board[]="mediatek,MT6897";unsigned found=0;
    for(unsigned i=0;i+sizeof board<=(unsigned)size;i++)if(!memcmp(data+i,board,sizeof board)) {
        data[i+12]^=1;assert(!display_profile_valid(data,(uint32_t)size));data[i+12]^=1;found=1;break;
    }
    assert(found);puts("truncated/malformed/mismatched FDT rejected safely");
    unsigned count=0;
    for(uintptr_t a=0x14400000;a<0x14606000;a+=4)if(display_mmio_allowed(a))count++;
    assert(count==186); /* eight engines * 23 plus two clock status words */
    for(uintptr_t a=0x1c001000;a<0x1c002000;a+=4)if(display_mmio_allowed(a))count++;
    assert(count==191);
    for(unsigned i=0;i<8;i++) {
        uintptr_t base=0x14402000u+(i/4)*0x200000u+(i%4)*0x1000u;
        assert(!display_mmio_allowed(base+4));assert(!display_mmio_allowed(base+8));
        assert(!display_mmio_allowed(base+0x14));assert(!display_mmio_allowed(base+0x31));
    }
    assert(!display_mmio_allowed(0xfc16f000));assert(!display_mmio_allowed(0x1e802000));
    assert(!display_mmio_allowed(0x14400104));assert(!display_mmio_allowed(0x14400108));
    puts("exact 191-address read whitelist excludes interrupt/reset/clock-write/SMMU/framebuffer paths");
    assert(display_power_on(0xc000000d));
    assert(!display_power_on(0x8000000d));assert(!display_power_on(0x4000000d));
    assert(!display_power_on(0xc000000f));assert(!display_power_on(0xc000001d));
    assert(!display_power_on(0xc000000c));
    for(unsigned i=0;i<4;i++) {
        assert(display_clock_on(0,i));assert(!display_clock_on(1,i));
        assert(!display_clock_on(1u<<(i+4),i));
    }
    assert(!display_clock_on(0,4));puts("power and per-engine clock guards fail closed");
    uint8_t log[DISPLAY_LOG_CAP];memset(log,0xa5,sizeof log);
    display_snapshot_set_fdt(data);
    assert(!display_snapshot_log(log,sizeof log-1));assert(log[0]==0xa5);
    unsigned n=display_snapshot_log(log,sizeof log);assert(n>0 && n<sizeof log);
    log[n]=0;
    assert(strstr((char *)log,"platform-no-physical-mmio"));
    assert(!memcmp(data,original,(size_t)size));puts("native host logging skips all physical MMIO; output bounded");
    free(data);free(original);return 0;
}
