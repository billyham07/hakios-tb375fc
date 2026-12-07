/*
 * TB375FC battery: the MM8013 fuel gauge (i2c-7, address 0x55, LOS: /sys/class/power_supply/battery_mm8013)
 * read over the MT6897 I2C controller at 0x11d02000 (and whether a charger is there from the MT6375 at
 * i2c-5 0x11f01000 / 0x34, also read-only) ("mediatek,mt6897-i2c", regs_v2, slave_addr_ver 1,
 * FIFO 16 bytes; reference: work/references/mtk-kernel-modules-6.1/drivers/i2c/busses/i2c-mt65xx.c), and
 * handed to HakiosBattery (iokit/Kernel/hakios.battery.cpp) as an IOPMPowerSource: status bar battery,
 * Settings > Battery.
 *
 * READ-ONLY on the gauge: only WRRD transactions (one register byte written, two bytes read), FIFO mode,
 * no DMA, interrupt mask 0 (polled; the SPI is never enabled: rtclock-return contract). The controller is
 * used only if LK left it configured (TIMING != 0); its timing/clock registers are not touched. Polling
 * stops at tbbatt_until (default 320 s; 0 in resident mode), or on orderly-return shutdown.
 *
 * Boot-args: tbbatt=0 off, 1 controller registers only, 2 also one gauge read + register dump,
 * 3 (default) also the power source, refreshed every tbbatt_ms (default 20000).
 * tbchg=0 keeps LK's charger state; 1 (default) applies the charge policy;
 * 2 temporarily isolates USB input for battery-only power measurements.
 * Included from hakios.tb375fc_wdt.c (like tb375fc_usb_probe.h).
 */
#include <sys/hakios.input.h>

#define TBB_I2C_PHYS   0x11d02000u      /* i2c-7: MM8013 gauge at 0x55 */
#define TBB_ADDR       0x55u
#define TBC_I2C_PHYS   0x11f01000u      /* i2c-5: MT6375 charger, PMU bank at 0x34 (regs 0x1xx) */
#define TBC_ADDR       0x34u
#define I_DATA   0x00
#define I_SLAVE  0x04
#define I_IMASK  0x08
#define I_ISTAT  0x0c
#define I_CTRL   0x10
#define I_TLEN   0x14
#define I_TACLEN 0x18
#define I_DELAY  0x1c
#define I_TIMING 0x20
#define I_START  0x24
#define I_EXT    0x28
#define I_LTIM   0x2c
#define I_HS     0x30
#define I_IOCFG  0x34
#define I_FIFOCLR 0x38
#define I_TLENAUX 0x44
#define I_CLKDIV 0x48
#define I_SLAVE1 0x94
#define I_FIFOST 0xf4
#define IS_COMP  (1u << 0)
#define IS_ACKERR (1u << 1)
#define IS_HSNACK (1u << 2)
#define IS_ARB   (1u << 3)
#define IC_RS    (1u << 1)
#define IC_DMA   (1u << 2)
#define IC_DIRCHG (1u << 4)
#define IC_DMAACK (1u << 8)
#define IC_ASYNC (1u << 9)

#include <sys/sysctl.h>

static vm_offset_t b_i2c, b_gauge, b_chg;
static uint8_t b_addr = TBB_ADDR;
static volatile int c_emerg, c_emerg_done, b_last_temp_c100 = 2500, b_last_ma, b_last_mv, b_last_soc;   /* thermal guard: restore LK charger values now, then stop */
static uint32_t b_level = 3, b_ms = 20000, b_until = 320, b_ok, b_err, b_tmo, b_reads;

static int
b_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char out[128];
    int mv = b_last_mv, ma = b_last_ma, t = b_last_temp_c100;
    int mw = (mv * ma) / 1000;
    (void)snprintf(out, sizeof(out), "soc=%d%% mv=%d ma=%d mw=%d temp=%d.%02dC reads=%u",
        b_last_soc, mv, ma, mw, t / 100, t % 100 < 0 ? -(t % 100) : t % 100, b_reads);
    return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbbatt, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, b_sysctl, "A", "Latest MM8013 battery voltage/current/power reading");

static uint16_t b_rd(uint32_t o) { return *(volatile uint16_t *)(b_i2c + o); }
static void b_wr(uint32_t o, uint16_t v) { *(volatile uint16_t *)(b_i2c + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }

static uint64_t
b_uptime_ms(void)
{
    uint64_t t, ns;
    clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns);
    return ns / 1000000;
}

/* one WRRD: write reg, repeated start, read n (<= 16) bytes. 0 ok, -1 NACK/arbitration, -2 timeout */
static int
b_wrrd(uint8_t reg, uint8_t *out, unsigned n)
{
    uint16_t st = 0;
    uint64_t t0;

    b_wr(I_CTRL, (b_rd(I_CTRL) & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC)) | IC_DIRCHG | IC_RS);
    b_wr(I_SLAVE1, b_addr << 1);
    b_wr(I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    b_wr(I_FIFOCLR, 1);
    b_wr(I_IMASK, 0);                         /* polled: never raise the (unattached) SPI */
    b_wr(I_TLEN, 1);
    b_wr(I_TLENAUX, (uint16_t)n);
    b_wr(I_TACLEN, 2);                        /* I2C_WRRD_TRANAC_VALUE */
    *(volatile uint8_t *)(b_i2c + I_DATA) = reg;
    __asm__ volatile("dsb sy" ::: "memory");
    b_wr(I_START, 1);
    t0 = b_uptime_ms();
    for (;;) {
        st = b_rd(I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB))
            break;
        if (b_uptime_ms() - t0 > 20) {
            b_tmo++;
            printf("tb375fc-batt: 0x%02x reg 0x%02x timeout istat=0x%x start=0x%x fifo=0x%x\n", b_addr, reg, st, b_rd(I_START), b_rd(I_FIFOST));
            b_wr(I_FIFOCLR, 1);
            return -2;
        }
        delay(50);
    }
    b_wr(I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) {
        b_err++;
        if (b_err < 8) printf("tb375fc-batt: 0x%02x reg 0x%02x error istat=0x%x\n", b_addr, reg, st);
        b_wr(I_FIFOCLR, 1);
        return -1;
    }
    for (unsigned i = 0; i < n; i++)
        out[i] = *(volatile uint8_t *)(b_i2c + I_DATA);
    b_ok++;
    return 0;
}

/* one register write (MT65xx I2C master write: TRANSFER_LEN 2 = register + value, one transaction).
 * Used only for MT6375 PMU charger registers 0x120/0x122/0x126. */
static int
b_wr1(uint8_t reg, uint8_t val)
{
    uint16_t st = 0;
    uint64_t t0;

    b_wr(I_CTRL, b_rd(I_CTRL) & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC));
    b_wr(I_SLAVE1, b_addr << 1);
    b_wr(I_ISTAT, IS_HSNACK | IS_ACKERR | IS_ARB | IS_COMP | (1u << 9) | (1u << 4));
    b_wr(I_FIFOCLR, 1);
    b_wr(I_IMASK, 0);
    b_wr(I_TLEN, 2);
    b_wr(I_TLENAUX, 0);
    b_wr(I_TACLEN, 1);
    *(volatile uint8_t *)(b_i2c + I_DATA) = reg;
    *(volatile uint8_t *)(b_i2c + I_DATA) = val;
    __asm__ volatile("dsb sy" ::: "memory");
    b_wr(I_START, 1);
    t0 = b_uptime_ms();
    for (;;) {
        st = b_rd(I_ISTAT);
        if (st & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() - t0 > 20) { b_tmo++; b_wr(I_FIFOCLR, 1); printf("tb375fc-batt: write 0x%02x reg 0x%02x timeout\n", b_addr, reg); return -2; }
        delay(50);
    }
    b_wr(I_ISTAT, st);
    if (st & (IS_ACKERR | IS_HSNACK | IS_ARB)) { b_err++; b_wr(I_FIFOCLR, 1); printf("tb375fc-batt: write 0x%02x reg 0x%02x error istat=0x%x\n", b_addr, reg, st); return -1; }
    return 0;
}

static int
b_word(uint8_t reg, int32_t *v, bool sign)
{
    uint8_t b[2];
    int r = b_wrrd(reg, b, 2);
    if (r == 0) *v = sign ? (int32_t)(int16_t)(b[0] | b[1] << 8) : (int32_t)(b[0] | b[1] << 8);
    return r;
}

static void b_use(vm_offset_t base, uint8_t addr) { b_i2c = base; b_addr = addr; }

/* MT6375 (read-only): CHG_STAT0 0x1e0 bit0 power ready (VBUS good), CHG_STAT 0x134 [3:0] IC state,
 * CHG_TOP1 0x120 bit0 CHG_EN bit3 HZ, AICR 0x122, ICHG 0x126 (Linux mt6375-charger.c). -1 if unknown. */
static int b_chg_ok = 1;
static uint32_t b_last_chg = ~0u, b_last_ichg;
static int
b_charger(uint8_t *st0, uint8_t *ic, uint8_t *top1, uint8_t *aicr, uint8_t *ichg)
{
    int r;
    if (!b_chg || !b_chg_ok) return -1;
    b_use(b_chg, TBC_ADDR);
    r = b_wrrd(0xe0, st0, 1) || b_wrrd(0x34, ic, 1) || b_wrrd(0x20, top1, 1) || b_wrrd(0x22, aicr, 1) || b_wrrd(0x26, ichg, 1);
    b_use(b_gauge, TBB_ADDR);
    if (r) { b_chg_ok = 0; printf("tb375fc-batt: charger not answering; gauge only\n"); return -1; }
    return 0;
}

/* MM8013 registers (as Linux's mm8013.c): temperature 0.1 K, voltage mV, flags, full charge mAh,
 * average current mA (signed, > 0 charging), cycle count, state of charge %, design capacity mAh */
static int
b_sample(struct hakios_battery_state *s, uint32_t *flags_out)
{
    int32_t temp, volt, flags, full, cur, cyc, soc, design, rem;
    if (b_word(0x06, &temp, false) || b_word(0x08, &volt, false) || b_word(0x0a, &flags, false) ||
        b_word(0x14, &cur, true) || b_word(0x2c, &soc, false))
        return -1;
    if (b_word(0x0e, &full, false)) full = 0;
    if (b_word(0x2a, &cyc, false)) cyc = 0;
    if (b_word(0x3c, &design, false)) design = 0;
    if (b_word(0x10, &rem, false)) rem = 0;          /* remaining capacity (bq27 layout), mAh */
    if (soc > 100 || volt < 2500 || volt > 5000) return -3;     /* not this register map */
    bzero(s, sizeof(*s));
    s->size = sizeof(*s);
    s->percent_hundredths = soc * 100;
    s->voltage_uv = volt * 1000;
    s->current_ua = cur * 1000;
    s->temperature_hundredths = temp * 10 - 27315;
    s->present = 1;
    /* (no charger IC read: on a charger = taking charge, or full and not discharging) */
    {
        uint8_t st0, ic, top1, aicr, ichg;
        if (b_charger(&st0, &ic, &top1, &aicr, &ichg) == 0) {
            s->external = st0 & 1;
            b_last_chg = (uint32_t)st0 | (uint32_t)ic << 8 | (uint32_t)top1 << 16 | (uint32_t)aicr << 24;
            b_last_ichg = ichg;
        } else {
            /* (no charger reading: on a charger = taking charge, or full and not discharging) */
            s->external = cur > 0 || ((flags & (1 << 9)) && !(flags & 1));
        }
    }
    s->status = (flags & (1 << 9)) && s->external ? 4 : s->external && cur > 0 ? 1 : s->external ? 3 : 2;
    s->charge_uah = rem * 1000; s->full_uah = full * 1000; s->design_uah = design * 1000; s->cycles = cyc;
    *flags_out = (uint32_t)flags;
    return 0;
}

/*
 * Charger policy (tbchg=1, default; tbchg=0 leaves LK's values alone). Approved by the user 2026-11-10; see docs/daily-use.md.
 * - Input limit AICR (0x122[6:0]) to the Type-C current the source advertises on CC (TCPC 0x4e CC_STATUS 0x1d:
 *   Rp default 500 mA, Rp1.5 1500 mA, Rp3.0 3000 mA), capped at 1500 mA. Bit 7 (ILIM_EN) kept as LK left it.
 * - Charge current ICHG (0x126[5:0]) 2000 mA. CV (0x125) left at LK's 4350 mV. Nothing else is written.
 * - Temperature (gauge): below 5 C or above 45 C -> LK's values back; again from 7..43 C.
 * - Like LOS's EU battery protection: CHG_EN (0x120 bit0) off at >= 80 %, on again at <= 75 %.
 * - Every write is read back; a mismatch restores LK's values and stops all charger writes.
 * - Before the thread stops (<= tbbatt_until, before the timed return) LK's values are written back.
 */
static uint32_t c_level = 1, c_max_ma = 1500, c_ichg_ma = 2000;
static uint8_t c_lk_top1, c_lk_aicr, c_lk_ichg, c_have_lk, c_dead, c_applied, c_hot, c_full;

static int
c_set(uint8_t reg, uint8_t val)
{
    uint8_t rb = 0;
    if (c_dead) return -1;
    b_use(b_chg, TBC_ADDR);
    int r = b_wr1(reg, val);
    if (!r) r = b_wrrd(reg, &rb, 1);
    b_use(b_gauge, TBB_ADDR);
    if (r || rb != val) {
        printf("tb375fc-chg: reg 0x1%02x write 0x%02x readback 0x%02x r=%d: restoring LK values, charger writes stopped\n", reg, val, rb, r);
        c_dead = 1;
        b_use(b_chg, TBC_ADDR);
        b_wr1(0x22, c_lk_aicr); b_wr1(0x26, c_lk_ichg); b_wr1(0x20, c_lk_top1);
        b_use(b_gauge, TBB_ADDR);
        return -1;
    }
    return 0;
}

/* Like Lenovo's mt6375_enable_buck(): CHG_TOP1.BUCK_EN is bit 1.
 * Read back only that bit: PP_PG_FLAG can change when the input path opens.
 * This runs on the battery worker, which owns both I2C controllers. */
#define TBC_BUCK_EN (1u << 1)
static int
c_set_buck(bool enable)
{
    uint8_t before = 0, after = 0;
    b_use(b_chg, TBC_ADDR);
    int r = b_wrrd(0x20, &before, 1);
    if (!r) {
        uint8_t want = enable ? before | TBC_BUCK_EN : before & ~TBC_BUCK_EN;
        if (want != before) r = b_wr1(0x20, want);
        if (!r) r = b_wrrd(0x20, &after, 1);
        if (!r && (after & TBC_BUCK_EN) != (want & TBC_BUCK_EN)) r = -1;
    }
    b_use(b_gauge, TBB_ADDR);
    printf("tb375fc-chg: input buck want=%u top1=0x%02x->0x%02x r=%d\n", enable, before, after, r);
    return r;
}

static void
c_restore(const char *why)
{
    if (!c_have_lk || !c_applied) return;
    if (c_level == 2) {
        int r = c_set_buck((c_lk_top1 & TBC_BUCK_EN) != 0);
        if (!r) c_applied = 0;
        printf("tb375fc-chg: input path LK restore (%s) r=%d\n", why, r);
        return;
    }
    if (c_dead) return;
    int r = c_set(0x22, c_lk_aicr) | c_set(0x26, c_lk_ichg) | c_set(0x20, c_lk_top1);
    c_applied = 0;
    printf("tb375fc-chg: LK values restored (%s): aicr=0x%02x ichg=0x%02x top1=0x%02x r=%d\n", why, c_lk_aicr, c_lk_ichg, c_lk_top1, r);
}

static void
c_policy(int soc, int temp_c)
{
    uint8_t top1, aicr, ichg, cc;
    if (!c_level || !b_chg || !b_chg_ok) return;
    if (c_level == 2) {
        if (c_dead || soc < 20 || temp_c < 5 || temp_c > 45) {
            if (!c_dead) printf("tb375fc-chg: input isolation stopped at soc=%d%% temp=%dC\n", soc, temp_c);
            c_dead = 1;
            c_restore("input isolation stopped");
            return;
        }
        if (c_have_lk) return;
        b_use(b_chg, TBC_ADDR);
        int r = b_wrrd(0x20, &c_lk_top1, 1);
        b_use(b_gauge, TBB_ADDR);
        if (r) return;
        c_have_lk = 1;
        c_applied = (c_lk_top1 & TBC_BUCK_EN) != 0;
        if (c_set_buck(false)) {
            c_dead = 1;
            c_restore("input isolate failed");
        }
        return;
    }
    if (c_dead) return;
    if (!c_have_lk) {
        b_use(b_chg, TBC_ADDR);
        int r = b_wrrd(0x20, &top1, 1) || b_wrrd(0x22, &aicr, 1) || b_wrrd(0x26, &ichg, 1);
        b_use(b_gauge, TBB_ADDR);
        if (r) return;
        c_lk_top1 = top1; c_lk_aicr = aicr; c_lk_ichg = ichg; c_have_lk = 1;
        printf("tb375fc-chg: LK values top1=0x%02x aicr=0x%02x ichg=0x%02x\n", top1, aicr, ichg);
    }
    /* source current from CC */
    b_use(b_chg, 0x4e);
    int r = b_wrrd(0x1d, &cc, 1);
    b_use(b_gauge, TBB_ADDR);
    if (r) return;
    unsigned rp = (cc & 3) > ((cc >> 2) & 3) ? (cc & 3) : ((cc >> 2) & 3);
    unsigned ma = rp == 3 ? 3000 : rp == 2 ? 1500 : 500;
    if (ma > c_max_ma) ma = c_max_ma;
    /* temperature hold with hysteresis */
    if (!c_hot && (temp_c < 5 || temp_c > 45)) { c_hot = 1; printf("tb375fc-chg: temperature %d C outside 5..45: LK values\n", temp_c); c_restore("temperature"); }
    else if (c_hot && temp_c >= 7 && temp_c <= 43) { c_hot = 0; printf("tb375fc-chg: temperature %d C back in range\n", temp_c); }
    /* 80 / 75 % protection */
    if (!c_full && soc >= 80) { c_full = 1; printf("tb375fc-chg: soc %d%% >= 80: charging off (LOS EU protection)\n", soc); }
    else if (c_full && soc <= 75) { c_full = 0; printf("tb375fc-chg: soc %d%% <= 75: charging on again\n", soc); }
    if (c_hot) return;
    uint8_t want_aicr = (uint8_t)((c_lk_aicr & 0x80) | (((ma - 100) / 25 + 2) & 0x7f));
    uint8_t want_ichg = (uint8_t)((c_lk_ichg & 0xc0) | (((c_ichg_ma - 300) / 50 + 6) & 0x3f));
    uint8_t want_top1 = c_full ? (uint8_t)(c_lk_top1 & ~1) : (uint8_t)(c_lk_top1 | 1);
    b_use(b_chg, TBC_ADDR);
    r = b_wrrd(0x20, &top1, 1) || b_wrrd(0x22, &aicr, 1) || b_wrrd(0x26, &ichg, 1);
    b_use(b_gauge, TBB_ADDR);
    if (r) return;
    if (aicr == want_aicr && ichg == want_ichg && top1 == want_top1) return;
    c_applied = 1;
    if (aicr != want_aicr && c_set(0x22, want_aicr)) return;
    if (ichg != want_ichg && c_set(0x26, want_ichg)) return;
    if (top1 != want_top1 && c_set(0x20, want_top1)) return;
    printf("tb375fc-chg: applied cc=0x%02x rp=%u -> aicr=0x%02x (%u mA) ichg=0x%02x (%u mA) top1=0x%02x soc=%d%% temp=%dC\n",
        cc, rp, want_aicr, ma, want_ichg, c_ichg_ma, want_top1, soc, temp_c);
}

static volatile int b_worker;
static void
b_thread_run(__unused void *p, __unused wait_result_t w)
{
    struct hakios_battery_state s;
    uint32_t flags = 0, n = 0;

    for (;;) {
        if (tb_stopping || (b_until && b_uptime_ms() / 1000 >= b_until)) {
            c_restore("stop");
            printf("tb375fc-batt: stopped at %llus (before the timed return): reads=%u ok=%u err=%u timeouts=%u\n",
                b_uptime_ms() / 1000, b_reads, b_ok, b_err, b_tmo);
            return;
        }
        b_reads++;
        int r = b_sample(&s, &flags);
        if (r == 0) {
            if (b_level >= 3) hakios_battery_report(&s);
            b_last_temp_c100 = s.temperature_hundredths;
            b_last_ma = s.current_ua / 1000;
            b_last_mv = s.voltage_uv / 1000;
            b_last_soc = s.percent_hundredths / 100;
            c_policy(s.percent_hundredths / 100, s.temperature_hundredths / 100);
            if (!(n++ % 6))
                printf("tb375fc-batt: soc=%d%% %dmV %dmA %d.%02dC flags=0x%04x full=%dmAh design=%dmAh cycles=%d status=%d ext=%d chg(st0,ic,top1,aicr)=0x%08x ichg=0x%x\n",
                    s.percent_hundredths / 100, s.voltage_uv / 1000, s.current_ua / 1000,
                    s.temperature_hundredths / 100, s.temperature_hundredths % 100 < 0 ? -(s.temperature_hundredths % 100) : s.temperature_hundredths % 100,
                    flags, s.full_uah / 1000, s.design_uah / 1000, s.cycles, s.status, s.external, b_last_chg, b_last_ichg);
        } else if (b_err + b_tmo > 20) {
            printf("tb375fc-batt: giving up (err=%u timeouts=%u)\n", b_err, b_tmo);
            c_restore("giving up");
            return;
        }
        if (b_level < 3) { c_restore("level"); return; }
        if (b_until && b_uptime_ms() + b_ms >= (uint64_t)b_until * 1000) {
            c_restore("stop");
            printf("tb375fc-batt: stopped at %llus (next read would pass tbbatt_until=%u): reads=%u ok=%u err=%u timeouts=%u\n",
                b_uptime_ms() / 1000, b_until, b_reads, b_ok, b_err, b_tmo);
            return;
        }
        for (uint32_t slept = 0; slept < b_ms && !c_emerg; slept += 250) IOSleep(250);
        if (c_emerg) {
            c_restore("thermal emergency");
            c_emerg_done = 1;
            printf("tb375fc-batt: stopped for the thermal guard at %llus\n", b_uptime_ms() / 1000);
            return;
        }
    }
}

static void
b_thread(void *p, wait_result_t w)
{
    b_thread_run(p, w);
    b_worker = 0;
}
static void
tbbatt_start(void)
{
    thread_t th;

    PE_parse_boot_argn("tbbatt", &b_level, sizeof(b_level));
    PE_parse_boot_argn("tbbatt_ms", &b_ms, sizeof(b_ms));
    if (tb_resident) b_until = 0;
    PE_parse_boot_argn("tbbatt_until", &b_until, sizeof(b_until));
    PE_parse_boot_argn("tbchg", &c_level, sizeof(c_level));
    PE_parse_boot_argn("tbchg_ma", &c_max_ma, sizeof(c_max_ma));
    if (c_max_ma > 1500) c_max_ma = 1500;     /* the approved cap */
    if (c_max_ma < 500) c_max_ma = 500;
    if (!b_level) return;
    if (b_ms < 2000) b_ms = 2000;
    b_gauge = ml_io_map(TBB_I2C_PHYS, 0x1000);
    if (!b_gauge) { printf("tb375fc-batt: map refused\n"); return; }
    b_use(b_gauge, TBB_ADDR);
    printf("tb375fc-batt: i2c7 timing=0x%x ltiming=0x%x hs=0x%x ext=0x%x clkdiv=0x%x ctrl=0x%x iocfg=0x%x delay=0x%x slave=0x%x slave1=0x%x imask=0x%x istat=0x%x start=0x%x fifo=0x%x\n",
        b_rd(I_TIMING), b_rd(I_LTIM), b_rd(I_HS), b_rd(I_EXT), b_rd(I_CLKDIV), b_rd(I_CTRL), b_rd(I_IOCFG),
        b_rd(I_DELAY), b_rd(I_SLAVE), b_rd(I_SLAVE1), b_rd(I_IMASK), b_rd(I_ISTAT), b_rd(I_START), b_rd(I_FIFOST));
    if (b_level < 2) return;
    if (b_rd(I_TIMING) == 0 || (b_rd(I_START) & 1)) {
        printf("tb375fc-batt: controller not left configured/idle by LK; not using it\n");
        return;
    }
    {   /* one register dump for checking the map against LOS's values */
        char line[256]; unsigned o = 0;
        for (uint8_t r = 0; r < 0x40 && o < sizeof(line) - 8; r += 2) {
            int32_t v;
            if (b_word(r, &v, false)) { o += snprintf(line + o, sizeof(line) - o, " ----"); if (b_tmo) break; }
            else o += snprintf(line + o, sizeof(line) - o, " %04x", v);
        }
        printf("tb375fc-batt: mm8013 words 0x00-0x3e:%s\n", line);
        if (b_tmo || b_ok == 0) { printf("tb375fc-batt: gauge not answering; stopping\n"); return; }
    }
    b_chg = ml_io_map(TBC_I2C_PHYS, 0x1000);
    if (b_chg) {
        b_use(b_chg, TBC_ADDR);
        printf("tb375fc-batt: i2c5 timing=0x%x ltiming=0x%x ext=0x%x clkdiv=0x%x ctrl=0x%x iocfg=0x%x start=0x%x\n",
            b_rd(I_TIMING), b_rd(I_LTIM), b_rd(I_EXT), b_rd(I_CLKDIV), b_rd(I_CTRL), b_rd(I_IOCFG), b_rd(I_START));
        if (b_rd(I_TIMING) == 0 || (b_rd(I_START) & 1)) { b_chg_ok = 0; printf("tb375fc-batt: i2c5 not left configured/idle; gauge only\n"); }
        else {  /* one read-only dump: MT6375 PMU (0x34) charger regs and TCPC (0x4e) TCPCI status, as LK left them */
            static const uint8_t pmu[] = { 0x17, 0x20, 0x21, 0x22, 0x23, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d,
                0x34, 0x50, 0x51, 0xe0, 0xe1 };
            static const uint8_t tc[] = { 0x00, 0x01, 0x02, 0x03, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x70, 0x71, 0x72, 0x73, 0x74 };
            char line[320]; unsigned o = 0; uint8_t v;
            for (unsigned i = 0; i < sizeof(pmu) && o < sizeof(line) - 12; i++)
                o += snprintf(line + o, sizeof(line) - o, b_wrrd(pmu[i], &v, 1) ? " %02x=--" : " %02x=%02x", pmu[i], v);
            printf("tb375fc-batt: mt6375 pmu (LK state):%s\n", line);
            b_use(b_chg, 0x4e); o = 0;
            for (unsigned i = 0; i < sizeof(tc) && o < sizeof(line) - 12; i++)
                o += snprintf(line + o, sizeof(line) - o, b_wrrd(tc[i], &v, 1) ? " %02x=--" : " %02x=%02x", tc[i], v);
            printf("tb375fc-batt: mt6375 tcpc (LK state):%s\n", line);
            b_err = 0;
        }
        b_use(b_gauge, TBB_ADDR);
    }
    b_worker = 1;
    if (kernel_thread_start(b_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
    else b_worker = 0;
}
