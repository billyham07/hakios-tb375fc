/* Local UniPro setup + bounded link startup. No UPIU, DMA or SCSI commands.
 * Standard UIC layout: Linux include/ufs/ufshci.h; MTK pre-link sequence:
 * pinned ufs-mediatek.c, ufs_mtk_pre_link(). QEMU lacks the MTK DME attributes
 * and deliberately skips that platform preparation, never fabricates values.
 */
#include "ufs_link.h"
#define HCS 0x30u
#define IS 0x20u
#define UCCS (1u<<10)
#define UHES (1u<<6)
#define UIC_ERROR (1u<<2)
#define FATAL ((1u<<11)|(1u<<12)|(1u<<16)|(1u<<17))
static const uint32_t attrs[3]={0xd0a8,0x155e,0xd0a6};
static uint32_t rd(uintptr_t b,unsigned r) { return *(volatile uint32_t *)(b+r); }
enum { DIAG_POLICY=1, DIAG_READY_TIMEOUT, DIAG_FATAL_BEFORE,
       DIAG_COMMAND_TIMEOUT, DIAG_COMMAND_ERROR, DIAG_ATTRIBUTE_VALUE,
       DIAG_READBACK, DIAG_LINK_READY, DIAG_HIBERN8_STATUS };
static unsigned fail(uintptr_t b,struct ufs_link_result *r,unsigned op,
                     unsigned status,unsigned reason,unsigned issued)
{
    /* UEC reads may clear latched error information. Preserve the first image
     * before acknowledging completion, cleanup UICs, or disabling HCE. Never
     * replace it with the later cleanup state. No register writes here. */
    if(!r->failure[0]) {
        static const unsigned regs[12]={0x34,0x30,0x20,0x90,0x94,0x98,0x9c,
                                        0x38,0x3c,0x40,0x44,0x48};
        r->failure[0]=1u|(issued?2u:0u);
        r->failure[1]=(op<<16)|(reason<<8)|status;
        for(unsigned i=0;i<12;i++)r->failure[2+i]=rd(b,regs[i]);
    }
    return status;
}
/* Only the UIC argument, command and W1C event registers are writable here. */
static void wr(uintptr_t b,unsigned r,uint32_t v)
{ *(volatile uint32_t *)(b+r)=v; __asm__ volatile("dsb sy" ::: "memory"); }
static uint64_t ticks(void)
{ uint64_t t; __asm__ volatile("isb; mrs %0, cntpct_el0":"=r"(t));return t; }
static uint64_t freq(void)
{ uint64_t t; __asm__ volatile("mrs %0, cntfrq_el0":"=r"(t));return t; }
static int wait_bits(uintptr_t b,unsigned reg,uint32_t mask,uint32_t value)
{
    uint64_t t=ticks(), limit=freq()/2;
    do { if((rd(b,reg)&mask)==value)return 1; __asm__ volatile("yield"); }
    while(ticks()-t<limit);
    return 0;
}
void ufs_link_init(struct ufs_link_result *r)
{
    uint8_t *p=(uint8_t *)r;
    for(size_t i=0;i<sizeof(*r);i++)p[i]=0;
}
static unsigned uic(uintptr_t b,struct ufs_link_result *r,unsigned op,unsigned attr,uint32_t value,uint32_t *out)
{
    int local=(op==1 || op==2) && (attr==attrs[0] || attr==attrs[1] || attr==attrs[2]);
    int transition=(op==0x16 || op==0x17) && !attr && !value;
    if(r->count>=UFS_LINK_TRACES || (!local && !transition) ||
       r->engine_lost || (op==1 && value) || rd(b,0x34)!=1 ||
       rd(b,0x50) || rd(b,0x54) || rd(b,0x58) || rd(b,0x60) || rd(b,0x78))
        return fail(b,r,op,LINK_POLICY_ERROR,DIAG_POLICY,0);
    if(!wait_bits(b,HCS,8,8))return fail(b,r,op,LINK_UIC_TIMEOUT,DIAG_READY_TIMEOUT,0);
    if(rd(b,IS)&FATAL)return fail(b,r,op,LINK_UIC_ERROR,DIAG_FATAL_BEFORE,0);
    uint32_t *t=r->trace[r->count++];
    t[0]=(op<<16)|attr;t[1]=0xff;t[2]=value;
    wr(b,IS,UCCS); /* clear only our preceding command completion */
    wr(b,0x94,attr<<16);wr(b,0x98,0);wr(b,0x9c,value);
    wr(b,0x90,op);
    int done=0;
    if(op==0x17) {
        /* Hibern8 is an asynchronous power transition. Linux waits for UHES
         * and checks UPMCRS, not for the ordinary UCCS interrupt. An early
         * ordinary command error still must be reported without waiting. */
        uint64_t start=ticks(),limit=freq()/2;
        do {
            uint32_t pending=rd(b,IS);
            if((pending&UHES) || ((pending&UCCS) && (rd(b,0x98)&255))) {done=1;break;}
            __asm__ volatile("yield");
        } while(ticks()-start<limit);
    } else done=wait_bits(b,IS,UCCS,UCCS);
    if(!done) {
        r->engine_lost=1;t[1]=(rd(b,IS)<<8)|0xff;
        return fail(b,r,op,LINK_UIC_TIMEOUT,DIAG_COMMAND_TIMEOUT,1);
    }
    uint32_t events=rd(b,IS), result=rd(b,0x98)&255;
    t[1]=(events<<8)|result;t[2]=rd(b,0x9c);
    if(result || (events&FATAL))
        fail(b,r,op,LINK_UIC_ERROR,DIAG_COMMAND_ERROR,1);
    wr(b,IS,UCCS);
    if(result || (events&FATAL))return LINK_UIC_ERROR;
    if(out)*out=t[2];
    return 0;
}
#ifndef STAGE0_UFS_QEMU
static unsigned prepare(uintptr_t b,struct ufs_link_result *r)
{
    for(unsigned i=0;i<3;i++) {
        unsigned e=uic(b,r,1,attrs[i],0,&r->saved[i]);if(e)return e;
        if(i<2 && r->saved[i]>1)
            return fail(b,r,1,LINK_POLICY_ERROR,DIAG_ATTRIBUTE_VALUE,1);
        uint32_t desired=i==2 ? r->saved[i]&~0x40u : 0;
        if(desired==r->saved[i])continue;
        r->changed|=1u<<i; /* restore even if the write's completion fails */
        e=uic(b,r,2,attrs[i],desired,0);if(e)return e;
        uint32_t got=0;e=uic(b,r,1,attrs[i],0,&got);if(e)return e;
        if(got!=desired)return fail(b,r,1,LINK_UIC_ERROR,DIAG_READBACK,1);
    }
    return 0;
}
#endif
unsigned ufs_link_start(uintptr_t b,struct ufs_link_result *r)
{
    unsigned e=0;
#ifndef STAGE0_UFS_QEMU
    e=prepare(b,r);if(e)return e;
#elif defined(UFS_LINK_QEMU_BAD_GET)
    /* Actual QEMU UFS rejects this unsupported local DME_GET. This tests the
     * shared error/cleanup path, not a modeled MTK attribute. */
    e=uic(b,r,1,attrs[0],0,0);if(e)return e;
#endif
    /* A device just released from reset needs one startup. The first physical
     * reset experiment reached DP/ready after it; issuing startup again then
     * returned FAILURE while the link remained present. Keep the older
     * no-device-reset path's inactive-device sequence separate. */
#ifdef UFS_DEVICE_RESET
    const unsigned startups=1;
#else
    const unsigned startups=2;
#endif
    for(unsigned n=0;n<startups;n++) {
        e=uic(b,r,0x16,0,0,0);if(e)return e;
        if(!wait_bits(b,HCS,9,9)) {
            r->hcs=rd(b,HCS);r->link_started=(r->hcs&1)!=0;
            return fail(b,r,0x16,LINK_NOT_READY,DIAG_LINK_READY,1);
        }
        r->link_started=1;
    }
    if(!wait_bits(b,HCS,0xb,0xb)) {
        r->hcs=rd(b,HCS);return fail(b,r,0x16,LINK_NOT_READY,DIAG_LINK_READY,1);
    }
    r->hcs=rd(b,HCS);
    /* As in Linux link startup, read the PHY error code left by LINERESET. */
    r->uecpa=rd(b,0x38);
    return 0;
}
unsigned ufs_link_quiesce(uintptr_t b,struct ufs_link_result *r)
{
    if(r->engine_lost)return (r->changed || r->link_started) ? LINK_RESTORE_ERROR : 0;
    if(r->link_started) {
        unsigned e=uic(b,r,0x17,0,0,0);
        if(e || !wait_bits(b,IS,UHES,UHES) || ((rd(b,HCS)>>8)&7)!=1)
            return fail(b,r,0x17,LINK_HIBERN8_ERROR,DIAG_HIBERN8_STATUS,1);
        wr(b,IS,UHES);
    }
#ifndef STAGE0_UFS_QEMU
    for(unsigned j=3;j>0;j--) {
        unsigned i=j-1;if(!(r->changed&(1u<<i)))continue;
        unsigned e=uic(b,r,2,attrs[i],r->saved[i],0);if(e)return LINK_RESTORE_ERROR;
        r->restored|=1u<<i;
        /* Powerdown control is restored last; acknowledging that SET can
         * itself enter low power, so do not require another GET afterwards. */
        if(i==0)continue;
        uint32_t got=0;e=uic(b,r,1,attrs[i],0,&got);
        if(e || got!=r->saved[i])
            return fail(b,r,1,LINK_RESTORE_ERROR,DIAG_READBACK,1);
        r->verified|=1u<<i;
    }
#endif
    return 0;
}
void ufs_link_clear_events(uintptr_t b)
{
    /* The caller accepted an initially empty IS. Clear only UIC completion,
     * Hibern8-enter and UIC-error events generated by this probe; fatal events
     * remain visible to the final restoration check. */
    wr(b,IS,rd(b,IS)&(UCCS|UHES|UIC_ERROR));
}
static void be32(uint8_t *p,uint32_t v)
{p[0]=v>>24;p[1]=v>>16;p[2]=v>>8;p[3]=v;}
void ufs_link_encode(const struct ufs_link_result *r,uint8_t *p)
{
    const uint32_t h[6]={r->count,r->hcs,r->changed,r->restored,r->verified,r->uecpa};
    for(unsigned i=0;i<6;i++)be32(p+4*i,h[i]);
    for(unsigned i=0;i<UFS_LINK_TRACES;i++)for(unsigned j=0;j<3;j++)
        be32(p+24+(i*3+j)*4,r->trace[i][j]);
    for(unsigned i=0;i<UFS_LINK_DIAG_WORDS;i++)
        be32(p+24+UFS_LINK_TRACES*12+4*i,r->failure[i]);
#ifdef UFS_DEVICE_RESET
    p+=24+UFS_LINK_TRACES*12+UFS_LINK_DIAG_WORDS*4;
    be32(p,r->reset_flags);
    for(unsigned i=0;i<2;i++) {
        be32(p+4+i*8,(uint32_t)(r->reset_result[i]>>32));
        be32(p+8+i*8,(uint32_t)r->reset_result[i]);
    }
#endif
}
