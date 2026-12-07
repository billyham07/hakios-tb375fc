/* MT6685 RTC boot-time UTC, TB375FC (SPMI SID 9, RTC base 0x580).
 * Reference: MediaTek rtc-mt6685.c::__mtk_rtc_read_time(), rtc.h/registers.h;
 * hakios-xaga pmif-shared.c for SWINF2 command/ack ordering.
 * Run synchronously before USB, keys, Wi-Fi or GPU workers start: this is the
 * sole owner of AP SWINF2 here. No runtime PMIF accesses or shutdown work.
 * Calendar/alarm/oscillator configuration is unchanged; only latch RELOAD and
 * WRTGR are written, with the vendor MCLK/32K gate sequence restored on exit.
 * tbrtc=0 disables boot-time RTC; kern.tbrtc reports the boot observation.
 */
#include <sys/sysctl.h>

#define TBR_PMIF       0x1cc04000u
#define TBR_BASE       0x580u
#define TBR_CKPDN      0x514u
#define TBR_CKPDN_SET  0x515u
#define TBR_CKPDN_CLR  0x516u
#define TBR_CLOCKS     0x30u
#define TBR_BBPU       (TBR_BASE + 0x08u)
#define TBR_TC_SEC     (TBR_BASE + 0x12u)
#define TBR_WRTGR      (TBR_BASE + 0x42u)

static vm_offset_t r_pmif;
static uint32_t r_writes;
static char r_status[256] = "not read";
SYSCTL_STRING(_kern, OID_AUTO, tbrtc, CTLFLAG_RD, r_status, sizeof(r_status), "MT6685 RTC status");

static uint32_t r_rd(uint32_t off) { return *(volatile uint32_t *)(r_pmif + off); }
static void r_wr(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(r_pmif + off) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int
r_wait(unsigned state)
{
    uint64_t end = b_uptime_ms() + 5;
    for (unsigned polls = 0; polls < 10000; polls++) {
        uint32_t sta = r_rd(0x8a8);
        if (sta & (1u << 18)) return -1;
        if (((sta >> 1) & 7) == state) return 0;
        if (b_uptime_ms() >= end) break;
        delay(1);
    }
    return -1;
}

/* One or two little-endian bytes, not two independent writes to RTC_BBPU. */
static int
r_xfer(uint16_t addr, unsigned bytes, int write, uint16_t *value)
{
    if (r_wait(0)) goto fail;
    if (write) r_wr(0x884, *value);
    r_wr(0x880, (3u << 30) | (write ? 1u << 29 : 0) | (9u << 24) |
        ((bytes - 1) << 16) | addr);
    if (r_wait(write ? 0 : 6)) goto fail;
    if (!write) {
        *value = (uint16_t)r_rd(0x894);
        if (bytes == 1) *value &= 0xff;
        r_wr(0x8a4, 1);
        if (r_wait(0)) goto fail;
    }
    return 0;
fail:
    printf("tb375fc-rtc: %s sid9 reg=0x%x bytes=%u sta=0x%x\n",
        write ? "write failed" : "read failed", addr, bytes, r_rd(0x8a8));
    if (((r_rd(0x8a8) >> 1) & 7) == 6) r_wr(0x8a4, 1);
    return -1;
}

static int r_read(uint16_t addr, unsigned bytes, uint16_t *value) { return r_xfer(addr, bytes, 0, value); }
static int r_write(uint16_t addr, unsigned bytes, uint16_t value) { return r_xfer(addr, bytes, 1, &value); }

static int
r_latch(void)
{
    uint16_t bbpu;
    if (r_read(TBR_BBPU, 2, &bbpu) ||
        r_write(TBR_BBPU, 2, bbpu | 0x4300u | (1u << 5)) ||
        r_write(TBR_WRTGR, 2, 1)) return -1;
    uint64_t end = b_uptime_ms() + 1000;
    do {
        if (r_read(TBR_BBPU, 2, &bbpu)) return -1;
        if (!(bbpu & (1u << 6))) return 0;
        delay(10);
    } while (b_uptime_ms() < end);
    printf("tb375fc-rtc: BBPU busy timeout 0x%04x\n", bbpu);
    return -1;
}

static int r_leap(unsigned y) { return !(y % 4) && ((y % 100) || !(y % 400)); }

static void
tbrtc_start(void)
{
    uint32_t on = 1;
    uint16_t gates = 0, after = 0, tc[7] = { 0 }, sec = 0;
    int bad = 0, restore = 0, stable = 0;
    static const uint8_t mask[7] = { 0x3f, 0x3f, 0x1f, 0x1f, 7, 0xf, 0x7f };
    static const uint8_t month_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    PE_parse_boot_argn("tbrtc", &on, sizeof(on));
    if (!on) { strlcpy(r_status, "disabled", sizeof(r_status)); return; }
    r_pmif = ml_io_map(TBR_PMIF, 0x1000);
    if (!r_pmif) { strlcpy(r_status, "PMIF map failed", sizeof(r_status)); return; }
    /* Retire a stale completed word, as the vendor PMIF idle recovery does. */
    if (((r_rd(0x8a8) >> 1) & 7) == 6) r_wr(0x8a4, 1);
    if (r_read(TBR_CKPDN, 1, &gates)) goto fail;
    restore = 1;
    for (unsigned attempt = 0; attempt < 3 && !stable; attempt++) {
        bad = r_write(TBR_CKPDN_CLR, 1, TBR_CLOCKS);
        delay(1000);
        if (!bad) bad = r_latch();
        /* Restore the gate bits that were set at entry, not all clocks. */
        if (r_write(TBR_CKPDN_SET, 1, gates & TBR_CLOCKS)) bad = 1;
        delay(1000);
        if (bad) break;
        for (unsigned i = 0; i < 7 && !bad; i++) {
            bad = r_read(TBR_TC_SEC + i * 2, 2, &tc[i]);
            tc[i] &= mask[i];
        }
        if (!bad) bad = r_read(TBR_TC_SEC, 2, &sec);
        if (bad) break;
        stable = (sec & 0x3f) >= tc[0]; /* vendor rollover retry */
    }
    if (r_read(TBR_CKPDN, 1, &after) || ((gates ^ after) & TBR_CLOCKS)) bad = 1;
    printf("tb375fc-rtc: sid9 base=0x580 gates=0x%02x->0x%02x tc=%u,%u,%u,%u,%u,%u,%u stable=%d\n",
        gates, after, tc[0], tc[1], tc[2], tc[3], tc[4], tc[5], tc[6], stable);
    if (bad || !stable) goto fail;
    unsigned year = 1968 + tc[6], month = tc[5], day = tc[3];
    if (year < 1970 || month < 1 || month > 12 || day < 1 ||
        day > month_days[month - 1] + (month == 2 && r_leap(year)) ||
        tc[0] > 59 || tc[1] > 59 || tc[2] > 23) goto fail;
    uint64_t days = 0;
    for (unsigned y = 1970; y < year; y++) days += 365 + r_leap(y);
    for (unsigned m = 1; m < month; m++) days += month_days[m - 1] + (m == 2 && r_leap(year));
    days += day - 1;
    clock_sec_t epoch = (clock_sec_t)(days * 86400 + tc[2] * 3600 + tc[1] * 60 + tc[0]);
    clock_sec_t old, now; clock_usec_t us;
    clock_get_calendar_microtime(&old, &us);
    clock_set_calendar_microtime(epoch, 0);
    clock_get_calendar_microtime(&now, &us);
    snprintf(r_status, sizeof(r_status), "UTC %04u-%02u-%02uT%02u:%02u:%02uZ epoch=%llu uptime_ms=%llu previous=%llu calendar=%llu gates=0x%02x restored",
        year, month, day, tc[2], tc[1], tc[0], (uint64_t)epoch, b_uptime_ms(), (uint64_t)old, (uint64_t)now, gates);
    printf("tb375fc-rtc: %s\n", r_status);
    return;
fail:
    if (restore) {
        r_write(TBR_CKPDN_CLR, 1, TBR_CLOCKS & ~gates);
        r_write(TBR_CKPDN_SET, 1, TBR_CLOCKS & gates);
    }
    strlcpy(r_status, "read failed; boot clock unchanged", sizeof(r_status));
    printf("tb375fc-rtc: %s\n", r_status);
}

/* Write UTC epoch to MT6685 hardware RTC (reference: buntOS 0113 mt6685_rtc_set_time).
 * Shares AP SWINF2 via k_hold CAS lock; verifies readback before releasing. */
static int
tbrtc_write_epoch(clock_sec_t epoch)
{
    static const uint8_t month_days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    static const uint8_t mask[7] = { 0x3f, 0x3f, 0x1f, 0x1f, 7, 0xf, 0x7f };
    if (!r_pmif || tb_stopping) return ENXIO;
    if (epoch < 1704067200LL || epoch >= 3976224000LL) return EINVAL;

    uint64_t rem = (uint64_t)epoch;
    unsigned sec = (unsigned)(rem % 60); rem /= 60;
    unsigned min = (unsigned)(rem % 60); rem /= 60;
    unsigned hour = (unsigned)(rem % 24); rem /= 24;
    unsigned year = 1970;
    while (rem >= (uint64_t)(365 + r_leap(year))) {
        rem -= (uint64_t)(365 + r_leap(year));
        year++;
    }
    unsigned month = 1;
    while (month <= 12) {
        unsigned md = month_days[month - 1] + (month == 2 && r_leap(year));
        if (rem < md) break;
        rem -= md;
        month++;
    }
    unsigned day = (unsigned)rem + 1;
    unsigned yea_reg = year - 1968;

    int got = 0;
    for (int tries = 0; tries < 200; tries++) {
        if (__sync_bool_compare_and_swap(&k_hold, 0, 1)) { got = 1; break; }
        IOSleep(5);
    }
    if (!got) return EBUSY;
    IOSleep(10); /* let keys poller finish any in-flight SWINF2 access */

    uint16_t gates = 0, bbpu = 0, tc[7] = { 0 };
    int err = EIO, restore = 0, verified = 0;
    clock_sec_t have = 0;

    if (((r_rd(0x8a8) >> 1) & 7) == 6) r_wr(0x8a4, 1);
    if (r_read(TBR_CKPDN, 1, &gates)) goto out;
    restore = 1;
    if (r_write(TBR_CKPDN_CLR, 1, TBR_CLOCKS)) goto out;
    delay(1000);

    if (r_write(TBR_TC_SEC + 0, 2, (uint16_t)sec) ||
        r_write(TBR_TC_SEC + 2, 2, (uint16_t)min) ||
        r_write(TBR_TC_SEC + 4, 2, (uint16_t)hour) ||
        r_write(TBR_TC_SEC + 6, 2, (uint16_t)day) ||
        r_write(TBR_TC_SEC + 10, 2, (uint16_t)month) ||
        r_write(TBR_TC_SEC + 12, 2, (uint16_t)yea_reg) ||
        r_write(TBR_WRTGR, 2, 1)) goto out;

    uint64_t end = b_uptime_ms() + 1000;
    int busy_ok = 0;
    do {
        if (r_read(TBR_BBPU, 2, &bbpu)) goto out;
        if (!(bbpu & (1u << 6))) { busy_ok = 1; break; }
        delay(10);
    } while (b_uptime_ms() < end);
    if (!busy_ok) goto out;

    for (unsigned attempt = 0; attempt < 4 && !verified; attempt++) {
        if (attempt) IOSleep(50);
        if (r_latch()) break;
        int bad = 0;
        for (unsigned i = 0; i < 7 && !bad; i++) {
            bad = r_read(TBR_TC_SEC + i * 2, 2, &tc[i]);
            tc[i] &= mask[i];
        }
        if (bad) break;
        unsigned ry = 1968 + tc[6], rm = tc[5], rd = tc[3];
        if (ry >= 1970 && rm >= 1 && rm <= 12 && rd >= 1 && rd <= 31 && tc[0] <= 59 && tc[1] <= 59 && tc[2] <= 23) {
            uint64_t d = 0;
            for (unsigned y = 1970; y < ry; y++) d += 365 + r_leap(y);
            for (unsigned m = 1; m < rm; m++) d += month_days[m - 1] + (m == 2 && r_leap(ry));
            d += rd - 1;
            have = (clock_sec_t)(d * 86400 + tc[2] * 3600 + tc[1] * 60 + tc[0]);
            if (have >= epoch && have - epoch <= 3) verified = 1;
        }
    }
    err = verified ? 0 : EIO;
out:
    if (restore) {
        (void)r_write(TBR_CKPDN_SET, 1, gates & TBR_CLOCKS);
        delay(1000);
    }
    __sync_lock_release(&k_hold);
    if (!err) {
        r_writes++;
        snprintf(r_status, sizeof(r_status),
            "UTC %04u-%02u-%02uT%02u:%02u:%02uZ written=%llu verified=%llu writes=%u",
            year, month, day, hour, min, sec, (unsigned long long)epoch, (unsigned long long)have, r_writes);
        printf("tb375fc-rtc: %s\n", r_status);
    } else {
        printf("tb375fc-rtc: writeback failed err=%d want=%llu have=%llu bbpu=0x%04x\n",
            err, (unsigned long long)epoch, (unsigned long long)have, bbpu);
    }
    return err;
}

static int
tbrtc_sync_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)r_writes;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (!err && req->newptr && val != 0) {
        clock_sec_t now = 0;
        clock_usec_t us = 0;
        clock_get_calendar_microtime(&now, &us);
        err = tbrtc_write_epoch(now);
    }
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbrtc_sync, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbrtc_sync_sysctl, "I", "Write current calendar UTC to MT6685 hardware RTC (read: write count)");
