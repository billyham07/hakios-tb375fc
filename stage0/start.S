/*
 * TB375FC stage0, relocating form.
 *
 * Payload layout built by bin/ipados-stage0-build.py (base = where LK loads it):
 *   base + 0          arm64 Image header whose code0 branches to stage0 below
 *   base + 0x200000   unmodified LOS Image (L bytes)
 *   base + T          this stage0 (T = 0x200000 + L rounded up to 4 KiB)
 *
 * On TB375FC, Linux runs as an EL1 guest under MediaTek GenieZone and the
 * platform (MKP etc.) expects the kernel physically at the LK load address, so
 * stage0 copies the LOS Image back to base + 0 and enters it there with the Linux
 * boot contract (x0 = FDT, x1..x3 = 0, MMU off, unchanged EL). stage0 itself sits
 * past base + 0x200000 + L, so the copy (dest < src, ascending) never overwrites it.
 *
 * Variants: STAGE0_RECORD also snapshots entry state into FDT /chosen.
 */
#include "stage0.h"

	.section .text.head, "ax"
	.globl _start
_start:
	b	entry
	.long	0
	/* Parameters patched by the build script (offsets relative to _start). */
	.globl stage0_params
stage0_params:
param_base_rel:	.quad	0	/* payload base - _start (negative) */
param_src_rel:	.quad	0	/* embedded LOS Image - _start (negative) */
param_size:	.quad	0	/* LOS Image bytes, multiple of 16 */
param_magic:	.quad	0x3053303542335442	/* "BT3B50S0": build script locates block by this */
#ifdef XNU_BOOT
	.globl stage0_payload_rel
	.globl stage0_payload_size
stage0_payload_rel:	.quad	0	/* XNUP payload - _start */
stage0_payload_size:	.quad	0
#endif

	.text
	.globl stage0_next_hook
stage0_next_hook:
	ret

entry:
	mov	x19, x0
	mov	x20, x1
	mov	x21, x2
	mov	x22, x3

	adr	x9, _start
	ldr	x10, param_base_rel
	add	x23, x9, x10			/* x23 = payload base = final Linux entry */
	ldr	x10, param_src_rel
	add	x24, x9, x10			/* x24 = embedded LOS Image */
	ldr	x25, param_size			/* x25 = LOS Image size */

#ifdef STAGE0_RECORD
	adr	x9, diag
	stp	x19, x20, [x9, #DIAG_X0]
	stp	x21, x22, [x9, #DIAG_X2]
	mrs	x10, CurrentEL
	str	x10, [x9, #DIAG_CURRENTEL]
	lsr	x10, x10, #2
	and	x10, x10, #3
	mov	x11, xzr
	mov	x12, xzr
	cmp	x10, #2
	b.eq	1f
	cmp	x10, #1
	b.ne	2f
	mrs	x11, sctlr_el1
	b	2f
1:	mrs	x11, sctlr_el2
	mrs	x12, hcr_el2
2:	stp	x11, x12, [x9, #DIAG_SCTLR]
	mrs	x10, cntfrq_el0
	mrs	x11, cntpct_el0
	stp	x10, x11, [x9, #DIAG_CNTFRQ]
	mrs	x10, midr_el1
	mrs	x11, mpidr_el1
	stp	x10, x11, [x9, #DIAG_MIDR]
	mrs	x10, daif
	mrs	x11, ctr_el0
	stp	x10, x11, [x9, #DIAG_DAIF]
	mrs	x10, id_aa64mmfr0_el1
	mrs	x11, id_aa64pfr0_el1
	stp	x10, x11, [x9, #DIAG_MMFR0]
	stp	x23, x23, [x9, #DIAG_BASE]	/* stage0 payload base, Linux entry */
#endif

	/* D-cache line size from CTR_EL0.DminLine. */
	mrs	x10, ctr_el0
	ubfx	x10, x10, #16, #4
	mov	x26, #4
	lsl	x26, x26, x10			/* x26 = line bytes */

#ifdef STAGE0_UFS_RO
    /* Discard stale cache aliases before initializing our NOLOAD storage. */
    adr x0, __bss_start
    adr x1, _end
    bl dcache_civac_range
    adr x0, __bss_start
    adr x1, _end
6:  strb wzr, [x0], #1
    cmp x0, x1
    b.lo 6b
    adr x10, stack_top
    mov sp, x10
    mov x0, x19
    bl stage0_ufs_main
    mov x0, x19
    bl stage0_fdt_extent
    cbz x0, 7f
    add x1, x19, x0
    mov x0, x19
    bl dcache_civac_range
7:
#endif

	/*
	 * 1. Clean+invalidate [base, src + size) to PoC: pushes any dirty lines
	 *    the previous stage left (so uncached reads see current data) and
	 *    drops lines that would otherwise later shadow the copied kernel.
	 */
	mov	x0, x23
	add	x1, x24, x25
	bl	dcache_civac_range

	/* 2. Copy the LOS Image down to base (dest < src: ascending is overlap-safe). */
	mov	x0, x23
	mov	x1, x24
	mov	x2, x25
3:	ldp	x10, x11, [x1], #16
	stp	x10, x11, [x0], #16
	subs	x2, x2, #16
	b.ne	3b

	/* 3. Drop anything that could shadow the new bytes, then I-cache. */
	mov	x0, x23
	add	x1, x23, x25
	bl	dcache_civac_range
	ic	iallu
	dsb	sy
	isb

#ifdef STAGE0_RECORD
	adr	x10, stack_top
	mov	sp, x10
	mov	x0, x19
	adr	x1, diag
	bl	stage0_main
	mov	x0, x19
	bl	stage0_fdt_extent
	cbz	x0, 4f
	add	x1, x19, x0
	mov	x0, x19
	bl	dcache_civac_range
4:
#endif

	mov	x0, x19
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	br	x23

/* x0 = start, x1 = end, x26 = line size; clobbers x0, x12. */
dcache_civac_range:
	sub	x12, x26, #1
	bic	x0, x0, x12
5:	dc	civac, x0
	add	x0, x0, x26
	cmp	x0, x1
	b.lo	5b
	dsb	sy
	ret

#ifdef XNU_BOOT
	.globl jump_to_kernel
	.globl xnu_return_stub
	.globl xnu_back
/* XNU replaces LR, both stacks, callee-saved registers and EL1 mappings.
 * Save outside its RAM window; return without touching the kernel stack. */
jump_to_kernel:
	adr x10, xnu_context
	stp x18, x19, [x10, #0]
	stp x20, x21, [x10, #16]
	stp x22, x23, [x10, #32]
	stp x24, x25, [x10, #48]
	stp x26, x27, [x10, #64]
	stp x28, x29, [x10, #80]
	str x30, [x10, #96]
	mrs x9, spsel
	str x9, [x10, #120]
	mrs x9, daif
	str x9, [x10, #128]
	msr daifset, #0xf
	msr spsel, #1
	mov x9, sp
	str x9, [x10, #112]
	mrs x9, sp_el0
	str x9, [x10, #104]
	mrs x9, ttbr0_el1
	str x9, [x10, #136]
	mrs x9, ttbr1_el1
	str x9, [x10, #144]
	mrs x9, tcr_el1
	str x9, [x10, #152]
	mrs x9, mair_el1
	str x9, [x10, #160]
	mrs x9, sctlr_el1
	str x9, [x10, #168]
	mrs x9, vbar_el1
	str x9, [x10, #176]
	mrs x9, cpacr_el1
	str x9, [x10, #184]
	mrs x9, cntv_ctl_el0
	str x9, [x10, #192]
	mrs x9, cntv_cval_el0
	str x9, [x10, #200]
	mrs x9, cntkctl_el1
	str x9, [x10, #208]
	mrs x9, contextidr_el1
	str x9, [x10, #216]
	mrs x9, tpidr_el1
	str x9, [x10, #224]
	mrs x9, tpidr_el0
	str x9, [x10, #232]
	mrs x9, tpidrro_el0
	str x9, [x10, #240]
	ldr x9, [x10, #120]
	msr spsel, x9
	dsb sy
	mov x16, x0
	mov x0, x1
	br x16
/* x0/x1: log PA/length; x2/x3: reason/code; x4..x7: exception state. */
xnu_return_stub:
	msr daifset, #0xf
	mrs x9, sctlr_el1
	bic x9, x9, #1
	bic x9, x9, #4
	bic x9, x9, #0x1000
	msr sctlr_el1, x9
	isb
	adr x9, xnu_back
	stp x0, x1, [x9]
	stp x2, x3, [x9, #16]
	stp x4, x5, [x9, #32]
	stp x6, x7, [x9, #48]
	mov w10, #1
	str w10, [x9, #64]
	adr x10, xnu_context
	msr cntv_ctl_el0, xzr
	ldr x9, [x10, #136]
	msr ttbr0_el1, x9
	ldr x9, [x10, #144]
	msr ttbr1_el1, x9
	ldr x9, [x10, #152]
	msr tcr_el1, x9
	ldr x9, [x10, #160]
	msr mair_el1, x9
	ldr x9, [x10, #176]
	msr vbar_el1, x9
	ldr x9, [x10, #184]
	msr cpacr_el1, x9
	ldr x9, [x10, #200]
	msr cntv_cval_el0, x9
	ldr x9, [x10, #208]
	msr cntkctl_el1, x9
	ldr x9, [x10, #216]
	msr contextidr_el1, x9
	ldr x9, [x10, #224]
	msr tpidr_el1, x9
	ldr x9, [x10, #232]
	msr tpidr_el0, x9
	ldr x9, [x10, #240]
	msr tpidrro_el0, x9
	isb
	tlbi vmalle1
	dsb sy
	ic iallu
	isb
	ldr x9, [x10, #168]
	msr sctlr_el1, x9
	isb
	msr spsel, #1
	ldr x9, [x10, #104]
	msr sp_el0, x9
	ldr x9, [x10, #112]
	mov sp, x9
	ldr x9, [x10, #120]
	msr spsel, x9
#if XNU_CHECKPOINT == 51 || XNU_CHECKPOINT == 21 || defined(STAGE0_XNU_RTCLOCK)
	/* C needs a valid stack, but must run before CNTV_CTL/DAIF restore.
	 * Its snapshot is in stage0, not XNU RAM; also covers exception exits. */
	bl gic_return_restore
	adr x10, xnu_context
#endif
	ldr x9, [x10, #192]
	msr cntv_ctl_el0, x9
	ldp x18, x19, [x10, #0]
	ldp x20, x21, [x10, #16]
	ldp x22, x23, [x10, #32]
	ldp x24, x25, [x10, #48]
	ldp x26, x27, [x10, #64]
	ldp x28, x29, [x10, #80]
	ldr x30, [x10, #96]
	ldr x9, [x10, #128]
	msr daif, x9
	ret

#endif

#if defined(STAGE0_RECORD) || defined(STAGE0_UFS_RO)
	.bss
#ifdef XNU_BOOT
	.balign	16
xnu_back:
	.space	72
	.balign 64
xnu_context:
	.space 256
#endif
	.balign	16
	.globl diag
diag:
	.space	DIAG_BYTES
	.balign	16
stack:
	.space	16384
stack_top:
#endif
