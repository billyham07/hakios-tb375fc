/* Regression from the real 2026-11-05 device property: the raw MT6897 version
 * and missing bypass must be accepted by the new mode and refused by the old.
 * This tests the actual gate, not MMIO behavior. */
#include "ufs_hce_policy.h"
#include <assert.h>
#include <stdio.h>
static uint32_t be32(const unsigned char *p)
{ return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3]; }
int main(int argc, char **argv)
{
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb"); assert(f);
    unsigned char raw[261]; size_t n=fread(raw,1,sizeof(raw),f); fclose(f);
    assert(n==260 && be32(raw)==0x55484345 && be32(raw+4)==1 && be32(raw+28)==19);
    uint32_t s[19];
    for (unsigned i=0;i<19;i++) s[i]=be32(raw+32+4*i);
    assert(!ufs_hce_platform_matches(s,0));
    assert(ufs_hce_platform_matches(s,1));
    s[17]=0x10440000; assert(!ufs_hce_platform_matches(s,1));
    s[17]=0x01440000; s[15]^=1; assert(!ufs_hce_platform_matches(s,1));
    puts("Recorded TB375FC entry accepted only by the explicit bypass mode; normalized IP and changed XOUFS bits refused");
}
