/* Exact TB375FC runtime ATF ABI; LK confirms the release/assert lifecycle.
 * LK c944247d...: 0x827c8 releases, 0x828ec asserts; 0x1af7c is SMC.
 * Paired ATF 8b3a340b...: kernel service table 0x676a0 -> 0x467fc,
 * subcommand 2 -> 0x468ec -> reset helper 0x46778, returns 0.
 * LK's 0xc200040d service calls that same helper through 0x46658.
 * Never call firmware code by address or touch the secure reset MMIO directly.
 */
#include "ufs_link.h"
#if !defined(STAGE0_UFS_QEMU)
static uint64_t reset_call(unsigned high)
{
    register uint64_t x0 __asm__("x0")=0xc2000276;
    register uint64_t x1 __asm__("x1")=2;
    register uint64_t x2 __asm__("x2")=high;
    register uint64_t x3 __asm__("x3")=0;
    register uint64_t x4 __asm__("x4")=0;
    register uint64_t x5 __asm__("x5")=0;
    register uint64_t x6 __asm__("x6")=0;
    register uint64_t x7 __asm__("x7")=0;
    __asm__ volatile("dsb sy; smc #0; isb"
        : "+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),
          "+r"(x4),"+r"(x5),"+r"(x6),"+r"(x7)
        : : "x8","x9","x10","x11","x12","x13","x14","x15",
            "x16","x17","cc","memory");
    return x0;
}
static void settle(unsigned us)
{
    uint64_t start,now,hz;
    __asm__ volatile("mrs %0,cntfrq_el0; isb; mrs %1,cntpct_el0":"=r"(hz),"=r"(start));
    do {__asm__ volatile("yield; isb; mrs %0,cntpct_el0":"=r"(now));}
    while(now-start<(hz*us+999999)/1000000);
}
#endif
unsigned ufs_reset_release(struct ufs_link_result *r)
{
#ifndef STAGE0_UFS_QEMU
    r->reset_flags|=1;
    r->reset_result[0]=reset_call(1);
    r->reset_flags|=2;
    if(r->reset_result[0])return LINK_RESET_RELEASE_ERROR;
    settle(10000); /* LK's release-to-HCE delay. */
#else
    (void)r; /* QEMU has no MTK secure service. Do not fabricate acknowledgments. */
#endif
    return 0;
}
unsigned ufs_reset_assert(struct ufs_link_result *r)
{
#ifndef STAGE0_UFS_QEMU
    if(!(r->reset_flags&1))return 0;
    r->reset_flags|=4;
    r->reset_result[1]=reset_call(0);
    r->reset_flags|=8;
    if(r->reset_result[1])return LINK_RESET_ASSERT_ERROR;
    settle(13000); /* Covers both LK's 10 us and vendor-specific 13000 us. */
#else
    (void)r;
#endif
    return 0;
}
