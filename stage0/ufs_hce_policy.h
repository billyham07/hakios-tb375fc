#ifndef TB375FC_UFS_HCE_POLICY_H
#define TB375FC_UFS_HCE_POLICY_H
#include <stdint.h>

/* Input is the raw hardware snapshot, not Linux's normalized software version.
 * The bypass variant additionally pins all other XOUFS bits to the observed
 * TB375FC value; it may change bit 7 only. */
static inline int ufs_hce_platform_matches(const uint32_t *s, int allow_bypass)
{
    if (s[0]!=0x55c7051f || s[1]!=0x400 || s[17]!=0x01440000 ||
        (s[16]&3)!=3) return 0;
    return allow_bypass ? (s[15]&~0x80u)==0x102u : (s[15]&0x80u)!=0;
}
#endif
