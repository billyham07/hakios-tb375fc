/* MT6897 TOPRGU watchdog (mediatek,mt6897-wdt / mt6589-wdt at 0x1c00a000, per the device FDT).
 * Register layout and keys as Linux drivers/watchdog/mtk_wdt.c and HakiOS mtkloader/mtkdbg.h.
 * Armed just before XNU is entered: any hang (XNU, a park(), a restore loop) resets the SoC, LK
 * boots boot_a again, stage0 finds the one-shot request consumed and chains straight to LOS.
 */
#include <stdint.h>
#ifndef STAGE0_UFS_QEMU
#define WDT_BASE    0x1c00a000ul
#define WDT_MODE    (WDT_BASE+0x00)
#define WDT_LENGTH  (WDT_BASE+0x04)
#define WDT_RESTART (WDT_BASE+0x08)
#define MODE_KEY    0x22000000u
#define LENGTH_KEY  0x8u
#define RESTART_KEY 0x1971u
static uint32_t rd32(uintptr_t p) { return *(volatile uint32_t *)p; }
static void wr32(uintptr_t p,uint32_t v) { *(volatile uint32_t *)p=v; __asm__ volatile("dsb sy":::"memory"); }
#endif
uint32_t wdt_entry_mode, wdt_entry_length, wdt_armed_seconds;
void wdt_arm(uint32_t seconds) {
#ifdef STAGE0_UFS_QEMU
    (void)seconds;
#else
    wdt_entry_mode=rd32(WDT_MODE); wdt_entry_length=rd32(WDT_LENGTH);
    if(seconds>31)seconds=31;
    /* length unit: 512/32768 s; field starts at bit 5 */
    wr32(WDT_LENGTH,((seconds*64u)<<5)|LENGTH_KEY);
    wr32(WDT_RESTART,RESTART_KEY);
    /* Keep every mode bit LK set (0x7d on TB375FC: EXRST_EN, IRQ/DUAL, ...), only force EN.
     * mtkloader's MODE_KEY|1 (MT6768) dropped EXRST_EN here: the expiry then ended in BootROM
     * with no preloader (devloop 20261107T122357Z). This is what an early-hanging stock Linux gets. */
    wr32(WDT_MODE,(wdt_entry_mode&0x00ffffffu)|MODE_KEY|1u);
    wdt_armed_seconds=seconds;
#endif
}
void wdt_kick(void) {
#ifndef STAGE0_UFS_QEMU
    if(wdt_armed_seconds)wr32(WDT_RESTART,RESTART_KEY);
#endif
}
/* Give Linux the watchdog the way LK left it. */
void wdt_restore(void) {
#ifndef STAGE0_UFS_QEMU
    if(!wdt_armed_seconds)return;
    wr32(WDT_RESTART,RESTART_KEY);
    wr32(WDT_LENGTH,(wdt_entry_length&~0x1fu)|LENGTH_KEY);
    wr32(WDT_RESTART,RESTART_KEY);
    wr32(WDT_MODE,(wdt_entry_mode&0x00ffffffu)|MODE_KEY);
#endif
}
