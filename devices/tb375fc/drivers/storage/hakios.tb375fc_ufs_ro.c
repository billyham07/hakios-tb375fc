/* TB375FC M2a: one 4 KiB read-only BSD disk, not a root filesystem.
 * BSD registration model: ios-sweet 0028 and HakiOS virtio_blk.
 * Raw reads use uiomove, not physio: non-cluster buf_map returns b_datap as-is.
 * No foreign controller addresses, GPT scanner, or storage writes are reused.
 * tb375fc-ufs-ro.inc and ufs_ro.h link to the actual stage0 source at build time.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <vm/pmap.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include <pexpert/arm64/boot.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern uint64_t kvtophys(vm_offset_t);
#define UFS_RO_KERNEL 1
/* libkern exports a different, three-argument crc32; keep the stage0 helper local. */
#define crc32 tb375fc_crc32
#include "tb375fc-ufs-ro.inc"
#undef crc32

static uintptr_t hci;
static uint32_t expected_crc;
static int ready;
/* LUN2 read window from stage0 (handoff[4..5]). M2a: LBA8 x1 (misc head, CRC-checked);
 * M3: the APFS root image inside boot_a. Shared with ufs_ro_permitted(). */
uint32_t ufs_ro_window_lba = UFS_RO_HEAD_LBA, ufs_ro_window_blocks = 1;
static uint64_t win_bytes = UFS_RO_BLOCK;
static int bmajor = -1;
static unsigned reads, requests;
static uint64_t read_ns, read_bytes;          /* time inside read_block, for the throughput line */
static uint64_t phase_ns[4];      /* stop stage0's list, start ours, the READ(10), restore stage0's */
static uint64_t now_ns(void) { uint64_t t, ns; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns); return ns; }
static LCK_GRP_DECLARE(tb_ufs_grp, "tb375fc-ufs-ro");
static LCK_MTX_DECLARE(tb_ufs_lock, &tb_ufs_grp);

/* Single CPU, IRQs masked while a command owns DMA. Every exit either restores
 * the stage0 list or parks: the timer must never return with unknown ownership.
 * No cold reset, UIC, query, list sharing, or new stage0 write range is added.
 */
/*
 * IS.UE (UIC error) is not fatal by itself: on the HS-G4 link the PHY/DL layers report recovered
 * errors, which Linux's ufshcd_update_uic_error() reads (UECPA..UECDME, read-to-clear) and logs, and
 * resets the host only for a data-link PA_INIT error. Do the same: record and clear it; a PA_INIT
 * error (UECDL bit 13) stays fatal. Before this the UE bit was in FATAL and parked the CPU with IRQs
 * off -- no timed return, the watchdog reset the SoC and the log was lost (devloop 20261107T202835Z..).
 */
#define UIC_UE (1u << 2)
static unsigned uic_errors, retries;
static int
absorb_uic_error(uintptr_t b)
{
    if (!(rd(b, IS) & UIC_UE)) return 0;
    uint32_t uec[5];
    for (unsigned i = 0; i < 5; i++) uec[i] = rd(b, 0x38 + 4 * i);   /* UECPA UECDL UECN UECT UECDME */
    wr(b, IS, UIC_UE);
    if (uic_errors++ < 16)
        printf("tb375fc-ufs-ro: uic-error %u pa=0x%x dl=0x%x n=0x%x t=0x%x dme=0x%x\n", uic_errors,
            uec[0], uec[1], uec[2], uec[3], uec[4]);
    return (uec[1] & (1u << 31)) && (uec[1] & (1u << 13)) ? -1 : 1;   /* valid + PA_INIT */
}

/*
 * Flight recorder: console and kernel message tails, every 0.5 s, into the second half of the
 * misc channel (LUN2 LBA 128..135, inside the LBA 120..135 the policy gives XNU). A run that hangs
 * and ends in a watchdog reset loses DRAM; this survives on the flash, and stage0's postmortem now
 * writes LBA 121..127 only, so devloop finds it beside the postmortem. The ONLY write of this
 * driver: WRITE(10), LUN 2, LBA 128, 8 blocks, from fr_buf; anything else is refused.
 *
 * Second write target (user-approved 2026-11-08, docs/experiment-policy.md): screenshots into
 * mrdump, LUN2 LBA 31170552..31236087, at most SHOT_CHUNK blocks per WRITE(10). write_permitted()
 * is the single clamp both paths go through, re-checked on the command about to be rung.
 */
#define FR_LBA      128u
#define FR_BLOCKS   8u
#define FR_MAGIC    0x52464254u   /* "TBFR" */
static uint8_t fr_buf[FR_BLOCKS * UFS_RO_BLOCK] __attribute__((aligned(4096)));
static uint32_t fr_seq, fr_writes, fr_errors;
#define MRD_LBA     31170552u
#define MRD_BLOCKS  65536u
#define SHOT_CHUNK  64u           /* 256 KiB: one PRDT entry (DBC is 18 bits) */
/*
 * Third write target (M4, persistent /private/var): the 16.5 data volume, an HFS Plus volume inside
 * tb_ipados (sdc83, LUN2 LBA 14393088..31170551, project-owned and XNU read-write per
 * docs/experiment-policy.md), 56 GiB in, 4 GiB long (or tbdata=2, below): past the frozen 27 images (OS at 0, SystemOS at
 * 9168 MiB, both ending by 14906 MiB in), which are never inside the clamp. Off unless boot-arg tbdata=1;
 * published as /dev/tbdata0 (minor 1). Every data write carries FUA.
 */
#define TBI_LBA     14393088u
#define TBI_END     31170552u
/* tbdata=1: the first 4 GiB volume, 56 GiB in (kept as the fallback). tbdata=2: 40 GiB, 16 GiB in up to
 * the first one (copied from it on the Android side, then grown with HFSIOC_RESIZE_VOLUME; 2026-11-16). */
#define DV1_LBA     29073152u
#define DV1_BLOCKS  1048576u
#define DV2_LBA     18587392u
#define DV2_BLOCKS  10485760u
#define DV_CHUNK    16u           /* 64 KiB per WRITE(10), from dv_buf */
_Static_assert(DV1_LBA >= TBI_LBA + 14906u * 256u && DV1_LBA + DV1_BLOCKS <= TBI_END &&
    DV2_LBA >= TBI_LBA + 14906u * 256u && DV2_LBA + DV2_BLOCKS <= DV1_LBA,
    "data volumes must stay in tb_ipados past the 27 images and apart");
static uint32_t dv_lba = DV1_LBA, dv_blocks = DV1_BLOCKS;
uint32_t ufs_data_lba, ufs_data_blocks;   /* 0 until tbdata=1; ufs_ro_permitted() reads them too */
static int
write_permitted(uint32_t lba, uint32_t blocks)
{
    return (lba == FR_LBA && blocks == FR_BLOCKS) ||
           (blocks >= 1 && blocks <= SHOT_CHUNK && lba >= MRD_LBA &&
            (uint64_t)lba + blocks <= (uint64_t)MRD_LBA + MRD_BLOCKS) ||
           (ufs_data_blocks == dv_blocks && ufs_data_lba == dv_lba && blocks >= 1 && blocks <= DV_CHUNK &&
            lba >= dv_lba && (uint64_t)lba + blocks <= (uint64_t)dv_lba + dv_blocks);
}
/* What the next issue_fr_write() sends; set under tb_ufs_lock by its caller. */
static struct { uint32_t lba, blocks; uint64_t pa; int fua; } wreq;

static int
issue_fr_write(uintptr_t b, struct ufs_ro_result *r)
{
    uint32_t lba = wreq.lba, blocks = wreq.blocks;
    unsigned n = blocks * UFS_RO_BLOCK;
    if (!write_permitted(lba, blocks)) return fail(b, r, UFS_RO_POLICY);
    if (wreq.pa == UFS_DMA(fr_buf))
        for (unsigned i = 1; i < FR_BLOCKS; i++)
            if (UFS_DMA(fr_buf + i * UFS_RO_BLOCK) != UFS_DMA(fr_buf) + i * UFS_RO_BLOCK) return UFS_RO_DMA_RANGE;
    zero(list, sizeof(list)); zero(command, sizeof(command));
    command[0] = 1; command[1] = 0x20; command[2] = UFS_RO_LUN;
    put32(command + 12, n);
    command[16] = 0x2a; command[17] = wreq.fua ? 0x08 : 0; put32(command + 18, lba);
    command[23] = blocks >> 8; command[24] = blocks;
    uint32_t *p = (uint32_t *)(command + PRDT);
    p[0] = (uint32_t)wreq.pa; p[1] = (uint32_t)(wreq.pa >> 32); p[3] = n - 1;
    list[0] = CT | DOUT; list[2] = 15;
    list[4] = (uint32_t)UFS_DMA(command); list[5] = (uint32_t)((uint64_t)UFS_DMA(command) >> 32);
    list[6] = (RESP / 4) << 16 | RESP / 4;
    list[7] = (PRDT / 4) << 16 | 1;
    /* the one write this driver makes, checked on what is about to be rung */
    if (command[16] != 0x2a || command[2] != UFS_RO_LUN || get32(command + 12) != n ||
        !write_permitted(get32(command + 18), (uint32_t)command[23] << 8 | command[24]))
        return fail(b, r, UFS_RO_POLICY);
    cache(list, sizeof(list)); cache(command, sizeof(command));
    if (wreq.pa == UFS_DMA(fr_buf)) cache(fr_buf, n);
    else __asm__ volatile("dsb sy" ::: "memory");   /* framebuffer: WCOMB stores drained */
    if (rd(b, BA) != (uint32_t)UFS_DMA(list) || rd(b, BAU) != (uint32_t)((uint64_t)UFS_DMA(list) >> 32) ||
        rd(b, RSR) != 1 || rd(b, DBR) || rd(b, TMDBR) || (rd(b, IS) & FATAL))
        return fail(b, r, UFS_RO_POLICY);
    r->commands++;
    wr(b, DBR, 1);
    if (!wait_bits(b, DBR, 1, 0)) return fail(b, r, UFS_RO_TIMEOUT);
    cache(list, sizeof(list)); cache(command, sizeof(command));
    r->ocs = list[2] & 255;
    const uint8_t *q = command + RESP;
    if (r->ocs || q[0] != 0x21 || q[2] != UFS_RO_LUN || q[3] || q[6] || q[7] || (q[1] & 0x60) || get32(q + 12))
        return fail(b, r, UFS_RO_RESPONSE);
    r->completed++;
    return UFS_RO_OK;
}

/*
 * MT6897 UFS HIBERN8 + RefClk release (refs: mtk-kernel-modules-6.1/drivers/ufs/ufs-mediatek.c, ufs-mediatek-sip.h).
 * All callers hold tb_ufs_lock with IRQs disabled. Any UFS I/O automatically exits HIBERN8 first.
 */
#define UFS_UICCMD      0x90u
#define UFS_UICARG1     0x94u
#define UFS_UICARG2     0x98u
#define UFS_UICARG3     0x9cu
#define UFS_REFCLK_CTRL 0x144u
#define UFS_IS_UCCS     (1u << 10)
#define UFS_IS_UHES     (1u << 6)
#define UFS_IS_UHXS     (1u << 5)
#define UFS_HCS_UCRDY   (1u << 3)
#define UFS_DME_HIB_ENT 0x17u
#define UFS_DME_HIB_EXT 0x18u

static int ufs_hib_state, ufs_refclk_off, ufs_sram_off, ufs_cg_off, ufs_mtcmos_off, ufs_auto_hib;
static uint32_t ufs_hib_enters, ufs_hib_exits, ufs_hib_errs;
static int ufs_hib_last_err;
static uintptr_t ufs_cg_ao, ufs_cg_pdn;

static void
ufs_cg_map_once(void)
{
    if (!ufs_cg_ao) ufs_cg_ao = (uintptr_t)ml_io_map(0x112b8000ULL, 0x1000);
    if (!ufs_cg_pdn) ufs_cg_pdn = (uintptr_t)ml_io_map(0x112bb000ULL, 0x1000);
}

static uint64_t
ufs_mtk_smc(uint64_t cmd, uint64_t v1, uint64_t v2)
{
    register uint64_t x0 __asm__("x0") = 0xc2000276ULL;
    register uint64_t x1 __asm__("x1") = cmd;
    register uint64_t x2 __asm__("x2") = v1;
    register uint64_t x3 __asm__("x3") = v2;
    register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return x0;
}

static int
ufs_mtk_refclk_locked(uintptr_t b, int on)
{
    if ((on && !ufs_refclk_off) || (!on && ufs_refclk_off)) return 0;
    ufs_mtk_smc(1ULL << 3, (uint64_t)on, 0);   /* PRE_CHANGE */
    if (on) {
        wr(b, UFS_REFCLK_CTRL, 1u);
    } else {
        delay(32);
        wr(b, UFS_REFCLK_CTRL, 0u);
    }
    uint32_t v = 0;
    int ok = 0;
    for (int i = 0; i < 500; i++) {
        v = rd(b, UFS_REFCLK_CTRL);
        if (((v & 2u) >> 1) == (v & 1u)) { ok = 1; break; }
        delay(10);
    }
    if (!ok) {
        if (on) ufs_mtk_smc(1ULL << 3, 0, 1);
        else ufs_refclk_off = 1;
        return -ETIMEDOUT;
    }
    ufs_refclk_off = !on;
    if (on) delay(32);
    ufs_mtk_smc(1ULL << 3, (uint64_t)on, 1);   /* POST_CHANGE */
    return 0;
}

static int
ufs_uic_hib_locked(uintptr_t b, int enter)
{
    if (!(rd(b, HCS) & UFS_HCS_UCRDY)) return -EBUSY;
    wr(b, IS, UFS_IS_UCCS | UFS_IS_UHES | UFS_IS_UHXS);
    wr(b, UFS_UICARG1, 0);
    wr(b, UFS_UICARG2, 0);
    wr(b, UFS_UICARG3, 0);
    wr(b, UFS_UICCMD, enter ? UFS_DME_HIB_ENT : UFS_DME_HIB_EXT);
    int ok = 0;
    for (int i = 0; i < 5000; i++) {
        if (rd(b, IS) & UFS_IS_UCCS) { ok = 1; break; }
        delay(10);
    }
    if (!ok) return -ETIMEDOUT;
    uint32_t arg2 = rd(b, UFS_UICARG2) & 0xffu;
    wr(b, IS, UFS_IS_UCCS);
    if (arg2) return -(int)arg2;
    uint32_t bit = enter ? UFS_IS_UHES : UFS_IS_UHXS;
    ok = 0;
    for (int i = 0; i < 5000; i++) {
        if (rd(b, IS) & bit) { ok = 1; break; }
        delay(10);
    }
    wr(b, IS, bit);
    return ok ? 0 : -ETIMEDOUT;
}

/* level: 1=hib+refclk, 2=hib_only, 3=hib+refclk+sram+cg, 4=hib+refclk+sram+cg+mtcmos */
static int
ufs_hib_enter_locked(uintptr_t b, int level)
{
    int with_refclk = (level != 2);
    int r = 0;
    if (!ufs_hib_state) {
        if (rd(b, DBR) || rd(b, TMDBR)) return -EBUSY;
        r = ufs_uic_hib_locked(b, 1);
        if (r) { ufs_hib_errs++; ufs_hib_last_err = r; return r; }
        ufs_hib_state = 1;
        ufs_hib_enters++;
    }
    if (with_refclk && !ufs_refclk_off) {
        r = ufs_mtk_refclk_locked(b, 0);
        if (r) { ufs_hib_errs++; ufs_hib_last_err = r; return r; }
    }
    if (level >= 3 && !ufs_sram_off) {
        (void)ufs_mtk_smc(1ULL << 5, 0, 0);   /* UFS_MTK_SIP_SRAM_PWR_CTRL(off) */
        ufs_sram_off = 1;
    }
    if (level >= 3 && !ufs_cg_off && ufs_cg_ao && ufs_cg_pdn) {
        wr(ufs_cg_pdn, 0x8u, 0x3u);           /* gate ufscfg_pdn (ufs_ck, aes) */
        wr(ufs_cg_ao, 0x8u, 0xfu);            /* gate ufscfg_ao (tx/rx/sysclk) */
        ufs_cg_off = 1;
    }
    if (level >= 4 && !ufs_mtcmos_off) {
        (void)ufs_mtk_smc(1ULL << 9, 0, 0);   /* UFS_MTK_SIP_MTCMOS_CTRL(off) */
        ufs_mtcmos_off = 1;
    }
    return 0;
}

static int
ufs_hib_exit_locked(uintptr_t b)
{
    if (!ufs_hib_state && !ufs_refclk_off && !ufs_sram_off && !ufs_cg_off && !ufs_mtcmos_off) return 0;
    int r = 0;
    if (ufs_mtcmos_off) {
        (void)ufs_mtk_smc(1ULL << 9, 1, 0);   /* UFS_MTK_SIP_MTCMOS_CTRL(on) */
        delay(50);
        ufs_mtcmos_off = 0;
    }
    if (ufs_cg_off && ufs_cg_ao && ufs_cg_pdn) {
        wr(ufs_cg_ao, 0xcu, 0xfu);            /* un-gate ufscfg_ao */
        wr(ufs_cg_pdn, 0xcu, 0x3u);           /* un-gate ufscfg_pdn */
        delay(10);
        ufs_cg_off = 0;
    }
    if (ufs_sram_off) {
        (void)ufs_mtk_smc(1ULL << 5, 1, 0);   /* UFS_MTK_SIP_SRAM_PWR_CTRL(on) */
        delay(10);
        ufs_sram_off = 0;
    }
    if (ufs_refclk_off) {
        r = ufs_mtk_refclk_locked(b, 1);
        if (r) { ufs_hib_errs++; ufs_hib_last_err = r; return r; }
    }
    if (ufs_hib_state) {
        r = ufs_uic_hib_locked(b, 0);
        if (r) { ufs_hib_errs++; ufs_hib_last_err = r; return r; }
        ufs_hib_state = 0;
        ufs_hib_exits++;
    }
    return 0;
}

void tb375fc_ufs_hibern8_restore(void);
void
tb375fc_ufs_hibern8_restore(void)
{
    ufs_auto_hib = 0;
    if (!ready || !hci) return;
    lck_mtx_lock(&tb_ufs_lock);
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    int r = ufs_hib_exit_locked(hci);
    ml_set_interrupts_enabled(irq);
    lck_mtx_unlock(&tb_ufs_lock);
    if (ufs_hib_enters || r)
        printf("tb375fc-ufs: hibern8 restored r=%d enters=%u exits=%u errs=%u last=%d refclk=0x%x hcs=0x%x\n",
            r, ufs_hib_enters, ufs_hib_exits, ufs_hib_errs, ufs_hib_last_err, rd(hci, UFS_REFCLK_CTRL), rd(hci, HCS));
}

int tb375fc_ufs_auto_hib_set(int level);
int
tb375fc_ufs_auto_hib_set(int level)
{
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    ufs_auto_hib = level;
    if (!ready || !hci) return -ENXIO;
    ufs_cg_map_once();
    lck_mtx_lock(&tb_ufs_lock);
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    int rc = (level == 0) ? ufs_hib_exit_locked(hci) : ufs_hib_enter_locked(hci, level);
    ml_set_interrupts_enabled(irq);
    lck_mtx_unlock(&tb_ufs_lock);
    printf("tb375fc-ufs: auto_hib=%d rc=%d state=%d ref=%d sram=%d cg=%d enters=%u exits=%u errs=%u\n",
        level, rc, ufs_hib_state, ufs_refclk_off, ufs_sram_off, ufs_cg_off, ufs_hib_enters, ufs_hib_exits, ufs_hib_errs);
    return rc;
}

static int
ufs_hib_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = ufs_mtcmos_off ? 4 : (ufs_sram_off ? 3 : (ufs_hib_state ? (ufs_refclk_off ? 1 : 2) : 0));
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 4) return EINVAL;
    if (!ready || !hci) return ENXIO;
    ufs_cg_map_once();
    lck_mtx_lock(&tb_ufs_lock);
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    int rc = (value == 0) ? ufs_hib_exit_locked(hci) : ufs_hib_enter_locked(hci, value);
    uint32_t hcs = (!ufs_mtcmos_off && !ufs_cg_off) ? rd(hci, HCS) : 0xdead0000u;
    uint32_t ref = (!ufs_mtcmos_off && !ufs_cg_off) ? rd(hci, UFS_REFCLK_CTRL) : 0xdead0000u;
    uint32_t isv = (!ufs_mtcmos_off && !ufs_cg_off) ? rd(hci, IS) : 0u;
    ml_set_interrupts_enabled(irq);
    lck_mtx_unlock(&tb_ufs_lock);
    printf("tb375fc-ufs: hib req=%d rc=%d state=%d ref=%d sram=%d cg=%d mtc=%d hcs=0x%x refclk=0x%x is=0x%x enters=%u exits=%u errs=%u\n",
        value, rc, ufs_hib_state, ufs_refclk_off, ufs_sram_off, ufs_cg_off, ufs_mtcmos_off, hcs, ref, isv, ufs_hib_enters, ufs_hib_exits, ufs_hib_errs);
    return rc ? EIO : 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbufs_hib, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, ufs_hib_sysctl, "I", "UFS HIBERN8: 0=active, 1=hib+refclk, 2=hib_only, 3=+sram+cg, 4=+mtcmos");

static char ufs_hib_buf[224];
static int
ufs_hib_stat_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int ok = (hci && !ufs_mtcmos_off && !ufs_cg_off);
    snprintf(ufs_hib_buf, sizeof(ufs_hib_buf),
        "state=%d ref=%d sram=%d cg=%d mtc=%d enters=%u exits=%u errs=%u last=%d hcs=0x%x refclk=0x%x",
        ufs_hib_state, ufs_refclk_off, ufs_sram_off, ufs_cg_off, ufs_mtcmos_off,
        ufs_hib_enters, ufs_hib_exits, ufs_hib_errs, ufs_hib_last_err,
        ok ? rd(hci, HCS) : 0xdead0000u, ok ? rd(hci, UFS_REFCLK_CTRL) : 0xdead0000u);
    return SYSCTL_OUT(req, ufs_hib_buf, strlen(ufs_hib_buf) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbufs_hib_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, ufs_hib_stat_sysctl, "A", "UFS HIBERN8 statistics");
SYSCTL_INT(_kern, OID_AUTO, tbufs_auto_hib, CTLFLAG_RW | CTLFLAG_LOCKED,
    &ufs_auto_hib, 0, "Auto re-enter UFS LPM level after I/O (0=off, 1=hib+refclk, 3=+sram+cg, 4=+mtcmos)");

static int read_ok_pages = 1;   /* how many pages of data[] were proved physically contiguous */
static int
read_run_or_fr(struct ufs_ro_result *r, uint32_t lba, unsigned nblk, int fr_write)
{
    uintptr_t b = hci;
    uint64_t lp = UFS_DMA(list);
    if ((ufs_hib_state || ufs_refclk_off) && ufs_hib_exit_locked(b) != 0) return EIO;
    if (absorb_uic_error(b) < 0) return EIO;
    uint32_t lo = rd(b, BA), hi = rd(b, BAU), ie = rd(b, IE);
    uint32_t old_is = rd(b, IS), cnr = rd(b, CNR);
    zero(r, sizeof(*r));
    snapshot(b, r->before);
    if (rd(b, HCE) != 1 || (rd(b, HCS) & 3) != 3 || rd(b, RSR) != 1 ||
        rd(b, DBR) || rd(b, TMDBR) || rd(b, AHIT) || ie || (old_is & FATAL)) {
        /* Nothing taken over yet: refuse this read, keep the CPU (a park here lost the whole log). */
        printf("tb375fc-ufs-ro: entry mismatch hce=%u hcs=0x%x rsr=%u dbr=0x%x ie=0x%x is=0x%x\n",
            rd(b, HCE), rd(b, HCS), rd(b, RSR), rd(b, DBR), ie, old_is);
        r->restored = 1; r->status = UFS_RO_POLICY;
        return EIO;
    }
    /* No takeover yet: an allocation refusal can safely return an error. */
    r->restored = 1;
    r->status = UFS_RO_DMA_RANGE;
    /* Allocation is in the loaded kernel's BSS; prove each descriptor/bounce
     * extent is physically contiguous, aligned, and addressable before DMA. */
    if ((lp & 1023) || (UFS_DMA(command) & 127) || (UFS_DMA(data) & 4095) ||
        UFS_DMA(list + 255) != lp + sizeof(list) - 4 ||
        UFS_DMA(command + sizeof(command) - 1) != UFS_DMA(command) + sizeof(command) - 1 ||
        UFS_DMA(data + UFS_RO_BLOCK - 1) != UFS_DMA(data) + UFS_RO_BLOCK - 1 ||
        nblk < 1 || nblk > UFS_RO_TAIL_BLOCKS || (fr_write && nblk != 1) || (int)nblk > read_ok_pages ||
        (!(rd(b, CAP) & (1u << 24)) &&
         ((lp + sizeof(list) - 1) >> 32 ||
          (UFS_DMA(command) + sizeof(command) - 1) >> 32 ||
          (UFS_DMA(data) + UFS_RO_BLOCK - 1) >> 32))) return EINVAL;
    r->restored = 0;
    uint64_t p0 = now_ns(), p1 = p0, p2 = p0, p3 = p0;
    wr(b, RSR, 0);
    int status = UFS_RO_STOP;
    if (wait_bits(b, RSR, 1, 0) && !rd(b, DBR)) {
        p1 = now_ns();
        wr(b, BA, (uint32_t)lp); wr(b, BAU, (uint32_t)(lp >> 32)); wr(b, RSR, 1);
        if (wait_bits(b, RSR, 1, 1)) {
            p2 = now_ns();
            status = fr_write ? issue_fr_write(b, r) : issue(b, r, lba, nblk);
            p3 = now_ns();
        }
    }
    if (rd(b, BA) == (uint32_t)lp && rd(b, BAU) == (uint32_t)(lp >> 32) && (rd(b, DBR) & 1)) {
        wr(b, CLR, ~1u); (void)wait_bits(b, DBR, 1, 0);
    }
    wr(b, RSR, 0);
    if (wait_bits(b, RSR, 1, 0) && !rd(b, DBR)) {
        wr(b, CNR, (rd(b, CNR) & ~cnr) & 1);
        wr(b, IS, (rd(b, IS) & ~old_is) & 1);
        wr(b, BA, lo); wr(b, BAU, hi); wr(b, RSR, 1);
        r->restored = wait_bits(b, RSR, 1, 1) && rd(b, BA) == lo &&
            rd(b, BAU) == hi && !rd(b, DBR) && rd(b, IE) == ie && !rd(b, TMDBR);
    }
    phase_ns[0] += p1 - p0; phase_ns[1] += p2 - p1; phase_ns[2] += p3 - p2; phase_ns[3] += now_ns() - p3;
    snapshot(b, r->after);
    /* All non-completion state must be identical. IS/CNR may only lose our
     * newly raised slot-0 completion; fatal state is never accepted. */
    for (unsigned i = 0; i < UFS_RO_SNAPSHOT_WORDS; i++)
        if (i != 10 && i != 11 && r->before[i] != r->after[i]) r->restored = 0;
    if (absorb_uic_error(b) < 0) r->restored = 0;   /* a UE raised during the command: logged, cleared */
    if (rd(b, IS) & FATAL) r->restored = 0;
    if (!r->restored) {
        /* Say what differs and stop using the device; do not park. A park held tb_ufs_lock with IRQs off:
         * the flight recorder blocked on the lock, no timed return, the watchdog took the log
         * (devloop 20261108T045940Z). stage0 checks the controller again on the way back. */
        for (unsigned i = 0; i < UFS_RO_SNAPSHOT_WORDS; i++)
            if (r->before[i] != r->after[i])
                printf("tb375fc-ufs-ro: restore mismatch word %u: 0x%x -> 0x%x\n", i, r->before[i], r->after[i]);
        printf("tb375fc-ufs-ro: restore mismatch lba=%u fr=%d status=%u is=0x%x ba=0x%x/0x%x rsr=%u dbr=0x%x; device disabled\n",
            lba, fr_write, status, rd(b, IS), rd(b, BA), rd(b, BAU), rd(b, RSR), rd(b, DBR));
        ready = 0;
        r->status = status ? status : UFS_RO_POLICY;
        return EIO;
    }
    r->status = status;
    if (ufs_auto_hib && !status) (void)ufs_hib_enter_locked(b, ufs_auto_hib);
    return status ? EIO : 0;
}
static int read_block_or_fr(struct ufs_ro_result *r, uint32_t lba, int fr_write) { return read_run_or_fr(r, lba, 1, fr_write); }
static int read_block(struct ufs_ro_result *r, uint32_t lba) { return read_block_or_fr(r, lba, 0); }
/* data[] is UFS_RO_TAIL_BLOCKS pages of BSS; a multi-block READ(10) uses one PRDT entry, so prove the
 * pages are physically contiguous first (else stay at 1 block per command). tbufs_blocks= caps it. */
static unsigned ufs_run_max = UFS_RO_TAIL_BLOCKS;
static void
read_run_init(void)
{
    uint64_t pa0 = UFS_DMA(data);
    int n = 1;
    while (n < (int)UFS_RO_TAIL_BLOCKS && UFS_DMA(data + n * UFS_RO_BLOCK) == pa0 + (uint64_t)n * UFS_RO_BLOCK &&
           UFS_DMA(data + (n + 1) * UFS_RO_BLOCK - 1) == pa0 + (uint64_t)(n + 1) * UFS_RO_BLOCK - 1) n++;
    read_ok_pages = n;
    PE_parse_boot_argn("tbufs_blocks", &ufs_run_max, sizeof(ufs_run_max));
    if (ufs_run_max < 1) ufs_run_max = 1;
    if (ufs_run_max > (unsigned)n) ufs_run_max = (unsigned)n;
    printf("tb375fc-ufs-ro: multi-block reads: data pa=0x%llx contiguous pages=%d -> up to %u blocks per READ(10)\n",
        pa0, n, ufs_run_max);
}

/*
 * Preserve both output channels: loader_log contains the user-space console, but kernel printf
 * may only reach msgbuf once the video console is handed to userland. Reserve 8 KiB for msgbuf so
 * PMRD, watchdog and UFS diagnostics survive even when the last user-space line never changes.
 * loader_live (osfmk/arm64/loader_return.c) describes a 256 KiB head followed by a 1 MiB ring.
 */
#include <sys/msgbuf.h>
extern struct msgbuf *msgbufp;
struct tb_loader_live {
    uint64_t magic, heartbeat;
    const char *log;
    const uint32_t *log_len, *log_ring_at;
    const bool *log_wrapped;
    uint64_t log_head, log_ring;
};
extern struct tb_loader_live loader_live;
static void
fr_flush(void)
{
    const struct tb_loader_live *l = &loader_live;
    if (!ready || !l->log || !l->log_len || !l->log_ring_at || !l->log_wrapped) return;
    static const char marker[] = "\n--- kernel message buffer ---\n";
    struct msgbuf *mb = msgbufp;
    unsigned kernel_take = 0, kernel_at = 0, kernel_size = 0;
    if (mb && mb->msg_magic == MSG_MAGIC && mb->msg_size > 0 &&
        mb->msg_bufc && mb->msg_bufx >= 0 && mb->msg_bufx <= mb->msg_size) {
        kernel_size = (unsigned)mb->msg_size;
        kernel_at = (unsigned)mb->msg_bufx % kernel_size;
        kernel_take = kernel_size < 8192 ? kernel_size : 8192;
    }
    unsigned cap = sizeof(fr_buf) - 64 - kernel_take - (sizeof(marker) - 1), take = 0;
    zero(fr_buf, sizeof(fr_buf));
    if (!*l->log_wrapped) {
        /* head, then the ring's first lap: contiguous */
        unsigned len = *l->log_len;
        take = cap < len ? cap : len;
        for (unsigned i = 0; i < take; i++) fr_buf[64 + i] = (uint8_t)l->log[len - take + i];
    } else {
        unsigned ring = (unsigned)l->log_ring, at = *l->log_ring_at;
        take = cap < ring ? cap : ring;
        for (unsigned i = 0; i < take; i++)
            fr_buf[64 + i] = (uint8_t)l->log[l->log_head + (at + ring - take + i) % ring];
    }
    bcopy(marker, fr_buf + 64 + take, sizeof(marker) - 1);
    take += sizeof(marker) - 1;
    for (unsigned i = 0; i < kernel_take; i++)
        fr_buf[64 + take + i] = (uint8_t)mb->msg_bufc[(kernel_at + kernel_size - kernel_take + i) % kernel_size];
    take += kernel_take;
    for (unsigned i = 0; i < take; i++) if (!fr_buf[64 + i]) fr_buf[64 + i] = ' ';
    uint64_t now = now_ns();
    put32(fr_buf, FR_MAGIC); put32(fr_buf + 4, 1); put32(fr_buf + 8, ++fr_seq); put32(fr_buf + 12, take);
    put32(fr_buf + 16, (uint32_t)(now / 1000000)); put32(fr_buf + 20, tb375fc_crc32(fr_buf + 64, take));
    lck_mtx_lock(&tb_ufs_lock);
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    struct ufs_ro_result result;
    wreq.lba = FR_LBA; wreq.blocks = FR_BLOCKS; wreq.pa = UFS_DMA(fr_buf); wreq.fua = 0;
    int e = read_block_or_fr(&result, FR_LBA, 1);
    ml_set_interrupts_enabled(irq);
    lck_mtx_unlock(&tb_ufs_lock);
    if (e) { if (fr_errors++ < 4) printf("tb375fc-ufs-ro: flight-recorder write error %d status %u\n", e, result.status); }
    else fr_writes++;
}
extern void IOSleep(unsigned int milliseconds);
extern kern_return_t kernel_thread_start_priority(thread_continue_t, void *, integer_t, thread_t *);
extern void thread_deallocate(thread_t);
static void
fr_thread(__unused void *param, __unused wait_result_t wr)
{
    for (;;) {
        if (ufs_auto_hib) { IOSleep(1000); continue; }
        IOSleep(500);    /* every 0.5 s: what a hang leaves is at most this old */
        fr_flush();
    }
}

/*
 * Screenshots (boot-arg tbshot=N, seconds; default off): every N s the scanned-out framebuffer that
 * stage0 describes in "tb375fc-fbcon" (reg/width/height/stride) is DMA'd straight from its physical
 * pages into a ring of slots in mrdump. Slot = 1 header block + the frame. The header is zeroed
 * first and written last, so a torn slot never looks valid. Host: bin/tb375fc-mrdump-shots.py.
 */
#define SHOT_MAGIC  0x48534254u   /* "TBSH" */
static uint64_t shot_pa;
static uint32_t shot_w, shot_h, shot_stride, shot_blocks, shot_slots, shot_seq, shot_errors, shot_every;
static uint8_t shot_hdr[UFS_RO_BLOCK] __attribute__((aligned(4096)));
static const char *shot_why = "init";
static LCK_MTX_DECLARE(shot_mtx, &tb_ufs_grp);
static int
shot_write(uint32_t lba, uint32_t blocks, uint64_t pa)
{
    lck_mtx_lock(&tb_ufs_lock);
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    struct ufs_ro_result result;
    result.status = 0;
    wreq.lba = lba; wreq.blocks = blocks; wreq.pa = pa; wreq.fua = 0;
    int e = ready ? read_block_or_fr(&result, lba, 1) : ENXIO;
    ml_set_interrupts_enabled(irq);
    lck_mtx_unlock(&tb_ufs_lock);
    if (e && shot_errors++ < 4)
        printf("tb375fc-shot: write error %d status %u lba=%u blocks=%u\n", e, result.status, lba, blocks);
    return e;
}
extern int tb375fc_scanout_capture_begin(uint64_t *pa) __attribute__((weak));
extern void tb375fc_scanout_capture_end(void) __attribute__((weak));
static void
shot_take(uint32_t tag)
{
    uint64_t frame_pa = shot_pa;
    int scanout_held = tb375fc_scanout_capture_begin && tb375fc_scanout_capture_end ?
        tb375fc_scanout_capture_begin(&frame_pa) : 0;
    uint32_t slot = shot_seq % shot_slots, base = MRD_LBA + slot * (shot_blocks + 1);
    uint64_t t0 = now_ns();
    zero(shot_hdr, sizeof(shot_hdr));
    cache(shot_hdr, sizeof(shot_hdr));   /* cacheable BSS: clean to DRAM before the UFS DMA reads it */
    int e = shot_write(base, 1, UFS_DMA(shot_hdr));
    for (uint32_t off = 0; !e && off < shot_blocks; off += SHOT_CHUNK) {
        uint32_t n = shot_blocks - off < SHOT_CHUNK ? shot_blocks - off : SHOT_CHUNK;
        e = shot_write(base + 1 + off, n, frame_pa + (uint64_t)off * UFS_RO_BLOCK);
    }
    uint32_t ms = (uint32_t)((now_ns() - t0) / 1000000);
    if (!e) {
        put32(shot_hdr, SHOT_MAGIC); put32(shot_hdr + 4, 1); put32(shot_hdr + 8, shot_seq);
        put32(shot_hdr + 12, (uint32_t)(t0 / 1000000)); put32(shot_hdr + 16, shot_w);
        put32(shot_hdr + 20, shot_h); put32(shot_hdr + 24, shot_stride); put32(shot_hdr + 28, shot_blocks);
        put32(shot_hdr + 32, ms); put32(shot_hdr + 36, (uint32_t)frame_pa); put32(shot_hdr + 40, (uint32_t)(frame_pa >> 32));
        put32(shot_hdr + 48, tag);   /* word 11 stays 0 (slot pitch = blocks + 1); 12 = request tag, 0 = periodic */
        cache(shot_hdr, sizeof(shot_hdr));
        e = shot_write(base, 1, UFS_DMA(shot_hdr));
    }
    printf("tb375fc-shot: seq=%u slot=%u lba=%u blocks=%u ms=%u error=%d tag=%u\n", shot_seq, slot, base, shot_blocks, ms, e, tag);
    shot_seq++;
    if (scanout_held) tb375fc_scanout_capture_end();
}
extern void IOSleep(unsigned int milliseconds);
/*
 * kern.tbshot_now=TAG (root): one screenshot now, into the same ring, header word 12 = TAG, so a
 * job file can bracket a gesture (app-launch shot TAG). Then the framebuffer's swap summary is
 * printed, which lands in the log tail even when the boot-time traces were cut.
 */
extern void tb375fc_framebuffer_report(void);
static int
sysctl_tbshot_now(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int tag = 0, error = sysctl_handle_int(oidp, &tag, 0, req);
    if (error || !req->newptr) return error;
    if (!shot_slots || !ready) {
        printf("tb375fc-shot: request tag=%d refused why=%s\n", tag, shot_slots ? "not-ready" : shot_why);
        return ENXIO;
    }
    lck_mtx_lock(&shot_mtx);
    shot_take((uint32_t)tag);
    lck_mtx_unlock(&shot_mtx);
    tb375fc_framebuffer_report();
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbshot_now, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, sysctl_tbshot_now, "I",
    "TB375FC: write a tag to take one screenshot now");
static void
shot_thread(__unused void *param, __unused wait_result_t wr)
{
    for (;;) {
        IOSleep(shot_every * 1000);
        /* the init line is long gone from a tail-only log: repeat why, every period */
        if (!shot_slots) printf("tb375fc-shot: disabled why=%s\n", shot_why);
        else if (ready) { lck_mtx_lock(&shot_mtx); shot_take(0); lck_mtx_unlock(&shot_mtx); }
    }
}
static void
shot_init(void)
{
    DTEntry entry;
    const uint64_t *reg; const uint32_t *val; unsigned size;
    thread_t th;
    if (!PE_parse_boot_argn("tbshot", &shot_every, sizeof(shot_every)) || !shot_every) return;
    const char *why = "fbcon-node";
    uint64_t limit = 0;
    if (SecureDTFindEntry("name", "tb375fc-fbcon", &entry) == kSuccess &&
        SecureDTGetProperty(entry, "reg", (void const **)&reg, &size) == kSuccess && size >= 16) {
        shot_pa = reg[0]; limit = reg[1];
        if (SecureDTGetProperty(entry, "width", (void const **)&val, &size) == kSuccess) shot_w = *val;
        if (SecureDTGetProperty(entry, "height", (void const **)&val, &size) == kSuccess) shot_h = *val;
        if (SecureDTGetProperty(entry, "stride", (void const **)&val, &size) == kSuccess) shot_stride = *val;
    } else if (PE_state.bootArgs) {
        /* --display-video: stage0 hands OVL0 L1 over as boot_args.Video (physical base), no fbcon node */
        const boot_args *ba = (const boot_args *)PE_state.bootArgs;
        why = "boot-video";
        shot_pa = ba->Video.v_baseAddr; shot_w = (uint32_t)ba->Video.v_width;
        shot_h = (uint32_t)ba->Video.v_height; shot_stride = (uint32_t)ba->Video.v_rowBytes;
        limit = (uint64_t)shot_stride * shot_h;
        if (ba->Video.v_depth != 32) goto bad;
    } else goto bad;
    why = "geometry";
    if (!shot_pa || (shot_pa & 4095) || !shot_w || !shot_h || shot_stride < shot_w * 4 ||
        (uint64_t)shot_stride * shot_h > limit) goto bad;
    shot_blocks = (uint32_t)(((uint64_t)shot_stride * shot_h + UFS_RO_BLOCK - 1) / UFS_RO_BLOCK);
    shot_slots = MRD_BLOCKS / (shot_blocks + 1);
    why = "slots";
    if (!shot_slots) goto bad;
    why = "thread";
    if (kernel_thread_start_priority(shot_thread, NULL, 80, &th) != KERN_SUCCESS) goto bad;
    thread_deallocate(th);
    shot_why = "ok";
    printf("tb375fc-shot: every %u s, fb pa=0x%llx %ux%u stride %u, %u slots x %u blocks at mrdump LBA %u\n",
        shot_every, shot_pa, shot_w, shot_h, shot_stride, shot_slots, shot_blocks + 1, MRD_LBA);
    return;
 bad:
    shot_slots = 0; shot_why = why;
    printf("tb375fc-shot: disabled why=%s\n", why);
    if (strcmp(why, "thread") && kernel_thread_start_priority(shot_thread, NULL, 80, &th) == KERN_SUCCESS)
        thread_deallocate(th);
}

/* DMA is always to our BSS, never to caller/user memory. uiomove may fault or
 * sleep, so it runs only AFTER the list is restored and IRQs re-enabled.
 * One 4 KiB command per block of the window. */
static int
transfer_at(uint32_t base, uint64_t off, unsigned n, caddr_t dst, struct uio *uio)
{
    int error = 0;
    lck_mtx_lock(&tb_ufs_lock);
    requests++;
    while (n && !error) {
        if (!ready) { error = ENXIO; break; }
        uint32_t lba = base + (uint32_t)(off / UFS_RO_BLOCK);
        unsigned in = (unsigned)(off % UFS_RO_BLOCK), take = UFS_RO_BLOCK - in;
        unsigned nblk = 1;
        if (take > n) take = n;
        else if (base != UFS_RO_HEAD_LBA) {
            /* the blocks this request still wants after the first, up to ufs_run_max (window end: policy checks) */
            unsigned more = (n - take + UFS_RO_BLOCK - 1) / UFS_RO_BLOCK;
            nblk = 1 + more; if (nblk > ufs_run_max) nblk = ufs_run_max;
            uint32_t wend = base == ufs_data_lba && ufs_data_blocks ? ufs_data_lba + ufs_data_blocks :
                            ufs_ro_window_lba + ufs_ro_window_blocks;
            if (lba >= wend) nblk = 1; else if (wend - lba < nblk) nblk = wend - lba;
            take = (nblk * UFS_RO_BLOCK - in) < n ? nblk * UFS_RO_BLOCK - in : n;
        }
        uint64_t t0 = now_ns();
        struct ufs_ro_result result;
        /* A read a recovered UIC error got in the way of is tried again (twice): what Linux's error
         * handler does for a request that failed with a non-fatal link error. */
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            unsigned errors_before = uic_errors;
            boolean_t irq = ml_set_interrupts_enabled(FALSE);
            error = read_run_or_fr(&result, lba, nblk, 0);
            if (!error && base == UFS_RO_HEAD_LBA && ufs_ro_window_lba == UFS_RO_HEAD_LBA &&
                result.head_crc != expected_crc) error = EIO;
            ml_set_interrupts_enabled(irq);
            if (!error || uic_errors == errors_before || !result.restored) break;
            retries++;
        }
        if (error) {
            ready = 0;
            printf("tb375fc-ufs-ro: read-error=%d lba=%u status=%u restored=%u disabled=1\n",
                error, lba, result.status, result.restored);
            break;
        }
        error = uio ? uiomove((caddr_t)data + in, take, uio) : 0;
        if (!uio) { bcopy(data + in, dst, take); dst += take; }
        if (reads++ < 4)
            printf("tb375fc-ufs-ro: live-read lba=%u bytes=%u crc=0x%08x restored=1 copy-error=%d\n",
                lba, take, result.head_crc, error);
        read_ns += now_ns() - t0; read_bytes += take;
        if (!(reads % 512))
            printf("tb375fc-ufs-ro: reads=%u avg_us=%llu requests=%u uic-errors=%u retries=%u bytes=%llu MBps=%llu\n", reads,
                read_ns / reads / 1000, requests, uic_errors, retries, read_bytes,
                read_ns ? read_bytes * 1000 / read_ns : 0);
        if (!(reads % 512))
            printf("tb375fc-ufs-ro: phases stop/start/read/restore_us=%llu/%llu/%llu/%llu\n",
                phase_ns[0] / reads / 1000, phase_ns[1] / reads / 1000, phase_ns[2] / reads / 1000,
                phase_ns[3] / reads / 1000);
        off += take; n -= take;
    }
    lck_mtx_unlock(&tb_ufs_lock);
    return error;
}
static int transfer(uint64_t off, unsigned n, caddr_t dst, struct uio *uio)
{ return transfer_at(ufs_ro_window_lba, off, n, dst, uio); }

/* boot-arg tbufs_bench=<s> (default 0): at that uptime read 32 MiB of the root window (reads only), once with
 * one block per command and once with ufs_run_max blocks, 64 KiB per transfer() call; log MB/s. */
static uint8_t bench_buf[64 * 1024];
static uint32_t bench_at;
static void
bench_pass(unsigned run, uint64_t start)
{
    unsigned keep = ufs_run_max, chunks = 512; uint64_t t0, ns; int e = 0;
    ufs_run_max = run;
    t0 = now_ns();
    for (unsigned i = 0; i < chunks && !e; i++) {
        uint64_t off = start + (uint64_t)i * sizeof(bench_buf);
        if (off + sizeof(bench_buf) > win_bytes) off = (off % (win_bytes - sizeof(bench_buf))) & ~4095ULL;
        e = transfer(off, sizeof(bench_buf), (caddr_t)bench_buf, NULL);
    }
    ns = now_ns() - t0;
    ufs_run_max = keep;
    printf("tb375fc-ufs-bench: %u block(s)/command: %u x 64 KiB in %llu us -> %llu MB/s err=%d\n",
        run, chunks, ns / 1000, ns ? (uint64_t)chunks * sizeof(bench_buf) * 1000 / ns : 0, e);
}
static void
bench_thread(__unused void *p, __unused wait_result_t w)
{
    while (now_ns() / 1000000000ULL < bench_at) IOSleep(500);
    if (!ready || win_bytes < (64ULL << 20)) { printf("tb375fc-ufs-bench: skipped (ready=%d window=%llu)\n", ready, win_bytes); return; }
    bench_pass(1, 0);
    bench_pass(ufs_run_max, 32ULL << 20);
    bench_pass(1, 0);              /* same range again: the device cache, same for both */
    bench_pass(ufs_run_max, 0);
}

/*
 * Data volume writes (minor 1). Whole 4 KiB blocks go DV_CHUNK at a time from dv_buf; a piece of a
 * block is read, merged and written back. The caller's bytes are copied (or uiomove'd) into dv_buf
 * with IRQs on; only the command runs with them off, as for reads.
 */
static uint8_t dv_buf[DV_CHUNK * UFS_RO_BLOCK] __attribute__((aligned(4096)));
static unsigned dv_chunk = 1, dv_writes, dv_write_blocks, dv_rmw;
static uint32_t dv_bsize = UFS_RO_BLOCK;     /* the block size buf_blkno counts in (DKIOCSETBLOCKSIZE) */
static int
dv_write(uint64_t off, unsigned n, caddr_t src, struct uio *uio)
{
    int error = 0;
    lck_mtx_lock(&tb_ufs_lock);
    while (n && !error) {
        if (!ready || ufs_data_blocks != dv_blocks) { error = ENXIO; break; }
        uint32_t lba = dv_lba + (uint32_t)(off / UFS_RO_BLOCK);
        unsigned in = (unsigned)(off % UFS_RO_BLOCK), take, blocks = 1;
        struct ufs_ro_result result;
        if (in || n < UFS_RO_BLOCK) {
            /* part of a block: read it, merge */
            take = UFS_RO_BLOCK - in; if (take > n) take = n;
            boolean_t irq = ml_set_interrupts_enabled(FALSE);
            error = read_block(&result, lba);
            ml_set_interrupts_enabled(irq);
            if (error) { printf("tb375fc-data: rmw read-error=%d lba=%u status=%u\n", error, lba, result.status); break; }
            bcopy(data, dv_buf, UFS_RO_BLOCK);
            dv_rmw++;
        } else {
            blocks = n / UFS_RO_BLOCK; if (blocks > dv_chunk) blocks = dv_chunk;
            take = blocks * UFS_RO_BLOCK; in = 0;
        }
        if ((uint64_t)lba + blocks > (uint64_t)dv_lba + dv_blocks) { error = EINVAL; break; }
        if (uio) error = uiomove((caddr_t)dv_buf + in, take, uio);
        else { bcopy(src, dv_buf + in, take); src += take; }
        if (error) break;
        cache(dv_buf, blocks * UFS_RO_BLOCK);
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            unsigned errors_before = uic_errors;
            boolean_t irq = ml_set_interrupts_enabled(FALSE);
            wreq.lba = lba; wreq.blocks = blocks; wreq.pa = UFS_DMA(dv_buf); wreq.fua = 1;
            error = read_block_or_fr(&result, lba, 1);
            wreq.fua = 0;
            ml_set_interrupts_enabled(irq);
            if (!error || uic_errors == errors_before || !result.restored) break;
            retries++;
        }
        if (error) {
            printf("tb375fc-data: write-error=%d lba=%u blocks=%u status=%u restored=%u\n", error, lba, blocks,
                result.status, result.restored);
            break;
        }
        if (dv_writes++ < 4) printf("tb375fc-data: write lba=%u blocks=%u fua=1\n", lba, blocks);
        dv_write_blocks += blocks;
        if (!(dv_writes % 1024))
            printf("tb375fc-data: writes=%u blocks=%u rmw=%u\n", dv_writes, dv_write_blocks, dv_rmw);
        off += take; n -= take;
    }
    lck_mtx_unlock(&tb_ufs_lock);
    return error;
}
#define DV_BYTES ((uint64_t)dv_blocks * UFS_RO_BLOCK)
static int dv_on(dev_t dev) { return minor(dev) == 1 && ready && ufs_data_blocks == dv_blocks; }

static int
ro_open(dev_t dev, int flags, __unused int type, __unused proc_t p)
{
    if (dv_on(dev)) return 0;
    if (minor(dev) || !ready) return ENXIO;
    return flags & FWRITE ? EROFS : 0;
}
static int ro_close(__unused dev_t d, __unused int f, __unused int t, __unused proc_t p) { return 0; }
static void
ro_strategy(buf_t bp)
{
    unsigned n = buf_count(bp);
    daddr64_t block = buf_blkno(bp);
    int error = 0;
    caddr_t dst;
    buf_setresid(bp, n);
    if (dv_on(buf_device(bp))) {
        int fl = buf_flags(bp);
        uint64_t at = (uint64_t)block * dv_bsize;
        if ((fl & B_PHYS) && !(fl & B_CLUSTER)) error = EINVAL;
        else if (block < 0 || at > DV_BYTES || n > DV_BYTES - at) error = EINVAL;
        if (error || !n) goto done;
        error = buf_map(bp, &dst);
        if (error) goto done;
        error = (fl & B_READ) ? transfer_at(dv_lba, at, n, dst, NULL) : dv_write(at, n, dst, NULL);
        if (!error) buf_setresid(bp, 0);
        buf_unmap(bp);
        goto done;
    }
    if (!ready || minor(buf_device(bp))) error = ENXIO;
    else if (!(buf_flags(bp) & B_READ)) error = EROFS;
    else if (buf_flags(bp) & B_PHYS) error = EINVAL; /* no un-mapped user pointers */
    else if (block < 0 || (uint64_t)block > win_bytes / DEV_BSIZE ||
             n > win_bytes - (uint64_t)block * DEV_BSIZE) error = EINVAL;
    if (error || !n) goto done;
    error = buf_map(bp, &dst);
    if (error) goto done;
    error = transfer((uint64_t)block * DEV_BSIZE, n, dst, NULL);
    if (!error) buf_setresid(bp, 0);
    buf_unmap(bp);
 done:
    if (error) buf_seterror(bp, error);
    buf_biodone(bp);
}
static int
ro_ioctl(dev_t dev, u_long cmd, caddr_t out, __unused int f, __unused proc_t p)
{
    if (dv_on(dev)) {
        switch (cmd) {
        case DKIOCGETBLOCKSIZE: *(uint32_t *)out = dv_bsize; return 0;
        case DKIOCSETBLOCKSIZE:
            if (*(uint32_t *)out != DEV_BSIZE && *(uint32_t *)out != UFS_RO_BLOCK) return EINVAL;
            dv_bsize = *(uint32_t *)out; return 0;
        case DKIOCGETPHYSICALBLOCKSIZE: *(uint32_t *)out = UFS_RO_BLOCK; return 0;
        case DKIOCGETBLOCKCOUNT: *(uint64_t *)out = DV_BYTES / dv_bsize; return 0;
        case DKIOCISWRITABLE: *(uint32_t *)out = 1; return 0;
        case DKIOCGETMAXBLOCKCOUNTREAD:
        case DKIOCGETMAXBLOCKCOUNTWRITE: *(uint64_t *)out = (1u << 20) / dv_bsize; return 0;
        case DKIOCSYNCHRONIZE: return 0;    /* every write was FUA */
        default: return ENOTTY;
        }
    }
    if (!ready || minor(dev)) return ENXIO;
    switch (cmd) {
    case DKIOCGETBLOCKSIZE: *(uint32_t *)out = DEV_BSIZE; return 0;
    case DKIOCSETBLOCKSIZE: return *(uint32_t *)out == DEV_BSIZE ? 0 : EINVAL;
    case DKIOCGETPHYSICALBLOCKSIZE: *(uint32_t *)out = UFS_RO_BLOCK; return 0;
    case DKIOCGETBLOCKCOUNT: *(uint64_t *)out = win_bytes / DEV_BSIZE; return 0;
    case DKIOCISWRITABLE: *(uint32_t *)out = 0; return 0;
    case DKIOCGETMAXBLOCKCOUNTREAD: *(uint64_t *)out = win_bytes / DEV_BSIZE; return 0;
    case DKIOCGETMAXBLOCKCOUNTWRITE: *(uint64_t *)out = 0; return 0;
    default: return ENOTTY;
    }
}
static int ro_size(dev_t d) { if (dv_on(d)) return (int)dv_bsize; return ready ? (int)(win_bytes / DEV_BSIZE) : -1; }
static int ro_read(dev_t d, struct uio *u, __unused int f)
{
    off_t off = uio_offset(u);
    user_ssize_t n = uio_resid(u);
    if (dv_on(d)) {
        if (off < 0 || (uint64_t)off > DV_BYTES || n < 0 || (uint64_t)n > DV_BYTES - (uint64_t)off) return EINVAL;
        return n ? transfer_at(dv_lba, (uint64_t)off, (unsigned)n, NULL, u) : 0;
    }
    if (!ready || minor(d)) return ENXIO;
    if (off < 0 || (uint64_t)off > win_bytes || n < 0 || (uint64_t)n > win_bytes - (uint64_t)off) return EINVAL;
    return n ? transfer((uint64_t)off, (unsigned)n, NULL, u) : 0;
}
static int ro_write(dev_t d, struct uio *u, __unused int f)
{
    off_t off = uio_offset(u);
    user_ssize_t n = uio_resid(u);
    if (!dv_on(d)) return EROFS;
    if (off < 0 || (uint64_t)off > DV_BYTES || n < 0 || (uint64_t)n > DV_BYTES - (uint64_t)off) return EINVAL;
    return n ? dv_write((uint64_t)off, (unsigned)n, NULL, u) : 0;
}
static const struct bdevsw ro_bdev = {
    .d_open=ro_open, .d_close=ro_close, .d_strategy=ro_strategy, .d_ioctl=ro_ioctl,
    .d_dump=eno_dump, .d_psize=ro_size, .d_type=D_DISK,
};
static const struct cdevsw ro_cdev = {
    .d_open=ro_open, .d_close=ro_close, .d_read=ro_read, .d_write=ro_write,
    .d_ioctl=ro_ioctl, .d_stop=eno_stop, .d_reset=eno_reset, .d_ttys=NULL,
    .d_select=eno_select, .d_mmap=eno_mmap, .d_strategy=eno_strat,
    .d_reserved_1=eno_getc, .d_reserved_2=eno_putc, .d_type=D_DISK,
};

/* Exercise the real pre-doorbell predicate. No negative command reaches HCI. */
static int
policy_negative_checks(void)
{
    zero(list, sizeof(list)); zero(command, sizeof(command));
    command[0]=1; command[1]=0x40; command[2]=UFS_RO_LUN;
    put32(command+12, UFS_RO_BLOCK); command[16]=0x28;
    put32(command+18, UFS_RO_HEAD_LBA); command[24]=1;
    uint32_t *p=(uint32_t *)(command+PRDT);
    p[0]=UFS_DMA(data); p[1]=(uint64_t)UFS_DMA(data)>>32; p[3]=UFS_RO_BLOCK-1;
    list[0]=CT|DIN; list[2]=15; list[4]=UFS_DMA(command);
    list[5]=(uint64_t)UFS_DMA(command)>>32;
    list[6]=(RESP/4)<<16|RESP/4; list[7]=(PRDT/4)<<16|1;
#define ALLOWED() ufs_ro_permitted(list,command,UFS_DMA(command),UFS_DMA(data))
    if (!ALLOWED()) return 0;
    put32(command+18, UFS_RO_HEAD_LBA+1); if (ALLOWED()) return 0;
    put32(command+18, UFS_RO_HEAD_LBA);
    command[16]=0x2a; if (ALLOWED()) return 0; command[16]=0x28;
    command[1]=0x20; if (ALLOWED()) return 0; command[1]=0x40;
    list[0]=CT|DOUT; if (ALLOWED()) return 0; list[0]=CT|DIN;
    p[0]+=UFS_RO_BLOCK; if (ALLOWED()) return 0; p[0]-=UFS_RO_BLOCK;
    command[24]=2; if (ALLOWED()) return 0; command[24]=1;
    command[2]=0; if (ALLOWED()) return 0; command[2]=UFS_RO_LUN;
#undef ALLOWED
    printf("tb375fc-ufs-ro: policy rejected=7 lba-cdb-direction-dma-length-lun no-doorbell=1\n");
    return 1;
}

/* Read-only UniPro attribute probe (UIC DME_GET 0x01 / DME_PEER_GET 0x03, UFSHCI 5.6): the link
 * mode the controller was handed in. Same register use as stage0/ufs_link.c uic(). */
static int
dme_get(uintptr_t b, unsigned op, unsigned attr, uint32_t *out)
{
    uint64_t start = now_ns();
    while (!(rd(b, 0x30) & 8)) if (now_ns() - start > 100000000ull) return -1;   /* HCS.UCRDY */
    wr(b, 0x20, 1u << 10);                                                     /* IS.UCCS */
    wr(b, 0x94, attr << 16); wr(b, 0x98, 0); wr(b, 0x9c, 0);
    wr(b, 0x90, op);
    start = now_ns();
    while (!(rd(b, 0x20) & (1u << 10))) if (now_ns() - start > 100000000ull) return -2;
    uint32_t result = rd(b, 0x98) & 255;
    *out = rd(b, 0x9c);
    wr(b, 0x20, 1u << 10);
    return (int)result;
}
static int
dme_set(uintptr_t b, unsigned attr, uint32_t value)
{
    uint64_t start = now_ns();
    while (!(rd(b, 0x30) & 8)) if (now_ns() - start > 100000000ull) return -1;
    wr(b, 0x20, 1u << 10);
    wr(b, 0x94, attr << 16); wr(b, 0x98, 0); wr(b, 0x9c, value);
    wr(b, 0x90, 2);                                                            /* DME_SET */
    start = now_ns();
    while (!(rd(b, 0x20) & (1u << 10))) if (now_ns() - start > 100000000ull) return -2;
    int result = (int)(rd(b, 0x98) & 255);
    wr(b, 0x20, 1u << 10);
    return result;
}
/* PA_PWRMODE, then wait for IS.UPMS and require HCS.UPMCRS == PWR_LOCAL (ufshcd_uic_change_pwr_mode). */
static int
change_pwr_mode(uintptr_t b, uint32_t mode)
{
    wr(b, 0x20, 1u << 4);                                                      /* IS.UPMS */
    int e = dme_set(b, 0x1571, mode);
    if (e) return 100 + e;
    uint64_t start = now_ns();
    while (!(rd(b, 0x20) & (1u << 4))) if (now_ns() - start > 500000000ull) return -3;
    wr(b, 0x20, 1u << 4);
    uint32_t upmcrs = (rd(b, 0x30) >> 8) & 7;
    return upmcrs == 1 ? 0 : 200 + (int)upmcrs;
}
/*
 * LK hands the link over in PWM-G1, one lane (pwrmode 0x55): ~9 ms per 4 KiB read. Switch to the
 * fastest HS gear both ends report, both lanes, rate B, as Linux does on MT6897
 * (mtk-kernel-modules-6.1 ufs-mediatek.c ufs_mtk_pre_pwr_change + ufshcd_change_power_mode; the
 * FDT sets mediatek,ufs-pmc-via-fastauto: HS-G1B FASTAUTO first, then the target gear with
 * PA_INITIAL_ADAPT for G4+). HelioDarwin 0141 ufs_power_mode() is the same core sequence.
 * UniPro attributes only; no storage command.
 */
static int
power_mode_hs(uintptr_t b, uint32_t lanes_tx, uint32_t lanes_rx, uint32_t gear)
{
    static const unsigned sync[] = { 0x1552, 0x1554, 0x1556, 0x15d0, 0x15d6 };   /* PA_TXHSG1..G5SYNCLENGTH */
    static const unsigned user[] = { 0x15b0, 0x15b1, 0x15b2, 0x15b3, 0x15b4, 0x15b5, 0xd041, 0xd042, 0xd043 };
    static const uint32_t userv[] = { 8191, 65535, 32767, 8191, 65535, 32767, 8191, 65535, 32767 };
    int e;
#define S(a, v) do { if ((e = dme_set(b, (a), (v)))) return ((a) << 8) | (e & 255); } while (0)
    /* ufs_mtk_adjust_sync_length: local side, minimum 0x48 (peer side left as the device has it) */
    for (unsigned i = 0; i < 5; i++) {
        uint32_t v = 0;
        if (!dme_get(b, 1, sync[i], &v) && v < 0x48) S(sync[i], 0x48);
    }
    /* step 1: HS-G1 rate B, FASTAUTO */
    S(0x1569, 1); S(0x1568, 1); S(0x1584, 1); S(0x1583, 1);
    S(0x1560, lanes_tx); S(0x1580, lanes_rx); S(0x156a, 2); S(0x15d4, 3);   /* PA_NO_ADAPT */
    for (unsigned i = 0; i < 9; i++) S(user[i], userv[i]);
    if ((e = change_pwr_mode(b, 0x44))) return 0x10000 | (e & 0xffff);
    /* step 2: the target gear, FAST */
    S(0x15d4, gear >= 4 ? 1 : 3);                                             /* PA_INITIAL_ADAPT for G4+ */
    S(0x1583, gear); S(0x1580, lanes_rx); S(0x1584, 1);
    S(0x1568, gear); S(0x1560, lanes_tx); S(0x1569, 1); S(0x156a, 2);
    for (unsigned i = 0; i < 9; i++) S(user[i], userv[i]);
    if ((e = change_pwr_mode(b, 0x11))) return 0x20000 | (e & 0xffff);
#undef S
    return 0;
}

static void
link_probe(uintptr_t b)
{
    static const unsigned attrs[] = { 0x1571, 0x1568, 0x1583, 0x1560, 0x1580, 0x156a, 0x1561, 0x1581, 0x1587 };
    uint32_t v[10] = {0}, peer = 0;
    int e[10] = {0};
    for (unsigned i = 0; i < 9; i++) e[i] = dme_get(b, 1, attrs[i], &v[i]);
    e[9] = dme_get(b, 3, 0x1587, &peer);
    printf("tb375fc-ufs-ro: link pwrmode=0x%x txgear=%u rxgear=%u active-lanes=%u/%u hsseries=%u connected=%u/%u "
        "maxrxhs=%u peer-maxrxhs=%u errors=%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
        v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], peer,
        e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], e[8], e[9]);
    /* Only from the state LK leaves (PWM, both ends HS-capable, no error reading it); boot-arg tbufs_pwm=1 keeps PWM. */
    uint32_t keep = 0;
    PE_parse_boot_argn("tbufs_pwm", &keep, sizeof(keep));
    for (unsigned i = 0; i < 10; i++) if (e[i]) return;
    if (keep || v[0] != 0x55 || !v[6] || !v[7] || v[6] > 2 || v[7] > 2 || !v[8] || !peer) return;
    uint32_t gear = v[8] < peer ? v[8] : peer;
    if (gear > 5) gear = 5;
    int r = power_mode_hs(b, v[6], v[7], gear);
    for (unsigned i = 0; i < 9; i++) e[i] = dme_get(b, 1, attrs[i], &v[i]);
    printf("tb375fc-ufs-ro: power-mode-change result=0x%x -> pwrmode=0x%x txgear=%u rxgear=%u lanes=%u/%u hsseries=%u hcs=0x%x is=0x%x\n",
        r, v[0], v[1], v[2], v[3], v[4], v[5], rd(b, 0x30), rd(b, 0x20));
    /* our own UIC events (UCCS, UPMS, UE): read_block() refuses to start with them pending; the line above keeps them */
    wr(b, 0x20, rd(b, 0x20) & ((1u << 10) | (1u << 4) | (1u << 2)));
}

void tb375fc_ufs_ro_init(void);
void
tb375fc_ufs_ro_init(void)
{
    DTEntry chosen, armio;
    const void *raw, *kind;
    unsigned bytes, kind_bytes;
    uint64_t handoff[6] = {0, 0, 0, 0, UFS_RO_HEAD_LBA, 1};
    static int tried;
    if (tried++) return;   /* first caller wins: IOFindBSDRoot (rd=tbufs0) or bsd_init */
    if (SecureDTLookupEntry(NULL,"/chosen",&chosen) != kSuccess ||
        SecureDTGetProperty(chosen,"tb375fc-ufs-ro",&raw,&bytes) != kSuccess) return;
    const char *why = "handoff-size";
    if (bytes != 32 && bytes != 48) goto bad;
    bcopy(raw, handoff, bytes);
    /* Window: the M2a head block, a range inside boot_a (LUN2 LBA 200704..217087), or inside
     * mrdump (LUN2 LBA 31170552..31236087), or super's unallocated tail from 4 GiB in (LUN2 LBA
     * 1492992..2803711): the user-approved root places, docs/experiment-policy.md. */
    why = "window";
    if (!((handoff[4] == UFS_RO_HEAD_LBA && handoff[5] == 1) ||
          (handoff[4] >= 200704 && handoff[5] >= 1 && handoff[4] + handoff[5] <= 200704 + 16384) ||
          (handoff[4] >= 31170552 && handoff[5] >= 1 && handoff[4] + handoff[5] <= 31170552 + 65536) ||
          (handoff[4] >= 1492992 && handoff[5] >= 1 && handoff[4] + handoff[5] <= 1492992 + 1310720))) goto bad;
    ufs_ro_window_lba = (uint32_t)handoff[4];
    ufs_ro_window_blocks = (uint32_t)handoff[5];
    win_bytes = (uint64_t)ufs_ro_window_blocks * UFS_RO_BLOCK;
    why = "platform";
    if (SecureDTLookupEntry(NULL,"/arm-io",&armio) != kSuccess ||
        SecureDTGetProperty(armio,"device_type",&kind,&kind_bytes) != kSuccess) goto bad;
    int physical = kind_bytes == 7 && !memcmp(kind,"mt6897",7);
    int qemu = kind_bytes == 10 && !memcmp(kind,"qemu-virt",10);
    if (handoff[0] != 1 || handoff[2] != 0x3000 || handoff[3] > UINT32_MAX ||
        !((physical && handoff[1] == 0x112b0000) || (qemu && handoff[1] == 0x10000000))) goto bad;
    expected_crc = (uint32_t)handoff[3];
    hci = ml_io_map(handoff[1], handoff[2]);
    why = "map-or-policy";
    if (!hci || !policy_negative_checks()) goto bad;
    if (physical) link_probe(hci);
    why = "devsw";
    int bm=bdevsw_add(-1,&ro_bdev);
    if (bm < 0) goto bad;
    int cm=cdevsw_add_with_bdev(-1,&ro_cdev,bm);
    if (cm < 0) { bdevsw_remove(bm,&ro_bdev); goto bad; }
    void *bn=devfs_make_node(makedev(bm,0),DEVFS_BLOCK,UID_ROOT,GID_OPERATOR,0400,"tbufs0");
    void *cn=devfs_make_node(makedev(cm,0),DEVFS_CHAR,UID_ROOT,GID_OPERATOR,0400,"rtbufs0");
    if (!bn || !cn) {
        if (bn) devfs_remove(bn);
        if (cn) devfs_remove(cn);
        cdevsw_remove(cm,&ro_cdev); bdevsw_remove(bm,&ro_bdev); goto bad;
    }
    bmajor=bm;
    read_run_init();
    ready=1;
    PE_parse_boot_argn("tbufs_bench", &bench_at, sizeof(bench_at));
    if (bench_at) { thread_t bt; if (bench_at < 60) bench_at = 60; if (bench_at > 280) bench_at = 280;
        if (kernel_thread_start_priority(bench_thread, NULL, 80, &bt) == KERN_SUCCESS) thread_deallocate(bt); }
    {
        /* boot-arg tbfr=0: no flight recorder (the driver then writes nothing at all) */
        uint32_t fr = 1; thread_t th;
        PE_parse_boot_argn("tbfr", &fr, sizeof(fr));
        if (physical && fr && kernel_thread_start_priority(fr_thread, NULL, 95, &th) == KERN_SUCCESS) {
            thread_deallocate(th);
            printf("tb375fc-ufs-ro: flight recorder: msgbuf tail to LUN2 LBA %u x%u every 0.5 s\n", FR_LBA, FR_BLOCKS);
        }
        if (physical) shot_init();
        uint32_t dv = 0;
        PE_parse_boot_argn("tbdata", &dv, sizeof(dv));
        if (physical && (dv == 1 || dv == 2)) {
            if (dv == 2) { dv_lba = DV2_LBA; dv_blocks = DV2_BLOCKS; }
            unsigned c = 1;
            while (c < DV_CHUNK && UFS_DMA(dv_buf + c * UFS_RO_BLOCK) == UFS_DMA(dv_buf) + c * UFS_RO_BLOCK) c++;
            dv_chunk = c;
            ufs_data_lba = dv_lba; ufs_data_blocks = dv_blocks;
            void *db = devfs_make_node(makedev(bm,1),DEVFS_BLOCK,UID_ROOT,GID_OPERATOR,0640,"tbdata0");
            void *dc = devfs_make_node(makedev(cm,1),DEVFS_CHAR,UID_ROOT,GID_OPERATOR,0640,"rtbdata0");
            if (!db || !dc || !write_permitted(dv_lba, 1) || write_permitted(dv_lba - 1, 1) ||
                write_permitted(dv_lba + dv_blocks - 1, 2) || write_permitted(TBI_LBA, 1)) {
                ufs_data_lba = ufs_data_blocks = 0;
                if (db) devfs_remove(db);
                if (dc) devfs_remove(dc);
                printf("tb375fc-data: refused (nodes or clamp check)\n");
            } else
                printf("tb375fc-data: published /dev/tbdata0 /dev/rtbdata0 rw lun=2 lba=%u blocks=%u chunk=%u fua=1\n",
                    dv_lba, dv_blocks, dv_chunk);
        }
    }
    printf("tb375fc-ufs-ro: published /dev/tbufs0 /dev/rtbufs0 readonly=1 lun=2 lba=%u blocks=%u crc=0x%08x platform=%s\n",
        ufs_ro_window_lba,ufs_ro_window_blocks,expected_crc,physical?"physical":"qemu");
    return;
 bad:
    printf("tb375fc-ufs-ro: init refused why=%s bytes=%u lba=%llu blocks=%llu\n", why, bytes,
        handoff[4], handoff[5]);
}

/*
 * The end of a run (osfmk/arm64/loader_return.c, the timed return's thread call, before the GPU and
 * DSPs stop): unmount the data volume, forced, so HFS flushes, closes its journal and writes the
 * volume header with the unmounted bit -- the next mount and fsck find it clean instead of replaying
 * a journal. In a thread of its own, waited for at most tbdata_unmount_ms (default 15000): a stuck
 * unmount costs that long, never the return. Only when /dev/tbdata0 was published.
 */
#include <sys/mount.h>
#include <sys/vnode.h>
static fsid_t dv_fsid;
static int dv_found;
static volatile int dv_unmount_done = -1;
static int
dv_find(mount_t mp, __unused void *arg)
{
    struct vfsstatfs *sf = vfs_statfs(mp);
    if (sf && !strncmp(sf->f_fstypename, "hfs", MFSNAMELEN) && !strcmp(sf->f_mntonname, "/private/var") &&
        !strcmp(sf->f_mntfromname, "/dev/tbdata0")) {
        dv_fsid = sf->f_fsid;
        dv_found = 1;
        return VFS_RETURNED_DONE;
    }
    return VFS_RETURNED;
}
static void
dv_unmount_thread(__unused void *param, __unused wait_result_t wr)
{
    dv_unmount_done = vfs_unmountbyfsid(&dv_fsid, MNT_FORCE, vfs_context_kernel());
}
void hakios_var_save_on_return(void);
void
hakios_var_save_on_return(void)
{
    static int once;
    uint32_t ms = 15000, waited = 0;
    thread_t th;
    if (once++ || ufs_data_blocks != dv_blocks || !ready) return;
    PE_parse_boot_argn("tbdata_unmount_ms", &ms, sizeof(ms));
    dv_found = 0;
    vfs_iterate(0, dv_find, NULL);
    if (!dv_found) { printf("tb375fc-data: return: no HFS /private/var from /dev/tbdata0 mounted\n"); return; }
    printf("tb375fc-data: return: unmounting /private/var (forced), writes so far=%u blocks=%u\n", dv_writes, dv_write_blocks);
    if (kernel_thread_start_priority(dv_unmount_thread, NULL, 80, &th) != KERN_SUCCESS) {
        printf("tb375fc-data: return: no thread for the unmount\n");
        return;
    }
    thread_deallocate(th);
    while (dv_unmount_done < 0 && waited < ms) { IOSleep(20); waited += 20; }
    if (dv_unmount_done < 0)
        printf("tb375fc-data: return: unmount still running after %u ms; returning anyway\n", waited);
    else
        printf("tb375fc-data: return: unmount error=%d after %u ms, writes=%u blocks=%u\n", dv_unmount_done, waited,
            dv_writes, dv_write_blocks);
}

/* M3: root on the UFS window (IOFindBSDRoot, rd=tbufs0). */
int tb375fc_ufs_ro_rootdev(dev_t *dev);
int
tb375fc_ufs_ro_rootdev(dev_t *dev)
{
    tb375fc_ufs_ro_init();
    if (!ready || bmajor < 0 || ufs_ro_window_lba == UFS_RO_HEAD_LBA) return ENXIO;
    *dev = makedev(bmajor, 0);
    return 0;
}
