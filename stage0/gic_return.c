/* Checkpoints 51/21: single-CPU virtual-timer PPI setup / bounded IRQ.
 * Snapshot lives in stage0, outside XNU RAM, and the physical return stub
 * restores it even when XNU exits through its early exception vector.
 * This is NOT a general GIC context switch. M2b alone opts into a separate
 * SPI170 edge-pending restore; no SPI enable, group, SGI or WAKER writes.
 */
#include <stdint.h>
#define TIMER (1u << 27)
#define RD_SGI 0x10000u
#ifdef STAGE0_UFS_QEMU
#define DIST 0x08000000ul
#define REDIST 0x080a0000ul
#define REDIST_SIZE 0x100000ul
#else
#define DIST 0x0c400000ul
#define REDIST 0x0c440000ul
#define REDIST_SIZE 0x200000ul
#endif
#define READ_SYS(r) ({ uint64_t v; __asm__ volatile("mrs %0," #r : "=r"(v)); v; })
#define WRITE_SYS(r,v) __asm__ volatile("msr " #r ",%0; isb" :: "r"((uint64_t)(v)) : "memory")
#ifdef STAGE0_XNU_KEY
extern int key_ro_prepare(uint64_t *value); /* 0 ok, else refusal code */
extern void key_ro_restore(void);
#endif
static uint32_t rd32(uintptr_t p) { return *(volatile uint32_t *)p; }
static void wr32(uintptr_t p,uint32_t v) {
    *(volatile uint32_t *)p=v; __asm__ volatile("dsb sy" ::: "memory");
}
static struct {
    uintptr_t rd;
    uint32_t armed,ok,ctlr,waker,group,mod,enable,priority,ns_group_view;
    uint8_t sgi_priority[2];
    uint64_t sre,pmr,bpr,igrpen,ap1,icc_ctlr;
} saved;
static int settle(uintptr_t rd) {
    uint64_t start=READ_SYS(cntpct_el0),limit=READ_SYS(cntfrq_el0)/10+1;
    while(rd32(rd)&8u) if(READ_SYS(cntpct_el0)-start>limit)return 0;
    return 1;
}
/* Why the last prepare refused (0: accepted). Printed by xnu_boot_run with the raw values. */
uint32_t gic_refuse; uint64_t gic_refuse_value;
#define REFUSE(c,v) do{gic_refuse=(c);gic_refuse_value=(uint64_t)(v);return 0;}while(0)
/* Why the restore did not verify (0: it did). Recorded instead of parking: a park is a silent
 * hang that the watchdog turns into a lost log (devloop 20261107T162808Z). bits: 1 foreign
 * active at entry, 2 priority still running after our EOI, 4 active/running after clear,
 * 8 final readback mismatch (raw words in gic_restore_value). */
uint32_t gic_restore_why; uint64_t gic_restore_value;
int gic_return_prepare(void) {
    saved.armed=0;saved.ok=0;gic_refuse=0;gic_refuse_value=0;
    uint64_t mpidr=READ_SYS(mpidr_el1);
    uint32_t affinity=(uint32_t)(((mpidr>>32)&255)<<24 | (mpidr&0xffffff));
    uintptr_t rd=REDIST;
    for(;rd<REDIST+REDIST_SIZE;rd+=0x20000) {
        uint64_t typer=*(volatile uint64_t *)(rd+8);
        if((uint32_t)(typer>>32)==affinity)break;
        if(typer&16)REFUSE(0x01,mpidr);
    }
    if(rd==REDIST+REDIST_SIZE)REFUSE(0x02,mpidr);
    if(((rd32(DIST+0xffe8)>>4)&15)!=3)REFUSE(0x03,rd32(DIST+0xffe8));
    if((READ_SYS(daif)&0x3c0)!=0x3c0)REFUSE(0x04,READ_SYS(daif));
    if(!(READ_SYS(icc_sre_el1)&1))REFUSE(0x05,READ_SYS(icc_sre_el1));
#if defined(STAGE0_UFS_QEMU) && (XNU_CHECKPOINT == 51 || XNU_CHECKPOINT == 21 || defined(STAGE0_XNU_RTCLOCK))
    /* QEMU-only entry fixture. Real controller, deliberately non-default
     * PMR/BPR/PPI priority; never linked into a physical candidate. */
    wr32(DIST,0x12);
    wr32(rd+0x14,0);
    WRITE_SYS(icc_pmr_el1,0x90);WRITE_SYS(icc_bpr1_el1,3);
    WRITE_SYS(icc_igrpen1_el1,1);
    *(volatile uint8_t *)(rd+RD_SGI+0x400+27)=0x60;
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    saved.rd=rd;saved.ctlr=rd32(DIST);saved.waker=rd32(rd+0x14);
    saved.sre=READ_SYS(icc_sre_el1);saved.pmr=READ_SYS(icc_pmr_el1);
    saved.bpr=READ_SYS(icc_bpr1_el1);saved.igrpen=READ_SYS(icc_igrpen1_el1);
#if defined(STAGE0_UFS_QEMU) && (XNU_CHECKPOINT == 21 || defined(STAGE0_XNU_RTCLOCK))
    /* Exercise the actual split-EOI failure mode, not a software model. */
    WRITE_SYS(icc_ctlr_el1,READ_SYS(icc_ctlr_el1)|2);
    wr32(rd+RD_SGI+0x100,1u<<28);
    *(volatile uint8_t *)(rd+RD_SGI+0x400+28)=0x60;
#endif
    saved.ap1=READ_SYS(icc_ap1r0_el1);saved.icc_ctlr=READ_SYS(icc_ctlr_el1);
    saved.group=rd32(rd+RD_SGI+0x80);saved.mod=rd32(rd+RD_SGI+0xd00);
    /* Non-secure Linux Image ABI. With DS=0, group allocation is owned
     * by Secure firmware: IGROUPR/IGRPMODR read zero, writes are ignored. */
    saved.ns_group_view=!(saved.ctlr&64u);
    if(saved.ns_group_view && (saved.group || saved.mod))REFUSE(0x06,(uint64_t)saved.group<<32|saved.mod);
    saved.enable=rd32(rd+RD_SGI+0x100);
    saved.priority=*(volatile uint8_t *)(rd+RD_SGI+0x400+27);
    saved.sgi_priority[0]=*(volatile uint8_t *)(rd+RD_SGI+0x400+0);
    saved.sgi_priority[1]=*(volatile uint8_t *)(rd+RD_SGI+0x400+1);
    /* No ARE toggling or waking. Entry must be quiescent; checkpoint21
     * may subsequently acknowledge only the virtual-timer interrupt. */
    if((saved.ctlr&0x80000012u)!=0x12)REFUSE(0x07,saved.ctlr);
    if(saved.waker&6)REFUSE(0x08,saved.waker);
    if(saved.ap1)REFUSE(0x09,saved.ap1);
    if(READ_SYS(icc_rpr_el1)!=0xff)REFUSE(0x0a,READ_SYS(icc_rpr_el1));
    if(READ_SYS(cntv_ctl_el0)!=0)REFUSE(0x0b,READ_SYS(cntv_ctl_el0));
    if(rd32(rd+RD_SGI+0x200)&TIMER)REFUSE(0x0c,rd32(rd+RD_SGI+0x200));
    if(rd32(rd+RD_SGI+0x300))REFUSE(0x0d,rd32(rd+RD_SGI+0x300));
    if(!settle(rd))REFUSE(0x0e,rd32(rd));
#ifdef STAGE0_XNU_KEY
    { uint64_t kv; int kc=key_ro_prepare(&kv); if(kc)REFUSE(0x20|kc,kv); }
#endif
    saved.armed=1;return 1;
}
/* Called with MMU/cache off, valid stage0 stack and DAIF masked, BEFORE
 * restoring the entry CNTV_CTL or DAIF. Must not use any XNU virtual address. */
void gic_return_restore(void) {
    if(!saved.armed)return;
    uintptr_t rd=saved.rd;
    WRITE_SYS(icc_igrpen1_el1,0);
#ifdef STAGE0_XNU_KEY
    key_ro_restore(); /* MMU-off; includes early exception exits */
#endif
    wr32(rd+RD_SGI+0x180,TIMER);
#ifdef STAGE0_SMP
    /* XNU's inter-core interrupts on the boot core (SGI0 signal, SGI1 stop; gic_v3_irq.c): the
     * other core has switched itself off before XNU returned (psci_smp_stop_others()), so
     * whatever is left of them is stale. Disable what XNU enabled, clear pending and active,
     * restore their priorities. Only these two bits, only on this redistributor. */
    {
        uint32_t sgis=3u;
        wr32(rd+RD_SGI+0x180,sgis&~saved.enable);
        wr32(rd+RD_SGI+0x280,sgis);
        wr32(rd+RD_SGI+0x380,sgis);
        *(volatile uint8_t *)(rd+RD_SGI+0x400+0)=saved.sgi_priority[0];
        *(volatile uint8_t *)(rd+RD_SGI+0x400+1)=saved.sgi_priority[1];
    }
#endif
    int settled=settle(rd);
#if XNU_CHECKPOINT == 21 || defined(STAGE0_XNU_RTCLOCK)
    /* Timer was disabled by the physical stub. On an exception return,
     * finish only our PPI; never EOI an unknown interrupt or clear its state. */
    uint32_t active=rd32(rd+RD_SGI+0x300);
    gic_restore_why=0;
    if(active&~TIMER){gic_restore_why|=1;gic_restore_value=active;}
    if(active&TIMER) {
        if(READ_SYS(icc_rpr_el1)!=0xff)WRITE_SYS(icc_eoir1_el1,27);
        if(READ_SYS(icc_ctlr_el1)&2)WRITE_SYS(icc_dir_el1,27);
        /* In combined EOI mode DIR can be ignored. Clear only our PPI
         * after proving no active priority remains; never clear a foreign one. */
        if(READ_SYS(icc_rpr_el1)!=0xff || READ_SYS(icc_ap1r0_el1))
            gic_restore_why|=2;
        if(rd32(rd+RD_SGI+0x300)&TIMER)wr32(rd+RD_SGI+0x380,TIMER);
    }
    wr32(rd+RD_SGI+0x280,TIMER);
    if(READ_SYS(icc_rpr_el1)!=0xff || READ_SYS(icc_ap1r0_el1) ||
       rd32(rd+RD_SGI+0x300)){gic_restore_why|=4;gic_restore_value=(uint64_t)READ_SYS(icc_rpr_el1)<<32|rd32(rd+RD_SGI+0x300);}
    WRITE_SYS(icc_ctlr_el1,saved.icc_ctlr);
#endif
    if(!saved.ns_group_view) {
        wr32(rd+RD_SGI+0x80,saved.group);
        wr32(rd+RD_SGI+0xd00,saved.mod);
    }
    *(volatile uint8_t *)(rd+RD_SGI+0x400+27)=(uint8_t)saved.priority;
#if XNU_CHECKPOINT == 21 || defined(STAGE0_XNU_RTCLOCK)
    /* The IRQ test temporarily masks foreign local interrupts as well. */
    wr32(rd+RD_SGI+0x100,saved.enable);
#else
    if(saved.enable&TIMER)wr32(rd+RD_SGI+0x100,TIMER);
#endif
    __asm__ volatile("dsb sy" ::: "memory");
    settled=settle(rd)&&settled;
    WRITE_SYS(icc_ap1r0_el1,saved.ap1);
    WRITE_SYS(icc_pmr_el1,saved.pmr);WRITE_SYS(icc_bpr1_el1,saved.bpr);
    WRITE_SYS(icc_igrpen1_el1,saved.igrpen);
    saved.ok=settled && rd32(DIST)==saved.ctlr && rd32(rd+0x14)==saved.waker &&
        rd32(rd+RD_SGI+0x80)==saved.group && rd32(rd+RD_SGI+0xd00)==saved.mod &&
        rd32(rd+RD_SGI+0x100)==saved.enable &&
        *(volatile uint8_t *)(rd+RD_SGI+0x400+27)==saved.priority &&
        READ_SYS(icc_ctlr_el1)==saved.icc_ctlr && READ_SYS(icc_rpr_el1)==0xff &&
        READ_SYS(icc_sre_el1)==saved.sre && READ_SYS(icc_pmr_el1)==saved.pmr &&
        READ_SYS(icc_bpr1_el1)==saved.bpr && READ_SYS(icc_igrpen1_el1)==saved.igrpen &&
        READ_SYS(icc_ap1r0_el1)==saved.ap1 && !(rd32(rd+RD_SGI+0x200)&TIMER) &&
        rd32(rd+RD_SGI+0x300)==0;
    /* Not verified: report (xnu_boot_run prints why) and let the log reach storage; LOS may
     * then take a reboot or two on this development device, which is cheaper than a lost log. */
    if(!saved.ok){gic_restore_why|=8;
        if(!(gic_restore_why&5))gic_restore_value=(uint64_t)rd32(rd+RD_SGI+0x100)<<32|rd32(rd+0x14);}
}
int gic_return_verified(void) { return saved.armed && saved.ok; }
