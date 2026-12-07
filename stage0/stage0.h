/* Shared constants for start.S and stage0.c. */
#ifndef TB375FC_STAGE0_H
#define TB375FC_STAGE0_H

/* LOS Image is embedded here; 2 MiB keeps the Linux "anywhere" alignment rule. */
#define STAGE0_LINUX_OFFSET 0x200000
/* Patched to the real total footprint by the build script. */
#define STAGE0_IMAGE_SIZE_PLACEHOLDER 0

/* Diagnostic record: 17 little-endian u64 words written by start.S. */
#define DIAG_X0 0
#define DIAG_X2 16
#define DIAG_CURRENTEL 32
#define DIAG_SCTLR 40      /* followed by HCR_EL2 at 48 */
#define DIAG_CNTFRQ 56     /* followed by CNTPCT_EL0 at 64 */
#define DIAG_MIDR 72       /* followed by MPIDR_EL1 at 80 */
#define DIAG_DAIF 88       /* followed by CTR_EL0 at 96 */
#define DIAG_MMFR0 104     /* followed by ID_AA64PFR0_EL1 at 112 */
#define DIAG_BASE 120      /* followed by Linux entry at 128 */
#define DIAG_WORDS 17
#define DIAG_BYTES (DIAG_WORDS * 8)

/* FDT property: u32 magic, u32 version, u32 word count, u32 reserved, then words (BE u64). */
#define STAGE0_PROP_NAME "tb375fc,stage0"
#define STAGE0_PROP_MAGIC 0x53304431u /* "S0D1" */
#define STAGE0_PROP_VERSION 1u

#endif
