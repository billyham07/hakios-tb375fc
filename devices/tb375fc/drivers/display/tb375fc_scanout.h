/* MT6897 dual OVL direct scanout. References: vendor mtk_disp_ovl.c
 * write_phy_layer_addr_cmdq(), read_phy_layer_addr(), IRQ W0C semantics;
 * Ken-u/UniXNU-evb10 NativeLegacyDisplay.cpp: retain scanout and retiring
 * surfaces until a hardware frame boundary, not just GPU completion.
 * tbfb_scanout=1 probes, =2 reserves contiguous surfaces, =3 enables flips.
 * Included by MiniIOMobileFramebuffer.cpp after its swap/surface helpers. */
#ifndef TB375FC_SCANOUT_H
#define TB375FC_SCANOUT_H
#include <kern/sched_prim.h>
extern "C" void MiniIOSurfaceScanoutHold(MiniIOSurface *);
extern "C" void MiniIOSurfaceScanoutDrop(MiniIOSurface *);

static IOLock *gTBScanLock;
static IOLock *gTBPanelLock;
static volatile uint32_t *gTBOvl[2], *gTBLarb[2], *gTBLarb1[2];
static volatile uint32_t *gTBMipiTx[2];
static volatile uint32_t *gTBPanelGpio;
static uint32_t gTBOldAddr[2], gTBOldMSB[2], gTBOldPort[2], gTBOldPort1[2];
static MiniIOSurface *gTBScanCurrent, *gTBScanRetiring;
static uint64_t gTBScanPA, gTBScanFlips, gTBScanFallbacks, gTBScanTimeouts;
/* Exclusive reasons: surface format/size, multiple layers, geometry,
 * non-contiguous/addressable backing, hardware boundary timeout. */
static uint64_t gTBScanReasons[5];
static uint32_t gTBScanEvent;
static bool gTBScanActive, gTBScanStopping, gTBScanFailed;
static volatile bool gTBPanelSuspended;
static bool gTBPanelSaved, gTBPanelPhyOff, gTBMipiSaved;
static uint32_t gTBPanelLpm = 1;
static uint32_t gTBPanelReinit = 0;
static uint32_t gTBPanMode[2], gTBPanCon[2], gTBPanLccon[2], gTBPanLd0con[2];
static uint32_t gTBPanelSuspendCnt, gTBPanelResumeCnt, gTBPanelErrCnt;
static uint32_t gTBPanelLastSuspMs, gTBPanelLastResMs;
static uint32_t gTBPanelLastUnderrun, gTBPanelLastFrames[2];
struct TBMipiTxSaved {
    uint32_t lane_con, voltage_sel, preserved, pll_pwr, pll_con0, pll_con1, pll_con4;
    uint32_t phy_sel0, sw_ctrl_con4, ck_ckmode_en;
    uint32_t rt_p[6], rt_n[6], dem_p[6], dem_n[6];
};
static TBMipiTxSaved gTBMipiSave[2];

/* Video-mode FRAME_DONE (bit 4), from vendor mtk_dsi.c. Each output
 * changes its OVL at its own EOF, in interrupt context rather than after a
 * scheduler wake. Only armed commits generate IRQs; idle scanout is quiet. */
static TUNABLE(uint32_t, gTBDsiMode, "tbfb_dsi_irq", 1);
static TUNABLE(uint32_t, gTBHardwarePace, "tbfb_hw_pace", 1);
/* Opt-in compositor notification phase in us after EOF (0 keeps free running).
 * Kept in writable BSS (not TUNABLE/__DATA_CONST) so sysctl -w can tune live. */
static uint32_t gTBDsiVSyncPhase = 0;
SYSCTL_UINT(_kern_hakios, OID_AUTO, tbvsync_us, CTLFLAG_RW | CTLFLAG_LOCKED, &gTBDsiVSyncPhase, 0,
    "VSync notification phase in us after DSI EOF (0=free running, 1..6957=phase locked)");
static uint64_t gTBDsiLastEof;
extern "C" bool gic_v3_spi_attach_allowed(void);
extern "C" kern_return_t gic_v3_spi_attach(uint32_t, bool, void (*)(void *, uint32_t), void *);
extern "C" void gic_v3_spi_detach(uint32_t);
extern "C" void loader_log_line(const char *);
static volatile uint32_t *gTBDsi[2];
static const uint32_t gTBDsiIntid[2] = {400, 444}; /* FDT SPI 368 / 412 */
static uint32_t gTBDsiOldInten[2], gTBDsiAddr[2], gTBDsiMSB[2], gTBDsiPort[2], gTBDsiPort1[2];
static uint32_t gTBDsiPending;
static bool gTBDsiReady, gTBDsiWrite;
static unsigned gTBDsiAttached;
static uint64_t gTBDsiIrqs[2], gTBDsiCommits, gTBDsiWaits, gTBDsiTimeouts;
static uint64_t gTBDsiMaxUs, gTBDsiMismatches, gTBOvlWorkHits, gTBOvlRelatch;
static TUNABLE(uint32_t, gTBOvlCommitMode, "tbfb_ovl_commit", 1);
/* tbfb_timeline=3: write at the armed IRQ only; print off the IRQ path.
 * gTBScanLock serializes transfers; Pending publishes each side's sample. */
struct TBDsiFrameTrace {
    uint64_t clear[2], irq[2];
};
static TBDsiFrameTrace *gTBDsiFrameTrace;

/* buntOS 0197: MT6897 OVL layer registers have a shadow copy (writes) and a
 * working copy loaded at SOF. OVL is done with the previous buffer once either
 * it is between frames (IDLE=1 or WAIT_SOF=2, so the next SOF loads shadow) or
 * its working copy (OVL_EN | BIT(20) OVL_READ_WORK_REG) already holds addr/msb. */
static bool tbOvlLatched(unsigned side, uint32_t addr, uint32_t msb, bool *usedWorkReg)
{
    uint32_t state = gTBOvl[side][0x240/4] & 0x3ffu;
    if (state == 1u || state == 2u) return true;
    boolean_t ints = ml_set_interrupts_enabled(FALSE);
    uint32_t en = gTBOvl[side][0x0c/4];
    gTBOvl[side][0x0c/4] = en | (1u << 20);
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t waddr = gTBOvl[side][0xf60/4];
    uint32_t wmsb = gTBOvl[side][0xf6c/4];
    gTBOvl[side][0x0c/4] = en;
    __asm__ volatile("dsb sy" ::: "memory");
    ml_set_interrupts_enabled(ints);
    bool same = (waddr == addr) && ((wmsb & 0xfu) == (msb & 0xfu));
    if (same && usedWorkReg) *usedWorkReg = true;
    return same;
}

static void tbDsiIrq(void *context, __unused uint32_t intid)
{
    unsigned side = (unsigned)(uintptr_t)context;
    uint32_t status = gTBDsi[side][0x0c/4];
    if (!(status & 16)) return;
    const uint64_t entered = (!side || gTBFrameTimeline > 2) ? mach_absolute_time() : 0;
    gTBDsi[side][0x08/4] = 0;
    gTBDsi[side][0x0c/4] = ~16u; /* W0C, preserve other LK status */
    unsigned bit = 1u << side;
    if (__atomic_load_n(&gTBDsiPending, __ATOMIC_ACQUIRE) & bit) {
        if (gTBDsiFrameTrace) gTBDsiFrameTrace->irq[side] = entered;
        if (!side)
            __atomic_store_n(&gTBDsiLastEof, entered, __ATOMIC_RELAXED);
        if (gTBDsiWrite) {
            gTBLarb[side][0x384/4] = gTBDsiPort[side];
            if (gTBLarb1[side]) gTBLarb1[side][0x380/4] = gTBDsiPort1[side];
            /* Vendor write_phy_layer_addr_cmdq(): low, then MSB. */
            gTBOvl[side][0xf60/4] = gTBDsiAddr[side];
            gTBOvl[side][0xf6c/4] = gTBDsiMSB[side];
        }
        __asm__ volatile("dsb sy" ::: "memory");
        ++gTBDsiIrqs[side];
        if (__atomic_fetch_and(&gTBDsiPending, ~bit, __ATOMIC_RELEASE) == bit)
            thread_wakeup((event_t)&gTBDsiPending);
    }
}

static void tbDsiDisarm(void)
{
    if (!gTBDsiAttached) return;
    for (unsigned i = 0; i < 2; ++i)
        if (gTBDsi[i]) gTBDsi[i][0x08/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    /* detach waits for an in-flight handler before its targets can change */
    for (unsigned i = 0; i < gTBDsiAttached; ++i) gic_v3_spi_detach(gTBDsiIntid[i]);
    gTBDsiAttached = 0; gTBDsiReady = false;
    __atomic_store_n(&gTBDsiLastEof, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&gTBDsiPending, 0, __ATOMIC_RELEASE);
}

static void tbDsiInit(void)
{
    if (!gTBDsiMode || !gic_v3_spi_attach_allowed()) return;
    for (unsigned i = 0; i < 2; ++i) {
        gTBDsi[i] = (volatile uint32_t *)ml_io_map(i ? 0x1420d000 : 0x1400d000, 0x1000);
        if (!gTBDsi[i]) return;
        gTBDsiOldInten[i] = gTBDsi[i][0x08/4];
    }
    for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x08/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned i = 0; i < 2; ++i) {
        kern_return_t kr = gic_v3_spi_attach(gTBDsiIntid[i], false, tbDsiIrq, (void *)(uintptr_t)i);
        IOLog("tb375fc-dsi: side=%u INTID=%u attach=%d old_inten=%#x status=%#x mode=%#x\n",
            i, gTBDsiIntid[i], kr, gTBDsiOldInten[i], gTBDsi[i][0x0c/4], gTBDsi[i][0x14/4]);
        if (kr != KERN_SUCCESS) {
            tbDsiDisarm();
            for (unsigned j = 0; j < 2; ++j) gTBDsi[j][0x08/4] = gTBDsiOldInten[j];
            return;
        }
        ++gTBDsiAttached;
    }
    gTBDsiReady = true;
}

/* Caller holds gTBScanLock; both DMA surfaces remain held across a partial
 * commit or timeout. A wait-only transaction retires the previous readers. */
static bool tbDsiTransfer(uint64_t pa, bool boot, bool write, TBDsiFrameTrace *trace = NULL)
{
    if (!gTBDsiReady) return false;
    gTBDsiFrameTrace = trace;
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t p = pa + (i ? 1461 * 4 : 0);
        gTBDsiAddr[i] = boot ? gTBOldAddr[i] : (uint32_t)p;
        gTBDsiMSB[i] = boot ? gTBOldMSB[i] : (gTBOldMSB[i] & ~0xfu) | (uint32_t)(p >> 32);
        gTBDsiPort[i] = boot ? gTBOldPort[i] : gTBOldPort[i] & ~1u;
        gTBDsiPort1[i] = boot ? gTBOldPort1[i] : gTBOldPort1[i] & ~1u;
        if (trace) trace->clear[i] = mach_absolute_time();
        gTBDsi[i][0x0c/4] = ~16u;
    }
    gTBDsiWrite = write;
    __atomic_store_n(&gTBDsiPending, 3, __ATOMIC_RELEASE);
    __asm__ volatile("dsb sy" ::: "memory");
    uint64_t began = mach_absolute_time(), ns = 0;
    for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x08/4] = 16;
    __asm__ volatile("dsb sy" ::: "memory");
    unsigned pending;
    for (;;) {
        assert_wait_timeout((event_t)&gTBDsiPending, THREAD_UNINT, 50, NSEC_PER_MSEC);
        pending = __atomic_load_n(&gTBDsiPending, __ATOMIC_ACQUIRE);
        if (!pending) { clear_wait(current_thread(), THREAD_AWAKENED); break; }
        thread_block(THREAD_CONTINUE_NULL);
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        if (ns >= 50 * NSEC_PER_MSEC) break;
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    pending = __atomic_load_n(&gTBDsiPending, __ATOMIC_ACQUIRE);
    if (pending) {
        ++gTBDsiTimeouts;
        IOLog("tb375fc-dsi: timeout pending=%u status=%#x/%#x inten=%#x/%#x irq=%llu/%llu\n",
            pending, gTBDsi[0][3], gTBDsi[1][3], gTBDsi[0][2], gTBDsi[1][2], gTBDsiIrqs[0], gTBDsiIrqs[1]);
        tbDsiDisarm();
        gTBDsiFrameTrace = NULL;
        return false;
    }
    gTBDsiFrameTrace = NULL;
    if (write) for (unsigned i = 0; i < 2; ++i) {
        if (gTBOvl[i][0xf60/4] != gTBDsiAddr[i] || gTBOvl[i][0xf6c/4] != gTBDsiMSB[i] ||
            gTBLarb[i][0x384/4] != gTBDsiPort[i]) {
            ++gTBDsiMismatches;
            IOLog("tb375fc-dsi: commit readback mismatch side=%u addr=%#x/%#x msb=%#x/%#x port=%#x/%#x\n",
                i, gTBOvl[i][0xf60/4], gTBDsiAddr[i], gTBOvl[i][0xf6c/4], gTBDsiMSB[i],
                gTBLarb[i][0x384/4], gTBDsiPort[i]);
            tbDsiDisarm();
            return false;
        }
    }
    if (ns / 1000 > gTBDsiMaxUs) gTBDsiMaxUs = ns / 1000;
    if (write) ++gTBDsiCommits; else ++gTBDsiWaits;
    return true;
}

/* On-demand observation of the physical stream, not the compositor counter.
 * Vendor DSI_STATE_DBG7[12] is the video front-porch indication; an edge
 * proves the video timing is advancing. OVL_FLOW_CTRL_DBG adds a check of
 * the upstream display engine. Do not arm IRQs or clear status to measure. */
static int
tbDsiActivitySysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    if (!gTBScanLock) return ENXIO;
    constexpr unsigned samples = 48;
    constexpr uint32_t vfpBit = 1u << 12;
    uint32_t mode[2], vact[2], prevVfp[2], prevOvl[2];
    unsigned vfpEdges[2] = {}, ovlChanges[2] = {};
    const uint64_t began = mach_absolute_time();
    for (unsigned j = 0; j < samples; j++) {
        IOLockLock(gTBScanLock);
        if (__atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE)) {
            uint32_t m0 = gTBDsi[0] ? gTBDsi[0][0x14/4] : 0, m1 = gTBDsi[1] ? gTBDsi[1][0x14/4] : 0;
            uint32_t f0 = gTBOvl[0] ? gTBOvl[0][0x240/4] : 0, f1 = gTBOvl[1] ? gTBOvl[1][0x240/4] : 0;
            IOLockUnlock(gTBScanLock);
            char out[192];
            (void)snprintf(out, sizeof(out),
                "suspended=1 lpm=%u phy_off=%u dsi_mode=%#x/%#x ovl_flow=%#x/%#x",
                gTBPanelLpm, gTBPanelPhyOff ? 1u : 0u, m0, m1, f0, f1);
            return SYSCTL_OUT(req, out, strlen(out) + 1);
        }
        if (!gTBDsiReady || !gTBOvl[0] || !gTBOvl[1] || gTBScanStopping) {
            IOLockUnlock(gTBScanLock);
            return ENXIO;
        }
        for (unsigned i = 0; i < 2; i++) {
            if (!j) {
                mode[i] = gTBDsi[i][0x14/4];
                vact[i] = gTBDsi[i][0x2c/4];
            }
            uint32_t vfp = gTBDsi[i][0x164/4] & vfpBit;
            uint32_t ovl = gTBOvl[i][0x240/4];
            if (j) {
                vfpEdges[i] += vfp != prevVfp[i];
                ovlChanges[i] += ovl != prevOvl[i];
            }
            prevVfp[i] = vfp;
            prevOvl[i] = ovl;
        }
        IOLockUnlock(gTBScanLock);
        if (j + 1 < samples) IOSleep(1);
    }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    char out[192];
    (void)snprintf(out, sizeof(out),
        "samples=%u elapsed_us=%llu dsi_mode=%#x/%#x vact=%u/%u vfp_edges=%u/%u ovl_changes=%u/%u",
        samples, ns / 1000, mode[0], mode[1], vact[0], vact[1], vfpEdges[0], vfpEdges[1],
        ovlChanges[0], ovlChanges[1]);
    return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, tb_dsi_activity, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbDsiActivitySysctl, "A", "Read-only dual DSI video timing and OVL activity sample");

static void tbDsiStop(void)
{
    if (!gTBDsi[0] || !gTBDsi[1]) return;
    tbDsiDisarm();
    for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x08/4] = gTBDsiOldInten[i];
    __asm__ volatile("dsb sy" ::: "memory");
    char line[256];
    snprintf(line, sizeof(line), "tb375fc-dsi: restored commits=%llu waits=%llu irq=%llu/%llu timeouts=%llu mismatches=%llu work_hits=%llu relatch=%llu max_us=%llu inten=%#x/%#x sta=%#x/%#x flow=%#x/%#x\n",
        gTBDsiCommits, gTBDsiWaits, gTBDsiIrqs[0], gTBDsiIrqs[1], gTBDsiTimeouts, gTBDsiMismatches,
        gTBOvlWorkHits, gTBOvlRelatch,
        gTBDsiMaxUs, gTBDsi[0][2], gTBDsi[1][2], gTBDsi[0][3], gTBDsi[1][3],
        gTBOvl[0] ? gTBOvl[0][0x240/4] : 0, gTBOvl[1] ? gTBOvl[1][0x240/4] : 0);
    IOLog("%s", line);
    /* USB is already stopping and the msgbuf tail can be displaced by the
     * GPU power-off dump. Preserve the final counters in the return ring. */
    loader_log_line(line);
}

static bool
tbScanBoundary(void)
{
    /* Frame-complete is bit 1, write-zero-to-clear. Do not enable an IRQ or
     * clear any unrelated LK status. Both halves must complete. */
    for (unsigned i = 0; i < 2; ++i) gTBOvl[i][0x08/4] = ~2u;
    __asm__ volatile("dsb sy" ::: "memory");
    uint64_t began = mach_absolute_time(), ns = 0;
    unsigned done = 0;
    while (done != 3) {
        for (unsigned i = 0; i < 2; ++i)
            if (gTBOvl[i][0x08/4] & 2) done |= 1u << i;
        if (done == 3) return true;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        if (ns >= 50 * NSEC_PER_MSEC) {
            ++gTBScanTimeouts;
            IOLog("tb375fc-scanout: boundary timeout done=%u status=%#x/%#x flow=%#x/%#x\n",
                done, gTBOvl[0][2], gTBOvl[1][2], gTBOvl[0][0x240/4], gTBOvl[1][0x240/4]);
            return false;
        }
        assert_wait_timeout((event_t)&gTBScanEvent, THREAD_UNINT, 100, NSEC_PER_USEC);
        thread_block(THREAD_CONTINUE_NULL);
    }
    return true;
}

static void
tbScanWrite(unsigned side, uint64_t pa)
{
    /* Preserve the AFBC header-address bits of ADDR_MSB. */
    gTBOvl[side][0xf6c/4] = (gTBOldMSB[side] & ~0xfu) | (uint32_t)(pa >> 32);
    gTBOvl[side][0xf60/4] = (uint32_t)pa;
}

static bool
tbScanToBoot(bool force = false)  /* caller holds gTBScanLock */
{
    if (!gTBScanActive && !force) return true;
    if (!gTBDsiReady || !tbDsiTransfer(0, true, true)) {
        tbScanBoundary();
        for (unsigned i = 0; i < 2; ++i) {
            gTBOvl[i][0xf60/4] = gTBOldAddr[i];
            gTBOvl[i][0xf6c/4] = gTBOldMSB[i];
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }
    /* Keep both surfaces pinned even on a dead display. A watchdog reset is
     * preferable to returning DMA pages to an allocator still being read. */
    bool drained = gTBDsiReady && tbDsiTransfer(0, false, false);
    if (!drained) drained = tbScanBoundary();
    for (unsigned i = 0; i < 2; ++i) {
        gTBLarb[i][0x384/4] = gTBOldPort[i];
        if (gTBLarb1[i]) gTBLarb1[i][0x380/4] = gTBOldPort1[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (drained) {
        if (gTBScanRetiring) MiniIOSurfaceScanoutDrop(gTBScanRetiring);
        if (gTBScanCurrent) MiniIOSurfaceScanoutDrop(gTBScanCurrent);
        gTBScanCurrent = gTBScanRetiring = NULL;
        __atomic_store_n(&gTBScanCurrentSid, 0, __ATOMIC_RELEASE);
    }
    gTBScanActive = false; gTBScanPA = 0;
    char line[256];
    snprintf(line, sizeof(line), "tb375fc-scanout: boot restored flips=%llu fallback=%llu timeouts=%llu drained=%u addr=%#x/%#x port=%#x/%#x\n",
        gTBScanFlips, gTBScanFallbacks, gTBScanTimeouts, drained,
        gTBOvl[0][0xf60/4], gTBOvl[1][0xf60/4], gTBLarb[0][0x384/4], gTBLarb[1][0x384/4]);
    IOLog("%s", line);
    if (gTBScanStopping) loader_log_line(line);
    return drained;
}

static bool
tbScanInit(void)
{
    if (gTBScanLock) return !gTBScanFailed;
    if (gTBScanStopping) return false;
    gTBScanLock = IOLockAlloc();
    gTBPanelLock = IOLockAlloc();
    if (!gTBScanLock || !gTBPanelLock) return false;
    PE_parse_boot_argn("tbpanel_lpm", &gTBPanelLpm, sizeof(gTBPanelLpm));
    PE_parse_boot_argn("tbvsync_us", &gTBDsiVSyncPhase, sizeof(gTBDsiVSyncPhase));
    PE_parse_boot_argn("tbfb_timeline", &gTBFrameTimeline, sizeof(gTBFrameTimeline));
    for (unsigned i = 0; i < 2; ++i) {
        gTBOvl[i] = (volatile uint32_t *)ml_io_map(i ? 0x14602000 : 0x14402000, 0x1000);
        gTBLarb[i] = (volatile uint32_t *)ml_io_map(i ? 0x1460c000 : 0x1440c000, 0x1000);
        gTBLarb1[i] = (volatile uint32_t *)ml_io_map(i ? 0x1460d000 : 0x1440d000, 0x1000);
        if (!gTBOvl[i] || !gTBLarb[i]) { gTBScanFailed = true; return false; }
        gTBOldAddr[i] = gTBOvl[i][0xf60/4];
        gTBOldMSB[i] = gTBOvl[i][0xf6c/4];
        gTBOldPort[i] = gTBLarb[i][0x384/4];
        gTBOldPort1[i] = gTBLarb1[i] ? gTBLarb1[i][0x380/4] : 0;
        IOLog("tb375fc-scanout: init side=%u ovl_src=%#x l0=%#x:%#x l1=%#x:%#x larb%u=%#x/%#x/%#x larb%u=%#x/%#x/%#x\n",
            i, gTBOvl[i][0x2c/4],
            gTBOvl[i][0xf4c/4], gTBOvl[i][0xf40/4],
            gTBOldMSB[i], gTBOldAddr[i],
            i ? 20u : 0u, gTBLarb[i][0x380/4], gTBLarb[i][0x384/4], gTBLarb[i][0x388/4],
            i ? 21u : 1u,
            gTBLarb1[i] ? gTBLarb1[i][0x380/4] : 0xeeu,
            gTBLarb1[i] ? gTBLarb1[i][0x384/4] : 0xeeu,
            gTBLarb1[i] ? gTBLarb1[i][0x388/4] : 0xeeu);
        if (!(gTBOvl[i][0x2c/4] & 2) || (gTBOvl[i][0x64/4] & 0xffff) != 11776 ||
            (gTBOldMSB[i] & 0xf) || (gTBOvl[i][0x50/4] & 0x100)) gTBScanFailed = true;
    }
    if (gTBOldAddr[0] != vinfo.v_physaddr || gTBOldAddr[1] - gTBOldAddr[0] != 1461 * 4)
        gTBScanFailed = true;
    IOLockLock(gTBScanLock);
    if (!gTBScanFailed && !gTBScanStopping) tbDsiInit();
    IOLockUnlock(gTBScanLock);
    return !gTBScanFailed;
}

/* Only the verified interrupt-driven path supplies its own frame boundary.
 * Copy fallback and non-resident/polling scanout retain the software beat. */
static bool tbScanoutHardwarePaced(void)
{
    return gTBHardwarePace && gTBScanout >= 3 && tbScanInit() && gTBDsiReady &&
        !__atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE);
}

/* Use the latest already-armed EOF; no new periodic MMIO or IRQ. Slew at
 * most 250 us per notification, and let the original timer coast when idle. */
static uint64_t tbDsiVSyncDue(uint64_t now, uint64_t due, uint32_t hz)
{
    uint32_t phaseUs = __atomic_load_n(&gTBDsiVSyncPhase, __ATOMIC_RELAXED);
    if (!phaseUs || phaseUs >= 6958 || hz != 144) return due;
    uint64_t eof = __atomic_load_n(&gTBDsiLastEof, __ATOMIC_RELAXED);
    if (!eof || eof > now) return due;
    uint64_t period, phase, limit;
    nanoseconds_to_absolutetime(6958 * NSEC_PER_USEC, &period);
    nanoseconds_to_absolutetime((uint64_t)phaseUs * NSEC_PER_USEC, &phase);
    nanoseconds_to_absolutetime(250 * NSEC_PER_USEC, &limit);
    if (now - eof > 8 * period) return due;
    const uint64_t offset = (due - eof + period - phase) % period;
    if (offset <= period / 2) {
        const uint64_t advance = offset < limit ? offset : limit;
        return due - now > advance + limit ? due - advance : due;
    }
    const uint64_t delay = period - offset;
    return due + (delay < limit ? delay : limit);
}

static bool
tbScanoutTry(const uint8_t *swap, MiniIOSurface **surfaces)
{
    if (gTBScanout < 3 || !tbScanInit()) return false;
    MiniIOSurface *s = surfaces[0];
    bool eligible = s && !s->client && s->info.width == 2944 && s->info.height == 1840 &&
        !s->info.planeCount && s->info.bytesPerElement == 4 && s->info.bytesPerRow == 11776 &&
        (s->info.pixelFormat == FOURCC('B','G','R','A') || s->info.pixelFormat == FOURCC('&','B','G','A')) &&
        (uint64_t)s->info.offset + 11776ULL * 1840 <= s->info.allocSize;
    unsigned reason = eligible ? 3 : 0;
    for (unsigned i = 1; i < SWAP_LAYERS; ++i) {
        if (surfaces[i]) { if (eligible) reason = 1; eligible = false; }
    }
    int32_t src[4], dst[4];
    memcpy(src, swap + SWAP_SOURCE(0), sizeof(src));
    memcpy(dst, swap + SWAP_DEST(0), sizeof(dst));
    if (src[0] || src[1] || src[2] != 2944 || src[3] != 1840 ||
        dst[0] || dst[1] || dst[2] != 2944 || dst[3] != 1840) {
        if (eligible) reason = 2;
        eligible = false;
    }
    IOByteCount length = 0;
    uint64_t pa = eligible ? s->memory->getPhysicalSegment(PAGE_SIZE + s->info.offset, &length) : 0;
    /* Unprepared kernel descriptors may return one VM page per segment even
     * for a physically contiguous allocation. Validate adjacent runs too. */
    IOByteCount covered = length;
    while (eligible && pa && covered < 11776ULL * 1840) {
        IOByteCount nextLength = 0;
        uint64_t next = s->memory->getPhysicalSegment(PAGE_SIZE + s->info.offset + covered, &nextLength);
        if (next != pa + covered || !nextLength) { eligible = false; break; }
        covered += nextLength;
    }
    if (!pa || covered < 11776ULL * 1840 || pa + covered > (1ULL << 36)) eligible = false;
    IOLockLock(gTBScanLock);
    if (gTBScanStopping || __atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gTBScanLock);
        return false;
    }
    if (!eligible || (!gTBDsiReady && !tbScanBoundary())) {
        ++gTBScanReasons[eligible ? 4 : reason];
        ++gTBScanFallbacks;
        tbScanToBoot();
        IOLockUnlock(gTBScanLock);
        return false;
    }
    MiniIOSurfaceScanoutHold(s);
    TBDsiFrameTrace trace = {};
    const bool traceDsi = gTBDsiReady && gTBFrameTimeline > 2;
    bool latched = false;
    if (gTBDsiReady) {
        uint32_t addr[2], msb[2];
        for (unsigned i = 0; i < 2; ++i) {
            uint64_t p = pa + (i ? 1461 * 4 : 0);
            addr[i] = (uint32_t)p;
            msb[i] = (gTBOldMSB[i] & ~0xfu) | (uint32_t)(p >> 32);
        }
        bool ok = false;
        if (gTBOvlCommitMode) {
            if (gTBScanActive) {
                /* buntOS 0197: write both OVL shadow copies at commit time (LARB is already 0);
                 * OVL loads them atomically at the next SOF even if CPU idle delays the IRQ. */
                boolean_t ints = ml_set_interrupts_enabled(FALSE);
                for (unsigned i = 0; i < 2; ++i) {
                    gTBOvl[i][0xf60/4] = addr[i];
                    gTBOvl[i][0xf6c/4] = msb[i];
                }
                __asm__ volatile("dsb sy" ::: "memory");
                ml_set_interrupts_enabled(ints);
                ok = tbDsiTransfer(pa, false, false, traceDsi ? &trace : NULL);
                if (ok) ++gTBDsiCommits;
            } else {
                /* First switch from boot FB also updates LARB20 IOMMU bit at EOF. */
                ok = tbDsiTransfer(pa, false, true, traceDsi ? &trace : NULL);
            }
            for (unsigned attempt = 0; ok && attempt < 3; ++attempt) {
                bool w0 = false, w1 = false;
                if (tbOvlLatched(0, addr[0], msb[0], &w0) &&
                    tbOvlLatched(1, addr[1], msb[1], &w1)) {
                    if (w0 || w1) ++gTBOvlWorkHits;
                    latched = true;
                    break;
                }
                if (attempt == 2) { latched = true; break; }
                ++gTBOvlRelatch;
                ok = tbDsiTransfer(pa, false, false, NULL);
            }
        } else {
            ok = tbDsiTransfer(pa, false, true, traceDsi ? &trace : NULL);
        }
        if (!ok) {
            ++gTBScanReasons[4]; ++gTBScanFallbacks;
            /* Either output may already use s; do not drop it until both
             * have returned to boot and a complete frame has drained. */
            if (tbScanToBoot(true)) MiniIOSurfaceScanoutDrop(s);
            IOLockUnlock(gTBScanLock);
            return false;
        }
    } else {
        if (!gTBScanActive) {
            for (unsigned i = 0; i < 2; ++i) {
                gTBLarb[i][0x384/4] = gTBOldPort[i] & ~1u;
                if (gTBLarb1[i]) gTBLarb1[i][0x380/4] = gTBOldPort1[i] & ~1u;
            }
        }
        tbScanWrite(0, pa); tbScanWrite(1, pa + 1461 * 4);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    if (latched) {
        /* Both OVL pipes are hardware-verified past the old surface (IDLE/WAIT_SOF or
         * working regs == new): drop the previous frontbuffer immediately so double-buffered
         * backboardd sees useCount==0 on its free backbuffer. */
        if (gTBScanRetiring) { MiniIOSurfaceScanoutDrop(gTBScanRetiring); gTBScanRetiring = NULL; }
        if (gTBScanCurrent) MiniIOSurfaceScanoutDrop(gTBScanCurrent);
        gTBScanCurrent = s;
    } else {
        if (gTBScanRetiring) MiniIOSurfaceScanoutDrop(gTBScanRetiring);
        gTBScanRetiring = gTBScanCurrent; gTBScanCurrent = s;
    }
    __atomic_store_n(&gTBScanCurrentSid, s->sid, __ATOMIC_RELEASE);
    gTBScanActive = true; gTBScanPA = pa;
    if (traceDsi)
        IOLog("tb375fc-frame: eof %u clear %llu/%llu irq %llu/%llu\n", swapWord(swap, SWAP_ID),
            micros(trace.clear[0]), micros(trace.clear[1]), micros(trace.irq[0]), micros(trace.irq[1]));
    if (++gTBScanFlips <= 8 || gTBScanFlips % 300 == 0)
        IOLog("tb375fc-scanout: flip=%llu sid=%u pa=%#llx addr=%#x:%#x/%#x:%#x port=%#x/%#x irq=%llu/%llu wh=%llu rl=%llu\n",
            gTBScanFlips, s->sid, pa, gTBOvl[0][0xf6c/4], gTBOvl[0][0xf60/4],
            gTBOvl[1][0xf6c/4], gTBOvl[1][0xf60/4], gTBLarb[0][0x384/4], gTBLarb[1][0x384/4],
            gTBDsiIrqs[0], gTBDsiIrqs[1], gTBOvlWorkHits, gTBOvlRelatch);
    IOLockUnlock(gTBScanLock);
    return true;
}

/* MT6897 dual-DSI NT36532 lock-screen DISPOFF/SLPIN & SLPOUT/DISPON.
 * References:
 *   work/references/buntos-TB375FC patches 0084 (tb375fc_off_sequence: 0x28+20ms, 0x10+120ms;
 *     tb375fc_display_on: 0x11+150ms, 0x29+20ms), 0127 (MT6897 MIPI TX PHY PLL off/on + trim),
 *     0133/0138 (LPM command TX, HS clk off during cmd), 0135 (MT6897 reg_cmdq_off=0xd00,
 *     mtk_dsi_stop_links, mtk_dsi_host_send_cmd_polled, mtk_dsi_start_video),
 *     0153/0188 (keep display power domains ON), 0183 (TDDI: never assert reset or drop supplies).
 *   work/references/mtk-kernel-modules-6.1 mtk_dsi.c (mt6897_dsi_driver_data, DSI_PHY_LCPAT=0x55). */
static bool
tbPanelPollMask(volatile uint32_t *base, uint32_t off, uint32_t mask, uint32_t want, unsigned max_ms)
{
    uint64_t began = mach_absolute_time(), ns = 0;
    for (;;) {
        if ((base[off/4] & mask) == want) return true;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        if (ns >= (uint64_t)max_ms * NSEC_PER_MSEC) return false;
        IODelay(50);
    }
}

static uint32_t
tbMipiLaneOfs(unsigned lane)
{
    return (lane == 5 ? 6u : lane) * 0x100u;
}

static void
tbPanelSaveMipiTx(void)
{
    if (gTBMipiSaved) return;
    for (unsigned i = 0; i < 2; ++i) {
        gTBMipiTx[i] = (volatile uint32_t *)ml_io_map(i ? 0x11e60000ULL : 0x11e50000ULL, 0x1000);
        if (!gTBMipiTx[i]) return;
        volatile uint32_t *b = gTBMipiTx[i];
        TBMipiTxSaved *s = &gTBMipiSave[i];
        s->lane_con = b[0x004/4];
        s->voltage_sel = b[0x008/4];
        s->preserved = b[0x00c/4];
        s->pll_pwr = b[0x028/4];
        s->pll_con0 = b[0x02c/4];
        s->pll_con1 = b[0x030/4];
        s->pll_con4 = b[0x03c/4];
        s->phy_sel0 = b[0x040/4];
        s->sw_ctrl_con4 = b[0x050/4];
        s->ck_ckmode_en = b[0x320/4];
        for (unsigned l = 0; l < 6; ++l) {
            uint32_t o = tbMipiLaneOfs(l);
            s->rt_p[l] = b[(0x100u + o)/4];
            s->rt_n[l] = b[(0x108u + o)/4];
            s->dem_p[l] = b[(0x1c4u + o)/4];
            s->dem_n[l] = b[(0x1c8u + o)/4];
        }
        IOLog("tb375fc-panel: saved mipitx%u lane=%#x pwr=%#x con0=%#x con1=%#x sw4=%#x\n",
            i, s->lane_con, s->pll_pwr, s->pll_con0, s->pll_con1, s->sw_ctrl_con4);
    }
    gTBMipiSaved = true;
}

static void
tbPanelPhyPowerOff(void)
{
    tbPanelSaveMipiTx();
    if (!gTBMipiSaved) return;
    for (unsigned i = 0; i < 2; ++i) {
        volatile uint32_t *b = gTBMipiTx[i];
        b[0x030/4] &= ~1u;                /* RG_DSI_PLL_EN = 0 */
        b[0x050/4] &= ~1u;                /* MIPITX_SW_ANA_CK_EN = 0 */
        b[0x028/4] |= (1u << 1);          /* AD_DSI_PLL_SDM_ISO_EN = 1 */
        b[0x028/4] &= ~1u;                /* AD_DSI_PLL_SDM_PWR_ON = 0 */
        b[0x004/4] = 0x3fff0180u;         /* RG_DSI_LANE_CON_BG_ON_TIE_LOW */
        __asm__ volatile("dsb sy" ::: "memory");
        b[0x004/4] = 0x3fff0100u;         /* RG_DSI_LANE_CON_TIE_LOW */
        __asm__ volatile("dsb sy" ::: "memory");
    }
    gTBPanelPhyOff = true;
}

static void
tbPanelPhyPowerOn(void)
{
    if (!gTBPanelPhyOff || !gTBMipiSaved) return;
    for (unsigned i = 0; i < 2; ++i) {
        volatile uint32_t *b = gTBMipiTx[i];
        const TBMipiTxSaved *s = &gTBMipiSave[i];
        b[0x008/4] = s->voltage_sel;
        b[0x00c/4] = s->preserved;
        b[0x03c/4] = s->pll_con4;
        b[0x004/4] = 0x3fff0180u;         /* BG_ON_TIE_LOW */
        __asm__ volatile("dsb sy" ::: "memory");
        IODelay(500);
        b[0x004/4] = 0x3fff0080u;         /* BG_ON */
        b[0x028/4] |= 1u;                 /* SDM_PWR_ON = 1 */
        __asm__ volatile("dsb sy" ::: "memory");
        IODelay(30);
        b[0x028/4] &= ~(1u << 1);         /* SDM_ISO_EN = 0 */
        b[0x02c/4] = s->pll_con0;
        b[0x030/4] = s->pll_con1 & ~1u;
        __asm__ volatile("dsb sy" ::: "memory");
        b[0x030/4] = s->pll_con1;         /* RG_DSI_PLL_EN = 1 */
        b[0x004/4] = s->lane_con;         /* restores DEM_EN & BG_ON */
        __asm__ volatile("dsb sy" ::: "memory");
        IODelay(100);
        b[0x050/4] = s->sw_ctrl_con4;
        b[0x320/4] = s->ck_ckmode_en;
        b[0x040/4] = s->phy_sel0;
        for (unsigned l = 0; l < 6; ++l) {
            uint32_t o = tbMipiLaneOfs(l);
            b[(0x100u + o)/4] = s->rt_p[l];
            b[(0x108u + o)/4] = s->rt_n[l];
            b[(0x1c4u + o)/4] = s->dem_p[l];
            b[(0x1c8u + o)/4] = s->dem_n[l];
        }
        __asm__ volatile("dsb sy" ::: "memory");
        /* Pulse DSI_PHY_RESET (bit 2) so lanes settle cleanly in LP11 before SLPOUT */
        gTBDsi[i][0x10/4] |= (1u << 2);
        __asm__ volatile("dsb sy" ::: "memory");
        IODelay(20);
        gTBDsi[i][0x10/4] &= ~(1u << 2);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    IODelay(100);
    gTBPanelPhyOff = false;
}

static bool
tbPanelStopVideoLocked(void)
{
    for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x08/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    bool ok = true;
    if (gTBDsi[0][0x14/4] & 3u) {
        gTBDsi[0][0x0c/4] = ~16u; /* W0C FRAME_DONE */
        __asm__ volatile("dsb sy" ::: "memory");
        (void)tbPanelPollMask(gTBDsi[0], 0x0c, 16u, 16u, 70);
        for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x14/4] &= ~3u; /* CMD_MODE */
        for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x00/4] = 0;    /* DSI_START=0 */
        __asm__ volatile("dsb sy" ::: "memory");
        bool idle0 = tbPanelPollMask(gTBDsi[0], 0x0c, 1u << 31, 0, 100);
        bool idle1 = tbPanelPollMask(gTBDsi[1], 0x0c, 1u << 31, 0, 100);
        gTBDsi[1][0x10/4] &= ~(1u << 4); /* clear DSI_DUAL_EN */
        __asm__ volatile("dsb sy" ::: "memory");
        ok = idle0 && idle1;
    }
    /* Turn off HS clock so DCS commands transmit in Low-Power Mode (buntOS 0133/0138). */
    for (unsigned i = 0; i < 2; ++i) gTBDsi[i][0x104/4] &= ~1u;
    __asm__ volatile("dsb sy" ::: "memory");
    IODelay(100);
    return ok;
}

static bool
tbPanelSendCmdLocked(const uint8_t *buf, unsigned len)
{
    if (!len || len > 32) return false;
    if (!tbPanelPollMask(gTBDsi[0], 0x0c, 1u << 31, 0, 100) ||
        !tbPanelPollMask(gTBDsi[1], 0x0c, 1u << 31, 0, 100))
        return false;
    uint32_t words[10] = {0};
    unsigned cmdq_size = 1;
    uint32_t type;
    if (len <= 2) {
        type = (buf[0] < 0xb0u) ? (len == 1 ? 0x05u : 0x15u) : (len == 1 ? 0x13u : 0x23u);
        words[0] = (type << 8) | ((uint32_t)buf[0] << 16) |
            ((len == 2 ? (uint32_t)buf[1] : 0u) << 24);
    } else {
        type = (buf[0] < 0xb0u) ? 0x39u : 0x29u;
        cmdq_size = 1u + (len + 3u) / 4u;
        words[0] = 0x02u | (type << 8) | ((uint32_t)len << 16);
        for (unsigned j = 0; j < len; ++j)
            words[1u + (j >> 2)] |= (uint32_t)buf[j] << ((j & 3u) * 8u);
    }
    for (unsigned i = 0; i < 2; ++i) {
        gTBDsi[i][0x0c/4] = ~(1u << 1); /* W0C CMD_DONE */
        for (unsigned w = 0; w < cmdq_size; ++w)
            gTBDsi[i][0xd00/4 + w] = words[w]; /* MT6897 DSI_CMDQ0 = 0xd00 */
        gTBDsi[i][0x60/4] = (gTBDsi[i][0x60/4] & ~0xffu) | (1u << 15) | cmdq_size;
    }
    gTBDsi[1][0x10/4] |= (1u << 4);     /* DSI_DUAL_EN */
    __asm__ volatile("dsb sy" ::: "memory");
    gTBDsi[0][0x00/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    gTBDsi[0][0x00/4] = 1;
    __asm__ volatile("dsb sy" ::: "memory");
    gTBDsi[0][0x00/4] = 0;              /* clear immediately (buntOS 0135) */
    __asm__ volatile("dsb sy" ::: "memory");
    bool idle0 = tbPanelPollMask(gTBDsi[0], 0x0c, 1u << 31, 0, 100);
    bool idle1 = tbPanelPollMask(gTBDsi[1], 0x0c, 1u << 31, 0, 100);
    gTBDsi[1][0x10/4] &= ~(1u << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    return idle0 && idle1;
}

static bool
tbPanelSendDcs0Locked(uint8_t cmd)
{
    return tbPanelSendCmdLocked(&cmd, 1);
}

/* Full Lenovo BOE NT36532 144Hz panel reset (GPIO41) + init sequence
 * (vendor panel-nt36532-dsi-vdo-boe.c / buntOS 0084 tb375fc_boe_init_sequence). */
static bool
tbPanelBoeReinitLocked(void)
{
    if (!gTBPanelGpio)
        gTBPanelGpio = (volatile uint32_t *)ml_io_map(0x10005000ULL, 0x1000);
    if (gTBPanelGpio) {
        uint32_t dir1 = gTBPanelGpio[0x010/4];
        uint32_t pid = (gTBPanelGpio[0x250/4] >> 24) & 1u; /* GPIO184: 0=BOE, 1=Tianma */
        IOLog("tb375fc-panel: boe reinit gpio41_dir=%u panel_id=%u\n", (dir1 >> 9) & 1u, pid);
        if ((dir1 & (1u << 9)) && pid == 0) {
            /* GPIO41 active-low LCM_RST: 12ms L -> 12ms H -> 12ms L -> 12ms H */
            gTBPanelGpio[0x118/4] = (1u << 9); __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(12);
            gTBPanelGpio[0x114/4] = (1u << 9); __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(12);
            gTBPanelGpio[0x118/4] = (1u << 9); __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(12);
            gTBPanelGpio[0x114/4] = (1u << 9); __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(12);
        }
    }
    static const uint8_t c01[] = {0xff, 0x27}, c02[] = {0xfb, 0x01}, c03[] = {0x13, 0x06};
    static const uint8_t c04[] = {0xd0, 0x71}, c05[] = {0xd1, 0x84}, c06[] = {0xd2, 0x38};
    static const uint8_t c07[] = {0xde, 0x43}, c08[] = {0xdf, 0x02};
    static const uint8_t c09[] = {0xff, 0x20}, c10[] = {0xfb, 0x01}, c11[] = {0x0d, 0x43}, c12[] = {0x69, 0xdd};
    static const uint8_t c13[] = {0xff, 0x2a}, c14[] = {0xb1, 0x00, 0x01};
    static const uint8_t c15[] = {0xff, 0x10}, c16[] = {0xfb, 0x01}, c17[] = {0x35, 0x00};
    static const uint8_t c18[] = {0x3b, 0x03, 0xb8, 0x1a, 0x0a, 0x0a, 0x00};
    static const uint8_t c19[] = {0x90, 0x03};
    static const uint8_t c20[] = {0x91, 0x89, 0x28, 0x00, 0x14, 0xd2, 0x00, 0x00, 0x00,
                                  0x02, 0x19, 0x00, 0x0a, 0x05, 0x7a, 0x03, 0xac};
    static const uint8_t c21[] = {0x92, 0x10, 0xd0}, c22[] = {0x9d, 0x01};
    static const uint8_t c23[] = {0xb2, 0x80}, c24[] = {0xb3, 0x00}; /* 144Hz */
    static const struct { const uint8_t *d; unsigned n; } seq[] = {
        {c01,sizeof(c01)}, {c02,sizeof(c02)}, {c03,sizeof(c03)}, {c04,sizeof(c04)},
        {c05,sizeof(c05)}, {c06,sizeof(c06)}, {c07,sizeof(c07)}, {c08,sizeof(c08)},
        {c09,sizeof(c09)}, {c10,sizeof(c10)}, {c11,sizeof(c11)}, {c12,sizeof(c12)},
        {c13,sizeof(c13)}, {c14,sizeof(c14)}, {c15,sizeof(c15)}, {c16,sizeof(c16)},
        {c17,sizeof(c17)}, {c18,sizeof(c18)}, {c19,sizeof(c19)}, {c20,sizeof(c20)},
        {c21,sizeof(c21)}, {c22,sizeof(c22)}, {c23,sizeof(c23)}, {c24,sizeof(c24)},
    };
    for (unsigned k = 0; k < sizeof(seq)/sizeof(seq[0]); ++k) {
        if (!tbPanelSendCmdLocked(seq[k].d, seq[k].n)) {
            IOLog("tb375fc-panel: boe init cmd #%u (0x%02x) failed\n", k, seq[k].d[0]);
            return false;
        }
    }
    return true;
}

static bool
tbPanelStartVideoLocked(unsigned frames_out[2])
{
    gTBDsi[1][0x10/4] |= (1u << 4);     /* DSI_DUAL_EN */
    for (unsigned i = 0; i < 2; ++i) {
        gTBDsi[i][0x100/4] = 0x55u;     /* DSI_PHY_LCPAT for D-PHY (vendor mtk_dsi.c) */
        gTBDsi[i][0x14/4] = gTBPanMode[i];
        gTBDsi[i][0x104/4] = gTBPanLccon[i] | 1u; /* LC_HS_TX_EN = 1 */
        gTBDsi[i][0x0c/4] = ~((1u << 4) | (1u << 12) | (1u << 14)); /* W0C FRAME_DONE|UNDERRUN|INP_UNFINISH */
    }
    __asm__ volatile("dsb sy" ::: "memory");
    gTBDsi[0][0x00/4] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    gTBDsi[0][0x00/4] = 1;
    __asm__ volatile("dsb sy" ::: "memory");
    frames_out[0] = frames_out[1] = 0;
    uint64_t began = mach_absolute_time(), ns = 0;
    while (frames_out[0] < 2 || frames_out[1] < 2) {
        for (unsigned i = 0; i < 2; ++i) {
            if (frames_out[i] < 2 && (gTBDsi[i][0x0c/4] & 16u)) {
                gTBDsi[i][0x0c/4] = ~16u;
                frames_out[i]++;
            }
        }
        if (frames_out[0] >= 2 && frames_out[1] >= 2) break;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        if (ns >= 80 * NSEC_PER_MSEC) break;
        IODelay(100);
    }
    return frames_out[0] >= 2 && frames_out[1] >= 2;
}

extern "C" void tb375fc_dvfsrc_panel_sleep(int sleep) __attribute__((weak));
extern "C" int tb375fc_panel_set_power(int on);
extern "C" int
tb375fc_panel_set_power(int on)
{
    if (!on && !gTBPanelLpm) return 0;
    if (!tbScanInit() || !gTBDsi[0] || !gTBDsi[1] || !gTBPanelLock) return 0;
    IOLockLock(gTBPanelLock);
    uint64_t began = mach_absolute_time(), ns = 0;
    if (!on) {
        if (!gTBPanelLpm || gTBScanStopping || __atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE)) {
            IOLockUnlock(gTBPanelLock);
            return 0;
        }
        if (!gTBPanelSaved) {
            for (unsigned i = 0; i < 2; ++i) {
                gTBPanMode[i] = gTBDsi[i][0x14/4];
                gTBPanCon[i] = gTBDsi[i][0x10/4];
                gTBPanLccon[i] = gTBDsi[i][0x104/4];
                gTBPanLd0con[i] = gTBDsi[i][0x108/4];
            }
            gTBPanelSaved = true;
            IOLog("tb375fc-panel: saved LK dsi0/1 con=%#x/%#x mode=%#x/%#x lccon=%#x/%#x ld0=%#x/%#x txrx=%#x/%#x\n",
                gTBPanCon[0], gTBPanCon[1], gTBPanMode[0], gTBPanMode[1],
                gTBPanLccon[0], gTBPanLccon[1], gTBPanLd0con[0], gTBPanLd0con[1],
                gTBDsi[0][0x18/4], gTBDsi[1][0x18/4]);
        }
        IOLockLock(gTBScanLock);
        tbScanToBoot();
        __atomic_store_n(&gTBPanelSuspended, true, __ATOMIC_RELEASE);
        IOLockUnlock(gTBScanLock);

        bool stop_ok = tbPanelStopVideoLocked();
        bool dcs_off = tbPanelSendDcs0Locked(0x28); /* MIPI_DSI_DCS_SET_DISPLAY_OFF */
        IOSleep(20);
        bool dcs_slp = tbPanelSendDcs0Locked(0x10); /* MIPI_DSI_DCS_ENTER_SLEEP_MODE */
        IOSleep(120);
        uint32_t mode = gTBPanelLpm;
        if (mode >= 2) tbPanelPhyPowerOff();
        if (tb375fc_dvfsrc_panel_sleep) tb375fc_dvfsrc_panel_sleep(1);

        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        gTBPanelLastSuspMs = (uint32_t)(ns / NSEC_PER_MSEC);
        gTBPanelSuspendCnt++;
        if (!stop_ok || !dcs_off || !dcs_slp) gTBPanelErrCnt++;
        IOLog("tb375fc-panel: SUSPENDED lpm=%u stop=%u dcs=%u/%u phy_off=%u ms=%u mode=%#x/%#x sta=%#x/%#x lccon=%#x/%#x flow=%#x/%#x\n",
            mode, stop_ok ? 1u : 0u, dcs_off ? 1u : 0u, dcs_slp ? 1u : 0u,
            gTBPanelPhyOff ? 1u : 0u, gTBPanelLastSuspMs,
            gTBDsi[0][0x14/4], gTBDsi[1][0x14/4], gTBDsi[0][0x0c/4], gTBDsi[1][0x0c/4],
            gTBDsi[0][0x104/4], gTBDsi[1][0x104/4],
            gTBOvl[0][0x240/4], gTBOvl[1][0x240/4]);
        IOLockUnlock(gTBPanelLock);
        return (stop_ok && dcs_off && dcs_slp) ? 0 : EIO;
    } else {
        if (!__atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE)) {
            IOLockUnlock(gTBPanelLock);
            return 0;
        }
        if (tb375fc_dvfsrc_panel_sleep) tb375fc_dvfsrc_panel_sleep(0);
        if (gTBPanelPhyOff) tbPanelPhyPowerOn();
        bool reinit_ok = true;
        if (gTBPanelReinit) reinit_ok = tbPanelBoeReinitLocked();
        bool dcs_out = tbPanelSendDcs0Locked(0x11); /* MIPI_DSI_DCS_EXIT_SLEEP_MODE */
        IOSleep(150);
        bool dcs_on = tbPanelSendDcs0Locked(0x29);  /* MIPI_DSI_DCS_SET_DISPLAY_ON */
        IOSleep(20);
        unsigned frames[2] = {0, 0};
        bool vid_ok = tbPanelStartVideoLocked(frames);
        uint32_t sta0 = gTBDsi[0][0x0c/4], sta1 = gTBDsi[1][0x0c/4];
        gTBPanelLastUnderrun = (sta0 | sta1) & 0x5000u;
        gTBPanelLastFrames[0] = frames[0];
        gTBPanelLastFrames[1] = frames[1];

        IOLockLock(gTBScanLock);
        __atomic_store_n(&gTBPanelSuspended, false, __ATOMIC_RELEASE);
        IOLockUnlock(gTBScanLock);

        absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
        gTBPanelLastResMs = (uint32_t)(ns / NSEC_PER_MSEC);
        gTBPanelResumeCnt++;
        if (!reinit_ok || !dcs_out || !dcs_on || !vid_ok || gTBPanelLastUnderrun) gTBPanelErrCnt++;
        IOLog("tb375fc-panel: RESUMED reinit=%u/%u dcs=%u/%u vid=%u frames=%u/%u ms=%u mode=%#x/%#x sta=%#x/%#x underrun=%#x flow=%#x/%#x\n",
            gTBPanelReinit, reinit_ok ? 1u : 0u,
            dcs_out ? 1u : 0u, dcs_on ? 1u : 0u, vid_ok ? 1u : 0u,
            frames[0], frames[1], gTBPanelLastResMs,
            gTBDsi[0][0x14/4], gTBDsi[1][0x14/4], sta0, sta1, gTBPanelLastUnderrun,
            gTBOvl[0][0x240/4], gTBOvl[1][0x240/4]);
        IOLockUnlock(gTBPanelLock);
        return (reinit_ok && dcs_out && dcs_on && vid_ok) ? 0 : EIO;
    }
}

static int
tbPanelReinitSysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int value = (int)gTBPanelReinit;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 1) return EINVAL;
    if (gTBScanStopping) return ENXIO;
    gTBPanelReinit = (uint32_t)value;
    IOLog("tb375fc-panel: tbpanel_reinit=%u\n", gTBPanelReinit);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbpanel_reinit, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbPanelReinitSysctl, "I", "0=SLPOUT/DISPON only, 1=GPIO41 reset + BOE init sequence on wake");

static int
tbPanelLpmSysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int value = (int)gTBPanelLpm;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 2) return EINVAL;
    if (gTBScanStopping) return ENXIO;
    gTBPanelLpm = (uint32_t)value;
    IOLog("tb375fc-panel: tbpanel_lpm=%u\n", gTBPanelLpm);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbpanel_lpm, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbPanelLpmSysctl, "I", "Lock-screen panel sleep (0=off, 1=DISPOFF/SLPIN+stop DSI, 2=+MIPI TX PLL off)");

static int
tbPanelStateSysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    char out[256];
    (void)snprintf(out, sizeof(out),
        "lpm=%u susp=%u phy_off=%u cnt=%u/%u err=%u ms=%u/%u frames=%u/%u underrun=%#x mode=%#x/%#x sta=%#x/%#x flow=%#x/%#x",
        gTBPanelLpm, __atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE) ? 1u : 0u,
        gTBPanelPhyOff ? 1u : 0u, gTBPanelSuspendCnt, gTBPanelResumeCnt, gTBPanelErrCnt,
        gTBPanelLastSuspMs, gTBPanelLastResMs, gTBPanelLastFrames[0], gTBPanelLastFrames[1],
        gTBPanelLastUnderrun,
        gTBDsi[0] ? gTBDsi[0][0x14/4] : 0, gTBDsi[1] ? gTBDsi[1][0x14/4] : 0,
        gTBDsi[0] ? gTBDsi[0][0x0c/4] : 0, gTBDsi[1] ? gTBDsi[1][0x0c/4] : 0,
        gTBOvl[0] ? gTBOvl[0][0x240/4] : 0, gTBOvl[1] ? gTBOvl[1][0x240/4] : 0);
    return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbpanel_state, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbPanelStateSysctl, "A", "NT36532 panel DISPOFF/SLPIN state and DSI/OVL health");

/* Screenshot holds the scanout surface/PA stable while UFS reads it. */
extern "C" int tb375fc_scanout_capture_begin(uint64_t *pa)
{
    if (!gTBScanLock) return 0;
    IOLockLock(gTBScanLock);
    if (gTBScanActive) *pa = gTBScanPA;
    return 1;
}
extern "C" void tb375fc_scanout_capture_end(void) { IOLockUnlock(gTBScanLock); }
extern "C" void tb375fc_scanout_stop(void)
{
    if (__atomic_load_n(&gTBPanelSuspended, __ATOMIC_ACQUIRE))
        (void)tb375fc_panel_set_power(1);
    gTBScanStopping = true;
    if (!gTBScanLock) return;
    IOLockLock(gTBScanLock);
    tbScanToBoot();
    tbDsiStop();
    char line[256];
    snprintf(line, sizeof(line), "tb375fc-scanout: fallback reasons surface=%llu layers=%llu geometry=%llu physical=%llu boundary=%llu total=%llu panel=%u/%u/%u\n",
        gTBScanReasons[0], gTBScanReasons[1], gTBScanReasons[2],
        gTBScanReasons[3], gTBScanReasons[4], gTBScanFallbacks,
        gTBPanelSuspendCnt, gTBPanelResumeCnt, gTBPanelErrCnt);
    IOLog("%s", line);
    loader_log_line(line);
    IOLockUnlock(gTBScanLock);
}
#endif
