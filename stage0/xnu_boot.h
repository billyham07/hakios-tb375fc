#ifndef TB375FC_XNU_BOOT_H
#define TB375FC_XNU_BOOT_H
#include <stdint.h>
/* Load the embedded XNUP Mach-O, enter it, and return at the selected checkpoint, on timeout, or on an early exception.
 * The kernel currently packed is the open QEMU/BCM2837 build, not an MT6897 kernel. */
unsigned xnu_boot_run(uint8_t *msg, unsigned cap);
#ifdef STAGE0_XNU_UFS_RO
void xnu_boot_ufs_ro(uintptr_t mmio, uint32_t head_crc);
#endif

#ifdef STAGE0_NEXT_HOOK
/* Optional debug probe, called at the entry of xnu_boot_run and before it:
 * weak no-op in start.S unless a build overrides it. */
void stage0_next_hook(void);
#endif
#endif
