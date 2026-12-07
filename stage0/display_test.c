/* M2 step 1: draw opaque white blocks into the buffers OVL0 is scanning right now.
 * As HakiOS mtk mtkloader.c display_find(): take L0/L1 ADDR/PITCH from OVL0 and use them only
 * inside LK's framebuffer reservation (FDT/LK: [0xfc16f000,0xfffff000)). MMU is off here, so
 * stores go straight to DRAM where the display DMA reads them. A stage-2 refusal by GZ would
 * hang or abort us: the watchdog (--wdt) brings LOS back.
 * L0 block: x 300..1099, y 300..699. L1 block: x 300..1099, y 1000..1399 (left OVL half).
 */
#include <stdint.h>
#define OVL0 0x14402000ul
#define SRC_CON 0x2c
#define L_CON(l) (0x30u+0x20u*(l))
#define L_PITCH(l) (0x44u+0x20u*(l))
#define L_ADDR(l) (0xf40u+0x20u*(l))
#define FB_LO 0xfc16f000ul
#define FB_HI 0xfffff000ul
static uint32_t rd32(uintptr_t p) { return *(volatile uint32_t *)p; }
uint32_t disp_src, disp_con[2], disp_addr[2], disp_pitch[2], disp_written[2], disp_readback_ok[2];
static void block(unsigned l, unsigned y0) {
    uintptr_t base=disp_addr[l]; uint32_t pitch=disp_pitch[l]&0xffff;
    if(!(disp_src&(1u<<l)) || pitch<1100*4 || base<FB_LO || base+(uintptr_t)pitch*(y0+400)>FB_HI) return;
    for(unsigned y=y0;y<y0+400;y++) {
        volatile uint32_t *row=(volatile uint32_t *)(base+(uintptr_t)y*pitch);
        for(unsigned x=300;x<1100;x++) row[x]=0xffffffffu;
    }
    __asm__ volatile("dsb sy":::"memory");
    disp_written[l]=800*400;
    disp_readback_ok[l]=((volatile uint32_t *)(base+(uintptr_t)(y0+200)*pitch))[700]==0xffffffffu;
}
void display_test_draw(void) {
#ifndef STAGE0_UFS_QEMU
    disp_src=rd32(OVL0+SRC_CON);
    for(unsigned l=0;l<2;l++) {
        disp_con[l]=rd32(OVL0+L_CON(l)); disp_addr[l]=rd32(OVL0+L_ADDR(l)); disp_pitch[l]=rd32(OVL0+L_PITCH(l));
    }
    block(0,300);
    block(1,1000);
#endif
}

/* M2 step 2: hand OVL0's top layer (L1, LK's overlay, above the logo) to XNU's text console.
 * Per-pixel alpha off on L1 of both OVL halves (left 0x14402000, right 0x14602000 scans the
 * same buffer +0x16d4), as mtkloader display_alpha_off(): XNU writes 0x00rrggbb, which with
 * alpha on is fully transparent. Returns the buffer address, or 0 if L1 is not usable. */
#define OVL_R 0x14602000ul
uint32_t disp_l1_con_before[2], disp_l1_con_after[2];
uint64_t display_console_prepare(void) {
#ifdef STAGE0_UFS_QEMU
    return 0;
#else
    uint32_t src=rd32(OVL0+SRC_CON), addr=rd32(OVL0+L_ADDR(1)), pitch=rd32(OVL0+L_PITCH(1))&0xffff;
    if(!(src&2) || pitch!=2944*4 || addr<FB_LO || (uint64_t)addr+(uint64_t)pitch*1840>FB_HI) return 0;
    const uintptr_t side[2]={OVL0,OVL_R};
    for(unsigned i=0;i<2;i++) {
        disp_l1_con_before[i]=rd32(side[i]+L_CON(1));
        *(volatile uint32_t *)(side[i]+L_CON(1))=disp_l1_con_before[i]&~(1u<<8);
        __asm__ volatile("dsb sy":::"memory");
        disp_l1_con_after[i]=rd32(side[i]+L_CON(1));
    }
    /* clear the overlay to opaque black so stale logo/warning pixels do not show through */
    for(uint64_t off=0;off<(uint64_t)pitch*1840;off+=4)*(volatile uint32_t *)(addr+off)=0xff000000u;
    __asm__ volatile("dsb sy":::"memory");
    return addr;
#endif
}
