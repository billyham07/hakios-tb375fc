/*
 * TB375FC Wi-Fi stage 1 (user-approved register writes + SMC; boot-arg tbwifi=1, default 0).
 * Included by hakios.tb375fc_wdt.c after tb375fc_keys.h (uses its SPMI channel helpers).
 * Sequence follows MediaTek conninfra connv2 consys_hw_pwr_on() for mt6897 (ATF variant, A-die MT6637):
 *   0 snapshot of everything we may touch (SPM, infra bus protect, GPIO/IOCFG, MT6363 LDOs, MT6685 DCXO)
 *   1 clock type from MT6685 (sid 9) DCXO_DIGCLK_ELR 0x7f4 bit0 (1 = 52M co-TMS, else 26M co-TMS)
 *   2 SMC SMCCC_VERSION (harmless check that SMC reaches firmware), then CONNSYS INIT_ATF_DATA(0, clock)
 *   3 MT6363 (sid 4): VRFIO18 1.7 V (vosel 0x1f2c=0xb), SW_OP_EN bit7, EN bit0 / LP=0; VCN13 SW_OP_EN, EN
 *     (VCN13 voltage left as LK set it: vosel 4 = 1.3 V + vocal 5 -> 1.35 V; Linux cannot set it either)
 *   4 interface pinmux on; conn_infra_on MTCMOS on (skipped if LK left it on and unprotected)
 *   5 SMC POLLING_CHIPID, EMI_SET_REMAPPING_REG, D_DIE_CFG, SPI_MASTER_CFG, A_DIE_CFG (a1 = A-die version)
 *   6 CONN_CFG_IP_VERSION / HW version reads
 *   7 always: full power-down (bus protect + MTCMOS off, pinmux off, IOCFG restored, LDOs back to LK values)
 *     done right after step 6, and in any case before tbwifi_off (default 280 s, capped 300).
 * Every step logs; every poll has a timeout; a failed step jumps to the power-down.
 */
#define TBW_SPM      0x1c001000ULL
#define TBW_IFR      0x1002c000ULL
#define TBW_GPIO     0x10005000ULL
#define TBW_IOCFG    0x11b20000ULL
#define TBW_CONN_CFG 0x18011000ULL
#define TBW_SIP_CONN 0xC2000534u
#define P_WDATA      0x884

#include <kern/locks.h>
#include <sys/sysctl.h>
static int
w_user_note(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char line[256] = { 0 };
    int error = sysctl_handle_string(oidp, line, sizeof(line), req);
    if (!error && req->newptr) printf("tb375fc-wifi: user: %s\n", line);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, tbwifi_note, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY,
    NULL, 0, w_user_note, "A", "TB375FC network diagnostic status to live USB log");
#include <sys/hakios.sta.h>
#include <sys/hakios.net.h>
#include <stdarg.h>
static LCK_GRP_DECLARE(w_lock_group, "tb375fc-wifi");
static LCK_MTX_DECLARE(w_lock, &w_lock_group);
static unsigned w_until = 290;
static volatile int w_ready, w_last_error;
static struct hakios_sta_bss w_pub[48];
static unsigned w_pub_n;
static uint64_t w_pub_ms;
static bool w_beacon_lost;
static volatile int w_sta_phase = HAKIOS_STA_OFF;
static void w_publish(void);
static void w_session(void);
static void wj_receive(const uint8_t *, uint32_t, uint32_t, uint32_t);
static uint32_t w_level, w_at = 100, w_clk_force = 0xff, w_join_channel;
static bool w_scan_busy;
static vm_offset_t w_spm, w_ifr, w_gpio, w_io, w_cc;

static uint32_t w_r(vm_offset_t b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static void w_w(vm_offset_t b, uint32_t o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void w_m(vm_offset_t b, uint32_t o, uint32_t v, uint32_t m) { w_w(b, o, (w_r(b, o) & ~m) | (v & m)); }
static int w_poll(vm_offset_t b, uint32_t o, uint32_t bit, uint32_t want, uint32_t ms)
{
    uint64_t t0 = b_uptime_ms();
    while (((w_r(b, o) >> bit) & 1) != want) { if (b_uptime_ms() - t0 > ms) return -1; delay(50); }
    return 0;
}

struct w_smc { uint64_t a0, a1, a2, a3; };
static struct w_smc
w_smc(uint64_t fn, uint64_t x1, uint64_t x2, uint64_t x3)
{
    register uint64_t r0 __asm__("x0") = fn, r1 __asm__("x1") = x1, r2 __asm__("x2") = x2, r3 __asm__("x3") = x3;
    register uint64_t r4 __asm__("x4") = 0, r5 __asm__("x5") = 0, r6 __asm__("x6") = 0, r7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    struct w_smc s = { r0, r1, r2, r3 };
    return s;
}

/* SPMI on the keys driver's SWINF2 channel, with an explicit slave id; keys polling is held off meanwhile. */
static int
w_spmi_rd(uint32_t sid, uint16_t addr, uint8_t *v)
{
    uint64_t t0 = b_uptime_ms(); uint32_t sta;
    while (SWINF(sta = k_rd(P_STA)) != 0) { if (SWINF(sta) == 6) k_wr(P_VLDCLR, 1); if (b_uptime_ms() - t0 > 3) return -1; delay(5); }
    k_wr(P_ACC, (3u << 30) | (sid << 24) | addr);
    t0 = b_uptime_ms();
    while (SWINF(sta = k_rd(P_STA)) != 6) { if (b_uptime_ms() - t0 > 3) return -1; delay(5); }
    *v = (uint8_t)k_rd(P_RDATA); k_wr(P_VLDCLR, 1);
    return 0;
}
static int
w_spmi_wr(uint32_t sid, uint16_t addr, uint8_t v)
{
    uint64_t t0 = b_uptime_ms(); uint32_t sta; uint8_t rb = 0;
    while (SWINF(sta = k_rd(P_STA)) != 0) { if (SWINF(sta) == 6) k_wr(P_VLDCLR, 1); if (b_uptime_ms() - t0 > 3) return -1; delay(5); }
    k_wr(P_WDATA, v);
    k_wr(P_ACC, (3u << 30) | (1u << 29) | (sid << 24) | addr);
    t0 = b_uptime_ms();
    while (SWINF(sta = k_rd(P_STA)) != 0) { if (b_uptime_ms() - t0 > 3) return -2; delay(5); }
    if (w_spmi_rd(sid, addr, &rb) || rb != v) { printf("tb375fc-wifi: spmi wr sid%u 0x%x=0x%02x readback 0x%02x\n", sid, addr, v, rb); return -3; }
    return 0;
}
/* a SET/CLR register write (no readback: those read as 0) */
static int
w_spmi_wr_raw(uint32_t sid, uint16_t addr, uint8_t v)
{
    uint64_t t0 = b_uptime_ms(); uint32_t sta;
    while (SWINF(sta = k_rd(P_STA)) != 0) { if (SWINF(sta) == 6) k_wr(P_VLDCLR, 1); if (b_uptime_ms() - t0 > 3) return -1; delay(5); }
    k_wr(P_WDATA, v);
    k_wr(P_ACC, (3u << 30) | (1u << 29) | (sid << 24) | addr);
    t0 = b_uptime_ms();
    while (SWINF(sta = k_rd(P_STA)) != 0) { if (b_uptime_ms() - t0 > 3) return -2; delay(5); }
    return 0;
}
static int w_pmic_bits(uint16_t addr, uint8_t mask, uint8_t val)
{
    uint8_t v; if (w_spmi_rd(4, addr, &v)) return -1;
    return w_spmi_wr(4, addr, (uint8_t)((v & ~mask) | (val & mask)));
}

static const uint16_t w_ldo_regs[] = { 0x1d07, 0x1d16, 0x1b3f, 0x1bcd, 0x1bd4, 0x1f2c };
static uint8_t w_ldo_lk[6];
static uint32_t w_lk_gpio24, w_lk_gpio25, w_lk_io30, w_lk_iod0, w_lk_pwr;
static int w_pmic_on, w_pinmux_on, w_mtcmos_ours;

/* MT6368 (SPMI sid 5) RF rails, mt6897_pmic.c consys_plt_pmic_wifi_power_ctrl: VCN33_1/2 3.3 V (VOSEL 13 of ldo_volt_table4).
 * No rt6160 buckboost on this board (no DT node, LOS rt6160 driver unbound), so that step is skipped like LOS's optional get. */
static const uint16_t w_rf_regs[] = { 0x1cc0, 0x1cce, 0x1cc7, 0x1cd5, 0x1db1, 0x1db5 };
static uint8_t w_rf_lk[6];
static int w_rf_on, w_rf_snap, w_rf_en = 1;
static int w_rf_bits(uint16_t addr, uint8_t mask, uint8_t val)
{
    uint8_t v; if (w_spmi_rd(5, addr, &v)) return -1;
    return w_spmi_wr(5, addr, (uint8_t)((v & ~mask) | (val & mask)));
}
static int
w_rf_power_on(void)
{
    int r;
    w_rf_on = 1;
    if ((r = w_rf_bits(0x1db1, 0x0f, 0x0d))) return -1;   /* VCN33_1 3.3 V */
    if ((r = w_rf_bits(0x1db5, 0x0f, 0x0d))) return -2;   /* VCN33_2 3.3 V */
    if ((r = w_rf_bits(0x1cc7, 0x80, 0x80))) return -3;   /* SW_OP_EN */
    if ((r = w_rf_bits(0x1cd5, 0x80, 0x80))) return -4;
    if ((r = w_rf_bits(0x1cc0, 0x03, 0x01))) return -5;   /* EN=1, LP=0 (normal mode) */
    if ((r = w_rf_bits(0x1cce, 0x03, 0x01))) return -6;
    IOSleep(2);
    return 0;
}
static void
w_rf_power_off(void)
{
    if (!w_rf_on || !w_rf_snap) return;
    int bad = 0;
    for (unsigned k = 0; k < 6; k++) {   /* enables first, then OP_EN, then voltage */
        uint8_t v = 0;
        if (w_spmi_rd(5, w_rf_regs[k], &v) == 0 && v != w_rf_lk[k]) {
            int r = w_spmi_wr(5, w_rf_regs[k], w_rf_lk[k]);
            printf("tb375fc-wifi: restore mt6368 0x%x 0x%02x -> 0x%02x r=%d\n", w_rf_regs[k], v, w_rf_lk[k], r);
        }
        if (k == 1) IOSleep(1);   /* LOS waits 1 ms after VCN33_x off */
    }
    for (unsigned k = 0; k < 6; k++) { uint8_t v = 0xee; if (w_spmi_rd(5, w_rf_regs[k], &v) || v != w_rf_lk[k]) bad++; }
    printf("tb375fc-wifi: mt6368 RF rails restored to LK: readback %s\n", bad ? "MISMATCH" : "ok");
    w_rf_on = 0;
}

static void
w_ldo_dump(const char *tag)
{
    char line[256]; unsigned o = 0;
    for (unsigned i = 0; i < 6; i++) { uint8_t v = 0xee; w_spmi_rd(4, w_ldo_regs[i], &v); o += snprintf(line + o, sizeof(line) - o, " %x=%02x", w_ldo_regs[i], v); }
    printf("tb375fc-wifi: %s mt6363:%s\n", tag, line);
    /* MT6368 (SPMI sid 5), read only: the RF rails LOS has on with Wi-Fi up (VCN33_1/2 3.3 V; VANT18 off) */
    static const uint16_t r68[] = { 0x08, 0x09, 0x1cc0, 0x1cc7, 0x1cc5, 0x1cc6, 0x1cce, 0x1cd5, 0x1cd4, 0x1db0, 0x1db1, 0x1db4, 0x1db5, 0x1c23, 0x1e09 };
    o = 0;
    for (unsigned i = 0; i < sizeof(r68) / sizeof(r68[0]); i++) { uint8_t v = 0xee; int e = w_spmi_rd(5, r68[i], &v); o += snprintf(line + o, sizeof(line) - o, " %x=%02x%s", r68[i], v, e ? "!" : ""); }
    printf("tb375fc-wifi: %s mt6368:%s\n", tag, line);
}

static void
w_state(const char *tag)
{
    printf("tb375fc-wifi: %s spm cfg=0x%x conn_pwr_con=0x%08x ifr en0=0x%x rdy0=0x%x en14=0x%x rdy14=0x%x gpio24=0x%x gpio25=0x%x io30=0x%x iod0=0x%x\n",
        tag, w_r(w_spm, 0), w_r(w_spm, 0xe04), w_r(w_ifr, 0x0), w_r(w_ifr, 0xc), w_r(w_ifr, 0x1c0), w_r(w_ifr, 0x1cc),
        w_r(w_gpio, 0x480), w_r(w_gpio, 0x490), w_r(w_io, 0x30), w_r(w_io, 0xd0));
}

/* mt6897_pos_gen.c consys_conninfra_on_power_ctrl_mt6897_gen(1) */
static int
w_mtcmos_on(void)
{
    w_m(w_spm, 0x0, 0xB160001, 0xFFFF0001);
    w_m(w_spm, 0xe04, 1u << 2, 1u << 2); if (w_poll(w_spm, 0xe04, 30, 1, 5)) return -1;
    w_m(w_spm, 0xe04, 1u << 3, 1u << 3); if (w_poll(w_spm, 0xe04, 31, 1, 5)) return -2;
    w_m(w_spm, 0xe04, 0, 1u << 4); delay(1);
    w_m(w_spm, 0xe04, 0, 1u << 1);
    w_m(w_spm, 0xe04, 1u << 0, 1u << 0); delay(500);
    w_w(w_ifr, 0x1c8, 1u << 0); if (w_poll(w_ifr, 0x1cc, 0, 0, 5)) return -3;
    w_w(w_ifr, 0x8, 1u << 25); if (w_poll(w_ifr, 0xc, 25, 0, 5)) return -4;
    w_w(w_ifr, 0x8, 1u << 26);
    w_w(w_ifr, 0x1c8, 1u << 1);
    delay(5000);
    return 0;
}
/* ... (0): bus protect on, then isolate / reset / clock off / power off */
static int
w_mtcmos_off(void)
{
    int e = 0;
    w_w(w_ifr, 0x4, 1u << 25);   if (w_poll(w_ifr, 0xc, 25, 1, 5)) e |= 1;
    w_w(w_ifr, 0x1c4, 1u << 0);  if (w_poll(w_ifr, 0x1cc, 0, 1, 5)) e |= 2;
    w_w(w_ifr, 0x1c4, 1u << 1);  if (w_poll(w_ifr, 0x1cc, 1, 1, 5)) e |= 4;
    w_w(w_ifr, 0x4, 1u << 26);   if (w_poll(w_ifr, 0xc, 26, 1, 5)) e |= 8;
    w_m(w_spm, 0xe04, 1u << 1, 1u << 1);
    w_m(w_spm, 0xe04, 0, 1u << 0);
    w_m(w_spm, 0xe04, 1u << 4, 1u << 4); delay(1);
    w_m(w_spm, 0xe04, 0, 1u << 2);
    w_m(w_spm, 0xe04, 0, 1u << 3);
    return e;
}


/* tbwifi=2: WFSYS MCU power-on after the conninfra bring-up (soc7_0.c wf_pwr_on_consys_mcu, gen4m), ROM-ready check
 * (0x18060b10 == 0x1D1E: the WM CPU sits in cos_idle_loop), then wf_pwr_off_consys_mcu before the conninfra power-down. */
static struct { uint64_t pg; vm_offset_t va; } w_pages[24];
static vm_offset_t
w_pa(uint64_t pa)
{
    uint64_t pg = pa & ~0xfffULL;
    for (unsigned i = 0; i < 24; i++) {
        if (w_pages[i].pg == pg && w_pages[i].va) return w_pages[i].va + (pa & 0xfff);
        if (!w_pages[i].va) { w_pages[i].va = p_map(pg, 0x1000); if (!w_pages[i].va) return 0; w_pages[i].pg = pg; return w_pages[i].va + (pa & 0xfff); }
    }
    return 0;
}
static uint32_t W_RD(uint64_t pa) { vm_offset_t v = w_pa(pa); return v ? *(volatile uint32_t *)v : 0xdeadbeef; }
static void W_WR(uint64_t pa, uint32_t x) { vm_offset_t v = w_pa(pa); if (v) { *(volatile uint32_t *)v = x; __asm__ volatile("dsb sy" ::: "memory"); } }
static int W_POLL(uint64_t pa, uint32_t mask, uint32_t want, unsigned tries, unsigned us)
{ for (unsigned i = 0; i <= tries; i++) { if ((W_RD(pa) & mask) == want) return 0; delay(us); } return -1; }
static int w_mcu_on;

static int
w_wake_conninfra_off(void)
{
    W_WR(0x180601a4, W_RD(0x180601a4) | 1); delay(200);
    if (W_POLL(0x18011000, 0xffffffff, 0x02050400, 10, 1000)) return -1;
    if (W_POLL(0x18001210, 0x10000, 0x10000, 10, 500)) return -2;
    return 0;
}

static int
w_wf_mcu_on(void)
{
    uint32_t v;
    int r = w_wake_conninfra_off();
    if (r) { printf("tb375fc-wifi: mcu: conninfra_off wake failed r=%d ip=0x%x pwrctrl1=0x%x\n", r, W_RD(0x18011000), W_RD(0x18001210)); return r; }
    W_WR(0x18012064, 0x01010101); W_WR(0x18012074, 0x00000101);            /* PTA clocks */
    W_WR(0x18000120, W_RD(0x18000120) & ~1u);                              /* WM CPU reset asserted */
    W_WR(0x18001440, W_RD(0x18001440) & ~1u);                              /* conn<->wf sleep protect off */
    w_mcu_on = 1;
    v = W_RD(0x18000010); v &= ~0xffff0080u; v |= 0x57460000u | 0x80u; W_WR(0x18000010, v);   /* wfsys_top_on */
    if (W_POLL(0x18060a10, 1u << 30, 1u << 30, 10, 500)) { printf("tb375fc-wifi: mcu: wfsys hreset not released 0x%x\n", W_RD(0x18060a10)); return -3; }
    if (W_POLL(0x18001444, 0xa0000000u, 0, 100, 500)) { printf("tb375fc-wifi: mcu: conn2wf protect still on 0x%x\n", W_RD(0x18001444)); return -4; }
    if (W_POLL(0x184c300c, 0x00800000u, 0, 100, 500) || W_POLL(0x184c300c, 0x00200000u, 0, 100, 500)) {
        printf("tb375fc-wifi: mcu: wfdma2conn protect still on 0x%x\n", W_RD(0x184c300c)); return -5; }
    {
        uint32_t ipv = 0; for (int i = 0; i < 11; i++) { ipv = W_RD(0x184b0010); if (ipv && ipv != 0xdeadbeef) break; delay(500); }
        printf("tb375fc-wifi: mcu: WF_TOP_CFG_IP_VERSION=0x%08x\n", ipv);
    }
    v = W_RD(0x184f0440); v = (v & ~0xffu) | 3; W_WR(0x184f0440, v);        /* wfsys bus timeout */
    W_WR(0x184f0440, W_RD(0x184f0440) | 0x90000000u);
    W_WR(0x18400120, 0x810f0000);                                          /* AP2WF remap 1 -> debug_ctrl_ao */
    W_WR(0x18500000, W_RD(0x18500000) | 0x8);
    W_WR(0x18500000, W_RD(0x18500000) | 0x200);
    W_WR(0x18500000, W_RD(0x18500000) & ~0x200u);
    v = W_RD(0x18500000); v = (v & 0xffffu) | 0x04f50000u; W_WR(0x18500000, v);
    W_WR(0x1850000c, W_RD(0x1850000c) | 0x100);
    W_WR(0x18500000, W_RD(0x18500000) | 0x1c);
    W_WR(0x18060b00, W_RD(0x18060b00) | 1);                                /* mailbox monitor flag */
    v = W_RD(0x18060b04); v = (v & ~0x1fu) | 0xc; W_WR(0x18060b04, v);
    W_WR(0x18000120, W_RD(0x18000120) | 1u);                               /* WM CPU reset released: ROM runs */
    uint64_t t0 = b_uptime_ms(); uint32_t mb = 0;
    for (int i = 0; i <= 1000; i++) { mb = W_RD(0x18060b10); if (mb == 0x1d1e) break; delay(1000); }
    printf("tb375fc-wifi: mcu: ROM %s after %llu ms: monflg_out=0x%x romcode_index=0x%x pwr_states=0x%x\n",
        mb == 0x1d1e ? "READY (cos_idle_loop)" : "not ready", b_uptime_ms() - t0, mb, W_RD(0x184c1604), W_RD(0x18060a10));
    W_WR(0x180601a4, W_RD(0x180601a4) & ~1u);
    return mb == 0x1d1e ? 0 : -6;
}

static void
w_wf_mcu_off(void)
{
    uint32_t v; int e = 0;
    if (!w_mcu_on) return;
    int awake = w_wake_conninfra_off() == 0;
    if (!awake) e |= 1;
    W_WR(0x18001440, W_RD(0x18001440) | 1u);
    if (W_POLL(0x18001444, 0x02000000u, 0x02000000u, 100, 500)) e |= 2;
    if (W_POLL(0x18001444, 0xa0000000u, 0xa0000000u, 100, 500)) e |= 4;
    v = W_RD(0x18000010); v &= ~0xffff0080u; v |= 0x57460000u; W_WR(0x18000010, v);
    if (W_POLL(0x18060a10, 1u << 30, 0, 10, 500)) e |= 8;
    W_WR(0x18000120, W_RD(0x18000120) & ~1u);                              /* hold the WM CPU in reset */
    if (awake) {   /* conn_infra off-domain registers only while it is awake */
        W_WR(0x18003124, W_RD(0x18003124) & ~1u);                          /* A-die top_ck_en_1 off */
        if (W_POLL(0x18003124, 2, 0, 100, 500)) e |= 16;
        W_WR(0x18012068, 0x01010101); W_WR(0x18012078, 0x00000101);        /* PTA clocks off */
    }
    W_WR(0x180601a4, W_RD(0x180601a4) & ~1u);
    w_mcu_on = 0;
    printf("tb375fc-wifi: mcu: power-off err=0x%x top_pwr=0x%x pwr_states=0x%x slp_status=0x%x\n", e, W_RD(0x18000010), W_RD(0x18060a10), W_RD(0x18001444));
    w_mcu_on = 0;
}

/* tbwifi=3: host WFDMA (conn_infra 0x18024000, gen4m soc7_0 / cmm_asic_connac2x / hal_pdma), LK-FWDL start and MAC read.
 * DMA memory: the start of LOS's wifi-reserve-memory pool (0x8d900000, 20 MiB, no-map, EMI MPU set by LK for connsys),
 * outside XNU's DRAM window. Uncached device mapping, 32-bit accesses only.
 * TX ring 15 (AP CMD) 4 descriptors, RX rings 0-3 8 x 2 KiB each. Polling only (WFDMA interrupts stay off).
 * Order as halWpdmaInitRing: DMA off -> rings -> manual prefetch -> reset indexes -> DMA on.
 * 1 INIT_CMD_ID_FW_IMAGE_START (0x42) -> INIT_EVENT_ID_CMD_RESULT (1)    (fw_dl.c wlanFwImageSendStart)
 * 2 CMD_ID_GET_NIC_CAPABILITY_V2 (0x8A) -> EVENT 0xEC, TLV tag 7 = MAC  (wlan_lib.c wlanQueryNicCapabilityV2)
 * Teardown: DMA off + idle, LK's WFDMA registers back, indexes reset, FW own, then the stage-2 MCU power-off. */
#define WFD          0x18024000ULL
#define W_DMA_PA     0x8d900000ULL
#define W_DMA_LEN    0x35000u
#define W_TX0N       32u
#define W_TX0D_OFF   0x24000u
#define W_TX0B_OFF   0x25000u
static uint32_t w_lk_tx0[3];
static uint8_t w_tx0_used[W_TX0N];
static unsigned w_tx0_free;
#define W_TXD_OFF    0x0000u      /* ring 15 descriptors */
#define W_RXD_OFF    0x1000u      /* + 0x100 * ring */
#define W_TXB_OFF    0x2000u      /* 4 x 0x800 */
#define W_RXB_OFF    0x4000u      /* + 0x8000 * ring + 0x800 * i */
#define W_RXN        16u          /* descriptors per RX ring */
static vm_offset_t w_dma;
static int w_wfdma_on;
static uint32_t w_lk_glo, w_lk_tx15[3], w_lk_rx[4][3], w_lk_ext_rx[8], w_lk_ext_tx[20], w_rx_cidx[4];
static uint8_t w_seq;
static unsigned w_scan_done_n;
static void D_WR(uint32_t o, uint32_t v) { *(volatile uint32_t *)(w_dma + o) = v; }
static uint32_t D_RD(uint32_t o) { return *(volatile uint32_t *)(w_dma + o); }

static void
w_wfdma_stop(const char *tag)
{
    uint32_t v = W_RD(WFD + 0x208);
    v &= ~((1u << 0) | (1u << 2) | (1u << 15) | (1u << 21) | (1u << 27) | (1u << 28));
    W_WR(WFD + 0x208, v);
    int idle = W_POLL(WFD + 0x208, 0xa, 0, 100, 1000) == 0;
    printf("tb375fc-wifi: wfdma %s: glo_cfg=0x%08x %s\n", tag, W_RD(WFD + 0x208), idle ? "idle" : "STILL BUSY");
}

static void
w_wfdma_setup(void)
{
    /* snapshot */
    w_lk_glo = W_RD(WFD + 0x208);
    for (int i = 0; i < 3; i++) {
        w_lk_tx15[i] = W_RD(WFD + 0x3f0 + 4 * i);
        w_lk_tx0[i] = W_RD(WFD + 0x300 + 4 * i);
    }
    for (int r = 0; r < 4; r++) for (int i = 0; i < 3; i++) w_lk_rx[r][i] = W_RD(WFD + 0x500 + 0x10 * r + 4 * i);
    for (int r = 0; r < 8; r++) w_lk_ext_rx[r] = W_RD(WFD + 0x680 + 4 * r);
    for (int r = 0; r < 20; r++) w_lk_ext_tx[r] = W_RD(WFD + 0x600 + 4 * r);
    printf("tb375fc-wifi: wfdma LK: glo=0x%08x int_ena=0x%x int_sta=0x%x tx15 base=0x%x cnt=0x%x cidx=%u didx=%u tx16 base=0x%x cnt=0x%x\n",
        w_lk_glo, W_RD(WFD + 0x204), W_RD(WFD + 0x200), w_lk_tx15[0], w_lk_tx15[1], w_lk_tx15[2], W_RD(WFD + 0x3fc),
        W_RD(WFD + 0x400), W_RD(WFD + 0x404));
    for (int r = 0; r < 8; r++)
        printf("tb375fc-wifi: wfdma LK: rx%d base=0x%x cnt=0x%x cidx=%u didx=%u\n", r, W_RD(WFD + 0x500 + 0x10 * r),
            W_RD(WFD + 0x504 + 0x10 * r), W_RD(WFD + 0x508 + 0x10 * r), W_RD(WFD + 0x50c + 0x10 * r));
    w_wfdma_on = 1;
    w_wfdma_stop("off for setup");

    /* memory */
    for (uint32_t o = 0; o < W_RXB_OFF; o += 4) D_WR(o, 0);
    for (int r = 0; r < 4; r++)
        for (int i = 0; i < (int)W_RXN; i++) {
            uint32_t d = W_RXD_OFF + 0x100 * r + 16 * i;
            D_WR(d + 0, (uint32_t)(W_DMA_PA + W_RXB_OFF + 0x8000 * r + 0x800 * i));
            D_WR(d + 4, 0x800u << 16);   /* SDLen0 = 2 KiB, DMADONE = 0 */
            D_WR(d + 8, 0); D_WR(d + 12, 0);
        }
    __asm__ volatile("dsb sy" ::: "memory");

    /* TX0 data ring, CONNAC2x TXP; legacy scan modes leave it untouched. */
    bzero(w_tx0_used, sizeof(w_tx0_used));
    if (w_level >= 9) {
        for (uint32_t o = W_TX0D_OFF; o < W_DMA_LEN; o += 4) D_WR(o, 0);
        W_WR(WFD + 0x300, (uint32_t)(W_DMA_PA + W_TX0D_OFF));
        W_WR(WFD + 0x304, W_TX0N); W_WR(WFD + 0x308, 0);
    }
    /* rings */
    W_WR(WFD + 0x3f0, (uint32_t)(W_DMA_PA + W_TXD_OFF)); W_WR(WFD + 0x3f4, 4); W_WR(WFD + 0x3f8, 0); W_WR(WFD + 0x63c, 4);
    for (int r = 0; r < 4; r++) {
        W_WR(WFD + 0x500 + 0x10 * r, (uint32_t)(W_DMA_PA + W_RXD_OFF + 0x100 * r));
        W_WR(WFD + 0x504 + 0x10 * r, W_RXN); W_WR(WFD + 0x508 + 0x10 * r, W_RXN - 1); W_WR(WFD + 0x680 + 4 * r, 4);
        w_rx_cidx[r] = W_RXN - 1;
    }
    /* manual prefetch (soc7_0asicConnac2xWfdmaManualPrefetch) */
    W_WR(WFD + 0x208, W_RD(WFD + 0x208) & ~(1u << 15));
    uint32_t pf = 4;
    for (int r = 0; r < 8; r++) { W_WR(WFD + 0x680 + 4 * r, pf); pf += 0x400000; }
    for (int r = 0; r < 3; r++) { W_WR(WFD + 0x600 + 4 * r, pf); pf += 0x400000; }
    for (int r = 15; r <= 16; r++) { W_WR(WFD + 0x600 + 4 * r, pf); pf += 0x400000; }
    for (int r = 8; r <= 10; r++) { W_WR(WFD + 0x600 + 4 * r, pf); pf += 0x400000; }
    W_WR(WFD + 0x638, pf);
    W_WR(WFD + 0x20c, 0xffffffffu); W_WR(WFD + 0x280, 0xffffffffu);   /* reset DMA indexes */
    for (int r = 0; r < 4; r++) W_WR(WFD + 0x508 + 0x10 * r, W_RXN - 1);
    W_WR(WFD + 0x3f8, 0);
    /* every other ring: nothing to fetch (CPU index = DMA index) */
    for (int r = 4; r < 8; r++) W_WR(WFD + 0x508 + 0x10 * r, W_RD(WFD + 0x50c + 0x10 * r));
    for (int r = 0; r <= 16; r++) if (r != 15) W_WR(WFD + 0x308 + 0x10 * r, W_RD(WFD + 0x30c + 0x10 * r));
    /* DMA on (asicConnac2xWfdmaControl + soc7_0asicConnac2xWpdmaConfig) */
    uint32_t v = W_RD(WFD + 0x208);
    v &= ~(3u << 4);
    v |= (3u << 4) | (1u << 6) | (1u << 12) | (1u << 15) | (1u << 21) | (1u << 28) | (1u << 30);
    W_WR(WFD + 0x208, v);
    v |= (1u << 0) | (1u << 2) | (1u << 10) | (1u << 26);
    W_WR(WFD + 0x208, v);
    printf("tb375fc-wifi: wfdma on: glo=0x%08x tx15 base=0x%x cnt=%u cidx=%u didx=%u rx0-3 didx %u %u %u %u\n", W_RD(WFD + 0x208),
        W_RD(WFD + 0x3f0), W_RD(WFD + 0x3f4), W_RD(WFD + 0x3f8), W_RD(WFD + 0x3fc),
        W_RD(WFD + 0x50c), W_RD(WFD + 0x51c), W_RD(WFD + 0x52c), W_RD(WFD + 0x53c));
}

static void
w_wfdma_teardown(void)
{
    if (!w_wfdma_on) return;
    w_wfdma_stop("teardown");
    W_WR(WFD + 0x3f0, w_lk_tx15[0]); W_WR(WFD + 0x3f4, w_lk_tx15[1]);
    if (w_level >= 9) { W_WR(WFD + 0x300, w_lk_tx0[0]); W_WR(WFD + 0x304, w_lk_tx0[1]); }
    for (int r = 0; r < 4; r++) { W_WR(WFD + 0x500 + 0x10 * r, w_lk_rx[r][0]); W_WR(WFD + 0x504 + 0x10 * r, w_lk_rx[r][1]); }
    for (int r = 0; r < 8; r++) W_WR(WFD + 0x680 + 4 * r, w_lk_ext_rx[r]);
    for (int r = 0; r < 20; r++) W_WR(WFD + 0x600 + 4 * r, w_lk_ext_tx[r]);
    W_WR(WFD + 0x20c, 0xffffffffu); W_WR(WFD + 0x280, 0xffffffffu);
    W_WR(WFD + 0x3f8, w_lk_tx15[2]);
    if (w_level >= 9) W_WR(WFD + 0x308, w_lk_tx0[2]);
    for (int r = 0; r < 4; r++) W_WR(WFD + 0x508 + 0x10 * r, w_lk_rx[r][2]);
    W_WR(WFD + 0x208, w_lk_glo & ~5u);
    W_WR(WFD + 0x200, W_RD(WFD + 0x200));     /* clear interrupt status */
    W_WR(0x18060010, 1);                       /* FW own */
    int fw = W_POLL(0x18060010, 4, 4, 50, 1000) == 0;
    printf("tb375fc-wifi: wfdma restored: glo=0x%08x tx15 base=0x%x rx0 base=0x%x; fw own %s (lpctl 0x%x)\n",
        W_RD(WFD + 0x208), W_RD(WFD + 0x3f0), W_RD(WFD + 0x500), fw ? "OK" : "not acked", W_RD(0x18060010));
    W_WR(0x180601a4, W_RD(0x180601a4) & ~1u);
    /* DMA is idle and the firmware no longer owns host buffers: erase key commands and data. */
    if (w_level >= 9) {
        for (uint32_t o = 0; o < W_DMA_LEN; o += 4) D_WR(o, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        bzero(w_tx0_used, sizeof(w_tx0_used));
    }
    w_wfdma_on = 0;
}

/* one command on TX ring 15; buf = dwords, len bytes */
static int
w_tx_cmd(const uint32_t *buf, uint32_t len)
{
    uint32_t cidx = W_RD(WFD + 0x3f8) & 0xfff, didx = W_RD(WFD + 0x3fc) & 0xfff;
    uint32_t b = W_TXB_OFF + 0x800 * cidx, d = W_TXD_OFF + 16 * cidx;
    if (len > 0x800) return -1;
    for (uint32_t i = 0; i < (len + 3) / 4; i++) D_WR(b + 4 * i, buf[i]);
    D_WR(d + 0, (uint32_t)(W_DMA_PA + b));
    D_WR(d + 4, (len << 16) | (1u << 30));   /* SDLen0, LastSec0, DMADONE = 0 */
    D_WR(d + 8, 0); D_WR(d + 12, 0);
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t next = (cidx + 1) % 4;
    W_WR(WFD + 0x3f8, next);
    int ok = W_POLL(WFD + 0x3fc, 0xfff, next, 200, 500) == 0;
    printf("tb375fc-wifi: tx15 cidx %u->%u didx %u->%u %s desc_dw1=0x%08x\n", cidx, next, didx, W_RD(WFD + 0x3fc), ok ? "consumed" : "NOT consumed", D_RD(d + 4));
    return ok ? 0 : -1;
}

/* one RX descriptor, any ring 0-3, without waiting: copies up to `room` bytes; returns its length or -1 */
static int
w_rx_poll(uint8_t *out, uint32_t room, int *ring)
{
    for (int r = 0; r < 4; r++) {
        uint32_t i = (w_rx_cidx[r] + 1) % W_RXN, d = W_RXD_OFF + 0x100 * r + 16 * i;
        uint32_t dw1 = D_RD(d + 4);
        if (!(dw1 & (1u << 31))) continue;
        uint32_t len = (dw1 >> 16) & 0x3fff, b = W_RXB_OFF + 0x8000 * r + 0x800 * i;
        if (len > 0x800) len = 0x800;
        uint32_t n = len < room ? len : room;
        for (uint32_t k = 0; k < (n + 3) / 4; k++) { uint32_t v = D_RD(b + 4 * k); for (int j = 0; j < 4 && 4 * k + j < n; j++) out[4 * k + j] = (uint8_t)(v >> (8 * j)); }
        D_WR(d + 4, 0x800u << 16); __asm__ volatile("dsb sy" ::: "memory");
        w_rx_cidx[r] = i; W_WR(WFD + 0x508 + 0x10 * r, i);
        *ring = r;
        return (int)n;
    }
    return -1;
}

/* wait for an event (any RX ring 0-3); copies up to 512 bytes; returns length or -1 */
static int
w_rx_wait(uint32_t *out, uint32_t ms, int *ring)
{
    uint64_t t0 = b_uptime_ms();
    while (b_uptime_ms() - t0 < ms) {
        int n = w_rx_poll((uint8_t *)out, 512, ring);
        if (n >= 0) return n;
        delay(500);
    }
    return -1;
}

static void
w_dump(const char *tag, const uint32_t *b, int len)
{
    int n = len > 96 ? 96 : len;
    for (int o = 0; o < n; o += 32)
        printf("tb375fc-wifi: %s +%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n", tag, o,
            b[o / 4], b[o / 4 + 1], b[o / 4 + 2], b[o / 4 + 3], b[o / 4 + 4], b[o / 4 + 5], b[o / 4 + 6], b[o / 4 + 7]);
}

/* ---- tbwifi=4: the running firmware (legacy CONNAC2X_WIFI_CMD, gen4m cmm_asic_connac2x asicConnac2xFillCmdTxd;
 * the sequence of HakiOS mt6768 redwood_mtkwifi.c steps 14-15) ---- */
#define W_CMD_BASIC_CONFIG      0x02
#define W_CMD_SCAN_REQ_V2       0x03
#define W_CMD_BSS_ACTIVATE_CTRL 0x11
#define W_CMD_NIC_CAP_V2        0x8a
#define W_EVT_SCAN_DONE         0x0d
#define W_EVT_NIC_CAP_V2        0xec
#define W_BSS_MOST              48
struct w_bss { uint8_t bssid[6], ssid_len, ch; char ssid[33]; int16_t rssi; uint16_t cap, bi; uint32_t seen; };
static struct w_bss w_heard[W_BSS_MOST];
static uint8_t w_heard_ie[W_BSS_MOST][1024]; static uint16_t w_heard_ie_len[W_BSS_MOST];
static unsigned w_heard_n, w_frames, w_mgmt_other, w_events_other;
static uint8_t w_mac[6], w_mac_ok;
static uint8_t w_frame[0x800];
static uint8_t w_cmdbuf[0x800];

/* TXD (32: length, port/queue 0x8000 via format, packet format 2 = command) + header (32: len, pq, CID, 0xA0, set, seq,
 * ..., S2D) + body. Returns its sequence number, 0 when the DMA did not take it. */
static uint8_t
w_cmd(uint8_t cid, int set, const void *body, uint32_t blen)
{
    uint32_t L = 64 + blen;
    if (L > sizeof(w_cmdbuf)) return 0;
    bzero(w_cmdbuf, 64);
    uint32_t *c = (uint32_t *)w_cmdbuf;
    c[0] = L | (2u << 23); c[1] = 1u << 16;
    c[8] = (L - 32) | (0x8000u << 16);
    uint8_t seq = ++w_seq; if (!seq) seq = ++w_seq;
    c[9] = cid | (0xA0u << 8) | ((set ? 1u : 0u) << 16) | ((uint32_t)seq << 24);
    if (blen) memcpy(w_cmdbuf + 64, body, blen);
    return w_tx_cmd(c, L) ? 0 : seq;
}

static void
w_rx_beacon(const uint8_t *f, uint32_t len, int rssi, unsigned ch)
{
    if (len < 36) return;
    struct w_bss *b = NULL;
    for (unsigned i = 0; i < w_heard_n; i++) if (!memcmp(w_heard[i].bssid, f + 16, 6)) b = &w_heard[i];
    if (!b) {
        if (w_heard_n < W_BSS_MOST) {
            b = &w_heard[w_heard_n++];
        } else {
            unsigned wi = 0;
            for (unsigned i = 1; i < W_BSS_MOST; i++)
                if (w_heard[i].rssi < w_heard[wi].rssi) wi = i;
            if (rssi <= w_heard[wi].rssi) return;
            b = &w_heard[wi];
        }
        bzero(b, sizeof(*b)); memcpy(b->bssid, f + 16, 6); b->rssi = -127;
    }
    b->seen++;
    if (rssi > b->rssi) b->rssi = (int16_t)rssi;
    b->bi = (uint16_t)(f[32] | f[33] << 8); b->cap = (uint16_t)(f[34] | f[35] << 8);
    {
        unsigned k = (unsigned)(b - w_heard), il = len - 36; if (il > sizeof(w_heard_ie[0])) il = sizeof(w_heard_ie[0]);
        memcpy(w_heard_ie[k], f + 36, il); w_heard_ie_len[k] = (uint16_t)il;
    }
    for (const uint8_t *ie = f + 36, *end = f + len; ie + 2 <= end && ie + 2 + ie[1] <= end; ie += 2 + ie[1]) {
        if (ie[0] == 0 && ie[1] <= 32 && (ie[1] || !b->ssid_len)) {
            int hidden = 1; for (int k = 0; k < ie[1]; k++) if (ie[2 + k]) hidden = 0;
            if (!hidden) { memcpy(b->ssid, ie + 2, ie[1]); b->ssid[ie[1]] = 0; b->ssid_len = ie[1]; }
        } else if (ie[0] == 3 && ie[1] == 1) ch = ie[2];
    }
    b->ch = (uint8_t)ch;
}

/* an RX packet (RXD v2, 24 bytes; groups 4/1/2/3/5 of 16/16/8/8/72; header offset; then 802.11) */
static uint32_t w_pk_type[32], w_pk_ring[4], w_pk_dumped; static int w_pk_last_ring;
static int
w_rx_packet(const uint8_t *p, uint32_t got, uint8_t want_eid, uint8_t want_seq, uint8_t *body, uint32_t room)
{
    /* HW_MAC_MSDU_REPORT (halDefaultProcessMsduReport): buffers live until the token returns, not just DIDX. */
    if (got >= 8 && (p[3] >> 3) == 6 && w_level >= 9) {
        unsigned ver = p[6] & 7, total = (p[2] | p[3] << 8) & (ver == 3 ? 0x3ff : 0x7f), done = 0;
        unsigned count = p[0] | p[1] << 8;
        if (count > got) return -1;
        for (unsigned at = 8; at + (ver == 0 ? 2u : 4u) <= count && done < total; at += ver == 0 ? 2 : 4) {
            uint32_t v = p[at] | p[at + 1] << 8;
            if (ver != 0) v |= (uint32_t)p[at + 2] << 16 | (uint32_t)p[at + 3] << 24;
            if (ver == 3 && (v & 0x80000000u)) continue;
            unsigned id = ver == 3 ? (v >> 16) & 0x7fff : v & (ver == 2 ? 0x7fff : 0xffff);
            if (id >= 0x100 && id < 0x100 + W_TX0N) { w_tx0_used[id - 0x100] = 0; w_tx0_free++; }
            done++;
        }
        return -1;
    }
    if (got < 24) return -1;
    w_pk_ring[w_pk_last_ring & 3]++; w_pk_type[(p[3] >> 3) & 31]++;
    uint32_t dw0 = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
    uint32_t dw1 = p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24;
    uint32_t dw2 = p[8] | p[9] << 8 | p[10] << 16 | (uint32_t)p[11] << 24;
    uint32_t dw3 = p[12] | p[13] << 8 | p[14] << 16 | (uint32_t)p[15] << 24;
    uint32_t cnt = dw0 & 0xffff;
    if (cnt > got) cnt = got;
    if (((dw0 >> 16) & 0xf80f) == 0x3800) {            /* SW event: WIFI_EVENT header 12 bytes after the RXD */
        if (cnt < 36) return -1;
        const uint8_t *e = p + 24;
        /* gen4m wsys_cmd_handler_fw.h: EVENT_ID_BSS_BEACON_TIMEOUT=0x13,
         * payload { bss_index, reason, reserved[2] }; the firmware owns beacon tracking. */
        if (w_level >= 9 && e[4] == 0x13 && cnt >= 40 && e[12] == 0) {
            w_beacon_lost = true;
            printf("tb375fc-wifi: firmware beacon timeout, reason=%u\n", e[13]);
        }
        if (e[4] == want_eid && (!want_seq || e[5] == want_seq)) {
            uint32_t n = cnt - 36; if (n > room) n = room;
            memcpy(body, e + 12, n);
            return (int)n;
        }
        if (w_events_other++ < 12) printf("tb375fc-wifi: event eid=0x%02x seq=%u len %u (unwaited)\n", e[4], e[5], cnt);
        return -1;
    }
    /* RX_PKT_TYPE_RX_DATA, or a frame the firmware forwards (SW-defined type 0x3801: beacons/probe responses during scan) */
    if ((dw0 >> 27) != 2 && ((dw0 >> 16) & 0xf80f) != 0x3801) return -1;
    w_frames++;
    if (w_level < 9 && w_frames <= 2) { w_dump("rx-frame", (const uint32_t *)p, (int)cnt); printf("tb375fc-wifi: rx-frame len %u dw1 0x%08x dw2 0x%08x\n", cnt, dw1, dw2); }
    unsigned g = (dw1 >> 11) & 0x1f, at = 24, g3 = 0;
    if (g & 8) at += 16;
    if (g & 1) at += 16;
    if (g & 2) at += 8;
    if (g & 4) { g3 = at; at += 8; }
    if (g & 16) at += 72;
    at += ((dw2 >> 14) & 3) << 1;
    if (w_level >= 9 && cnt >= at + 14) wj_receive(p + at, cnt - at, dw1, dw2);
    if (dw2 & (1u << 13)) return -1;                     /* data handled by the session */
    if (cnt < at + 24) return -1;
    const uint8_t *f = p + at; uint32_t len = cnt - at;
    int rssi = -127;
    if (g3) { uint8_t rcpi = p[g3 + 4]; if (rcpi && rcpi != 255) rssi = (int)(rcpi / 2) - 110; }
    if ((f[0] & 0x0c) == 0 && ((f[0] & 0xf0) == 0x80 || (f[0] & 0xf0) == 0x50)) w_rx_beacon(f, len, rssi, (dw3 >> 8) & 0xff);
    else w_mgmt_other++;
    return -1;
}

/* wait for event `eid` (seq unless 0), handling frames meanwhile */
static int
w_wait_evt(uint8_t eid, uint8_t seq, uint8_t *body, uint32_t room, uint32_t ms)
{
    uint64_t t0 = b_uptime_ms(); int ring, n;
    while (b_uptime_ms() - t0 < ms) {
        int any = 0;
        while ((n = w_rx_poll(w_frame, sizeof(w_frame), &ring)) >= 0) {
            any = 1; w_pk_last_ring = ring;
            if (w_level < 9 && ring != 2 && w_pk_dumped < 3) { w_pk_dumped++; w_dump("rx-nonevt", (const uint32_t *)w_frame, n); printf("tb375fc-wifi: rx-nonevt ring %d len %d\n", ring, n); }
            int r = w_rx_packet(w_frame, (uint32_t)n, eid, seq, body, room);
            if (r >= 0) return r;
        }
        if (!any) delay(300);
    }
    return -1;
}

/* NIC capability v2: TLVs bounded by the event's own length */
static int
w_nic_cap(void)
{
    static uint8_t ans[0x800];
    uint8_t seq = w_cmd(W_CMD_NIC_CAP_V2, 0, NULL, 0);
    if (!seq) return -1;
    int got = w_wait_evt(W_EVT_NIC_CAP_V2, seq, ans, sizeof(ans), 3000);
    if (got < 4) { printf("tb375fc-wifi: no NIC_CAPABILITY_V2 event\n"); return -1; }
    uint16_t n = ans[0] | ans[1] << 8; uint32_t off = 4; unsigned parsed = 0;
    for (uint16_t k = 0; k < n && off + 8 <= (uint32_t)got; k++) {
        uint32_t tag, bl; memcpy(&tag, ans + off, 4); memcpy(&bl, ans + off + 4, 4);
        if (bl > (uint32_t)got - off - 8) { printf("tb375fc-wifi: cap element %u (tag 0x%x) length %u past the event's %d bytes; stop\n", k, tag, bl, got); break; }
        const uint8_t *b = ans + off + 8;
        if (tag == 5 && bl >= 4) printf("tb375fc-wifi: cap hw version: chip 0x%x E%u\n", b[0] | b[1] << 8, b[2] + 1);
        else if (tag == 6 && bl >= 24) printf("tb375fc-wifi: cap fw version %u.%u build %u %.4s %.14s\n", b[1], b[0], b[2] | b[3] << 8, b + 4, b + 8);
        else if (tag == 7 && bl >= 6) printf("tb375fc-wifi: cap MAC (efuse) %02x:%02x:%02x:%02x:%02x:%02x\n", b[0], b[1], b[2], b[3], b[4], b[5]);
        else if (tag == 8 && bl >= 4) printf("tb375fc-wifi: cap phy: HT %u VHT %u 5G %u\n", b[0], b[1], b[2]);
        else if (tag == 0x14 && bl >= 4) printf("tb375fc-wifi: cap A-die 0x%x\n", b[0] | b[1] << 8);
        off += 8 + bl; parsed++;
    }
    printf("tb375fc-wifi: NIC_CAPABILITY_V2: %u of %u elements parsed in %d bytes\n", parsed, n, got);
    return 0;
}

static int
w_bss_activate(int on)
{
    uint8_t a[12] = { 0 };
    a[0] = 0; a[1] = on ? 1 : 0; a[2] = 0;       /* BSS 0, NETWORK_TYPE_AIS, own MAC slot 0 */
    memcpy(a + 4, w_mac, 6);
    a[10] = w_level >= 9 ? 2 : 1; a[11] = 0;                          /* BMC WTBL entry, MLD link 0 */
    uint8_t seq = w_cmd(W_CMD_BSS_ACTIVATE_CTRL, 1, a, sizeof(a));
    printf("tb375fc-wifi: BSS_ACTIVATE_CTRL(%s) %s seq %u\n", on ? "on" : "off", seq ? "sent" : "NOT TAKEN", seq);
    return seq ? 0 : -1;
}

#include "tb375fc_wifi_nvram.h"

static void
w_drain(uint32_t ms)
{
    uint8_t tmp[64];
    (void)w_wait_evt(0xff, 0, tmp, sizeof(tmp), ms);
}

/* NVRAM to the firmware (wlanLoadManufactureData, is_support_nvram_fragment: the 256-byte head with the first TLV,
 * then one TLV per CMD_ID_SET_NVRAM_SETTINGS (0x48), each in a 1500-byte CMD_NVRAM_FRAGMENT). RAM only. */
static void
w_send_nvram(void)
{
    static uint8_t frag[1500];
    uint32_t start = 0, off = 256; unsigned n = 0, fail = 0;
    uint8_t t = w_nvram[off]; uint32_t l = w_nvram[off + 1] | w_nvram[off + 2] << 8;
    for (;;) {
        off += 3 + l;
        if (off > sizeof(w_nvram) || off - start > sizeof(frag)) { printf("tb375fc-wifi: nvram TLV %u past the end; stop\n", t); break; }
        bzero(frag, sizeof(frag)); memcpy(frag, w_nvram + start, off - start);
        if (!w_cmd(0x48, 1, frag, sizeof(frag))) fail++;
        n++;
        w_drain(20);
        start = off;
        if (off + 3 > sizeof(w_nvram)) break;
        t = w_nvram[off]; l = w_nvram[off + 1] | w_nvram[off + 2] << 8;
        if (!t && !l) break;
    }
    printf("tb375fc-wifi: NVRAM: %u fragments sent (%u not taken), %u bytes (version %02x%02x, 5G %u)\n", n, fail, start,
        w_nvram[1], w_nvram[0], w_nvram[197]);
    w_drain(200);
}

static void
w_scan_done_report(const char *tag, const uint8_t *d, int got)
{
    if (got < 20) { printf("tb375fc-wifi: %s: SCAN_DONE %d bytes\n", tag, got); return; }
    uint32_t bcn = d[8] | d[9] << 8 | d[10] << 16 | (uint32_t)d[11] << 24;
    printf("tb375fc-wifi: %s: SCAN_DONE seq %u, %u channels complete, state %u, version %u, beacons+probe responses %u, %d bytes\n",
        tag, d[0], d[4], d[5], d[6], bcn, got);
    if (got >= 348) {
        uint32_t b24 = d[340] | d[341] << 8 | d[342] << 16 | (uint32_t)d[343] << 24, b5 = d[344] | d[345] << 8 | d[346] << 16 | (uint32_t)d[347] << 24;
        unsigned vn = d[16] > 64 ? 64 : d[16];
        char line[256]; int o = 0;
        for (unsigned i = 0; i < vn && o < 200; i++)
            if (d[212 + i] || d[276 + i]) o += snprintf(line + o, sizeof(line) - o, " %u:%u/%u", d[20 + i], d[212 + i], d[276 + i]);
        line[o] = 0;
        printf("tb375fc-wifi: %s: 2.4 GHz %u, 5 GHz %u; per channel (beacon+probe / mdrdy, non-zero, of %u):%s\n", tag, b24, b5, vn, o ? line : " none");
    }
}

/* The scan owns RX events, but releases the radio mutex between bounded batches:
 * en0 TX must keep running while firmware scans off-channel. The session pump
 * stays out until SCAN_DONE has been consumed by this waiter. */
static int
w_wait_scan(uint8_t *body, uint32_t room)
{
    uint64_t start = b_uptime_ms();
    while (!tb_stopping && b_uptime_ms() - start < 20000) {
        int ring, n;
        for (unsigned i = 0; i < 64 && (n = w_rx_poll(w_frame, sizeof(w_frame), &ring)) >= 0; i++) {
            w_pk_last_ring = ring;
            int r = w_rx_packet(w_frame, (uint32_t)n, W_EVT_SCAN_DONE, 0, body, room);
            if (r >= 0) return r;
        }
        lck_mtx_unlock(&w_lock); IOSleep(1); lck_mtx_lock(&w_lock);
    }
    return -1;
}

/* Passive scan: nothing is transmitted (no probe requests). */
static int
w_scan_radio(const char *tag, const struct hakios_sta_scan *what, bool connected)
{
    static uint8_t scan[1192], done[512];
    /* Never deactivate an associated BSS just to refresh Settings' list. */
    if (!connected && w_bss_activate(1)) return EIO;
    w_drain(200);
    bzero(scan, sizeof(scan));
    static uint8_t scan_seq;
    scan[0] = ++scan_seq;       /* ucSeqNum */
    scan[1] = 0;                /* BSS 0 */
    scan[2] = 0;                /* SCAN_TYPE_PASSIVE_SCAN */
    scan[3] = 1;                /* SCAN_REQ_SSID_WILDCARD */
    scan[6] = 0x02;             /* ENUM_SCN_DBDC_SCAN_DIS */
    scan[7] = 1;                /* auVersion */
    scan[158] = 0;              /* SCAN_CHANNEL_FULL */
    /* Several beacon intervals on every channel, not a boot-time AP/channel pin.
     * gen4m CMD_SCAN_REQ_V2: 32 CHANNEL_INFO entries at byte 160. */
    const unsigned dwell = 300; /* full scans stay inside the 20 s firmware wait */
    scan[154] = scan[828] = dwell & 255; scan[155] = scan[829] = dwell >> 8;
    if (what && what->frequency_count && what->frequency_count <= 32) {
        scan[158] = 4;
        for (unsigned i = 0; i < what->frequency_count; i++) {
            unsigned mhz = what->frequencies[i];
            unsigned ch = mhz == 2484 ? 14 : mhz < 5000 ? (mhz - 2407) / 5 : (mhz - 5000) / 5;
            if (!ch || ch > 196) continue;
            unsigned n = scan[159]++;
            scan[160 + 2 * n] = ch > 14 ? 2 : 1; scan[161 + 2 * n] = (uint8_t)ch;
        }
        if (!scan[159]) scan[158] = 0;
    } else if (!what && w_level >= 9 && w_join_channel) {
        /* Explicit legacy USB diagnostic override only; never used by Settings. */
        scan[158] = 4; scan[159] = 1;
        scan[160] = w_join_channel > 14 ? 2 : 1; scan[161] = (uint8_t)w_join_channel;
    }
    {
        uint8_t f[68] = { 0 }; f[0] = 0x0f;   /* CMD_RX_PACKET_FILTER: DIRECTED|MULTICAST|ALL_MULTICAST|BROADCAST */
        uint8_t fs = w_cmd(0x0a, 1, f, sizeof(f));
        printf("tb375fc-wifi: %s: SET_RX_FILTER 0x0f %s\n", tag, fs ? "sent" : "NOT TAKEN");
        w_drain(100);
    }
    w_heard_n = 0; w_frames = 0; w_mgmt_other = 0;
    bzero(w_pk_type, sizeof(w_pk_type)); bzero(w_pk_ring, sizeof(w_pk_ring));
    uint64_t t0 = b_uptime_ms();
    w_scan_busy = true;
    uint8_t seq = w_cmd(W_CMD_SCAN_REQ_V2, 1, scan, sizeof(scan));
    printf("tb375fc-wifi: %s: SCAN_REQ_V2 %u (passive, %u specified channels [0=all], %u bytes) %s\n", tag, scan_seq,
        scan[159], (unsigned)sizeof(scan), seq ? "sent" : "NOT TAKEN");
    bzero(done, sizeof(done));
    int got = seq ? (w_level >= 9 ? w_wait_scan(done, sizeof(done)) :
        w_wait_evt(W_EVT_SCAN_DONE, 0, done, sizeof(done), 20000)) : -1;
    w_scan_busy = false;
    printf("tb375fc-wifi: %s: SCAN_DONE %s after %llu ms; %u frames to the host, %u BSS, %u other mgmt\n", tag,
        got >= 0 ? "received" : "NOT received", b_uptime_ms() - t0, w_frames, w_heard_n, w_mgmt_other);
    if (got >= 0) w_scan_done_report(tag, done, got);
    w_drain(300);   /* stragglers */
    {
        char line[200]; int o = 0;
        for (int t = 0; t < 32; t++) if (w_pk_type[t]) o += snprintf(line + o, sizeof(line) - o, " t%d:%u", t, w_pk_type[t]);
        line[o] = 0;
        printf("tb375fc-wifi: %s: host rx packets ring0 %u ring1 %u ring2 %u ring3 %u; types%s; hw didx %u %u %u %u int_sta 0x%x\n", tag,
            w_pk_ring[0], w_pk_ring[1], w_pk_ring[2], w_pk_ring[3], o ? line : " none",
            W_RD(WFD + 0x50c), W_RD(WFD + 0x51c), W_RD(WFD + 0x52c), W_RD(WFD + 0x53c), W_RD(WFD + 0x200));
    }
    if (!connected) (void)w_bss_activate(0);
    w_drain(200);
    for (unsigned i = 0; i < w_heard_n; i++) {
        const struct w_bss *b = &w_heard[i];
        printf("tb375fc-wifi: %s %2u: %02x:%02x:%02x:%02x:%02x:%02x ch %3u %4d dBm cap 0x%04x %s\"%s\" (%u frames)\n", tag, i,
            b->bssid[0], b->bssid[1], b->bssid[2], b->bssid[3], b->bssid[4], b->bssid[5], b->ch, b->rssi, b->cap,
            (b->cap & 0x10) ? "secured " : "open ", b->ssid_len ? b->ssid : "<hidden>", b->seen);
    }
    w_scan_done_n = w_heard_n;
    return got >= 0 ? 0 : ETIMEDOUT;
}

static void w_scan_once(const char *tag) { (void)w_scan_radio(tag, NULL, false); }

static void
w_scan_stage(void)
{
    w_ldo_dump("before scan");
    uint8_t basic[12] = { 0 };
    uint8_t seq = w_cmd(W_CMD_BASIC_CONFIG, 1, basic, sizeof(basic));
    printf("tb375fc-wifi: BASIC_CONFIG %s\n", seq ? "sent" : "NOT TAKEN");
    w_drain(200);
    if (w_level == 4 || w_level == 6 || w_level == 7) w_scan_once("scan-bare");
    if (w_level >= 5) { w_send_nvram(); w_scan_once(w_level >= 8 ? "scan-sta" : "scan-nvram"); }
}

/* ---- pre-on PHY action (gen4m chips/common/pre_cal.c wlanPhyAction, g_fgPreCal == FALSE path), as INIT commands to the
 * ROM/patch before FW_IMAGE_START: COM_FEM (NVRAM ePA/eLNA tags 7/8/9/21, connfem "nofem": LOS DT hwid 0 -> parts
 * nofem/nofem, so FEM id 0 and no pins), then CAL FORCE_CAL_REQ (ucCalSaveResult 0: nothing kept in EMI). ---- */
static uint8_t w_init_buf[0x800];
static uint32_t w_epa_len;
static uint8_t w_epa[512];

static void
w_epa_from_nvram(void)
{
    uint32_t off = 256, total = 256 + (w_nvram[off + 4] | w_nvram[off + 5] << 8);
    if (w_nvram[off] != 0 || total > sizeof(w_nvram)) total = sizeof(w_nvram);
    w_epa_len = 0;
    while (off + 3 <= total) {
        uint8_t t = w_nvram[off]; uint32_t l = w_nvram[off + 1] | w_nvram[off + 2] << 8;
        if (!t && !l) break;
        if (off + 3 + l > sizeof(w_nvram)) break;
        if ((t == 7 || t == 8 || t == 21 || t == 9 || (t & 0x80)) && w_epa_len + 3 + l <= sizeof(w_epa)) {
            memcpy(w_epa + w_epa_len, w_nvram + off, 3 + l); w_epa_len += 3 + l;
        }
        off += 3 + l;
    }
    while (w_epa_len & 3) w_epa[w_epa_len++] = 0;
    printf("tb375fc-wifi: phy action: ePA/eLNA data from NVRAM %u bytes (NVRAM total %u)\n", w_epa_len, total);
}

static uint8_t *
w_tlv(uint8_t *p, uint16_t tag, const void *body, uint16_t len)
{
    p[0] = (uint8_t)tag; p[1] = (uint8_t)(tag >> 8); p[2] = (uint8_t)len; p[3] = (uint8_t)(len >> 8);
    if (len) { if (body) memcpy(p + 4, body, len); else bzero(p + 4, len); }
    return p + 4 + len;
}

/* one INIT command (TXD + INIT_HIF_TX_HEADER) and its INIT event `eid`: returns the event body length, -1 */
static int
w_init_cmd(uint8_t cid, const uint8_t *body, uint32_t blen, uint8_t eid, uint8_t *out, uint32_t room, uint32_t ms)
{
    uint32_t L = 64 + blen;
    if (L > sizeof(w_init_buf)) return -1;
    bzero(w_init_buf, 64);
    uint32_t *c = (uint32_t *)w_init_buf;
    c[0] = L | (2u << 23); c[1] = 1u << 16;
    c[8] = (L - 32) | (0x8000u << 16);
    uint8_t seq = ++w_seq;
    c[9] = cid | (0xA0u << 8) | ((uint32_t)seq << 24);
    memcpy(w_init_buf + 64, body, blen);
    if (w_tx_cmd(c, L)) return -1;
    uint64_t t0 = b_uptime_ms(); int ring, n;
    while (b_uptime_ms() - t0 < ms) {
        n = w_rx_poll(w_frame, sizeof(w_frame), &ring);
        if (n < 0) { delay(500); continue; }
        if (n < 32) continue;
        const uint8_t *e = w_frame + 24;
        if (e[4] != eid) { printf("tb375fc-wifi: init event eid=0x%02x seq=%u while waiting for 0x%02x\n", e[4], e[5], eid); continue; }
        uint32_t m = (uint32_t)n - 32; if (m > room) m = room;
        memcpy(out, e + 8, m);
        printf("tb375fc-wifi: init cmd 0x%02x seq %u -> event 0x%02x seq %u, %d bytes, after %llu ms\n", cid, seq, e[4], e[5], n, b_uptime_ms() - t0);
        return (int)m;
    }
    printf("tb375fc-wifi: init cmd 0x%02x seq %u: no event 0x%02x in %u ms\n", cid, seq, eid, ms);
    return -1;
}

static void
w_phy_rsp(const char *what, const uint8_t *r, int n)
{
    if (n < 12) { printf("tb375fc-wifi: phy action %s: short response %d\n", what, n); return; }
    uint32_t magic = r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24;
    uint16_t tag = r[8] | r[9] << 8;
    const uint8_t *b = r + 12;
    uint32_t emi = n >= 20 ? (b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24) : 0, el = n >= 24 ? (b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24) : 0;
    int32_t temp = n >= 28 ? (int32_t)(b[12] | b[13] << 8 | b[14] << 16 | (uint32_t)b[15] << 24) : 0;
    printf("tb375fc-wifi: phy action %s: magic 0x%08x tags %u tag %u event 0x%02x status %u emi 0x%x len 0x%x temp %d\n",
        what, magic, r[4], tag, b[0], b[1], emi, el, temp);
}

static int
w_phy_action(void)
{
    static uint8_t cmd[1024], rsp[128];
    uint8_t *p; int n;
    w_epa_from_nvram();
    /* 1 COM_FEM: NVRAM + COM_FEM (id 0, pins 0: 104 bytes) + LAA (chip 0, pins 0: 40 bytes) */
    bzero(cmd, sizeof(cmd));
    p = cmd + 8;
    p = w_tlv(p, 0, w_epa, (uint16_t)w_epa_len);
    p = w_tlv(p, 2, NULL, 104);
    p = w_tlv(p, 3, NULL, 40);
    { uint32_t bl = (uint32_t)(p - cmd) - 8; cmd[0] = 0xAA; cmd[1] = 0x89; cmd[2] = 0x67; cmd[3] = 0x55; cmd[4] = 3; cmd[5] = 1; cmd[6] = (uint8_t)bl; cmd[7] = (uint8_t)(bl >> 8); }
    n = w_init_cmd(8, cmd, (uint32_t)(p - cmd), 5, rsp, sizeof(rsp), 3000);
    w_phy_rsp("COM_FEM", rsp, n);
    if (n < 0) return -1;
    /* 2 CAL: CAL {FORCE_CAL_REQ, save 0, skip 0} + NVRAM + COM_FEM + LAA */
    bzero(cmd, sizeof(cmd));
    p = cmd + 8;
    { uint8_t cal[4] = { 0x01, 0, 0, 0 }; p = w_tlv(p, 1, cal, 4); }
    p = w_tlv(p, 0, w_epa, (uint16_t)w_epa_len);
    p = w_tlv(p, 2, NULL, 104);
    p = w_tlv(p, 3, NULL, 40);
    { uint32_t bl = (uint32_t)(p - cmd) - 8; cmd[0] = 0xAA; cmd[1] = 0x89; cmd[2] = 0x67; cmd[3] = 0x55; cmd[4] = 4; cmd[5] = 1; cmd[6] = (uint8_t)bl; cmd[7] = (uint8_t)(bl >> 8); }
    n = w_init_cmd(8, cmd, (uint32_t)(p - cmd), 5, rsp, sizeof(rsp), 8000);
    w_phy_rsp("CAL", rsp, n);
    return n < 0 ? -1 : 0;
}

#ifdef HAKIOS_WIFI_STA
#include "tb375fc_wifi_join.h"
#else
static void w_publish(void) {}
static void w_session(void) {}
static void wj_receive(__unused const uint8_t *f, __unused uint32_t len, __unused uint32_t d1, __unused uint32_t d2) {}
#endif

static void
w_fw_start_and_mac(void)
{
    uint32_t c[32], ev[128]; int ring = -1, len;
    if (w_wake_conninfra_off()) { printf("tb375fc-wifi: wfdma: conninfra wake failed\n"); return; }
    /* driver own (halSetDriverOwn: CLR_OWN, then OWNER_STATE_SYNC == 0) */
    uint32_t lp0 = W_RD(0x18060010);
    W_WR(0x18060010, 2);
    int own = W_POLL(0x18060010, 4, 0, 200, 1000) == 0;
    printf("tb375fc-wifi: driver own %s (lpctl 0x%x -> 0x%x)\n", own ? "OK" : "FAILED", lp0, W_RD(0x18060010));
    if (!own) return;
    if (!w_dma) w_dma = p_map(W_DMA_PA, W_DMA_LEN);
    if (!w_dma) { printf("tb375fc-wifi: dma map failed\n"); return; }
    w_wfdma_setup();
    if (w_level >= 7 && w_phy_action()) printf("tb375fc-wifi: phy action failed; FW start anyway\n");

    /* 1 FW_IMAGE_START: TXD (32) + INIT_HIF_TX_HEADER {len, pq, INIT_WIFI_CMD (28)} (32) + INIT_CMD_WIFI_START {override, address} (8) */
    for (int i = 0; i < 32; i++) c[i] = 0;
    uint32_t L = 32 + 32 + 8;
    c[0] = L | (2u << 23); c[1] = 1u << 16;
    c[8] = (L - 32) | (0x8000u << 16);
    c[9] = 0x42 | (0xA0u << 8) | ((uint32_t)(++w_seq) << 24);
    c[16] = 0; c[17] = 0;                     /* u4Override, u4Address */
    if (w_tx_cmd(c, L)) goto out;
    len = w_rx_wait(ev, 3000, &ring);
    if (len < 0) { printf("tb375fc-wifi: FW_IMAGE_START: no event in 3 s (int_sta=0x%x mcu monflg=0x%x)\n", W_RD(WFD + 0x200), W_RD(0x18060b10)); goto out; }
    {
        const uint8_t *e = (const uint8_t *)ev + 24;   /* rxd_size 24 */
        printf("tb375fc-wifi: FW_IMAGE_START event: ring %d len %d eid=0x%02x seq=%u status=%u cid=0x%02x\n", ring, len, e[4], e[5], e[8], e[9]);
        if (e[4] != 1 || e[8] != 0) goto out;
    }
    {
        uint32_t m = 0; uint64_t t0 = b_uptime_ms();
        for (int i = 0; i < 100; i++) { m = W_RD(0x180600f0); if (m & 0x7) break; IOSleep(10); }
        printf("tb375fc-wifi: CONN_ON_MISC=0x%x after %llu ms\n", m, b_uptime_ms() - t0);
    }
    /* 2 NIC capability v2 */
    if (w_nic_cap()) goto out;
    printf("tb375fc-wifi: MAC in use %02x:%02x:%02x:%02x:%02x:%02x (%s)\n", w_mac[0], w_mac[1], w_mac[2], w_mac[3], w_mac[4], w_mac[5],
        w_mac_ok ? "LOS nvdata, boot-arg tbwifi_mac" : "none given: locally administered default");
    /* 3 init + passive scan */
    if (w_level >= 4) w_scan_stage();
    if (w_level >= 9) { w_publish(); w_session(); }
out:
    w_wfdma_teardown();
}

static void
w_power_down(const char *why)
{
    int e = 0;
    printf("tb375fc-wifi: power-down (%s) at %llu ms\n", why, b_uptime_ms());
    if (w_wfdma_on) w_wfdma_teardown();
    if (w_mcu_on) {
        w_wf_mcu_off();
        struct w_smc q = w_smc(TBW_SIP_CONN, 24, 0, 3);
        printf("tb375fc-wifi: SMC SUBSYS_STATUS_UPDATE(off, wifi) -> a0=0x%llx\n", q.a0);
    }
    if (w_spm) {
        uint32_t pc = w_r(w_spm, 0xe04);
        if (pc & 1u << 2) e = w_mtcmos_off();
        printf("tb375fc-wifi: mtcmos off: err=0x%x conn_pwr_con 0x%08x -> 0x%08x\n", e, pc, w_r(w_spm, 0xe04));
    }
    if (w_pinmux_on) {
        w_w(w_gpio, 0x480, w_lk_gpio24); w_w(w_gpio, 0x490, w_lk_gpio25);
        w_w(w_io, 0x30, w_lk_io30); w_w(w_io, 0xd0, w_lk_iod0);
        w_pinmux_on = 0;
    }
    w_rf_power_off();
    if (w_pmic_on) {
        /* off order: enables first, then OP_EN, then voltage */
        static const int ord[] = { 0, 3, 1, 4, 5, 2 };
        for (unsigned i = 0; i < 6; i++) {
            int k = ord[i]; uint8_t v = 0;
            if (w_spmi_rd(4, w_ldo_regs[k], &v) == 0 && v != w_ldo_lk[k]) {
                int r = w_spmi_wr(4, w_ldo_regs[k], w_ldo_lk[k]);
                printf("tb375fc-wifi: restore mt6363 0x%x 0x%02x -> 0x%02x r=%d\n", w_ldo_regs[k], v, w_ldo_lk[k], r);
            }
        }
        w_pmic_on = 0;
    }
    w_state("after power-down");
    w_ldo_dump("after power-down");
}

static void
w_run(void)
{
    struct w_smc s; uint8_t dc = 0; uint32_t clk = 0; int r;

    if (!w_spm) {   /* once: tbwifi=8 runs this for every scan */
        w_spm = p_map(TBW_SPM, 0x1000); w_ifr = p_map(TBW_IFR, 0x1000); w_gpio = p_map(TBW_GPIO, 0x1000);
        w_io = p_map(TBW_IOCFG, 0x1000); w_cc = p_map(TBW_CONN_CFG, 0x1000);
    }
    if (!w_spm || !w_ifr || !w_gpio || !w_io || !w_cc || !k_pmif) { printf("tb375fc-wifi: map failed (pmif=%d)\n", k_pmif != 0); return; }
    k_hold = 1; IOSleep(60);   /* keys thread finishes its current SPMI read, then skips */

    /* 0 snapshot */
    w_lk_pwr = w_r(w_spm, 0xe04); w_lk_gpio24 = w_r(w_gpio, 0x480); w_lk_gpio25 = w_r(w_gpio, 0x490);
    w_lk_io30 = w_r(w_io, 0x30); w_lk_iod0 = w_r(w_io, 0xd0);
    for (unsigned i = 0; i < 6; i++) if (w_spmi_rd(4, w_ldo_regs[i], &w_ldo_lk[i])) { printf("tb375fc-wifi: spmi read failed; stop\n"); k_hold = 0; return; }
    w_state("LK state");
    w_ldo_dump("LK state");
    w_rf_snap = 1;
    for (unsigned i = 0; i < 6; i++) if (w_spmi_rd(5, w_rf_regs[i], &w_rf_lk[i])) w_rf_snap = 0;

    /* 1 clock type */
    r = w_spmi_rd(9, 0x7f4, &dc);
    clk = (r == 0 && (dc & 1)) ? 1 : 0;
    if (w_clk_force != 0xff) clk = w_clk_force;
    printf("tb375fc-wifi: mt6685 DCXO_DIGCLK_ELR 0x7f4=0x%02x r=%d -> clock_type=%u (%s)\n", dc, r, clk, clk ? "52M co-TMS" : "26M co-TMS");

    /* 2 SMC path check, INIT_ATF_DATA */
    s = w_smc(0x80000000u, 0, 0, 0);
    printf("tb375fc-wifi: SMCCC_VERSION -> 0x%llx\n", s.a0);
    s = w_smc(TBW_SIP_CONN, 0, 0, clk);
    printf("tb375fc-wifi: SMC INIT_ATF_DATA(platform_config=0, clock=%u) -> a0=0x%llx\n", clk, s.a0);
    if (s.a0 == 0xffffffffffffffffULL) { printf("tb375fc-wifi: SiP call not supported; stop\n"); goto down; }

    /* 3 PMIC */
    w_pmic_on = 1;
    if ((r = w_pmic_bits(0x1f2c, 0x0f, 0x0b))) { printf("tb375fc-wifi: VRFIO18 vosel r=%d\n", r); goto down; }
    if ((r = w_pmic_bits(0x1bd4, 0x80, 0x80))) { printf("tb375fc-wifi: VRFIO18 op_en r=%d\n", r); goto down; }
    if ((r = w_pmic_bits(0x1bcd, 0x03, 0x01))) { printf("tb375fc-wifi: VRFIO18 en r=%d\n", r); goto down; }
    if ((r = w_pmic_bits(0x1d16, 0x80, 0x80))) { printf("tb375fc-wifi: VCN13 op_en r=%d\n", r); goto down; }
    if ((r = w_pmic_bits(0x1d07, 0x03, 0x01))) { printf("tb375fc-wifi: VCN13 en r=%d\n", r); goto down; }
    IOSleep(2);
    if (w_rf_en) {
        if (!w_rf_snap) { printf("tb375fc-wifi: mt6368 snapshot failed; RF rails not touched\n"); }
        else if ((r = w_rf_power_on())) { printf("tb375fc-wifi: VCN33 on r=%d\n", r); goto down; }
        else printf("tb375fc-wifi: mt6368 VCN33_1/VCN33_2 on at 3.3 V\n");
    }
    w_ldo_dump("LDOs on");

    /* 4 pinmux + MTCMOS */
    w_pinmux_on = 1;
    w_m(w_gpio, 0x480, 0x11111111, 0x77777777); w_m(w_gpio, 0x490, 0x111, 0x777);
    w_m(w_io, 0x30, 0x49000, 0x1ff000); w_m(w_io, 0xd0, 0x0, 0xa);
    {
        uint32_t pc = w_r(w_spm, 0xe04);
        int on = (pc & 0xc000000f) == 0xc000000d && !(w_r(w_ifr, 0x1cc) & 1) && !(w_r(w_ifr, 0xc) & (3u << 25));
        if (on) printf("tb375fc-wifi: conn_infra_on already powered and unprotected (LK); MTCMOS on skipped\n");
        else if ((r = w_mtcmos_on())) { printf("tb375fc-wifi: MTCMOS on failed r=%d\n", r); goto down; }
        w_state("powered");
    }

    /* 5 ATF bring-up */
    s = w_smc(TBW_SIP_CONN, 10, 0, 0); printf("tb375fc-wifi: SMC POLLING_CHIPID -> a0=0x%llx a1=0x%llx\n", s.a0, s.a1);
    if (s.a0) goto down;
    printf("tb375fc-wifi: CONN_CFG_IP_VERSION=0x%08x\n", w_r(w_cc, 0x0));
    s = w_smc(TBW_SIP_CONN, 70, 0, 0); printf("tb375fc-wifi: SMC EMI_SET_REMAPPING_REG -> a0=0x%llx\n", s.a0);
    s = w_smc(TBW_SIP_CONN, 11, 0, 0); printf("tb375fc-wifi: SMC D_DIE_CFG -> a0=0x%llx\n", s.a0);
    if (s.a0) goto down;
    s = w_smc(TBW_SIP_CONN, 12, 0, 0); printf("tb375fc-wifi: SMC SPI_MASTER_CFG -> a0=0x%llx\n", s.a0);
    if (s.a0) goto down;
    s = w_smc(TBW_SIP_CONN, 13, 0, 0); printf("tb375fc-wifi: SMC A_DIE_CFG -> a0=0x%llx adie_hw_version=0x%llx\n", s.a0, s.a1);

    if (s.a0) goto down;
    if (w_level >= 2) {
        s = w_smc(TBW_SIP_CONN, 14, 0, 0); printf("tb375fc-wifi: SMC AFE_SW_PATCH -> a0=0x%llx\n", s.a0);
        s = w_smc(TBW_SIP_CONN, 15, 0, 0); printf("tb375fc-wifi: SMC AFE_WBG_CAL -> a0=0x%llx\n", s.a0);
        s = w_smc(TBW_SIP_CONN, 16, 0, 0); printf("tb375fc-wifi: SMC SUBSYS_PLL_INITIAL -> a0=0x%llx\n", s.a0);
        s = w_smc(TBW_SIP_CONN, 24, 1, 3); printf("tb375fc-wifi: SMC SUBSYS_STATUS_UPDATE(on, wifi) -> a0=0x%llx\n", s.a0);
        s = w_smc(TBW_SIP_CONN, 17, 0, 8); printf("tb375fc-wifi: SMC LOW_POWER_SETTING(0 -> wifi) -> a0=0x%llx\n", s.a0);
        r = w_wf_mcu_on();
        printf("tb375fc-wifi: mcu: power-on r=%d\n", r);
        if (!r) IOSleep(200);   /* the ROM idles; a moment for anything it reports */
        printf("tb375fc-wifi: mcu: monflg_out=0x%x romcode_index=0x%x\n", W_RD(0x18060b10), W_RD(0x184c1604));
        if (!r && w_level >= 3) w_fw_start_and_mac();
    }
    /* 6 reads */
    printf("tb375fc-wifi: CONN_CFG 0x00=0x%08x 0x04=0x%08x 0x08=0x%08x 0x10=0x%08x\n", w_r(w_cc, 0), w_r(w_cc, 4), w_r(w_cc, 8), w_r(w_cc, 0x10));
down:
    w_power_down("end of stage 1");
    k_hold = 0;
}


/* ---- tbwifi=8: the station side for HakiOS's sys/hakios.sta.h (drivers/wifi/hakios.sta.c + hakios.apple80211.c, built
 * as CONFIG_HAKIOS_WIFI_STA without ath11k), so wifid / Settings list what a scan hears. Scan only: every scan() is one
 * whole run (power up, FW start, NVRAM, passive scan, full teardown to LK state), inside the window tbwifi_at ..
 * tbwifi_until; join() is refused; en0's transmit drops every frame (nothing is sent). ---- */
#ifdef HAKIOS_WIFI_STA
static unsigned w_sta_scans, w_sta_refused;
static int w_sta_leave(void);
static bool w_radio_on = true;
/* Credentials and auto-join policy belong to the system wifid, not this driver. */
static int
w_control_ctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int action = 0, error = sysctl_handle_int(oidp, &action, 0, req);
    if (!error && req->newptr) {
        if (action == 1 || action == 2) error = hakios_sta_ask_power(action == 2);
        else if (action == 3) {
            lck_mtx_lock(&w_lock);
            if (w_ready && wj_net.linked) {
                wj_leave();
                w_sta_phase = HAKIOS_STA_IDLE;
                hakios_sta_lost(ECONNRESET);
            }
            lck_mtx_unlock(&w_lock);
        } else error = EINVAL;
    }
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, tbwifi_control, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, w_control_ctl, "I", "1 radio off, 2 on, 3 disconnect and reconnect");
static bool w_link_tx(mbuf_t m, size_t len)
{
    if (w_level < 9 || !w_ready || len > HAKIOS_NET_FRAME_MAX) return false;
    uint8_t frame[HAKIOS_NET_FRAME_MAX];
    if (mbuf_copydata(m, 0, len, frame)) return false;
    lck_mtx_lock(&w_lock);
    bool ok = w_ready && wj_net.linked && wj_tx_ethernet(frame, (uint32_t)len);
    lck_mtx_unlock(&w_lock);
    return ok;
}
static struct hakios_net_link w_link = { .name = "MT6897 CONNSYS", .wireless = true, .transmit = w_link_tx };

static uint16_t w_ch_mhz(unsigned ch) { return ch == 14 ? 2484 : ch < 14 ? (uint16_t)(2407 + 5 * ch) : (uint16_t)(5000 + 5 * ch); }

static int w_sta_power(bool on)
{
    if (!on && w_level >= 9) w_sta_leave();
    lck_mtx_lock(&w_lock);
    w_radio_on = on;
    w_sta_phase = on ? HAKIOS_STA_IDLE : HAKIOS_STA_OFF;
    lck_mtx_unlock(&w_lock);
    printf("tb375fc-wifi: sta: power %s\n", on ? "on" : "off");
    return 0;
}

static int
w_sta_scan(const struct hakios_sta_scan *what)
{
    uint64_t now = b_uptime_ms();
    if (w_level >= 9) {
        lck_mtx_lock(&w_lock);
        int error = EBUSY;
        if (w_ready && w_radio_on && !tb_stopping && (!w_until || now / 1000 + 22 < w_until)) {
            bool connected = wj_net.linked;
            if (!connected) w_sta_phase = HAKIOS_STA_SCANNING;
            w_sta_scans++;
            error = w_scan_radio("scan-settings", what, connected);
            w_publish();
            w_sta_phase = wj_net.linked ? HAKIOS_STA_JOINED : HAKIOS_STA_IDLE;
            printf("tb375fc-wifi: sta: system scan %u result=%d networks=%u linked=%u\n",
                w_sta_scans, error, w_pub_n, wj_net.linked);
        }
        lck_mtx_unlock(&w_lock);
        return error;
    }
    if (w_pub_ms && now - w_pub_ms < 20000) return 0;              /* fresh enough: what the last one heard */
    if (now / 1000 < w_at || (w_until && now / 1000 > w_until)) {
        if (w_sta_refused++ < 8) printf("tb375fc-wifi: sta: scan asked at %llus, outside the window %u..%us; %s\n", now / 1000, w_at, w_until,
            w_pub_n ? "last results kept" : "refused");
        return w_pub_n ? 0 : EBUSY;
    }
    w_sta_phase = HAKIOS_STA_SCANNING;
    w_sta_scans++;
    printf("tb375fc-wifi: sta: scan %u at %llus (wifid)\n", w_sta_scans, now / 1000);
    w_heard_n = 0;
    w_run();                                                       /* ends with the full power-down, every time */
    w_publish();
    unsigned n = w_pub_n;
    w_sta_phase = HAKIOS_STA_IDLE;
    printf("tb375fc-wifi: sta: scan %u done at %llus: %u networks for wifid\n", w_sta_scans, w_pub_ms / 1000, n);
    return 0;
}


static void w_publish(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < w_heard_n && n < W_BSS_MOST; i++) {
        const struct w_bss *b = &w_heard[i]; struct hakios_sta_bss *o = &w_pub[n++];
        bzero(o, sizeof(*o));
        memcpy(o->bssid, b->bssid, 6);
        o->ssid_length = b->ssid_len; memcpy(o->ssid, b->ssid, b->ssid_len);
        o->frequency = w_ch_mhz(b->ch); o->rssi = b->rssi; o->beacon_interval = b->bi; o->capability = b->cap;
        o->elements_length = w_heard_ie_len[i]; memcpy(o->elements, w_heard_ie[i], w_heard_ie_len[i]);
    }
    w_pub_n = n; w_pub_ms = b_uptime_ms();
}
static uint8_t w_usb_pmk[32];
static uint32_t w_usb_pmk_mask;
static char w_join_ssid[33];

/* USB provisioning is optional after the device-side service has saved the key in Data. */
static int
tbwifi_pmk_word(uint16_t index, uint16_t value)
{
    int error = EBUSY;
    lck_mtx_lock(&w_lock);
    if (w_level >= 9 && w_ready && !tb_stopping && (!w_until || b_uptime_ms() / 1000 + 20 < w_until)) {
        error = 0;
        if (index < 16) {
            if (index == 0) { bzero(w_usb_pmk, sizeof(w_usb_pmk)); w_usb_pmk_mask = 0; }
            w_usb_pmk[2 * index] = value; w_usb_pmk[2 * index + 1] = value >> 8;
            w_usb_pmk_mask |= 1u << index;
        } else if (index == 0x100 && w_usb_pmk_mask == 0xffff) {
            uint16_t sum = 0;
            for (unsigned i = 0; i < 16; i++) sum += w_usb_pmk[2 * i] | w_usb_pmk[2 * i + 1] << 8;
            if (sum != value || !w_join_ssid[0]) error = EINVAL;
            else {
                struct hakios_sta_join join = { 0 };
                join.ssid_length = (uint8_t)strlen(w_join_ssid);
                memcpy(join.ssid, w_join_ssid, join.ssid_length);
                join.security = HAKIOS_STA_WPA2_PSK;
                memcpy(join.pmk, w_usb_pmk, sizeof(join.pmk));
                w_last_error = 0;
                error = hakios_sta_ask_join(&join);
                bzero(&join, sizeof(join));
            }
            bzero(w_usb_pmk, sizeof(w_usb_pmk)); w_usb_pmk_mask = 0;
        } else error = EINVAL;
    }
    lck_mtx_unlock(&w_lock);
    return error;
}
static void tbwifi_usb_status(char *out, size_t room)
{
    snprintf(out, room, "ready=%d phase=%d error=%d txfree=%u", w_ready, w_sta_phase, w_last_error, w_tx0_free);
}
static int
w_status_ctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char out[128];
    tbwifi_usb_status(out, sizeof(out));
    return sysctl_handle_string(oidp, out, sizeof(out), req);
}
static uint32_t w_poll_ms = 2;
static uint32_t w_user_stop = 0;
SYSCTL_UINT(_kern, OID_AUTO, tbwifi_poll_ms, CTLFLAG_RW | CTLFLAG_LOCKED,
    &w_poll_ms, 0, "Wi-Fi session poll interval ms");
SYSCTL_UINT(_kern, OID_AUTO, tbwifi_stop, CTLFLAG_RW | CTLFLAG_LOCKED,
    &w_user_stop, 0, "Stop Wi-Fi session and power down CONNSYS");
SYSCTL_PROC(_kern, OID_AUTO, tbwifi_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, w_status_ctl, "A", "Station session status");

static void
w_session(void)
{
    w_ready = 1; w_sta_phase = HAKIOS_STA_IDLE;
    k_hold = 0;
    printf("tb375fc-wifi: session READY at %llus until %us, %u BSS\n", b_uptime_ms() / 1000, w_until, w_pub_n);
    uint64_t report_at = b_uptime_ms();
    while (w_scan_busy || (!tb_stopping && !w_user_stop && (!w_until || b_uptime_ms() / 1000 < w_until))) {
        if (w_scan_busy) {
            lck_mtx_unlock(&w_lock); IOSleep(2); lck_mtx_lock(&w_lock);
            continue;
        }
        (void)wj_pump(0xff, 0xff, NULL, 0);
        if (b_uptime_ms() - report_at >= 10000) {
            printf("tb375fc-wifi: live joined=%u keyed=%u rx-ether=%u tx=%u dropped=%u txfree=%u rx-didx=%u/%u/%u/%u\n",
                wj_net.joined, wj_net.keyed, wj_rx_ethernets, wj_tx_frames, wj_tx_dropped, w_tx0_free,
                W_RD(WFD + 0x50c), W_RD(WFD + 0x51c), W_RD(WFD + 0x52c), W_RD(WFD + 0x53c));
            report_at = b_uptime_ms();
        }
        if (w_beacon_lost && wj_net.linked) {
            w_beacon_lost = false;
            wj_leave(); hakios_sta_lost(ETIMEDOUT);
        }
        if (!wj_net.linked && w_sta_phase == HAKIOS_STA_JOINED) w_sta_phase = HAKIOS_STA_IDLE;
        uint32_t wms = w_poll_ms ? w_poll_ms : 2;
        if (!tb_display_awake && tb_lpm_quiet && wms < 50) wms = 50;
        lck_mtx_unlock(&w_lock); IOSleep(wms); lck_mtx_lock(&w_lock);
    }
    w_ready = 0; wj_leave(); hakios_net_link_state(false);
    w_sta_phase = HAKIOS_STA_OFF;
    bzero(&wj_net, sizeof(wj_net)); bzero(w_usb_pmk, sizeof(w_usb_pmk)); w_usb_pmk_mask = 0;
    bzero(w_cmdbuf, sizeof(w_cmdbuf)); bzero(w_frame, sizeof(w_frame));
    k_hold = 1; IOSleep(60);
    printf("tb375fc-wifi: session closed at %llus, txfree=%u, keys cleared\n", b_uptime_ms() / 1000, w_tx0_free);
}

static void
w_sta_heard(void (*each)(const struct hakios_sta_bss *bss, void *context), void *context)
{
    uint64_t now = b_uptime_ms();
    for (unsigned i = 0; i < w_pub_n; i++) { w_pub[i].age_ms = (uint32_t)(now - w_pub_ms); each(&w_pub[i], context); }
}

static int w_sta_join(const struct hakios_sta_join *what)
{
    if (w_level < 9) return EOPNOTSUPP;
    lck_mtx_lock(&w_lock);
    int error = EBUSY;
    if (w_ready && !tb_stopping && (!w_until || b_uptime_ms() / 1000 + 15 < w_until)) {
        wj_leave();
        w_sta_phase = HAKIOS_STA_JOINING;
        w_beacon_lost = false;
        error = wj_join(what);
        w_sta_phase = error ? HAKIOS_STA_IDLE : HAKIOS_STA_JOINED;
        if (error) { wj_leave(); bzero(&wj_net, sizeof(wj_net)); }
    }
    w_last_error = error;
    printf("tb375fc-wifi: sta: join result=%d at %llus\n", error, b_uptime_ms() / 1000);
    lck_mtx_unlock(&w_lock);
    return error;
}
static int w_sta_leave(void)
{
    lck_mtx_lock(&w_lock);
    if (w_ready) wj_leave();
    bzero(&wj_net, sizeof(wj_net));
    w_sta_phase = HAKIOS_STA_IDLE;
    lck_mtx_unlock(&w_lock);
    return 0;
}
static void w_sta_state(struct hakios_sta_state *st)
{
    bzero(st, sizeof(*st)); st->phase = (enum hakios_sta_phase)w_sta_phase;
    st->last_error = w_last_error;
    if (w_sta_phase == HAKIOS_STA_JOINED) st->bss = wj_net.bss;
}

static unsigned
w_sta_channels(struct hakios_sta_channel *c, unsigned most)
{
    static const uint8_t chs[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 36, 40, 44, 48, 52, 56, 60, 64, 149, 153, 157, 161, 165 };
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof(chs) && n < most; i++, n++) {
        c[n].frequency = w_ch_mhz(chs[i]);
        c[n].flags = HAKIOS_STA_CHANNEL_PASSIVE | ((chs[i] >= 52 && chs[i] <= 64) ? HAKIOS_STA_CHANNEL_RADAR : 0);
    }
    return n;
}

static struct hakios_sta_ops w_sta_ops = {
    .power = w_sta_power, .scan = w_sta_scan, .heard = w_sta_heard, .join = w_sta_join, .leave = w_sta_leave,
    .state = w_sta_state, .channels = w_sta_channels,
};

static void
w_sta_attach(void)
{
    if (tb_resident) w_until = 0;
    PE_parse_boot_argn("tbwifi_until", &w_until, sizeof(w_until));
    PE_parse_boot_arg_str("tbwifi_ssid", w_join_ssid, sizeof(w_join_ssid));
    memcpy(w_link.address, w_mac, 6); memcpy(w_sta_ops.address, w_mac, 6);
    bool ok = hakios_net_attach(&w_link);
    hakios_sta_attach(&w_sta_ops);
    printf("tb375fc-wifi: sta: en0 %s, station attached; window %us..%us, mode=%u\n",
        ok ? "attached (a radio)" : "NOT attached", w_at, w_until, w_level);
    if (w_level >= 9) printf("tb375fc-wifi: system Wi-Fi: live scans, Settings joins, system credentials/auto-join\n");
}
#else
static void w_sta_attach(void) { printf("tb375fc-wifi: tbwifi>=8 needs CONFIG_HAKIOS_WIFI_STA\n"); }
static int tbwifi_pmk_word(__unused uint16_t index, __unused uint16_t value) { return EOPNOTSUPP; }
static void tbwifi_usb_status(char *out, size_t room) { snprintf(out, room, "ready=0 phase=0 error=%d txfree=0", EOPNOTSUPP); }
#endif

static volatile int w_worker;
static void
w_thread_run(__unused void *a, __unused wait_result_t w)
{
    while (!tb_stopping && b_uptime_ms() / 1000 < w_at) IOSleep(500);
    if (tb_stopping) return;
    printf("tb375fc-wifi: stage 1 start at %llus\n", b_uptime_ms() / 1000);
    lck_mtx_lock(&w_lock);
    w_run();
    lck_mtx_unlock(&w_lock);
    printf("tb375fc-wifi: stage 1 done at %llus\n", b_uptime_ms() / 1000);
}

static void
w_thread(void *p, wait_result_t w)
{
    w_thread_run(p, w);
    w_worker = 0;
}
static void
tbwifi_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbwifi", &w_level, sizeof(w_level));
    PE_parse_boot_argn("tbwifi_at", &w_at, sizeof(w_at));
    PE_parse_boot_argn("tbwifi_clk", &w_clk_force, sizeof(w_clk_force));
    PE_parse_boot_argn("tbwifi_rf", &w_rf_en, sizeof(w_rf_en));
    PE_parse_boot_argn("tbwifi_channel", &w_join_channel, sizeof(w_join_channel));
    if (w_join_channel > 196) w_join_channel = 0;
    {
        char m[16] = { 0 };
        static const uint8_t def[6] = { 0x02, 0x54, 0x42, 0x37, 0x35, 0x01 };
        memcpy(w_mac, def, 6);
        if (PE_parse_boot_arg_str("tbwifi_mac", m, sizeof(m)) && strlen(m) == 12) {
            uint8_t t[6]; int ok = 1;
            for (int i = 0; i < 12; i++) {
                char ch = m[i]; int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
                if (v < 0) { ok = 0; break; }
                if (i & 1) t[i / 2] |= (uint8_t)v; else t[i / 2] = (uint8_t)(v << 4);
            }
            if (ok && !(t[0] & 1)) { memcpy(w_mac, t, 6); w_mac_ok = 1; }
        }
    }
    if (!w_level) return;
    if (w_at < 40) w_at = 40;
    if (w_at > 240) w_at = 240;
    if (w_level >= 8) { w_sta_attach(); if (w_level == 8) return; }                  /* runs only when wifid asks for a scan */
    w_worker = 1;
    if (kernel_thread_start(w_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
    else w_worker = 0;
}
