/* QEMU virt-only PCI setup, substitutes for LK's UFS initialization.
 * NEVER linked into the TB375FC ufs-ro variant. Device must be at PCI 01.0,
 * ECAM=0x4010000000 (virt highmem default), BAR0=0x10000000. */
#include <stdint.h>
#include <stddef.h>
#if !defined(UFS_QEMU_DISABLED) && !defined(UFS_QEMU_COLD)
static uint32_t old_list[256] __attribute__((aligned(1024)));
#endif
static void put(uintptr_t p, uint32_t v)
{ *(volatile uint32_t *)p = v; __asm__ volatile("dsb sy" ::: "memory"); }
uintptr_t ufs_qemu_prepare(void)
{
    uintptr_t cfg = 0x4010000000ul + (1ul << 15), base = 0x10000000;
    put(cfg + 0x10, base); put(cfg + 0x14, 0);
    *(volatile uint16_t *)(cfg + 4) = 6; /* memory decoding + bus mastering */
    __asm__ volatile("dsb sy" ::: "memory");
#if !defined(UFS_QEMU_DISABLED) && !defined(UFS_QEMU_COLD)
    put(base + 0x34, 1);
    put(base + 0x90, 0); put(base + 0x94, 0); put(base + 0x98, 0);
    put(base + 0x9c, 0);
    put(base + 0x90, 0x16); /* DME_LINK_STARTUP; confined to this test adapter */
    put(base + 0x20, ~0u);
    put(base + 0x50, (uintptr_t)old_list);
    put(base + 0x54, (uint64_t)(uintptr_t)old_list >> 32);
    put(base + 0x24, 1);
    put(base + 0x60, 1);
#endif
    return base;
}
