/* M2b: physical keypad reads only; restore only SPI170's new edge pending bit.
 * Snapshot remains in stage0 and covers early-exception returns as well.
 * No keypad/clock/pinctrl/PMIC writes; never enables or acknowledges an SPI.
 */
#include <stdint.h>
#include "../devices/tb375fc/drivers/input/tb375fc_key.h"
#ifndef STAGE0_UFS_QEMU
#define D 0x0c400000ul
#define KP TB_KEY_PHYS
static uint16_t en,deb,sel;
static uint32_t cfg_mode;
static int armed;
static uint16_t r16(uintptr_t p) { return *(volatile uint16_t *)p; }
static uint32_t r32(uintptr_t p) { return *(volatile uint32_t *)p; }
/* Mapped bit only (volume-down, bit0): a press also clears unmapped 9-stride bits. */
static int released(void) { return r16(KP+4)&1; }
#endif
/* 0: accepted; 1: controller/SPI170 entry state; 2: a key is held. *value: raw words. */
int key_ro_prepare(uint64_t *value) {
#ifdef STAGE0_UFS_QEMU
    *value=0;
    return 0; /* no physical mapping, fixture, or fabricated events */
#else
    armed=0; en=r16(KP+0x24); deb=r16(KP+0x18); sel=r16(KP+0x20);
    uint32_t e=r32(D+0x114),a=r32(D+0x314),pd=r32(D+0x214),cfg=r32(D+0xc28);
    /* en | KP+4 | SPI170 enable/active/pending bit | cfg[21:20] */
    *value=(uint64_t)en<<48|(uint64_t)r16(KP+4)<<32|(uint64_t)((e>>10)&1)<<12|(uint64_t)((a>>10)&1)<<8|(uint64_t)((pd>>10)&1)<<4|((cfg>>20)&3);
    cfg_mode=(cfg>>20)&3;
    if (!tb_key_entry(en,r16(KP+4),e,a,pd,cfg)) return 1;
    if (!released()) return 2;
    armed=1;
    return 0;
#endif
}
/* What the return path saw (printed by xnu_boot_run): bit0 key held at return, bit1 still
 * held after 3 s, bit2 keypad registers changed, bit3 SPI170 enabled/active, bit4 SPI170
 * pending stuck after W1C. Never parks: a held key is harmless to Android, and a park() hung
 * the phone until the watchdog while someone was pressing (devloop 20261107T150505Z). */
uint32_t key_ro_status;
void key_ro_restore(void) {
#ifndef STAGE0_UFS_QEMU
    if(!armed)return;
    uint64_t start,now,quiet,freq;
    __asm__ volatile("mrs %0,cntpct_el0":"=r"(start));
    __asm__ volatile("mrs %0,cntfrq_el0":"=r"(freq));
    key_ro_status=0; quiet=start;
    do {
        __asm__ volatile("mrs %0,cntpct_el0":"=r"(now));
        if(!released()) { quiet=now; key_ro_status|=1; }
        if(now-start>3*freq) { key_ro_status|=2; break; }
    } while(now-quiet<freq/10);
    if(r16(KP+0x24)!=en || r16(KP+0x18)!=deb || r16(KP+0x20)!=sel ||
       ((r32(D+0xc28)>>20)&3)!=cfg_mode) key_ro_status|=4;
    if(!tb_key_irq_idle(r32(D+0x114),r32(D+0x314))) key_ro_status|=8;
    /* W1C, one bit only: never RMW another interrupt or touch secure groups. */
    if(r32(D+0x214)&TB_KEY_IRQ_BIT) {
        *(volatile uint32_t *)(D+0x294)=TB_KEY_IRQ_BIT;
        __asm__ volatile("dsb sy":::"memory");
    }
    if(r32(D+0x214)&TB_KEY_IRQ_BIT) key_ro_status|=16;
#endif
}
