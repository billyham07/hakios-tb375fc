/*
 * TB375FC DRAM/Vcore DVFSRC observation and SW_REQ DRAM floor (MT6897, IP v3 "mt6983 series").
 * References (fixed in work/references):
 *   mtk-kernel-modules-6.1 drivers/soc/mediatek/mtk-dvfsrc.c: mt6897_data uses mt6983_regs
 *     (SW_REQ 0x18, SW_REQ2 0x604, LEVEL/TARGET 0x5F0, SW_BW 0x1E8, SW_PEAK_BW 0x1F4, VCORE_REQUEST 0x80),
 *     mt6983_get_current_level(): (LEVEL & 0x3f) + 1 counted from the top of dvfsrc_opp_mt6897_lp5x (42 entries),
 *     mt6983_set_dram_level(): rmw SW_REQ[15:12]; dram opp 0 = slowest .. 9 = fastest.
 *   misc/mediatek/dvfsrc/dvfsrc-debug-v3.c mt6897_dvfsrc_config: SW_REQ1..4 at 0x10..0x1C, DDR_REQUEST 0x2C8.
 *   tb375fc-linux drivers/memory/mediatek/dvfsrc-pin.c: with nobody voting DRAM stays where LK left it.
 * LK leaves DVFSRC stopped (BASIC_CONTROL 0x8, no requests) and DRAM at its boot rate. Boot default tbdvfsrc=1:
 * SiP DVFSRC_INIT + DVFSRC_START (as mtk-dvfsrc.c probe / mtk-dvfsrc-start.c), then SW_REQ DRAM floor tbdvfsrc_dram
 * (default 9, the fastest). Measured 2026-11-18 (work/evidence/dvfsrc-20261118/r2): 24 gestures 93.3 -> 115.5 fps,
 * Mali fence 6.15 -> 3.90 ms. Lowering the floor while DVFSRC runs froze the SoC at once (r2, floor 9 -> LK 0),
 * so once started the floor only goes up, and nothing is written back before the return (LOS re-inits DVFSRC).
 * tbdvfsrc=0 leaves DVFSRC as LK left it; then kern.tbdvfsrc_dram/-1 and kern.tbdvfsrc_sip work as plain pokes.
 */
#include <sys/sysctl.h>

#define TBD_BASE   0x1c00f000ULL
#define TBD_SWREQ  0x18u

static vm_offset_t ds_base;
static vm_offset_t ds_dsi[2], ds_ovl[2];
static uint32_t ds_orig_swreq, ds_have_orig, ds_written, ds_started, ds_allow_down;
static int ds_dram = -1, ds_sip_cmd = -1;
static long ds_sip_ret = 0;
static char ds_status[512] = "not read";

static uint32_t ds_rd(unsigned o) { return *(volatile uint32_t *)(ds_base + o); }
static void ds_wr(unsigned o, uint32_t v)
{
    *(volatile uint32_t *)(ds_base + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* dram opp of each DVFSRC level, mt6897 lp5x table, index = level counted from the slowest */
static const uint8_t ds_lvl_dram[42] = {
    0,0,0,0,0,0, 1,1,1,1,1,1, 2,2,2,2,2,2, 3,3,3,3,3,3, 4,4,4,4,4, 5,5,5,5, 6,6,6, 7,7, 7,8, 7,9 };
static const uint8_t ds_lvl_vcore[42] = {
    0,1,2,3,4,5, 0,1,2,3,4,5, 0,1,2,3,4,5, 0,1,2,3,4,5, 1,2,3,4,5, 2,3,4,5, 3,4,5, 4,5, 4,5, 4,5 };

/* DRAM data rate, vendor drivers/memory/mediatek/dramc.c fmeter_v2 with the LK FDT dramc@10230000 fields:
 * ddrphy AO ch0 0x10238000, NAO ch0 0x10236000; shu-lv AO 0xe98[15:14], pll-id AO 0xe98 (mask 0x200000 >> 25 = 0),
 * per-shuffle stride shu-of 0x700: sdmpcw NAO 0x908/0x928[18:3], posdiv NAO 0x90c/0x92c[13:11], ckdiv4 AO 0x153c[2],
 * fbksel NAO 0x910[6], dqsopen NAO 0xd94[26], ckdiv4-ca AO 0x148c[2]; crystal 26 MHz. */
static vm_offset_t ds_phy_ao, ds_phy_nao;
static uint32_t ds_shu;
static uint32_t
ds_dram_mbps(void)
{
    if (!ds_phy_ao) ds_phy_ao = ml_io_map(0x10238000ULL, 0x2000);
    if (!ds_phy_nao) ds_phy_nao = ml_io_map(0x10236000ULL, 0x2000);
    if (!ds_phy_ao || !ds_phy_nao) return 0;
#define AO(o)  (*(volatile uint32_t *)(ds_phy_ao + (o)))
#define NAO(o) (*(volatile uint32_t *)(ds_phy_nao + (o)))
    uint32_t shu = (AO(0xe98) & 0xc000) >> 14, pll = (AO(0xe98) & 0x200000) >> 25, so = 0x700 * shu;
    uint32_t sdm = (NAO((pll ? 0x928 : 0x908) + so) & 0x7fff8) >> 3;
    uint32_t pos = (NAO((pll ? 0x92c : 0x90c) + so) & 0x3800) >> 11;
    uint32_t ck4 = (AO(0x153c + so) & 0x4) >> 2, fbk = (NAO(0x910 + so) & 0x40) >> 6;
    uint32_t dqs = (NAO(0xd94 + so) & 0x4000000) >> 26, ck4ca = (AO(0x148c + so) & 0x4) >> 2;
#undef AO
#undef NAO
    uint32_t vco = ((26u * (sdm >> 7)) >> pos >> 1 >> ck4) << fbk;
    if (dqs) vco >>= ck4ca ? 2 : 1;
    ds_shu = shu;
    return vco;
}

static void
ds_disp_diag(const char *tag)
{
    if (!ds_dsi[0]) ds_dsi[0] = ml_io_map(0x1400d000ULL, 0x1000);
    if (!ds_dsi[1]) ds_dsi[1] = ml_io_map(0x1420d000ULL, 0x1000);
    if (!ds_ovl[0]) ds_ovl[0] = ml_io_map(0x14402000ULL, 0x1000);
    if (!ds_ovl[1]) ds_ovl[1] = ml_io_map(0x14602000ULL, 0x1000);
    if (!ds_dsi[0] || !ds_dsi[1] || !ds_ovl[0] || !ds_ovl[1]) return;
    printf("tb375fc-dvfsrc: disp[%s] dsi_sta=%08x/%08x ovl_flow=%08x/%08x mbps=%u\n", tag,
        *(volatile uint32_t *)(ds_dsi[0] + 0x0c), *(volatile uint32_t *)(ds_dsi[1] + 0x0c),
        *(volatile uint32_t *)(ds_ovl[0] + 0x240), *(volatile uint32_t *)(ds_ovl[1] + 0x240),
        ds_dram_mbps());
}

static int
ds_map(void)
{
    if (!ds_base) ds_base = ml_io_map(TBD_BASE, 0x1000);
    if (ds_base && !ds_have_orig) { ds_orig_swreq = ds_rd(TBD_SWREQ); ds_have_orig = 1; }
    return ds_base ? 0 : ENXIO;
}

/* Load-driven floor (2026-11-19, work/evidence/dvfsrc-20261118 down1/load1): DVFSRC steps 9 -> 4 cleanly idle and
 * toggles 9 <-> 4 every 2 s under 24 gestures without trouble; floor 3 (2133 Mbps) stops the display and then the SoC.
 * The Mali load governor calls this every 16 ms window: floor ds_hi at the first window >= 30 % busy or at >= 600 MHz,
 * ds_lo after ds_hold_ms without one (the idle home screen keeps a ~4 % trickle that must not count). tbdvfsrc_auto=0 keeps the fixed floor; writing kern.tbdvfsrc_dram turns the policy off. */
static uint32_t ds_auto = 0, ds_hi = 9, ds_lo = 4, ds_hold_ms = 1000, ds_ups, ds_downs;
static int ds_auto_cur = -1;
static uint64_t ds_last_work;
static int ds_in_sleep;
static uint32_t ds_saved_swreq1 = 0x3000u;
static void
ds_set_floor(uint32_t f)
{
    ds_wr(TBD_SWREQ, (ds_rd(TBD_SWREQ) & ~(0xfu << 12)) | (f << 12));
    ds_written = 1; ds_dram = (int)f;
}
static void
tb375fc_dvfsrc_set_sleep(int sleep)
{
    /* Panel-gated DRAM sleep is handled by tb375fc_dvfsrc_panel_sleep() only while DSI is stopped. */
    (void)sleep;
}
/* Called strictly from tb375fc_scanout.h while DSI video stream is stopped (after DISPOFF/SLPIN,
 * and before SLPOUT/DISPON video restart) so DRAM OPP switches never race active scanout. */
void
tb375fc_dvfsrc_panel_sleep(int sleep)
{
    if (!ds_started || !ds_base || tb_stopping) return;
    if (sleep) {
        if (ds_in_sleep) return;
        ds_in_sleep = 1;
        ds_set_floor(ds_lo);
        ds_auto_cur = (int)ds_lo;
        ds_downs++;
        delay(1000);
        printf("tb375fc-dvfsrc: panel-sleep DRAM floor -> %u (%u Mbps)\n", ds_lo, ds_dram_mbps());
    } else {
        if (!ds_in_sleep) return;
        ds_in_sleep = 0;
        ds_set_floor(ds_hi);
        ds_auto_cur = (int)ds_hi;
        ds_ups++;
        delay(2000);
        printf("tb375fc-dvfsrc: panel-wake DRAM floor -> %u (%u Mbps)\n", ds_hi, ds_dram_mbps());
    }
}
static void
ds_load_hook(int work, uint64_t now)
{
    if (!ds_auto || !ds_started || !ds_base || tb_stopping) return;
    if (work) ds_last_work = now;
    int want = (work || now - ds_last_work < ds_hold_ms) ? (int)ds_hi : (int)ds_lo;
    if (want == ds_auto_cur) return;
    ds_set_floor((uint32_t)want);
    if (want > ds_auto_cur) ds_ups++; else ds_downs++;
    ds_auto_cur = want;
    if (ds_downs == 1 && want == (int)ds_lo) {
        delay(2000);
        ds_disp_diag("after-first-drop");
    }
}

static void
ds_fill(void)
{
    if (ds_map()) { snprintf(ds_status, sizeof(ds_status), "unmapped"); return; }
    uint32_t lvl = ds_rd(0x5f0);
    int cur = 42 - (int)((lvl & 0x3f) + 1);
    int tgt = (lvl & (1u << 16)) ? (int)((lvl >> 8) & 0x3f) + 1 : 0;
    snprintf(ds_status, sizeof(ds_status),
        "level=0x%08x cur=%d dram_opp=%d vcore_opp=%d tgt=%d ctrl=0x%08x swreq1-4=%08x %08x %08x %08x "
        "swreq2=0x%08x vcore_req=0x%08x ddr_req=0x%08x bw=%u peak=%u orig=0x%08x written=%u sip=%d/%ld dram_mbps=%u shu=%u auto=%u %u/%u hold=%u ups=%u downs=%u",
        lvl, cur, (cur >= 0 && cur < 42) ? ds_lvl_dram[cur] : -1, (cur >= 0 && cur < 42) ? ds_lvl_vcore[cur] : -1, tgt,
        ds_rd(0x0), ds_rd(0x10), ds_rd(0x14), ds_rd(0x18), ds_rd(0x1c),
        ds_rd(0x604), ds_rd(0x80), ds_rd(0x2c8), ds_rd(0x1e8), ds_rd(0x1f4), ds_orig_swreq, ds_written, ds_sip_cmd, ds_sip_ret, ds_dram_mbps(), ds_shu, ds_auto, ds_lo, ds_hi, ds_hold_ms, ds_ups, ds_downs);
}

static int
ds_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    ds_fill();
    return SYSCTL_OUT(req, ds_status, strlen(ds_status) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfsrc, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, ds_status_sysctl, "A", "DVFSRC level and requests");

/* -1 = put LK's SW_REQ back; 0..9 = SW_REQ DRAM floor (opp 9 is the fastest) */
static int
ds_dram_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = ds_dram;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < -1 || value > 9) return EINVAL;
    if (tb_stopping || ds_map()) return ENXIO;
    uint32_t vcore_fl = (ds_rd(TBD_SWREQ) >> 4) & 0x7u;
    if (ds_started && value >= 0 && value < 4 && ds_allow_down < 2 && vcore_fl == 0) return EPERM; /* floor 3 without Vcore floor drops Vcore to 575 mV */
    ds_auto = 0; /* a hand-set floor stays */
    if (ds_started && !ds_allow_down && vcore_fl == 0 && (value < 0 || value < (int)((ds_rd(TBD_SWREQ) >> 12) & 0xf))) return EPERM; /* lowering froze the SoC */
    if (value < 0) ds_wr(TBD_SWREQ, ds_orig_swreq);
    else ds_wr(TBD_SWREQ, (ds_rd(TBD_SWREQ) & ~(0xfu << 12)) | ((uint32_t)value << 12));
    ds_written = 1;
    ds_dram = value;
    ds_fill();
    printf("tb375fc-dvfsrc: dram floor %d -> %s\n", value, ds_status);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfsrc_dram, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, ds_dram_sysctl, "I", "SW_REQ DRAM floor 0..9, -1 restores LK value");

/* 0..5 = SW_REQ[6:4] Vcore floor (0=575, 1=600, 2=650, 3=725, 4=750, 5=800 mV) */
static int
ds_vcore_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (ds_map()) return ENXIO;
    int value = (int)((ds_rd(TBD_SWREQ) >> 4) & 0x7u);
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 5) return EINVAL;
    if (tb_stopping) return ENXIO;
    ds_wr(TBD_SWREQ, (ds_rd(TBD_SWREQ) & ~(0x7u << 4)) | ((uint32_t)value << 4));
    ds_written = 1;
    ds_fill();
    printf("tb375fc-dvfsrc: vcore floor %d -> %s\n", value, ds_status);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfsrc_vcore, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, ds_vcore_sysctl, "I", "SW_REQ Vcore floor 0..5");

/* Inspect or override SW_REQ1 (0x10, boot leaves 0x3000 holding DRAM >= opp 3) */
static int
ds_swreq1_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (ds_map()) return ENXIO;
    int value = (int)ds_rd(0x10);
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (tb_stopping) return ENXIO;
    ds_wr(0x10, (uint32_t)value);
    ds_fill();
    printf("tb375fc-dvfsrc: swreq1 0x%x -> %s\n", (uint32_t)value, ds_status);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfsrc_swreq1, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, ds_swreq1_sysctl, "I", "SW_REQ1 (0x10) value");

/* MTK_SIP_VCOREFS_CONTROL (SMC64 SiP 0x506): 0 = DVFSRC_INIT, 1 = DVFSRC_START (mtk-dvfsrc.c / mtk-dvfsrc-start.c) */
static uint64_t ds_smc(uint64_t cmd)
{
    register uint64_t x0 __asm__("x0") = 0xc2000506, x1 __asm__("x1") = cmd;
    register uint64_t x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return x0;
}
static int
ds_sip_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = ds_sip_cmd;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 1) return EINVAL;
    if (tb_stopping || ds_map()) return ENXIO;
    ds_sip_cmd = value;
    ds_sip_ret = (long)ds_smc((uint64_t)value);
    if (value == 1 && ds_sip_ret == 0) ds_started = 1;
    ds_fill();
    printf("tb375fc-dvfsrc: SiP VCOREFS cmd %d ret %ld -> %s\n", value, ds_sip_ret, ds_status);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbdvfsrc_sip, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, ds_sip_sysctl, "I", "SiP VCOREFS command: 0 init, 1 start");

static void
tb375fc_dvfsrc_restore(void)
{
    if (!ds_base || !ds_written || ds_started) return;
    ds_wr(TBD_SWREQ, ds_orig_swreq);
    printf("tb375fc-dvfsrc: SW_REQ back to 0x%08x (read 0x%08x)\n", ds_orig_swreq, ds_rd(TBD_SWREQ));
}

static void
tb375fc_dvfsrc_boot_log(void)
{
    /* Default tbdvfsrc=1, floor=9 (8528 Mbps), tbdvfsrc_auto=0 (2026-12-07):
     * Never shuffle DRAM while DSI is actively scanning out (avoids DSI_INTSTA 0x5000 underrun);
     * instead lock OPP 9 at early boot (static console, zero GPU load) and drop to OPP 4 (3094 Mbps)
     * strictly while panel is in DISPOFF/SLPIN via tb375fc_dvfsrc_panel_sleep(). */
    uint32_t on = 1, floor = 9;
    ds_allow_down = 1;
    PE_parse_boot_argn("tbdvfsrc", &on, sizeof(on));
    PE_parse_boot_argn("tbdvfsrc_dram", &floor, sizeof(floor));
    PE_parse_boot_argn("tbdvfsrc_down", &ds_allow_down, sizeof(ds_allow_down));
    PE_parse_boot_argn("tbdvfsrc_auto", &ds_auto, sizeof(ds_auto));
    PE_parse_boot_argn("tbdvfsrc_lo", &ds_lo, sizeof(ds_lo));
    PE_parse_boot_argn("tbdvfsrc_hold", &ds_hold_ms, sizeof(ds_hold_ms));
    if (ds_lo < 4) ds_lo = 4;
    if (ds_lo > 9) ds_lo = 9; /* 1: let the sysctl lower the floor (probe rounds) */
    ds_fill();
    printf("tb375fc-dvfsrc: boot %s\n", ds_status);
    ds_disp_diag("pre-init");
    if (!on || ds_map()) return;
    if (floor > 9) floor = 9;
    long r0 = (long)ds_smc(0);
    ds_disp_diag("post-init");
    if (r0) { ds_sip_cmd = 0; ds_sip_ret = r0; printf("tb375fc-dvfsrc: SiP init %ld; DVFSRC left stopped\n", r0); return; }
    /* Set SW_REQ DRAM floor BEFORE DVFSRC_START releases the high-OPP lock (mtk-dvfsrc-start.c);
     * calling DVFSRC_START with SW_REQ=0 caused immediate DSI BUFFER_UNDERRUN (0x5000). */
    ds_wr(TBD_SWREQ, (ds_rd(TBD_SWREQ) & ~(0xfu << 12)) | (floor << 12));
    ds_written = 1; ds_dram = (int)floor;
    long r1 = (long)ds_smc(1);
    ds_sip_cmd = 1; ds_sip_ret = r1;
    if (r1) { printf("tb375fc-dvfsrc: SiP start %ld; DVFSRC left stopped\n", r1); return; }
    ds_started = 1;
    delay(5000);
    ds_disp_diag("post-start");
    ds_hi = floor; ds_auto_cur = (int)floor; ds_last_work = b_uptime_ms();
    if (ds_lo > ds_hi) ds_lo = ds_hi;
    m_dram_hook = ds_load_hook;
    ds_fill();
    printf("tb375fc-dvfsrc: started, DRAM floor %u: %s\n", floor, ds_status);
}
