/* MT6897 AFE / I2S4. LOS FDT: four-slot TDM, GPIO4/5/62/65 function 5.
 * References: lenovo-mt8792-modules mt6897-afe-{clk,pcm}.c, mt6897-dai-i2s.c,
 * mt6897-misc-control.c, clk-mt6897{,-adsp,-peri}.c, clk-pll.c.
 * tbafe=1 snapshot, 2 run clocks/observe amp PLL, 3 DSP + quiet sine, 4 DL0 PCM DMA.
 */
#include <vm/vm_kern.h>
#include <mach/vm_param.h>
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);

static uint64_t af_smc(uint64_t op)
{
    register uint64_t x0 __asm__("x0") = 0xc2000517, x1 __asm__("x1") = op;
    register uint64_t x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return x0;
}
static uint32_t af_rd(vm_offset_t b, unsigned o) { return *(volatile uint32_t *)(b + o); }
static void af_wr(vm_offset_t b, unsigned o, uint32_t v)
{
    *(volatile uint32_t *)(b + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

#if TBA_PROFILE_AVAILABLE
#include "tb375fc_pcm.h"
#endif

static void
tbafe_test(void)
{
    uint32_t mode = 0;
    PE_parse_boot_argn("tbafe", &mode, sizeof(mode));
    if (!mode) return;
    vm_offset_t spm = ml_io_map(0x1c001000, 0x1000);
    vm_offset_t top = ml_io_map(0x10000000, 0x1000);
    vm_offset_t pll = ml_io_map(0x1000c000, 0x1000);
    vm_offset_t peri = ml_io_map(0x11036000, 0x1000);
    vm_offset_t ifr = ml_io_map(0x10001000, 0x1000);
    if (!spm || !top || !pll || !peri || !ifr) return;
    uint32_t power = af_rd(spm, 0xe2c);
    printf("tb375fc-afe: boot AUDIO_PWR_CON=0x%08x prot=0x%08x/0x%08x peri18=0x%08x\n",
        power, af_rd(ifr, 0xe0), af_rd(ifr, 0xec), af_rd(peri, 0x18));
    printf("tb375fc-afe: top70=0x%08x b0=0x%08x c0=0x%08x e0=0x%08x APLL2=%08x/%08x/%08x/%08x/%08x\n",
        af_rd(top, 0x70), af_rd(top, 0xb0), af_rd(top, 0xc0), af_rd(top, 0xe0),
        af_rd(pll, 0x33c), af_rd(pll, 0x340), af_rd(pll, 0x344), af_rd(pll, 0x348), af_rd(pll, 0x34c));
    printf("tb375fc-afe: pins mode0=%08x mode7=%08x mode8=%08x\n",
        ag_rd(0x300), ag_rd(0x370), ag_rd(0x380));
    if ((power & 0xc0000000u) != 0xc0000000u) {
        printf("tb375fc-afe: audio domain off; power-on needed\n");
        return;
    }
    vm_offset_t afe = ml_io_map(0x11050000, 0x9000);
    if (!afe) return;
    printf("tb375fc-afe: top=%08x/%08x/%08x/%08x/%08x engen=%08x in4=%08x out4=%08x dl0=%08x\n",
        af_rd(afe, 0), af_rd(afe, 4), af_rd(afe, 8), af_rd(afe, 12), af_rd(afe, 16),
        af_rd(afe, 0x14), af_rd(afe, 0x13c0), af_rd(afe, 0x1540), af_rd(afe, 0x4460));
    if (mode == 1) return;
#if TBA_PROFILE_AVAILABLE
    /* The probe measured the domain, PERI gates, top muxes and pad muxes already on.
     * APLL2 PCW=0x78fd5264 / postdiv16 / 24 fraction bits = 196.608 MHz;
     * only its power/ISO and the AFE module gates need enabling. */
    const unsigned offsets[] = {0, 4, 8, 12, 16, 0x14, 0x38, 0x4380,
        0x13c0, 0x13c4, 0x13c8, 0x13cc, 0x13d0, 0x13e0, 0x13e4,
        0x1540, 0x1544, 0x1550, 0x15e0, 0x20, 0x24,
        0x4400, 0x4440, 0x4444, 0x4450, 0x4454, 0x4460, 0x2f04, 0x2f24, 0x2f44, 0x2f64};
    uint32_t saved[sizeof(offsets) / sizeof(offsets[0])];
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) saved[i] = af_rd(afe, offsets[i]);
    uint32_t ppwr = af_rd(pll, 0x34c), pen = af_rd(pll, 0x33c), ptune = af_rd(pll, 0xc);
    uint32_t pins0 = ag_rd(0x300), pins7 = ag_rd(0x370), pins8 = ag_rd(0x380);
    af_wr(pll, 0x34c, ppwr | 1); delay(1);
    af_wr(pll, 0x34c, (ppwr | 1) & ~2u); delay(1);
    af_wr(pll, 0x33c, pen | 1);
    af_wr(pll, 0xc, ptune | 2); delay(20);
    ag_wr(0x300, (pins0 & ~0xff0000u) | 0x550000u);
    ag_wr(0x370, (pins7 & ~0xf000000u) | 0x5000000u);
    ag_wr(0x380, (pins8 & ~0xf0u) | 0x50u);
    for (unsigned i = 0; i <= 16; i += 4) af_wr(afe, i, 0);
    af_wr(afe, 0x4380, af_rd(afe, 0x4380) | 1); /* CBIP */
    af_wr(afe, 0x38, 0x375);                  /* APLL2 tuner, mt6897_apll2_enable */
    af_wr(afe, 0x14, af_rd(afe, 0x14) | 9);  /* AFE + APLL2 engine */
    uint32_t fmt = (1u << 28) | (3u << 23) | (31u << 16) | (31u << 11) | (5u << 6);
    af_wr(afe, 0x1540, fmt);
    /* ETDM IN4/OUT4 CON1..: the values LOS has while its speakers play (regmap dump,
     * work/evidence/audio-20261116/los-playing-afe.txt); the earlier source-derived ones were silent. */
    af_wr(afe, 0x1544, 0x200184c5);
    af_wr(afe, 0x1550, 0x0a000445);
    af_wr(afe, 0x13c0, fmt | 2);              /* feedback IN4 shares OUT4 clock */
    af_wr(afe, 0x13c4, 0x80098465);
    af_wr(afe, 0x13c8, 0x0410c462);
    af_wr(afe, 0x13cc, 0x15f80000);
    af_wr(afe, 0x13d0, 0x00a00100);
    af_wr(afe, 0x13e0, 0x40004000);
    af_wr(afe, 0x13e4, 6u << 10);
    /* IN4 sync source OUT4 master (8), OUT4 source IN4 master (0), vendor cowork mapping. */
    af_wr(afe, 0x15e0, 0x88b2a008);
    af_wr(afe, 0x1204, 0x000000b8);
    af_wr(afe, 0x1540, fmt | 1);
    af_wr(afe, 0x13c0, fmt | 3);
    IOSleep(10);
    printf("tb375fc-afe: running APLL2pwr=%08x engen=%08x IN4=%08x OUT4=%08x CON4=%08x\n",
        af_rd(pll, 0x34c), af_rd(afe, 0x14), af_rd(afe, 0x13c0), af_rd(afe, 0x1540), af_rd(afe, 0x1550));
    /* For mode >= 4, start DL0 DMA on an all-zero ring BEFORE unmuting the amplifiers so I2S4
     * is actively clocking clean zeros when HMUTE clears (eliminates boot-time unmute pop). */
    vm_offset_t ring = 0;
    vm_size_t size = 0;
    unsigned dma_bytes = 0;
    uint64_t pa = 0;
    uint32_t dl = 0;
    int dl_started = 0;
    if (mode >= 4 && !tb_stopping) {
        dma_bytes = mode >= 5 ? 16384 : 4096;
        size = round_page(dma_bytes);
        uint64_t sideband = af_smc(7), dram = af_smc(1);
        printf("tb375fc-afe: SMC sidebands=%llx DRAM=%llx\n", sideband, dram);
        if (kmem_alloc_contig(kernel_map, &ring, size, PAGE_MASK, 0, 0,
            KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
            FlushPoC_DcacheRegion(ring, size);
            pa = kvtophys(ring);
            af_wr(afe, 0x20, 0);
            af_wr(afe, 0x24, 0xff); /* remove sine override */
            af_wr(afe, 0x4400, af_rd(afe, 0x4400) & ~2u);
            af_wr(afe, 0x4440, pa >> 32);
            af_wr(afe, 0x4444, (uint32_t)pa);
            af_wr(afe, 0x4450, (pa + dma_bytes - 1) >> 32);
            af_wr(afe, 0x4454, (uint32_t)(pa + dma_bytes - 1));
            af_wr(afe, 0x2f04, 1); af_wr(afe, 0x2f24, 2);
            af_wr(afe, 0x2f44, 1); af_wr(afe, 0x2f64, 2);
            dl = (af_rd(afe, 0x4460) & ~0x1000ff1fu) | (10u << 8) | 8;
            af_wr(afe, 0x4460, dl | (1u << 28));
            dl_started = 1;
            IOSleep(2);
            printf("tb375fc-afe: DL0 S16LE stereo ring=%llx bytes=%u con=%08x\n", pa, dma_bytes, af_rd(afe, 0x4460));
        } else printf("tb375fc-afe: no contiguous PCM memory\n");
    }
    af_cur_db = 720;
    for (unsigned ch = 0; ch < 4 && !tb_stopping; ch++) {
        uint8_t addr = 0x34 + ch;
        uint16_t ctrl = 0, st = 0, wdt = 0, dummy = 0;
        int r = a_read(addr, 4, &ctrl);
        if (!r) r = a_checked(addr, 4, ctrl & ~1u);
        IOSleep(3);
        if (!r) r = a_read(addr, 1, &st);
        printf("tb375fc-afe: amp 0x%x PLL status=%04x locked=%u error=%d\n", addr, st, (st & 0x11) == 0x11, r);
        if (mode >= 3 && !r && (st & 0x11) == 0x11) {
            /* Start as aw883xx_device_start + buntOS 0166/0167:
             * AMPPD on -> DSP CRC32 check -> DSP bypass -> vcalb & factory cali_re ->
             * DSP on + WDT check -> initial VBAT Vmax limit -> clear HMUTE at -90 dB. */
            r = a_checked(addr, 4, ctrl & ~3u);
            IOSleep(2);
            if (!r) (void)a_dsp_crc_verify(ch, ctrl);
            if (!r) r = a_checked(addr, 4, ctrl & ~3u); /* bypass DSP for vcalb + cali_re */
            if (!r) {
                (void)a_set_vcalb(ch);
                (void)a_set_cali_re(ch);
            }
            if (!r) r = a_checked(addr, 4, ctrl & ~7u);
            IOSleep(3);
            if (!r) r = a_read(addr, 0x42, &wdt);
            a_read(addr, 1, &st);
            printf("tb375fc-afe: amp 0x%x DSP status=%04x WDT=%04x error=%d\n", addr, st, wdt, r);
            if (!r && (addr == 0x34 || addr == 0x36)) { /* I2SCTRL CHSEL=left, as LOS sets these two */
                uint16_t i2s = 0;
                if (!a_read(addr, 6, &i2s)) a_checked(addr, 6, (i2s & ~0x0c00u) | 0x0400);
            }
            if (!r && wdt) {
                a_monitor_update_ch(ch, 1); /* VBAT limit in place before any sound */
                if (mode < 5) a_checked(addr, 5, 0x4005); /* -24 dB for sine/static test */
                a_checked(addr, 4, ctrl & ~0x107u);
                a_read(addr, 2, &dummy); a_read(addr, 2, &dummy); /* aw_dev_clear_int_status */
            }
        }
    }
    if (mode == 3) {
        /* mt6897_sgen_set: select output pair O116/117, then O118/119.
         * Two tones at 48k/64 and 48k/32, amplitude 1/16, two seconds each. */
        for (unsigned pair = 58; pair <= 59 && !tb_stopping; pair++) {
            af_wr(afe, 0x24, (10u << 12) | (1u << 8) | pair);
            af_wr(afe, 0x20, (1u << 26) | (3u << 20) | (2u << 12) | (3u << 8) | 1);
            printf("tb375fc-afe: sine O%u/O%u con0=%08x con1=%08x\n", pair * 2, pair * 2 + 1, af_rd(afe, 0x20), af_rd(afe, 0x24));
            for (unsigned j = 0; j < 20 && !tb_stopping; j++) IOSleep(100);
        }
    }
    if (dl_started && !tb_stopping) {
        if (mode == 4) {
            static const int16_t wave[16] = {0,784,1448,1892,2048,1892,1448,784,0,-784,-1448,-1892,-2048,-1892,-1448,-784};
            int16_t *samples = (int16_t *)ring;
            for (unsigned i = 0; i < 1024; i++) {
                samples[i * 2] = wave[(i / 4) & 15]; /* 750 Hz */
                samples[i * 2 + 1] = wave[(i / 2) & 15]; /* 1500 Hz */
            }
            FlushPoC_DcacheRegion(ring, size);
        }
        if (mode >= 5) af_stream(afe, ring, pa, dma_bytes);
        for (unsigned i = 0; mode == 4 && i < 12 && !tb_stopping; i++) {
            IOSleep(100);
            printf("tb375fc-afe: DMA t=%u cur=%x:%08x L=%08x R=%08x\n", i,
                af_rd(afe, 0x4448), af_rd(afe, 0x444c), af_rd(afe, 0x445c), af_rd(afe, 0x4458));
        }
    }
    /* Vendor aw883xx_device_stop order: HMUTE first, wait 4 ms, then DSPBY/AMPPD/PWDN. */
    for (unsigned ch = 0; ch < 4; ch++) {
        uint16_t ctrl = 0, st = 0, is = 0, vs = 0, cap = 0;
        a_read(0x34 + ch, 1, &st); a_read(0x34 + ch, 0x24, &is);
        a_read(0x34 + ch, 0x25, &vs); a_read(0x34 + ch, 0x27, &cap);
        printf("tb375fc-afe: amp 0x%x final status=%04x I=%04x V=%04x capture=%04x\n", 0x34 + ch, st, is, vs, cap);
        if (!a_read(0x34 + ch, 4, &ctrl)) a_checked(0x34 + ch, 4, ctrl | 0x100u);
    }
    IOSleep(4);
    for (unsigned ch = 0; ch < 4; ch++) {
        uint16_t ctrl = 0;
        if (!a_read(0x34 + ch, 4, &ctrl)) a_checked(0x34 + ch, 4, ctrl | 0x107u);
    }
    if (dl_started) {
        af_wr(afe, 0x4460, dl);
        IOSleep(2);
        kmem_free(kernel_map, ring, size);
    }
    if (mode >= 4) af_smc(2);
    af_wr(afe, 0x20, 0);
    af_wr(afe, 0x13c0, fmt | 2);
    af_wr(afe, 0x1540, fmt);
    for (unsigned i = sizeof(offsets) / sizeof(offsets[0]); i > 5; i--) af_wr(afe, offsets[i - 1], saved[i - 1]);
    printf("tb375fc-afe: restored before gating engen=%08x OUT4=%08x DL0=%08x\n",
        af_rd(afe, 0x14), af_rd(afe, 0x1540), af_rd(afe, 0x4460));
    for (unsigned i = 5; i > 0; i--) af_wr(afe, offsets[i - 1], saved[i - 1]);
    ag_wr(0x300, pins0); ag_wr(0x370, pins7); ag_wr(0x380, pins8);
    af_wr(pll, 0xc, ptune);
    af_wr(pll, 0x33c, pen);
    af_wr(pll, 0x34c, ppwr);
    printf("tb375fc-afe: stopped and restored APLL2pwr=%08x\n", af_rd(pll, 0x34c));
#endif
}
