/*
 * TB375FC SoC LPM / SPM / PMIC / UFS diagnostic & EL3 CPU_PM control (MT6897).
 * References (work/references/mtk-kernel-modules-6.1):
 *   drivers/misc/mediatek/lpm/inc/lpm_module.h (MTK_SIP_MTK_LPM_CONTROL = 0xc2000507)
 *   drivers/misc/mediatek/lpm/modules/platform/v1/lpm_plat.c (VALIDATE_PWR_STATE_CTRL)
 *   drivers/misc/mediatek/lpm/modules/debug/v2/lpm_dbg_logger.c (RES_USAGE, HWCG, PERI_REQ, RC_DUMP_PLL)
 *   work/references/buntos-TB375FC patch 0054 (SPM 0x1c001000 PWR_CON map & HWV 0x10321410)
 */
#include <sys/sysctl.h>

#define LPM_SMC_FUNC            0xc2000507ULL
#define LPM_SMC_ACT_SET         (1ULL << 0)
#define LPM_SMC_ACT_CLR         (1ULL << 1)
#define LPM_SMC_ACT_GET         (1ULL << 2)
#define LPM_UID(user, uid)      (0xDA000000ULL | (((uint64_t)(user) & 0xffULL) << 16) | ((uint64_t)(uid) & 0xffffULL))

/* user=0: cpu_pm */
#define LPM_CPUPM_VALIDATE      LPM_UID(0, 5)
#define LPM_CPUPM_CTRL          LPM_UID(0, 6)   /* val1: 0=BUCK_MODE, 1=ARMPLL_MODE */

/* user=1: spm_dbg */
#define LPM_SPM_IDLE_CNT        LPM_UID(1, 1)
#define LPM_SPM_RC_SWITCH       LPM_UID(1, 5)
#define LPM_SPM_RC_CNT          LPM_UID(1, 6)
#define LPM_SPM_COND_CHECK      LPM_UID(1, 7)
#define LPM_SPM_COND_BLOCK      LPM_UID(1, 8)
#define LPM_SPM_BLOCK_DETAIL    LPM_UID(1, 10)
#define LPM_SPM_RES_NUM         LPM_UID(1, 11)
#define LPM_SPM_RES_USAGE       LPM_UID(1, 13)
#define LPM_SPM_RES_USER_NUM    LPM_UID(1, 14)
#define LPM_SPM_RES_USER_NAME   LPM_UID(1, 16)
#define LPM_SPM_RC_DUMP_PLL     LPM_UID(1, 25)
#define LPM_SPM_HWCG_NUM        LPM_UID(1, 26)
#define LPM_SPM_HWCG_STATUS     LPM_UID(1, 27)
#define LPM_SPM_PERI_REQ_NUM    LPM_UID(1, 36)
#define LPM_SPM_PERI_REQ_STA    LPM_UID(1, 37)
#define LPM_SPM_PERI_REQ_RAW    LPM_UID(1, 41)
#define LPM_SPM_IDLE_PWR_STAT   LPM_UID(1, 42)
#define LPM_SPM_LP_REQ_STAT     LPM_UID(1, 44)

static vm_offset_t lpm_spm, lpm_hwv, lpm_hwv0, lpm_ufs;
static vm_offset_t lpm_perao, lpm_pextp, lpm_ufsao, lpm_ufspdn, lpm_ifr, lpm_vlp;
static char lpm_buf[4096];
static int lpm_validated;
static uint32_t lpm_gate_mask;
static int lpm_cg_saved;
static uint32_t lpm_lk_perao[3], lpm_lk_pextp, lpm_lk_hwv_p0;
static uint32_t lpm_pd_off_mask;

SYSCTL_UINT(_kern, OID_AUTO, tbcpuacct_ms, CTLFLAG_RW | CTLFLAG_LOCKED,
    (uint32_t *)&tbcpuacct_ms, 0, "tb375fc-cpuacct sample sleep interval ms");

static void
lpm_w32(vm_offset_t b, uint32_t o, uint32_t v)
{
    *(volatile uint32_t *)(b + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void
lpm_m32(vm_offset_t b, uint32_t o, uint32_t set, uint32_t clr)
{
    uint32_t v = (p_r32(b, o) & ~clr) | set;
    lpm_w32(b, o, v);
}

static int
lpm_poll32(vm_offset_t b, uint32_t o, uint32_t mask, uint32_t want, unsigned us_max)
{
    for (unsigned i = 0; i <= us_max; i += 10) {
        if ((p_r32(b, o) & mask) == want) return 0;
        delay(10);
    }
    return -1;
}

static void
lpm_map_all(void)
{
    if (!lpm_spm) lpm_spm = ml_io_map(0x1c001000ULL, 0x1000);
    if (!lpm_hwv) lpm_hwv = ml_io_map(0x10321000ULL, 0x1000);
    if (!lpm_hwv0) lpm_hwv0 = ml_io_map(0x10320000ULL, 0x1000);
    if (!lpm_ufs) lpm_ufs = ml_io_map(0x112b0000ULL, 0x1000);
    if (!lpm_perao) lpm_perao = ml_io_map(0x11036000ULL, 0x1000);
    if (!lpm_pextp) lpm_pextp = ml_io_map(0x112e0000ULL, 0x1000);
    if (!lpm_ufsao) lpm_ufsao = ml_io_map(0x112b8000ULL, 0x1000);
    if (!lpm_ufspdn) lpm_ufspdn = ml_io_map(0x112bb000ULL, 0x1000);
    if (!lpm_ifr) lpm_ifr = ml_io_map(0x1002c000ULL, 0x1000);
    if (!lpm_vlp) lpm_vlp = ml_io_map(0x1c00c000ULL, 0x1000);
}

struct lpm_bp { uint8_t is_vlp; uint16_t set_o, clr_o, sta_o; uint32_t mask; };
struct lpm_pd_desc {
    const char *name;
    uint16_t ctl_o;
    uint32_t sram_bit, sram_ack;
    uint8_t sram_iso, sram_inv;
    uint8_t nbp;
    struct lpm_bp bp[5];
};

/* Exact MT6897 domain tables from work/references/buntos-TB375FC patch 0054 */
static const struct lpm_pd_desc lpm_pds[] = {
    [0] = { "pextp-mac0", 0xe18, 1u << 8, 1u << 12, 0, 0, 1, {
        { 1, 0x234, 0x238, 0x240, 1u << 10 },
    } },
    [1] = { "pextp-phy0", 0xe20, 0, 0, 0, 0, 1, {
        { 1, 0x234, 0x238, 0x240, 1u << 12 },
    } },
    [2] = { "audio", 0xe2c, 1u << 8, 1u << 12, 0, 0, 1, {
        { 0, 0x0e4, 0x0e8, 0x0ec, 1u << 6 },
    } },
    [3] = { "adsp-top", 0xe30, 1u << 9, 1u << 13, 1, 1, 5, {
        { 1, 0x214, 0x218, 0x220, 0x0087c000u },
        { 0, 0x024, 0x028, 0x02c, 1u << 14 },
        { 1, 0x214, 0x218, 0x220, 0x02600000u },
        { 1, 0x234, 0x238, 0x240, 0x017fe000u },
        { 0, 0x004, 0x008, 0x00c, 0x60000000u },
    } },
    [4] = { "adsp-ao", 0xe38, 0, 0, 0, 0, 4, {
        { 1, 0x234, 0x238, 0x240, 0x01c00000u },
        { 0, 0x024, 0x028, 0x02c, 1u << 14 },
        { 0, 0x004, 0x008, 0x00c, 0x60000000u },
        { 0, 0x804, 0x808, 0x80c, 1u << 15 },
    } },
    [5] = { "mm-proc", 0xeb0, 1u << 9, 1u << 13, 1, 1, 4, {
        { 1, 0x214, 0x218, 0x220, 1u << 11 },
        { 0, 0x224, 0x228, 0x22c, 1u << 12 },
        { 1, 0x214, 0x218, 0x220, 1u << 12 },
        { 0, 0x224, 0x228, 0x22c, 1u << 15 },
    } },
};

static volatile int tb_vcp_active;

static int
lpm_pd_off(int idx)
{
    const struct lpm_pd_desc *d = &lpm_pds[idx];
    if (!lpm_spm || !lpm_ifr || !lpm_vlp) return -1;
    if (idx == 5 && tb_vcp_active) {
        printf("tb375fc-lpm: pd mm-proc skip OFF (VCP active)\n");
        return 0;
    }
    uint32_t before = p_r32(lpm_spm, d->ctl_o);
    if ((before & 0xc0000000u) == 0) return 0; /* already off */
    lpm_m32(lpm_spm, 0x000, 0x0b160001u, 0xffff0001u);
    for (unsigned i = 0; i < d->nbp; i++) {
        vm_offset_t b = d->bp[i].is_vlp ? lpm_vlp : lpm_ifr;
        lpm_w32(b, d->bp[i].set_o, d->bp[i].mask);
        if (lpm_poll32(b, d->bp[i].sta_o, d->bp[i].mask, d->bp[i].mask, 5000)) {
            printf("tb375fc-lpm: pd %s bp[%u] off timeout sta=0x%08x\n", d->name, i, p_r32(b, d->bp[i].sta_o));
            return -2;
        }
    }
    if (d->sram_bit) {
        if (d->sram_iso) {
            lpm_m32(lpm_spm, d->ctl_o, 1u << 5, 0); delay(1);
            lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 6);
        }
        if (d->sram_inv) {
            lpm_m32(lpm_spm, d->ctl_o, 0, d->sram_bit);
            if (lpm_poll32(lpm_spm, d->ctl_o, d->sram_ack, 0, 5000)) {
                printf("tb375fc-lpm: pd %s sram_inv off timeout ctl=0x%08x\n", d->name, p_r32(lpm_spm, d->ctl_o));
                return -3;
            }
        } else {
            lpm_m32(lpm_spm, d->ctl_o, d->sram_bit, 0);
            if (lpm_poll32(lpm_spm, d->ctl_o, d->sram_ack, d->sram_ack, 5000)) {
                printf("tb375fc-lpm: pd %s sram off timeout ctl=0x%08x\n", d->name, p_r32(lpm_spm, d->ctl_o));
                return -3;
            }
        }
    }
    lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 0);            /* RST_B=0 */
    lpm_m32(lpm_spm, d->ctl_o, 1u << 1, 0);            /* ISO=1 */
    lpm_m32(lpm_spm, d->ctl_o, 1u << 4, 0);            /* CLK_DIS=1 */
    lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 3);            /* PWR_ON_2ND=0 */
    lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 2);            /* PWR_ON=0 */
    int r = lpm_poll32(lpm_spm, d->ctl_o, 0xc0000000u, 0, 5000);
    lpm_pd_off_mask |= (1u << idx);
    printf("tb375fc-lpm: pd %s OFF r=%d ctl 0x%08x -> 0x%08x\n", d->name, r, before, p_r32(lpm_spm, d->ctl_o));
    return r;
}

static int
lpm_pd_on(int idx)
{
    const struct lpm_pd_desc *d = &lpm_pds[idx];
    if (!lpm_spm || !lpm_ifr || !lpm_vlp) return -1;
    if (!(lpm_pd_off_mask & (1u << idx))) return 0;
    uint32_t before = p_r32(lpm_spm, d->ctl_o);
    lpm_m32(lpm_spm, 0x000, 0x0b160001u, 0xffff0001u);
    lpm_m32(lpm_spm, d->ctl_o, 1u << 2, 0);
    if (lpm_poll32(lpm_spm, d->ctl_o, 1u << 30, 1u << 30, 5000)) return -1;
    lpm_m32(lpm_spm, d->ctl_o, 1u << 3, 0);
    if (lpm_poll32(lpm_spm, d->ctl_o, 1u << 31, 1u << 31, 5000)) return -2;
    lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 4);
    lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 1);
    lpm_m32(lpm_spm, d->ctl_o, 1u << 0, 0);
    if (d->sram_bit) {
        if (d->sram_inv) {
            lpm_m32(lpm_spm, d->ctl_o, d->sram_bit, 0);
            (void)lpm_poll32(lpm_spm, d->ctl_o, d->sram_ack, d->sram_ack, 5000);
        } else {
            lpm_m32(lpm_spm, d->ctl_o, 0, d->sram_bit);
            (void)lpm_poll32(lpm_spm, d->ctl_o, d->sram_ack, 0, 5000);
        }
        if (d->sram_iso) {
            lpm_m32(lpm_spm, d->ctl_o, 1u << 6, 0); delay(1);
            lpm_m32(lpm_spm, d->ctl_o, 0, 1u << 5);
        }
    }
    for (int i = (int)d->nbp - 1; i >= 0; i--) {
        vm_offset_t b = d->bp[i].is_vlp ? lpm_vlp : lpm_ifr;
        lpm_w32(b, d->bp[i].clr_o, d->bp[i].mask);
    }
    lpm_pd_off_mask &= ~(1u << idx);
    printf("tb375fc-lpm: pd %s ON ctl 0x%08x -> 0x%08x\n", d->name, before, p_r32(lpm_spm, d->ctl_o));
    return 0;
}

static void
lpm_apply_gate(uint32_t mask)
{
    lpm_map_all();
    if (!lpm_cg_saved && lpm_perao && lpm_pextp && lpm_hwv) {
        lpm_lk_perao[0] = p_r32(lpm_perao, 0x10);
        lpm_lk_perao[1] = p_r32(lpm_perao, 0x14);
        lpm_lk_perao[2] = p_r32(lpm_perao, 0x18);
        lpm_lk_pextp = p_r32(lpm_pextp, 0x14);
        lpm_lk_hwv_p0 = p_r32(lpm_hwv, 0xc3c);
        lpm_cg_saved = 1;
        printf("tb375fc-lpm: saved LK cg perao=%08x/%08x/%08x pextp=%08x hwv_p0=%08x\n",
            lpm_lk_perao[0], lpm_lk_perao[1], lpm_lk_perao[2], lpm_lk_pextp, lpm_lk_hwv_p0);
    }
    /* Power domains ON before un-gating clocks if clearing bits */
    if (!(mask & 0x20)) (void)lpm_pd_on(5);
    if (!(mask & 0x10)) { (void)lpm_pd_on(4); (void)lpm_pd_on(3); }
    if (!(mask & 0x08)) (void)lpm_pd_on(2);
    if (!(mask & 0x04)) { (void)lpm_pd_on(1); (void)lpm_pd_on(0); }

    /* Power domains OFF BEFORE gating their subsys clocks (pextp-mac0 needs pextpcfg_ao clk for SRAM ack!) */
    if (lpm_cg_saved && lpm_perao && lpm_pextp) {
        if (mask & 0x04) {
            lpm_w32(lpm_pextp, 0x1c, 0x0000003fu); /* ensure pextp clks on while powering off mac0 */
            (void)lpm_pd_off(0);
            (void)lpm_pd_off(1);
        }
        if ((mask & 0x08) && !a_worker && !mic_active) {
            lpm_w32(lpm_perao, 0x38, 0x00000007u); /* ensure audio clks on while powering off audio */
            (void)lpm_pd_off(2);
        }
    } else {
        if (mask & 0x04) { (void)lpm_pd_off(0); (void)lpm_pd_off(1); }
        if ((mask & 0x08) && !a_worker && !mic_active) (void)lpm_pd_off(2);
    }
    if (mask & 0x10) { (void)lpm_pd_off(3); (void)lpm_pd_off(4); }
    if (mask & 0x20) (void)lpm_pd_off(5);

    /* Clocks */
    if (lpm_cg_saved && lpm_perao && lpm_pextp) {
        if (mask & 0x01) {
            /* PERAO0: gate UART0..3(0..3), PWM(4..9), DISP_PWM0/1(10..11), SPI0,1,3..7(12,13,15..19); keep SPI2(14) */
            lpm_w32(lpm_perao, 0x24, 0x000fbfffu);
            /* HWV DISP_PWM0/1 (bits 10..11): vote clear */
            if (lpm_hwv0) lpm_w32(lpm_hwv0, 0x07c, 0x00000c00u);
            /* PERAO1: gate DMA_BCLK(1) + MSDC1/2(10..15); keep SSUSB(4) */
            lpm_w32(lpm_perao, 0x2c, 0x0000fc02u);
            /* PERAO2: gate AUDIO_SLV/MST/INTBUS(0..2) if audio/mic not active */
            if (!a_worker && !mic_active) lpm_w32(lpm_perao, 0x34, 0x00000007u);
            /* PEXTPCFG_AO: gate PCIe0 clocks(0..5) */
            lpm_w32(lpm_pextp, 0x18, 0x0000003fu);
        } else {
            /* restore LK un-gated bits */
            uint32_t u0 = (~lpm_lk_perao[0]) & 0x000fffffu;
            uint32_t u1 = (~lpm_lk_perao[1]) & 0x0000fc02u;
            uint32_t u2 = (~lpm_lk_perao[2]) & 0x00000007u;
            uint32_t up = (~lpm_lk_pextp) & 0x0000003fu;
            if (u0) lpm_w32(lpm_perao, 0x28, u0);
            if (lpm_hwv0 && (lpm_lk_hwv_p0 & 0xc00u)) lpm_w32(lpm_hwv0, 0x078, lpm_lk_hwv_p0 & 0xc00u);
            if (u1) lpm_w32(lpm_perao, 0x30, u1);
            if (u2) lpm_w32(lpm_perao, 0x38, u2);
            if (up) lpm_w32(lpm_pextp, 0x1c, up);
        }
        if (mask & 0x02) lpm_w32(lpm_perao, 0x24, 1u << 14);
        else if (!(lpm_lk_perao[0] & (1u << 14))) lpm_w32(lpm_perao, 0x28, 1u << 14);
    }
    lpm_gate_mask = mask;
    printf("tb375fc-lpm: gate=0x%x perao=%08x/%08x/%08x pextp=%08x pwr_sta=%08x/%08x\n",
        mask,
        lpm_perao ? p_r32(lpm_perao, 0x10) : 0,
        lpm_perao ? p_r32(lpm_perao, 0x14) : 0,
        lpm_perao ? p_r32(lpm_perao, 0x18) : 0,
        lpm_pextp ? p_r32(lpm_pextp, 0x14) : 0,
        lpm_spm ? p_r32(lpm_spm, 0xfb0) : 0,
        lpm_spm ? p_r32(lpm_spm, 0xfb8) : 0);
}

static void
tb375fc_lpm_restore(void)
{
    if (lpm_gate_mask || lpm_pd_off_mask) lpm_apply_gate(0);
}

static uint64_t
lpm_smc_call(uint64_t uid, uint64_t act, uint64_t v1, uint64_t v2)
{
    register uint64_t x0 __asm__("x0") = LPM_SMC_FUNC;
    register uint64_t x1 __asm__("x1") = uid;
    register uint64_t x2 __asm__("x2") = act;
    register uint64_t x3 __asm__("x3") = v1;
    register uint64_t x4 __asm__("x4") = v2;
    register uint64_t x5 __asm__("x5") = 0, x6 __asm__("x6") = 0, x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :: "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return x0;
}

static void
lpm_fill(void)
{
    int o = 0, cap = (int)sizeof(lpm_buf);
    lpm_map_all();

    /* 1. EL3 SPM resource requests, PLL/CG/PERI blockers, idle counts */
    uint64_t rnum = lpm_smc_call(LPM_SPM_RES_NUM, LPM_SMC_ACT_GET, 0, 0);
    uint64_t rusage = lpm_smc_call(LPM_SPM_RES_USAGE, LPM_SMC_ACT_GET, (uint64_t)-1LL, 0);
    uint64_t unum = lpm_smc_call(LPM_SPM_RES_USER_NUM, LPM_SMC_ACT_GET, 0, 0);
    uint64_t lpreq = lpm_smc_call(LPM_SPM_LP_REQ_STAT, LPM_SMC_ACT_GET, 0, 0);
    uint64_t pll = lpm_smc_call(LPM_SPM_RC_DUMP_PLL, LPM_SMC_ACT_GET, 0, 0);
    uint64_t buck_m = lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_GET, 0, 0);
    uint64_t pll_m = lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_GET, 1, 0);
    o += snprintf(lpm_buf + o, cap - o,
        "el3: rnum=%llu rusage=0x%llx unum=%llu lpreq=0x%llx pll_blk=0x%llx buck_mode=%llu armpll_mode=%llu val=%d\n",
        rnum, rusage, unum, lpreq, pll, buck_m, pll_m, lpm_validated);

    if (rnum <= 32 && unum <= 32 && rusage) {
        o += snprintf(lpm_buf + o, cap - o, "res_blk:");
        for (uint64_t i = 0; i < rnum && o < cap - 64; i++) {
            if (!(rusage & (1ULL << i))) continue;
            uint64_t pu = lpm_smc_call(LPM_SPM_RES_USAGE, LPM_SMC_ACT_GET, i, 0);
            o += snprintf(lpm_buf + o, cap - o, " r%llu=0x%llx(", i, pu);
            for (uint64_t j = 0; j < unum && o < cap - 32; j++) {
                if (!(pu & (1ULL << j))) continue;
                uint32_t nm = (uint32_t)lpm_smc_call(LPM_SPM_RES_USER_NAME, LPM_SMC_ACT_GET, j, 0);
                char s[5] = { (char)(nm & 0xff), (char)((nm >> 8) & 0xff), (char)((nm >> 16) & 0xff), (char)((nm >> 24) & 0xff), 0 };
                for (int k = 0; k < 4; k++) if (s[k] < 0x20 || s[k] > 0x7e) s[k] = '_';
                o += snprintf(lpm_buf + o, cap - o, "%s,", s);
            }
            o += snprintf(lpm_buf + o, cap - o, ")");
        }
        o += snprintf(lpm_buf + o, cap - o, "\n");
    }

    uint64_t hnum = lpm_smc_call(LPM_SPM_HWCG_NUM, LPM_SMC_ACT_GET, 0, 0);
    uint64_t pnum = lpm_smc_call(LPM_SPM_PERI_REQ_NUM, LPM_SMC_ACT_GET, 0, 0);
    o += snprintf(lpm_buf + o, cap - o, "hwcg(%llu):", hnum);
    for (uint64_t i = 0; i < hnum && i < 32 && o < cap - 32; i++) {
        uint64_t st = lpm_smc_call(LPM_SPM_HWCG_STATUS, LPM_SMC_ACT_GET, 0, i);
        if (st) o += snprintf(lpm_buf + o, cap - o, " [%llu]=0x%llx", i, st);
    }
    o += snprintf(lpm_buf + o, cap - o, "\nperi(%llu):", pnum);
    for (uint64_t i = 0; i < pnum && i < 32 && o < cap - 48; i++) {
        uint64_t st = lpm_smc_call(LPM_SPM_PERI_REQ_STA, LPM_SMC_ACT_GET, 0, i);
        uint64_t rw = lpm_smc_call(LPM_SPM_PERI_REQ_RAW, LPM_SMC_ACT_GET, 0, i);
        if (st || rw) o += snprintf(lpm_buf + o, cap - o, " [%llu]=0x%llx/raw=0x%llx", i, st, rw);
    }
    o += snprintf(lpm_buf + o, cap - o, "\nblk_cg:");
    for (uint64_t i = 1; i <= 16 && o < cap - 32; i++) {
        uint64_t bc = lpm_smc_call(LPM_SPM_BLOCK_DETAIL, LPM_SMC_ACT_GET, 0, i);
        if (bc) o += snprintf(lpm_buf + o, cap - o, " [%llu]=0x%llx", i, bc);
    }
    o += snprintf(lpm_buf + o, cap - o, "\nidle_cnt: %llu/%llu/%llu/%llu | sys_stat(AP/26M/VC): %llu:%llu / %llu:%llu / %llu:%llu\n",
        lpm_smc_call(LPM_SPM_IDLE_CNT, LPM_SMC_ACT_GET, 0, 0),
        lpm_smc_call(LPM_SPM_IDLE_CNT, LPM_SMC_ACT_GET, 1, 0),
        lpm_smc_call(LPM_SPM_IDLE_CNT, LPM_SMC_ACT_GET, 2, 0),
        lpm_smc_call(LPM_SPM_IDLE_CNT, LPM_SMC_ACT_GET, 3, 0),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 0, 0),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 0, 1),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 1, 0),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 1, 1),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 2, 0),
        lpm_smc_call(LPM_SPM_IDLE_PWR_STAT, LPM_SMC_ACT_GET, 2, 1));
    o += snprintf(lpm_buf + o, cap - o, "rc(sw/cnt/blk):");
    for (uint64_t r = 0; r < 5 && o < cap - 48; r++) {
        uint64_t sw = lpm_smc_call(LPM_SPM_RC_SWITCH, LPM_SMC_ACT_GET, r, 0);
        uint64_t cn = lpm_smc_call(LPM_SPM_RC_CNT, LPM_SMC_ACT_GET, r, 0);
        uint64_t bk = lpm_smc_call(LPM_SPM_COND_BLOCK, LPM_SMC_ACT_GET, r, 0);
        o += snprintf(lpm_buf + o, cap - o, " [%llu]=0x%llx/%llu/0x%llx", r, sw, cn, bk);
    }
    o += snprintf(lpm_buf + o, cap - o, "\n");

    /* 2. SPM hardware power domains + HWV */
    if (lpm_spm) {
        o += snprintf(lpm_buf + o, cap - o,
            "spm: sta=0x%08x/0x%08x xpu=0x%08x iso=0x%08x mfg0=0x%08x hwv_en=0x%08x hwv_sta=0x%08x\non_dom:",
            p_r32(lpm_spm, 0xfb0), p_r32(lpm_spm, 0xfb4), p_r32(lpm_spm, 0xfc0),
            p_r32(lpm_spm, 0xfa4), p_r32(lpm_spm, 0xf00),
            lpm_hwv ? p_r32(lpm_hwv, 0x410) : 0, lpm_hwv ? p_r32(lpm_hwv, 0x46c) : 0);
        for (uint32_t off = 0xe00; off <= 0xf04 && o < cap - 24; off += 4) {
            uint32_t v = p_r32(lpm_spm, off);
            if (v & 0x0c) o += snprintf(lpm_buf + o, cap - o, " %03x=%08x", off, v);
        }
        o += snprintf(lpm_buf + o, cap - o, "\n");
    }

    /* 3. PMIC GPU/VSRAM rails over SPMI */
    if (k_pmif && !tb_stopping) {
        uint8_t vg = 0xee, vgv = 0xee, vs = 0xee, vsv = 0xee;
        int held = k_hold; k_hold = 1; if (!held) IOSleep(40);
        w_spmi_rd(5, 0x240, &vg); w_spmi_rd(5, 0x24e, &vgv);
        w_spmi_rd(4, 0x243, &vs); w_spmi_rd(4, 0x259, &vsv);
        if (!held) k_hold = 0;
        o += snprintf(lpm_buf + o, cap - o,
            "pmic: mt6368_buck_en=0x%02x vgpu_vosel=0x%02x mt6363_vsram_en=0x%02x vsram_mdfe_vosel=0x%02x\n",
            vg, vgv, vs, vsv);
    }

    /* 4. UFS host state + peripheral clock gates */
    int ufs_on = (!lpm_spm || (p_r32(lpm_spm, 0xfb0) & 0x10u)) &&
                 (!lpm_ufspdn || (p_r32(lpm_ufspdn, 0x04) & 1u) == 0);
    if (lpm_ufs && ufs_on) {
        o += snprintf(lpm_buf + o, cap - o,
            "ufs: hce=0x%x hcs=0x%x ahit=0x%x is=0x%x dbr=0x%x\n",
            p_r32(lpm_ufs, 0x34), p_r32(lpm_ufs, 0x30), p_r32(lpm_ufs, 0x18),
            p_r32(lpm_ufs, 0x20), p_r32(lpm_ufs, 0x58));
    } else {
        o += snprintf(lpm_buf + o, cap - o, "ufs: powered/gated off\n");
    }
    o += snprintf(lpm_buf + o, cap - o,
        "cg: gate=0x%x pd_off=0x%x perao=%08x/%08x/%08x pextp=%08x ufs=%08x/%08x hwv_p0=%08x spm_msb=%08x\n",
        lpm_gate_mask, lpm_pd_off_mask,
        lpm_perao ? p_r32(lpm_perao, 0x10) : 0,
        lpm_perao ? p_r32(lpm_perao, 0x14) : 0,
        lpm_perao ? p_r32(lpm_perao, 0x18) : 0,
        lpm_pextp ? p_r32(lpm_pextp, 0x14) : 0,
        lpm_ufsao ? p_r32(lpm_ufsao, 0x04) : 0,
        lpm_ufspdn ? p_r32(lpm_ufspdn, 0x04) : 0,
        lpm_hwv ? p_r32(lpm_hwv, 0xc3c) : 0,
        lpm_spm ? p_r32(lpm_spm, 0xfb8) : 0);
}

static int
lpm_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    lpm_fill();
    return SYSCTL_OUT(req, lpm_buf, strlen(lpm_buf) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tblpm, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, lpm_status_sysctl, "A", "MT6897 EL3 LPM/SPM/PMIC/UFS diagnostics");

static int
lpm_validate_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = lpm_validated;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (tb_stopping) return ENXIO;
    uint64_t ret = lpm_smc_call(LPM_CPUPM_VALIDATE, LPM_SMC_ACT_SET, 0, 0);
    lpm_validated = value;
    printf("tb375fc-lpm: VALIDATE_PWR_STATE_CTRL(%d) -> ret=0x%llx\n", value, ret);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tblpm_validate, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, lpm_validate_sysctl, "I", "Call EL3 VALIDATE_PWR_STATE_CTRL");

static int
lpm_pmctrl_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = 0;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (tb_stopping) return ENXIO;
    uint64_t bm = (uint64_t)(value & 3), am = (uint64_t)((value >> 4) & 3);
    uint64_t r0 = lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 0, bm);
    uint64_t r1 = lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 1, am);
    printf("tb375fc-lpm: CPU_PM_CTRL buck=%llu(ret=0x%llx) armpll=%llu(ret=0x%llx)\n", bm, r0, am, r1);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tblpm_pmctrl, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, lpm_pmctrl_sysctl, "I", "Set EL3 CPU_PM_CTRL: low2=buck_mode, bits4..5=armpll_mode");

static int
lpm_gate_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    uint32_t value = lpm_gate_mask;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (tb_stopping) return ENXIO;
    lpm_apply_gate(value & 0x3fu);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tblpm_gate, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, lpm_gate_sysctl, "I", "Gate unused LK clocks & SPM domains (0x01=peri,0x02=spi2,0x04=pextp,0x08=aud,0x10=adsp,0x20=mmproc)");

extern int tb375fc_ufs_auto_hib_set(int level) __attribute__((weak));
extern void tb375fc_ufs_set_awake(int awake) __attribute__((weak));

static uint32_t lpm_auto = 1, lpm_auto_at_ms = 65000;
static volatile int lpm_auto_active, lpm_worker;
static int lpm_event;

static void
lpm_wake_thread(int awake)
{
    (void)awake;
    thread_wakeup((event_t)&lpm_event);
}

static void
lpm_set_profile(int awake)
{
    if (awake) {
        /* Plain WFI while display is awake: eliminates PSCI CPU_SUSPEND wakeup/GIC-reinit jitter
         * during touch/scroll without affecting active-screen power (docs/performance.md). */
        (void)psci_deep_idle_set(0, 0, 0);
        lpm_apply_gate(0x3du); /* 6 SPM domains OFF + unused peri/pextp gated; keep SPI2 for touch */
        tb375fc_dvfsrc_set_sleep(0);
        if (tb375fc_ufs_set_awake) tb375fc_ufs_set_awake(1);
    } else {
        if (tb375fc_ufs_set_awake) tb375fc_ufs_set_awake(0);
        lpm_apply_gate(0x3fu); /* also gate SPI2 (touch_thread skips SPI2 polling while locked) */
        tb375fc_dvfsrc_set_sleep(1);
        (void)psci_deep_idle_set(di_bsd_mask, di_bsd_param, di_bsd_min_us);
    }
}

static void
lpm_auto_enable(void)
{
    int awake = tb_display_awake;
    printf("tb375fc-lpm: auto LPM enabling at %llus (awake=%d)\n", b_uptime_ms() / 1000, awake);
    d_gov = 1;
    if (tb375fc_ufs_auto_hib_set) (void)tb375fc_ufs_auto_hib_set(3);
    (void)lpm_smc_call(LPM_CPUPM_VALIDATE, LPM_SMC_ACT_SET, 0, 0);
    lpm_validated = 1;
    (void)lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 0, 2); /* buck_mode=2 */
    (void)lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 1, 2); /* armpll_mode=2 */
    di_bsd_mask = 0xff;
    di_bsd_param = 0x020100ffu;
    di_bsd_min_us = 3000;
    m_auto_suspend = 1;
    tb_lpm_quiet = 1;
    lpm_set_profile(awake);
    lpm_auto_active = 1;
    delay(2000);
    ds_disp_diag("post-lpm");
    printf("tb375fc-lpm: auto LPM active (dvfs_gov=1 ufs=3 idle_lock=0xff/sys-vcore awake=%d pmctrl=0x22 mali_auto=1 gate=0x%x)\n",
        awake, lpm_gate_mask);
}

static void
lpm_auto_disable(void)
{
    printf("tb375fc-lpm: auto LPM disabling at %llus\n", b_uptime_ms() / 1000);
    tb_lpm_quiet = 0;
    tb375fc_dvfsrc_set_sleep(0);
    lpm_apply_gate(0);
    m_auto_suspend = 0;
    if (m_suspended) (void)mali_resume();
    di_bsd_mask = 0;
    (void)psci_deep_idle_set(0, 0, 0);
    (void)lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 0, 0);
    (void)lpm_smc_call(LPM_CPUPM_CTRL, LPM_SMC_ACT_SET, 1, 0);
    if (tb375fc_ufs_auto_hib_set) (void)tb375fc_ufs_auto_hib_set(0);
    d_gov = 0;
    for (int d = 0; d < 3 && d_active; d++) { d_load[d] = 0; d_apply(d); }
    lpm_auto_active = 0;
    printf("tb375fc-lpm: auto LPM disabled (restored to active baseline)\n");
}

static int
lpm_auto_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = (int)lpm_auto;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > 1) return EINVAL;
    if (tb_stopping) return ENXIO;
    lpm_auto = (uint32_t)value;
    thread_wakeup((event_t)&lpm_event);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tblpm_auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, lpm_auto_sysctl, "I", "Automatic SoC+GPU low-power management (0=off, 1=on)");

static void
lpm_thread(__unused void *a, __unused wait_result_t w)
{
    int last_awake = -1;
    while (!tb_stopping) {
        if (b_uptime_ms() >= lpm_auto_at_ms && (!bl_mode || bl_ready || b_uptime_ms() >= lpm_auto_at_ms + 15000))
            break;
        assert_wait_timeout((event_t)&lpm_event, THREAD_UNINT, 500, NSEC_PER_MSEC);
        thread_block(THREAD_CONTINUE_NULL);
    }
    while (!tb_stopping) {
        if (lpm_auto && !lpm_auto_active) {
            lpm_auto_enable();
            last_awake = tb_display_awake;
        } else if (!lpm_auto && lpm_auto_active) {
            lpm_auto_disable();
            last_awake = -1;
        } else if (lpm_auto_active) {
            int awake = tb_display_awake;
            if (awake != last_awake) {
                lpm_set_profile(awake);
                last_awake = awake;
            }
        }
        assert_wait_timeout((event_t)&lpm_event, THREAD_UNINT, 500, NSEC_PER_MSEC);
        thread_block(THREAD_CONTINUE_NULL);
    }
    tb_lpm_quiet = 0;
    lpm_auto_active = 0;
    lpm_worker = 0;
}

static void
tblpm_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tblpm_auto", &lpm_auto, sizeof(lpm_auto));
    PE_parse_boot_argn("tblpm_auto_ms", &lpm_auto_at_ms, sizeof(lpm_auto_at_ms));
    tb_awake_hook = lpm_wake_thread;
    lpm_worker = 1;
    if (kernel_thread_start_priority(lpm_thread, NULL, MAXPRI_KERNEL - 3, &th) == KERN_SUCCESS) thread_deallocate(th);
    else lpm_worker = 0;
    printf("tb375fc-lpm: worker started (auto=%u at=%ums)\n", lpm_auto, lpm_auto_at_ms);
}
