/*
 * TB375FC MT6897 SCP SensorHub driver + integer orientation detector.
 *
 * References:
 *   - work/references/ipocos/ios16/kernel-hardware.patch (bsd/dev/hakios.mtk_scp.c,
 *     hakios.mtk_scp_protocol.h): MT6897 RV55 SCP clock/ULPOSC2/SMC bring-up,
 *     mailbox IPI protocol, sensorhub shared memory rings.
 *   - work/references/hakios-xnu-mtk-new (origin/common:drivers/board/orientation_core.h):
 *     integer milli-g low-pass gravity filter and UIDeviceOrientation hysteresis.
 *   - Live TB375FC DT (/proc/device-tree/scp@1c400000, mblock-29-SCP-reserved,
 *     mblock-30-reserve-memory-scp_share + secure-dump-size 0x4c8000): all addresses,
 *     mailbox slot indices, and shared-memory offsets verified identical to MT6897.
 *
 * Boot-args:
 *   tbscp=1       enable SCP bring-up and accelerometer polling (default 1; 0 disables)
 *   tbscp_axes=N  0..3 axis mapping mode from Android sensor frame to Darwin frame (default 0)
 *   tbscp_force=N 0=live sensor, 1..6=force UIDeviceOrientation for testing (default 0)
 *
 * Sysctls:
 *   hw.sensors.hid         (RD int)    1 while publishing orientation/motion to HID
 *   hw.sensors.orientation (RD int)    UIDeviceOrientation 0..6
 *   kern.tbscp_accel       (RD int[4]) {dx_mg, dy_mg, dz_mg, seq} in Darwin milli-g
 *   kern.tbscp_force       (RW int)    0=live, 1..6=force orientation
 *   kern.tbscp_axes        (RW int)    0..3 axis remap mode
 *   kern.tbscp_hid         (RW int)    1=enable HID publishing, 0=disable
 *   kern.tbscp_status      (RD str)    diagnostic state, sensor list, raw/mg/orient
 */
#ifndef TB375FC_SCP_H
#define TB375FC_SCP_H

#include <sys/sysctl.h>
#include <kern/locks.h>

extern void delay(int microseconds);

/* MT6897 / TB375FC verified physical addresses */
#define TBSCP_VLP_CLOCK_PHYS     0x1c013000u
#define TBSCP_INFRA_PHYS         0x10001000u
#define TBSCP_TOP_METER_PHYS     0x10000000u
#define TBSCP_AWAKE_SET          0xb14u
#define TBSCP_AWAKE_CLEAR        0xb18u
#define TBSCP_TCM_PHYS           0x1c400000u
#define TBSCP_TCM_SIZE           0x200000u
#define TBSCP_CLKREG_PHYS        0x1cb21000u
#define TBSCP_SYSTEM_PHYS        0x1cb24000u
#define TBSCP_CFG_PHYS           0x1cb30000u
#define TBSCP_MBOX1_PHYS         0x1cbfc000u
#define TBSCP_MBOX2_PHYS         0x1cbfd000u

#define TBSCP_DVFS_SMC           0xc2000232u
#define TBSCP_CONTROL_SMC        0xc2000528u
#define TBSCP_RESOURCE_REQUEST   1u
#define TBSCP_RESOURCE_26M       1u
#define TBSCP_RESET_RELEASE      3u

#define TBSCP_CLOCK_MASK         0x8fu
#define TBSCP_CLOCK_UPDATE       0x04u
#define TBSCP_CLOCK_STATUS       0x10u
#define TBSCP_CLOCK_SET          0x14u
#define TBSCP_CLOCK_CLEAR        0x18u
#define TBSCP_MBOX_SET           0x100u
#define TBSCP_MBOX_CLEAR         0x10cu

/* Verified against TB375FC live DT send-table / recv-table */
#define TBSCP_LOGGER_RX_WORD     44u
#define TBSCP_LOGGER_RX_PIN      (1u << 22)
#define TBSCP_READY_WORD         50u
#define TBSCP_READY_PIN          (1u << 25)
#define TBSCP_LOGGER_INIT        0x4c4f4701u

#define TBSCP_SENSOR_TX_CTRL_W   10u
#define TBSCP_SENSOR_TX_CTRL_P   (1u << 5)
#define TBSCP_SENSOR_TX_NTFY_W   26u
#define TBSCP_SENSOR_TX_NTFY_P   (1u << 13)
#define TBSCP_SENSOR_RX_CTRL_W   52u
#define TBSCP_SENSOR_RX_CTRL_P   (1u << 26)
#define TBSCP_SENSOR_RX_NTFY_W   54u
#define TBSCP_SENSOR_RX_NTFY_P   (1u << 27)

#define TBSCP_SENSOR_READY       4u
#define TBSCP_SENSOR_LIST_CMD    5u
#define TBSCP_SENSOR_CTRL_SHARE  11u
#define TBSCP_SENSOR_DISABLE     0u
#define TBSCP_SENSOR_ENABLE      1u

#define TBSCP_TYPE_ACCEL         1u
#define TBSCP_TYPE_GYRO          4u
#define TBSCP_TYPE_LIGHT         5u

/* Verified against TB375FC mblock-30 (0x8f000000 + secure-dump 0x4c8000 + scp-mem-tbl) */
#define TBSCP_DATA_PHYS          0x8f592700u
#define TBSCP_DATA_BYTES         0x100000u
#define TBSCP_LOGGER_PHYS        0x8f692700u
#define TBSCP_LOGGER_BYTES       0x180000u
#define TBSCP_SUPER_PHYS         0x8f84f700u
#define TBSCP_LIST_PHYS          0x8f85f700u
#define TBSCP_LIST_BYTES         0x1000u
#define TBSCP_DEBUG_PHYS         0x8f860700u
#define TBSCP_CW_PHYS            0x8f862700u
#define TBSCP_CR_PHYS            0x8f862800u

#define TBSCP_RING_HEADER        16u
#define TBSCP_RECORD_BYTES       36u
#define TBSCP_DATA_CAPACITY      ((TBSCP_DATA_BYTES - TBSCP_RING_HEADER) / TBSCP_RECORD_BYTES * TBSCP_RECORD_BYTES)

/* Darwin UIDeviceOrientation */
enum {
    TB_ORIENT_UNKNOWN              = 0,
    TB_ORIENT_PORTRAIT             = 1,
    TB_ORIENT_PORTRAIT_UPSIDE_DOWN = 2,
    TB_ORIENT_LANDSCAPE_LEFT       = 3,
    TB_ORIENT_LANDSCAPE_RIGHT      = 4,
    TB_ORIENT_FACE_UP              = 5,
    TB_ORIENT_FACE_DOWN            = 6,
};

#define TB_ORIENT_LP_SHIFT       3
#define TB_ORIENT_FLAT_PULL      574
#define TB_ORIENT_FLAT_HOLD      60
#define TB_ORIENT_G_MIN          500
#define TB_ORIENT_G_MAX          1500
#define TB_ORIENT_MARGIN         180

struct tb_orient_detector {
    int32_t gx, gy, gz;
    int current;
    bool primed;
};

static inline void
tb_orient_reset(struct tb_orient_detector *d)
{
    d->gx = d->gy = d->gz = 0;
    d->current = TB_ORIENT_UNKNOWN;
    d->primed = false;
}

static inline int32_t
tb_orient_abs(int32_t v)
{
    return v < 0 ? -v : v;
}

static inline int
tb_orient_update(struct tb_orient_detector *d, int32_t ax, int32_t ay, int32_t az)
{
    int32_t hx, hy, flat_limit;
    int64_t length2;
    int candidate;

    if (ax > TB_ORIENT_G_MAX || ax < -TB_ORIENT_G_MAX ||
        ay > TB_ORIENT_G_MAX || ay < -TB_ORIENT_G_MAX ||
        az > TB_ORIENT_G_MAX || az < -TB_ORIENT_G_MAX) {
        return d->current;
    }
    length2 = (int64_t)ax * ax + (int64_t)ay * ay + (int64_t)az * az;
    if (length2 < (int64_t)TB_ORIENT_G_MIN * TB_ORIENT_G_MIN ||
        length2 > (int64_t)TB_ORIENT_G_MAX * TB_ORIENT_G_MAX) {
        return d->current;
    }
    if (!d->primed) {
        d->gx = ax;
        d->gy = ay;
        d->gz = az;
        d->primed = true;
    } else {
        d->gx += (ax - d->gx) >> TB_ORIENT_LP_SHIFT;
        d->gy += (ay - d->gy) >> TB_ORIENT_LP_SHIFT;
        d->gz += (az - d->gz) >> TB_ORIENT_LP_SHIFT;
    }
    hx = tb_orient_abs(d->gx);
    hy = tb_orient_abs(d->gy);
    flat_limit = TB_ORIENT_FLAT_PULL;
    if (d->current == TB_ORIENT_FACE_UP || d->current == TB_ORIENT_FACE_DOWN) {
        flat_limit += TB_ORIENT_FLAT_HOLD;
    } else if (d->current != TB_ORIENT_UNKNOWN) {
        flat_limit -= TB_ORIENT_FLAT_HOLD;
    }
    if (hx < flat_limit && hy < flat_limit) {
        candidate = d->gz < 0 ? TB_ORIENT_FACE_UP : TB_ORIENT_FACE_DOWN;
    } else if (hx > hy + TB_ORIENT_MARGIN) {
        candidate = d->gx < 0 ? TB_ORIENT_LANDSCAPE_LEFT : TB_ORIENT_LANDSCAPE_RIGHT;
    } else if (hy > hx + TB_ORIENT_MARGIN) {
        candidate = d->gy < 0 ? TB_ORIENT_PORTRAIT : TB_ORIENT_PORTRAIT_UPSIDE_DOWN;
    } else {
        candidate = d->current;
    }
    if (candidate != TB_ORIENT_UNKNOWN) {
        d->current = candidate;
    }
    return d->current;
}

static volatile int scp_worker;
static vm_offset_t scp_vlp_clock, scp_infra, scp_tcm, scp_cfg, scp_syscfg, scp_clkreg;
static vm_offset_t scp_mbox1, scp_mbox2, scp_top_meter, scp_data_ring, scp_list_ring;
static uint32_t scp_saved_clock, scp_read_pos, scp_list_wp;
static uint8_t scp_seq;
static uint16_t scp_osc_cal;
static uint32_t scp_fw_log_info[5];
static bool scp_clock_voted, scp_clock_changed, scp_ready, scp_accel_on, scp_gyro_on, scp_light_on;

static uint32_t scp_accel_gain, scp_gyro_gain, scp_light_gain;
static char scp_accel_name[20], scp_gyro_name[20], scp_light_name[20];
static uint32_t scp_sensor_count;
static uint32_t scp_accel_samples, scp_gyro_samples, scp_light_samples, scp_other_samples, scp_ring_errors, scp_orient_changes;
static int32_t scp_raw[3], scp_and_mg[3], scp_dar_mg[3];
static int32_t scp_gyro_raw[3], scp_gyro_mrads[3];
static uint32_t scp_light_lux, scp_light_logged_lux;
static int64_t scp_last_ts_ns;
static int scp_last_err;
static char scp_last_step[48] = "init";

static struct tb_orient_detector scp_orient;
static int tbscp_hid_ctl = 1;
static int tbscp_force = 0;
static int tbscp_axes = 0;

static inline uint32_t
tbscp_rd(vm_offset_t base, uint32_t off)
{
    return *(volatile uint32_t *)(base + off);
}

static inline void
tbscp_wr(vm_offset_t base, uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int64_t
tbscp_smc(uint64_t fn, uint64_t op, uint64_t arg)
{
    register uint64_t x0 __asm__("x0") = fn;
    register uint64_t x1 __asm__("x1") = op;
    register uint64_t x2 __asm__("x2") = arg;
    register uint64_t x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = 0;
    register uint64_t x5 __asm__("x5") = 0;
    register uint64_t x6 __asm__("x6") = 0;
    register uint64_t x7 __asm__("x7") = 0;
    __asm__ volatile("smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return (int64_t)x0;
}

static uint8_t
tbscp_crc8(const uint8_t *bytes, unsigned len)
{
    uint8_t crc = 0;
    for (unsigned i = 0; i < len; i++) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0x8c : 0);
        }
    }
    return crc;
}

static unsigned
tbscp_message(uint32_t words[16], uint8_t seq, uint8_t sensor, uint8_t cmd,
    const void *payload, unsigned len)
{
    if (len > 56) return 0;
    memset(words, 0, 16 * sizeof(*words));
    uint8_t *b = (uint8_t *)words;
    b[0] = seq;
    b[1] = sensor;
    b[2] = cmd;
    b[3] = (uint8_t)len;
    b[4] = tbscp_crc8(b, 4);
    if (len) memcpy(b + 8, payload, len);
    return (8 + len + 3) / 4;
}

static bool
tbscp_share_payload(uint8_t payload[36], unsigned count, const uint8_t *types, const uint32_t *bases)
{
    if (count > 4) return false;
    memset(payload, 0, 36);
    payload[0] = (uint8_t)count;
    for (unsigned i = 0; i < count; i++) {
        payload[1 + 8 * i] = types[i];
        memcpy(payload + 5 + 8 * i, bases + i, 4);
    }
    return true;
}

static bool
tbscp_find_cal(unsigned maximum, uint32_t target,
    uint32_t (*measure)(unsigned, void *), void *ctx, unsigned *result)
{
    unsigned low = 0, high = maximum;
    while (high - low > 1) {
        unsigned mid = low + (high - low) / 2;
        uint32_t freq = measure(mid, ctx);
        if (!freq) return false;
        if (freq > target) high = mid;
        else low = mid;
    }
    uint32_t a = measure(low, ctx), b = measure(high, ctx);
    if (!a || !b) return false;
    uint32_t da = a > target ? a - target : target - a;
    uint32_t db = b > target ? b - target : target - b;
    *result = da < db ? low : high;
    return true;
}

static inline bool
tbscp_logger_off_ok(uint32_t off)
{
    return off >= 4 && (off & 3u) == 0 && off <= TBSCP_TCM_SIZE - 4;
}

static inline bool
tbscp_ring_pos_ok(uint32_t pos, uint32_t cap)
{
    return pos < cap && (pos % TBSCP_RECORD_BYTES) == 0;
}

static int
tbscp_fail(const char *step, int err)
{
    scp_last_err = err;
    snprintf(scp_last_step, sizeof(scp_last_step), "%s", step);
    printf("tb375fc-scp: %s failed (%d)\n", step, err);
    return err;
}

static void
tbscp_ack(uint32_t pin)
{
    tbscp_wr(scp_mbox1, TBSCP_MBOX_CLEAR, pin);
    tbscp_wr(scp_syscfg, 0x94, 1);
}

static void
tbscp_clock_drop(void)
{
    if (scp_clock_changed && scp_vlp_clock) {
        tbscp_wr(scp_vlp_clock, TBSCP_CLOCK_CLEAR, TBSCP_CLOCK_MASK);
        tbscp_wr(scp_vlp_clock, TBSCP_CLOCK_SET, scp_saved_clock);
        tbscp_wr(scp_vlp_clock, TBSCP_CLOCK_UPDATE, 1);
        scp_clock_changed = false;
    }
    if (scp_clock_voted) {
        int64_t st = tbscp_smc(TBSCP_DVFS_SMC, TBSCP_RESOURCE_REQUEST, 0);
        if (st != 0) printf("tb375fc-scp: release 26MHz err=%lld\n", (long long)st);
        scp_clock_voted = false;
    }
}

static int
tbscp_clock_take(void)
{
    if (!scp_vlp_clock) scp_vlp_clock = ml_io_map(TBSCP_VLP_CLOCK_PHYS, 0x1000);
    if (!scp_top_meter) scp_top_meter = ml_io_map(TBSCP_TOP_METER_PHYS, 0x2000);
    if (scp_top_meter && !scp_infra) scp_infra = scp_top_meter + 0x1000;
    if (!scp_vlp_clock || !scp_infra) return tbscp_fail("map vlp/infra", ENOMEM);
    int64_t st = tbscp_smc(TBSCP_DVFS_SMC, TBSCP_RESOURCE_REQUEST, TBSCP_RESOURCE_26M);
    if (st != 0) return tbscp_fail("request 26MHz", (int)st);
    scp_clock_voted = true;
    scp_saved_clock = tbscp_rd(scp_vlp_clock, TBSCP_CLOCK_STATUS) & TBSCP_CLOCK_MASK;
    if (scp_saved_clock) {
        tbscp_wr(scp_vlp_clock, TBSCP_CLOCK_CLEAR, TBSCP_CLOCK_MASK);
        tbscp_wr(scp_vlp_clock, TBSCP_CLOCK_UPDATE, 1);
        scp_clock_changed = true;
    }
    if (tbscp_rd(scp_vlp_clock, TBSCP_CLOCK_STATUS) & TBSCP_CLOCK_MASK) {
        tbscp_clock_drop();
        return tbscp_fail("enable VLP mux", EIO);
    }
    return 0;
}

static bool
tbscp_wait(uint32_t reg, uint32_t pin, bool set, unsigned timeout_ms)
{
    for (unsigned i = 0; i < timeout_ms && !tb_stopping; i += 2) {
        if (((tbscp_rd(scp_mbox1, reg) & pin) != 0) == set) return true;
        IOSleep(2);
    }
    return false;
}

static int
tbscp_awake(unsigned bit)
{
    uint32_t req = 0xa0u | (1u << bit);
    tbscp_wr(scp_infra, TBSCP_AWAKE_SET, req);
    int res = ETIMEDOUT;
    for (unsigned i = 0; i < 500; i++) {
        uint32_t st = tbscp_rd(scp_infra, TBSCP_AWAKE_SET);
        if ((st & 0xa0u) != 0xa0u) { res = EPROTO; break; }
        if (!(st & (1u << bit))) { res = 0; break; }
        IOSleep(2);
    }
    tbscp_wr(scp_infra, TBSCP_AWAKE_CLEAR, req);
    if (res) return tbscp_fail(bit == 0 ? "awake lock" : "awake unlock", res);
    return 0;
}

static int
tbscp_tx_at(vm_offset_t base, uint32_t slot, uint32_t pin, const uint32_t *words, unsigned count)
{
    int err = tbscp_awake(0);
    if (err) return err;
    for (unsigned w = 0; w < 100 && (tbscp_rd(base, TBSCP_MBOX_SET) & pin); w += 2) {
        IOSleep(2);
    }
    if (tbscp_rd(base, TBSCP_MBOX_SET) & pin) {
        (void)tbscp_awake(1);
        return EBUSY;
    }
    for (unsigned i = 0; i < count; i++) {
        tbscp_wr(base, (slot + i) * 4, words[i]);
    }
    tbscp_wr(base, TBSCP_MBOX_SET, pin);
    return tbscp_awake(1);
}

static int
tbscp_tx(uint32_t slot, uint32_t pin, const uint32_t *words, unsigned count)
{
    return tbscp_tx_at(scp_mbox1, slot, pin, words, count);
}

static uint32_t
tbscp_ulposc_measure(void)
{
    if (!scp_top_meter) scp_top_meter = ml_io_map(TBSCP_TOP_METER_PHYS, 0x2000);
    if (scp_top_meter && !scp_infra) scp_infra = scp_top_meter + 0x1000;
    vm_offset_t top = scp_top_meter;
    if (!top || (tbscp_rd(top, 0x220) & 0x10)) return 0;
    uint32_t dbg = tbscp_rd(top, 0x28c), misc = tbscp_rd(top, 0x240);
    uint32_t cal0 = tbscp_rd(top, 0x220), cal1 = tbscp_rd(top, 0x224);
    tbscp_wr(top, 0x220, cal0 & ~0x8000u);
    tbscp_wr(top, 0x220, cal0 | 0x8000u);
    tbscp_wr(top, 0x28c, (dbg & 0xff80fffcu) | (62u << 16));
    tbscp_wr(top, 0x240, (misc & 0x00ffffffu) | (3u << 24));
    tbscp_wr(top, 0x220, 0x9000);
    tbscp_wr(top, 0x220, 0x9010);
    unsigned tries;
    for (tries = 0; tries < 100; tries++) {
        delay(10);
        if (!(tbscp_rd(top, 0x220) & 0x10)) break;
    }
    uint32_t count = tbscp_rd(top, 0x224) & 0xffffu;
    tbscp_wr(top, 0x220, 0x8000);
    tbscp_wr(top, 0x28c, dbg);
    tbscp_wr(top, 0x240, misc);
    tbscp_wr(top, 0x224, cal1);
    tbscp_wr(top, 0x220, cal0);
    return tries == 100 ? 0 : (uint32_t)((uint64_t)count * 26000 * 4 / 1024);
}

static uint32_t
tbscp_ulposc_trim(unsigned value, void *ctx)
{
    bool coarse = ctx != NULL;
    uint32_t mask = coarse ? 0x180u : 0x7fu;
    uint32_t bits = coarse ? (value << 7) : value;
    tbscp_wr(scp_vlp_clock, 0x210, (tbscp_rd(scp_vlp_clock, 0x210) & ~mask) | bits);
    delay(50);
    return tbscp_ulposc_measure();
}

static int
tbscp_calibrate_clock(void)
{
    if (!scp_clkreg) scp_clkreg = ml_io_map(TBSCP_CLKREG_PHYS, 0x1000);
    if (!scp_clkreg) return tbscp_fail("map clkreg", ENOMEM);
    if (tbscp_rd(scp_clkreg, 0) & 0xc00u) {
        int64_t st = tbscp_smc(TBSCP_DVFS_SMC, 2, 0);
        if (st) return tbscp_fail("enable existing ulposc2", (int)st);
        delay(200);
    } else {
        int64_t st = tbscp_smc(TBSCP_DVFS_SMC, 3, 0);
        if (st) return tbscp_fail("disable ulposc2", (int)st);
        tbscp_wr(scp_vlp_clock, 0x210, 0x041692c0);
        tbscp_wr(scp_vlp_clock, 0x214, 0x2400);
        tbscp_wr(scp_vlp_clock, 0x218, 0xc);
        st = tbscp_smc(TBSCP_DVFS_SMC, 2, 0);
        if (st) return tbscp_fail("enable ulposc2", (int)st);
        delay(200);
        unsigned coarse, fine;
        if (!tbscp_find_cal(2, 800000, tbscp_ulposc_trim, (void *)1, &coarse))
            return tbscp_fail("coarse ulposc2", EIO);
        (void)tbscp_ulposc_trim(coarse, (void *)1);
        if (!tbscp_find_cal(127, 800000, tbscp_ulposc_trim, NULL, &fine))
            return tbscp_fail("fine ulposc2", EIO);
        (void)tbscp_ulposc_trim(fine, NULL);
    }
    uint32_t freq = tbscp_ulposc_measure();
    scp_osc_cal = tbscp_rd(scp_vlp_clock, 0x210) & 0x1ffu;
    printf("tb375fc-scp: ULPOSC2 measured %u kHz cal=0x%x\n", freq, scp_osc_cal);
    return (freq > 768000 && freq < 832000) ? 0 : tbscp_fail("validate 800MHz ulposc2", ERANGE);
}

static int
tbscp_sync_clock(void)
{
    if (!scp_mbox2 && scp_mbox1) scp_mbox2 = scp_mbox1 + 0x1000;
    if (!scp_clkreg) scp_clkreg = ml_io_map(TBSCP_CLKREG_PHYS, 0x1000);
    if (!scp_mbox2 || !scp_clkreg) return tbscp_fail("map mbox2/clkreg", ENOMEM);
    const uint32_t ack_pin = 1u << 11;
    if (tbscp_rd(scp_mbox2, TBSCP_MBOX_CLEAR) & ack_pin) {
        tbscp_wr(scp_mbox2, TBSCP_MBOX_CLEAR, ack_pin);
    }
    const uint32_t cmd[2] = { 7, ((uint32_t)scp_osc_cal << 16) | 800u };
    int err = tbscp_tx_at(scp_mbox2, 2, 1u << 1, cmd, 2);
    if (err) return tbscp_fail("send ulposc cal", err);
    for (unsigned ms = 0; ms < 500 && !tb_stopping; ms += 2) {
        if (tbscp_rd(scp_mbox2, TBSCP_MBOX_CLEAR) & ack_pin) {
            uint32_t ack = tbscp_rd(scp_mbox2, 22 * 4);
            tbscp_wr(scp_mbox2, TBSCP_MBOX_CLEAR, ack_pin);
            tbscp_wr(scp_syscfg, 0x94, 1);
            uint32_t clk = tbscp_rd(scp_clkreg, 0);
            printf("tb375fc-scp: ulposc sync ack=0x%x clksel=0x%x\n", ack, clk);
            return (clk & 0xc00u) ? 0 : tbscp_fail("ulposc clksel", EPROTO);
        }
        IOSleep(2);
    }
    printf("tb375fc-scp: clock wait mbox2 tx=0x%x rx=0x%x mbox1 rx=0x%x PC=0x%x\n",
        tbscp_rd(scp_mbox2, TBSCP_MBOX_SET), tbscp_rd(scp_mbox2, TBSCP_MBOX_CLEAR),
        tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR), tbscp_rd(scp_cfg, 0x80));
    return tbscp_fail("wait ulposc sync ack", ETIMEDOUT);
}

static int
tbscp_logger_handoff(void)
{
    if (!tbscp_wait(TBSCP_MBOX_CLEAR, TBSCP_LOGGER_RX_PIN, true, 500)) {
        return tbscp_fail("wait logger init", ETIMEDOUT);
    }
    uint32_t req[6];
    for (unsigned i = 0; i < 6; i++) {
        req[i] = tbscp_rd(scp_mbox1, (TBSCP_LOGGER_RX_WORD + i) * 4);
    }
    tbscp_ack(TBSCP_LOGGER_RX_PIN);
    if (req[0] != TBSCP_LOGGER_INIT || !tbscp_logger_off_ok(req[1])) {
        return tbscp_fail("validate logger sram ptr", EPROTO);
    }
    memcpy(scp_fw_log_info, req + 1, sizeof(scp_fw_log_info));
    /* Map only the 16 KiB page covering the 32-byte logger control header (saves 1.5 MiB of io_submap). */
    vm_offset_t log_map = ml_io_map(0x8f690000u, 0x4000);
    if (!log_map) return tbscp_fail("map logger dram", ENOMEM);
    vm_offset_t log = log_map + (TBSCP_LOGGER_PHYS - 0x8f690000u);
    const uint32_t ctrl[8] = { 0x504c5402, 24, 0, 24, 32, 0x100000, 0, 0 };
    for (unsigned i = 0; i < 8; i++) tbscp_wr(log, i * 4, ctrl[i]);
    if (req[1] < 0x4000u) {
        tbscp_wr(scp_tcm, req[1], TBSCP_LOGGER_PHYS);
    } else {
        uint32_t pg = (TBSCP_TCM_PHYS + req[1]) & ~0x3fffu;
        vm_offset_t tcm_pg = ml_io_map(pg, 0x4000);
        if (!tcm_pg) return tbscp_fail("map logger tcm ptr", ENOMEM);
        tbscp_wr(tcm_pg, (TBSCP_TCM_PHYS + req[1]) - pg, TBSCP_LOGGER_PHYS);
    }
    const uint32_t resp[6] = { TBSCP_LOGGER_INIT, TBSCP_LOGGER_PHYS, TBSCP_LOGGER_BYTES, 0, 0, 0 };
    int err = tbscp_tx(0, 1, resp, 6);
    if (err) return tbscp_fail("ack logger init", err);
    printf("tb375fc-scp: logger handoff OK (req1=0x%x, recording disabled)\n", req[1]);
    return 0;
}

static void
tbscp_dump_fw_log(void)
{
    printf("tb375fc-scp: fw_log_info ptr=0x%x buf=0x%x end=0x%x bytes=0x%x\n",
        scp_fw_log_info[0], scp_fw_log_info[1], scp_fw_log_info[3], scp_fw_log_info[4]);
}

static int
tbscp_drain_notify(void)
{
    if (!(tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR) & TBSCP_SENSOR_RX_NTFY_P)) return -1;
    uint32_t words[7];
    for (unsigned i = 0; i < 7; i++) {
        words[i] = tbscp_rd(scp_mbox1, (TBSCP_SENSOR_RX_NTFY_W + i) * 4);
    }
    tbscp_ack(TBSCP_SENSOR_RX_NTFY_P);
    const uint8_t *hdr = (const uint8_t *)words;
    if (hdr[4] != tbscp_crc8(hdr, 4)) return -2;
    if (hdr[2] == TBSCP_SENSOR_LIST_CMD && hdr[3] >= 4) {
        scp_list_wp = words[2];
    }
    return (int)hdr[2];
}

static int
tbscp_command(uint8_t sensor, uint8_t cmd, const void *payload, unsigned len)
{
    uint32_t words[16], ack_words[2];
    uint8_t seq = scp_seq++;
    unsigned count = tbscp_message(words, seq, sensor, cmd, payload, len);
    if (!count) return EINVAL;
    (void)tbscp_drain_notify();
    int err = tbscp_tx(TBSCP_SENSOR_TX_CTRL_W, TBSCP_SENSOR_TX_CTRL_P, words, count);
    if (err) return err;
    unsigned limit = tb_stopping ? 150 : 750;
    for (unsigned ms = 0; ms < limit; ms += 2) {
        (void)tbscp_drain_notify();
        if (tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR) & TBSCP_SENSOR_RX_CTRL_P) {
            ack_words[0] = tbscp_rd(scp_mbox1, TBSCP_SENSOR_RX_CTRL_W * 4);
            ack_words[1] = tbscp_rd(scp_mbox1, (TBSCP_SENSOR_RX_CTRL_W + 1) * 4);
            tbscp_ack(TBSCP_SENSOR_RX_CTRL_P);
            const uint8_t *ack = (const uint8_t *)ack_words;
            if (ack[4] != tbscp_crc8(ack, 4)) return EPROTO;
            if (ack[0] == seq && ack[1] == sensor && ack[2] == cmd) {
                return (int8_t)ack[3] < 0 ? EPROTO : 0;
            }
        }
        IOSleep(2);
    }
    printf("tb375fc-scp: ctrl timeout seq=%u sensor=%u cmd=%u tx=0x%x rx=0x%x\n",
        seq, sensor, cmd, tbscp_rd(scp_mbox1, TBSCP_MBOX_SET), tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR));
    return ETIMEDOUT;
}

static void
tbscp_init_ring(vm_offset_t ring, uint32_t bytes, uint32_t item_size)
{
    tbscp_wr(ring, 0, 0);
    tbscp_wr(ring, 4, 0);
    tbscp_wr(ring, 8, (bytes - TBSCP_RING_HEADER) / item_size * item_size);
    tbscp_wr(ring, 12, item_size);
}

static void
tbscp_parse_sensor_list(void)
{
    const uint32_t cap = (TBSCP_LIST_BYTES - TBSCP_RING_HEADER) / 40 * 40;
    uint32_t head = scp_list_wp, tail = tbscp_rd(scp_list_ring, 0);
    unsigned count = 0;

    if (head >= cap || tail >= cap || (head % 40) || (tail % 40)) {
        printf("tb375fc-scp: sensor list pos invalid head=%u tail=%u cap=%u\n", head, tail, cap);
        return;
    }
    while (tail != head && count < 40) {
        uint32_t entry[10];
        char name[17], vendor[17];
        for (unsigned j = 0; j < 10; j++) {
            entry[j] = tbscp_rd(scp_list_ring, TBSCP_RING_HEADER + tail + j * 4);
        }
        memcpy(name, entry + 2, 16);
        memcpy(vendor, entry + 6, 16);
        name[16] = vendor[16] = 0;
        for (unsigned k = 0; k < 16; k++) {
            if (name[k] && (name[k] < 0x20 || name[k] > 0x7e)) name[k] = '.';
            if (vendor[k] && (vendor[k] < 0x20 || vendor[k] > 0x7e)) vendor[k] = '.';
        }
        uint32_t stype = entry[0] & 0xffu;
        uint32_t gain = entry[1];
        printf("tb375fc-scp: sensor[%u] type=%u gain=%u name=\"%s\" vendor=\"%s\"\n",
            count, stype, gain, name, vendor);
        if (stype == TBSCP_TYPE_ACCEL) {
            scp_accel_gain = gain;
            snprintf(scp_accel_name, sizeof(scp_accel_name), "%s", name);
        } else if (stype == TBSCP_TYPE_GYRO) {
            scp_gyro_gain = gain;
            snprintf(scp_gyro_name, sizeof(scp_gyro_name), "%s", name);
        } else if (stype == TBSCP_TYPE_LIGHT) {
            scp_light_gain = gain;
            snprintf(scp_light_name, sizeof(scp_light_name), "%s", name);
        }
        tail = (tail + 40) % cap;
        count++;
    }
    tbscp_wr(scp_list_ring, 0, tail);
    scp_sensor_count = count;
}

static int
tbscp_request_sensor_list(void)
{
    uint32_t words[16];
    tbscp_message(words, scp_seq++, 0, TBSCP_SENSOR_LIST_CMD, NULL, 0);
    (void)tbscp_drain_notify();
    int err = tbscp_tx(TBSCP_SENSOR_TX_NTFY_W, TBSCP_SENSOR_TX_NTFY_P, words, 7);
    if (err) return err;
    for (unsigned ms = 0; ms < 500 && !tb_stopping; ms += 2) {
        if (tbscp_drain_notify() == (int)TBSCP_SENSOR_LIST_CMD) return 0;
        IOSleep(2);
    }
    return ETIMEDOUT;
}

static int
tbscp_boot(void)
{
    int err = tbscp_clock_take();
    if (err) return err;

    /* Map only the first 16 KiB of TCM (handoff header) + single 16 KiB page covering mbox1+mbox2. */
    scp_tcm = ml_io_map(TBSCP_TCM_PHYS, 0x4000);
    scp_cfg = ml_io_map(TBSCP_CFG_PHYS, 0x1000);
    scp_syscfg = ml_io_map(TBSCP_SYSTEM_PHYS, 0x1000);
    scp_mbox1 = ml_io_map(TBSCP_MBOX1_PHYS, 0x2000);
    if (scp_mbox1) scp_mbox2 = scp_mbox1 + 0x1000;
    if (!scp_tcm || !scp_cfg || !scp_syscfg || !scp_mbox1) {
        tbscp_clock_drop();
        return tbscp_fail("map scp mmio", ENOMEM);
    }

    uint32_t loader = tbscp_rd(scp_tcm, 4);
    uint32_t loader_sz = tbscp_rd(scp_tcm, 8);
    uint32_t dram = tbscp_rd(scp_tcm, 20);
    uint32_t dram_sz = tbscp_rd(scp_tcm, 24);
    printf("tb375fc-scp: handoff loader=0x%x/0x%x dram=0x%x/0x%x core=0x%x PC=0x%x\n",
        loader, loader_sz, dram, dram_sz, tbscp_rd(scp_cfg, 0x70), tbscp_rd(scp_cfg, 0x80));
    if (!loader || loader == UINT32_MAX || loader_sz != 0x2000 ||
        dram < 0xbf300000u || dram >= 0xbfe00000u || !dram_sz || dram_sz > 0xbfe00000u - dram) {
        tbscp_clock_drop();
        return tbscp_fail("validate handoff", ENXIO);
    }

    if (!(tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR) & TBSCP_READY_PIN)) {
        err = tbscp_calibrate_clock();
        if (err) { tbscp_clock_drop(); return err; }
        int64_t st = tbscp_smc(TBSCP_CONTROL_SMC, TBSCP_RESET_RELEASE, 0);
        if (st != 0) {
            tbscp_clock_drop();
            return tbscp_fail("release SCP reset", (int)st);
        }
    }
    if (!scp_osc_cal) {
        err = tbscp_calibrate_clock();
        if (err) { tbscp_clock_drop(); return err; }
    }
    if (!tbscp_wait(TBSCP_MBOX_CLEAR, TBSCP_READY_PIN, true, 3600)) {
        printf("tb375fc-scp: READY timeout core=0x%x PC=0x%x mbox1_rx=0x%x\n",
            tbscp_rd(scp_cfg, 0x70), tbscp_rd(scp_cfg, 0x80), tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR));
        tbscp_clock_drop();
        return tbscp_fail("wait platform READY", ETIMEDOUT);
    }
    uint32_t img_sz = tbscp_rd(scp_mbox1, TBSCP_READY_WORD * 4);
    tbscp_ack(TBSCP_READY_PIN);
    if (img_sz != TBSCP_TCM_SIZE) {
        tbscp_clock_drop();
        return tbscp_fail("verify READY sram size", EPROTO);
    }
    printf("tb375fc-scp: platform READY from RV55 (sram=0x%x)\n", img_sz);

    err = tbscp_logger_handoff();
    if (!err) err = tbscp_sync_clock();
    tbscp_clock_drop();
    if (err) {
        tbscp_dump_fw_log();
        return err;
    }

    /* SensorHub READY handshake */
    uint32_t words[16];
    tbscp_message(words, scp_seq++, 0, TBSCP_SENSOR_READY, NULL, 0);
    err = tbscp_tx(TBSCP_SENSOR_TX_NTFY_W, TBSCP_SENSOR_TX_NTFY_P, words, 7);
    if (err) return tbscp_fail("send sensor READY", err);

    bool sensor_ready = false;
    for (unsigned ms = 0; ms < 5000 && !tb_stopping; ms += 2) {
        int n = tbscp_drain_notify();
        if (n == (int)TBSCP_SENSOR_READY) {
            sensor_ready = true;
            break;
        }
        IOSleep(2);
    }
    if (!sensor_ready) {
        printf("tb375fc-scp: sensor READY timeout tx=0x%x rx=0x%x PC=0x%x hart1=0x%x\n",
            tbscp_rd(scp_mbox1, TBSCP_MBOX_SET), tbscp_rd(scp_mbox1, TBSCP_MBOX_CLEAR),
            tbscp_rd(scp_cfg, 0x80), tbscp_rd(scp_cfg, 0x160));
        tbscp_dump_fw_log();
        return tbscp_fail("wait sensor READY", ETIMEDOUT);
    }
    printf("tb375fc-scp: sensorhub READY\n");

    /* Register all 6 shared memory rings */
    vm_offset_t data_map = ml_io_map(0x8f590000u, 0x104000);
    vm_offset_t other_map = ml_io_map(0x8f84c000u, 0x18000);
    if (!data_map || !other_map) return tbscp_fail("map sensor rings", ENOMEM);

    scp_data_ring = data_map + (TBSCP_DATA_PHYS - 0x8f590000u);
    scp_list_ring = other_map + (TBSCP_LIST_PHYS - 0x8f84c000u);
    tbscp_init_ring(scp_data_ring, TBSCP_DATA_BYTES, TBSCP_RECORD_BYTES);
    tbscp_init_ring(scp_list_ring, TBSCP_LIST_BYTES, 40);
    tbscp_init_ring(other_map + (TBSCP_SUPER_PHYS - 0x8f84c000u), 0x10000, 76);
    tbscp_init_ring(other_map + (TBSCP_DEBUG_PHYS - 0x8f84c000u), 0x2000, 4040);
    tbscp_init_ring(other_map + (TBSCP_CW_PHYS - 0x8f84c000u), 0x100, 64);
    tbscp_init_ring(other_map + (TBSCP_CR_PHYS - 0x8f84c000u), 0x100, 64);

    uint8_t share[36];
    const uint8_t types[6] = { 0, 1, 2, 3, 4, 5 };
    const uint32_t bases[6] = {
        TBSCP_DATA_PHYS, TBSCP_SUPER_PHYS, TBSCP_LIST_PHYS,
        TBSCP_DEBUG_PHYS, TBSCP_CW_PHYS, TBSCP_CR_PHYS
    };
    (void)tbscp_share_payload(share, 4, types, bases);
    err = tbscp_command(0, TBSCP_SENSOR_CTRL_SHARE, share, sizeof(share));
    if (err) return tbscp_fail("register share 0..3", err);
    (void)tbscp_share_payload(share, 2, types + 4, bases + 4);
    err = tbscp_command(0, TBSCP_SENSOR_CTRL_SHARE, share, sizeof(share));
    if (err) return tbscp_fail("register share 4..5", err);

    if (tbscp_request_sensor_list() == 0) {
        tbscp_parse_sensor_list();
    } else {
        printf("tb375fc-scp: sensor list timeout (continuing)\n");
    }
    if (!scp_accel_gain) {
        scp_accel_gain = 1000; /* fallback if list didn't advertise gain */
    }
    scp_ready = true;
    snprintf(scp_last_step, sizeof(scp_last_step), "ready");
    return 0;
}

static int
tbscp_set_accel(bool enable)
{
    if (!scp_ready) return ENXIO;
    if (enable) {
        uint32_t wp = tbscp_rd(scp_data_ring, 4);
        if (tbscp_ring_pos_ok(wp, TBSCP_DATA_CAPACITY)) {
            scp_read_pos = wp;
            tbscp_wr(scp_data_ring, 0, scp_read_pos);
        }
        const uint64_t batch[2] = { 20000000ULL, 0ULL }; /* 50 Hz, 0 batch latency */
        int err = tbscp_command(TBSCP_TYPE_ACCEL, TBSCP_SENSOR_ENABLE, batch, sizeof(batch));
        if (err) return tbscp_fail("enable accel", err);
        scp_accel_on = true;
        return 0;
    } else {
        if (!scp_accel_on) return 0;
        int err = tbscp_command(TBSCP_TYPE_ACCEL, TBSCP_SENSOR_DISABLE, NULL, 0);
        scp_accel_on = false;
        return err;
    }
}

static int
tbscp_set_gyro(bool enable)
{
    if (!scp_ready || !scp_gyro_name[0]) return ENXIO;
    if (enable) {
        if (scp_gyro_on) return 0;
        const uint64_t batch[2] = { 20000000ULL, 0ULL }; /* 50 Hz */
        int err = tbscp_command(TBSCP_TYPE_GYRO, TBSCP_SENSOR_ENABLE, batch, sizeof(batch));
        if (err) return err;
        scp_gyro_on = true;
        return 0;
    } else {
        if (!scp_gyro_on) return 0;
        int err = tbscp_command(TBSCP_TYPE_GYRO, TBSCP_SENSOR_DISABLE, NULL, 0);
        scp_gyro_on = false;
        return err;
    }
}

static int
tbscp_set_light(bool enable)
{
    if (!scp_ready || !scp_light_name[0]) return ENXIO;
    if (enable) {
        if (scp_light_on) return 0;
        const uint64_t batch[2] = { 200000000ULL, 0ULL }; /* 5 Hz (200 ms) */
        int err = tbscp_command(TBSCP_TYPE_LIGHT, TBSCP_SENSOR_ENABLE, batch, sizeof(batch));
        if (err) return err;
        scp_light_on = true;
        return 0;
    } else {
        if (!scp_light_on) return 0;
        int err = tbscp_command(TBSCP_TYPE_LIGHT, TBSCP_SENSOR_DISABLE, NULL, 0);
        scp_light_on = false;
        return err;
    }
}

/* Map Android SI milli-g (reaction to gravity, +1g up) to Darwin gravity milli-g (-1g down). */
static void
tbscp_map_axes(int32_t ax, int32_t ay, int32_t az, int32_t out[3])
{
    switch (tbscp_axes) {
    default:
    case 0: /* TB375FC landscape-native screen (2944x1840, 270 CW / 90 CCW from Android portrait) */
        out[0] = ay;
        out[1] = -ax;
        out[2] = -az;
        break;
    case 1: /* Standard Android portrait -> Darwin portrait (negate all 3) */
        out[0] = -ax;
        out[1] = -ay;
        out[2] = -az;
        break;
    case 2: /* 180 deg from mode 1 */
        out[0] = ax;
        out[1] = ay;
        out[2] = -az;
        break;
    case 3: /* 90 deg CW from Android portrait */
        out[0] = -ay;
        out[1] = ax;
        out[2] = -az;
        break;
    }
}

static void
tbscp_poll_ring(void)
{
    (void)tbscp_drain_notify();
    uint32_t wp = tbscp_rd(scp_data_ring, 4);
    if (!tbscp_ring_pos_ok(wp, TBSCP_DATA_CAPACITY)) {
        scp_ring_errors++;
        return;
    }
    unsigned drained = 0;
    while (scp_read_pos != wp && drained < 64) {
        uint32_t rec[TBSCP_RECORD_BYTES / 4];
        for (unsigned j = 0; j < TBSCP_RECORD_BYTES / 4; j++) {
            rec[j] = tbscp_rd(scp_data_ring, TBSCP_RING_HEADER + scp_read_pos + j * 4);
        }
        uint32_t stype = rec[0] & 0xffffu;
        if (stype == TBSCP_TYPE_ACCEL) {
            int64_t ts_ns;
            memcpy(&ts_ns, &rec[1], sizeof(ts_ns));
            int32_t raw[3] = { (int32_t)rec[3], (int32_t)rec[4], (int32_t)rec[5] };
            int32_t amg[3], dmg[3];
            int64_t denom = (int64_t)scp_accel_gain * 981;
            if (denom <= 0) denom = 981000;
            for (int k = 0; k < 3; k++) {
                amg[k] = (int32_t)((int64_t)raw[k] * 100000 / denom);
            }
            tbscp_map_axes(amg[0], amg[1], amg[2], dmg);
            int prev = scp_orient.current;
            int cur = tb_orient_update(&scp_orient, dmg[0], dmg[1], dmg[2]);
            scp_raw[0] = raw[0]; scp_raw[1] = raw[1]; scp_raw[2] = raw[2];
            scp_and_mg[0] = amg[0]; scp_and_mg[1] = amg[1]; scp_and_mg[2] = amg[2];
            scp_dar_mg[0] = dmg[0]; scp_dar_mg[1] = dmg[1]; scp_dar_mg[2] = dmg[2];
            scp_last_ts_ns = ts_ns;
            scp_accel_samples++;
            if (scp_accel_samples == 1 || cur != prev) {
                if (cur != prev) scp_orient_changes++;
                printf("tb375fc-scp: accel #%u raw=(%d,%d,%d) and_mg=(%d,%d,%d) dar_mg=(%d,%d,%d) orient=%d (axes=%d)\n",
                    scp_accel_samples, raw[0], raw[1], raw[2],
                    amg[0], amg[1], amg[2], dmg[0], dmg[1], dmg[2], cur, tbscp_axes);
            }
        } else if (stype == TBSCP_TYPE_GYRO) {
            int32_t raw[3] = { (int32_t)rec[3], (int32_t)rec[4], (int32_t)rec[5] };
            int32_t amr[3], dmr[3];
            int64_t g = scp_gyro_gain ? (int64_t)scp_gyro_gain : 1000000LL;
            for (int k = 0; k < 3; k++) {
                amr[k] = (int32_t)((int64_t)raw[k] * 1000LL / g);
            }
            /* Proper right-handed rotation (det=+1): negate accel's -1g sign inversion. */
            tbscp_map_axes(amr[0], amr[1], amr[2], dmr);
            scp_gyro_raw[0] = raw[0]; scp_gyro_raw[1] = raw[1]; scp_gyro_raw[2] = raw[2];
            scp_gyro_mrads[0] = -dmr[0]; scp_gyro_mrads[1] = -dmr[1]; scp_gyro_mrads[2] = -dmr[2];
            scp_gyro_samples++;
            if (scp_gyro_samples == 1) {
                printf("tb375fc-scp: gyro #1 raw=(%d,%d,%d) dar_mrads=(%d,%d,%d) gain=%u\n",
                    raw[0], raw[1], raw[2], scp_gyro_mrads[0], scp_gyro_mrads[1], scp_gyro_mrads[2], scp_gyro_gain);
            }
        } else if (stype == TBSCP_TYPE_LIGHT) {
            int32_t raw0 = (int32_t)rec[3];
            uint32_t g = scp_light_gain ? scp_light_gain : 1u;
            uint32_t lux = raw0 > 0 ? (uint32_t)raw0 / g : 0u;
            scp_light_lux = lux;
            scp_light_samples++;
            uint32_t diff = lux > scp_light_logged_lux ? lux - scp_light_logged_lux : scp_light_logged_lux - lux;
            if (scp_light_samples == 1 || (diff >= 10 && diff * 5 >= scp_light_logged_lux)) {
                scp_light_logged_lux = lux;
                printf("tb375fc-scp: light #%u raw=%d lux=%u (gain=%u)\n",
                    scp_light_samples, raw0, lux, g);
            }
        } else {
            scp_other_samples++;
        }
        scp_read_pos = (scp_read_pos + TBSCP_RECORD_BYTES) % TBSCP_DATA_CAPACITY;
        drained++;
    }
    if (drained) {
        tbscp_wr(scp_data_ring, 0, scp_read_pos);
    }
}

/* Sysctls: hw.sensors.{hid,orientation} + kern.tbscp_* */
SYSCTL_NODE(_hw, OID_AUTO, sensors, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "TB375FC sensors");

static int
tbscp_hid_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = (tbscp_hid_ctl && !tb_stopping && (scp_ready || (tbscp_force >= 1 && tbscp_force <= 6))) ? 1 : 0;
    return SYSCTL_OUT(req, &val, sizeof(val));
}
SYSCTL_PROC(_hw_sensors, OID_AUTO, hid, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_hid_sysctl, "I", "1 when sensor orientation/motion is active for HID");

static int
tbscp_orient_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = (tbscp_force >= 1 && tbscp_force <= 6) ? tbscp_force : scp_orient.current;
    return SYSCTL_OUT(req, &val, sizeof(val));
}
SYSCTL_PROC(_hw_sensors, OID_AUTO, orientation, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_orient_sysctl, "I", "UIDeviceOrientation 0..6");

static int
tbscp_accel_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int32_t out[4] = { scp_dar_mg[0], scp_dar_mg[1], scp_dar_mg[2], (int32_t)scp_accel_samples };
    return SYSCTL_OUT(req, out, sizeof(out));
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_accel, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_accel_sysctl, "S", "Latest Darwin milli-g {dx,dy,dz,seq}");

static int
tbscp_gyro_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int32_t out[4] = { scp_gyro_mrads[0], scp_gyro_mrads[1], scp_gyro_mrads[2], (int32_t)scp_gyro_samples };
    return SYSCTL_OUT(req, out, sizeof(out));
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_gyro, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_gyro_sysctl, "S", "Latest Darwin milli-rad/s {gx,gy,gz,seq}");

static int
tbscp_light_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    uint32_t out[2] = { scp_light_lux, scp_light_samples };
    return SYSCTL_OUT(req, out, sizeof(out));
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_light, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_light_sysctl, "S", "Latest ambient light {lux,seq}");

static int
tbscp_axes_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int v = tbscp_axes;
    int err = sysctl_handle_int(oidp, &v, 0, req);
    if (!err && req->newptr && v >= 0 && v <= 3) {
        tbscp_axes = v;
        tb_orient_reset(&scp_orient);
        printf("tb375fc-scp: axes mode -> %d (detector reset)\n", tbscp_axes);
    }
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_axes, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbscp_axes_sysctl, "I", "Axis mapping mode 0..3");

SYSCTL_INT(_kern, OID_AUTO, tbscp_force, CTLFLAG_RW | CTLFLAG_LOCKED,
    &tbscp_force, 0, "Force UIDeviceOrientation (0=live, 1..6=forced)");
SYSCTL_INT(_kern, OID_AUTO, tbscp_hid, CTLFLAG_RW | CTLFLAG_LOCKED,
    &tbscp_hid_ctl, 0, "Enable HID orientation publishing (0/1)");

static int
tbscp_status_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char buf[448];
    int eff = (tbscp_force >= 1 && tbscp_force <= 6) ? tbscp_force : scp_orient.current;
    int n = snprintf(buf, sizeof(buf),
        "ready=%d on=%d/%d/%d step=%s err=%d sensors=%u accel=%s(gain=%u) gyro=%s(gain=%u) light=%s(gain=%u) "
        "samples=%u gyro_n=%u light_n=%u other=%u ring_err=%u raw=%d,%d,%d dar_mg=%d,%d,%d "
        "gyro=%d,%d,%d lux=%u orient=%d eff=%d force=%d axes=%d changes=%u hid=%d\n",
        scp_ready, scp_accel_on, scp_gyro_on, scp_light_on, scp_last_step, scp_last_err, scp_sensor_count,
        scp_accel_name[0] ? scp_accel_name : "-", scp_accel_gain,
        scp_gyro_name[0] ? scp_gyro_name : "-", scp_gyro_gain,
        scp_light_name[0] ? scp_light_name : "-", scp_light_gain,
        scp_accel_samples, scp_gyro_samples, scp_light_samples, scp_other_samples, scp_ring_errors,
        scp_raw[0], scp_raw[1], scp_raw[2],
        scp_dar_mg[0], scp_dar_mg[1], scp_dar_mg[2],
        scp_gyro_mrads[0], scp_gyro_mrads[1], scp_gyro_mrads[2], scp_light_lux,
        scp_orient.current, eff, tbscp_force, tbscp_axes, scp_orient_changes, tbscp_hid_ctl);
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return SYSCTL_OUT(req, buf, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbscp_status_sysctl, "A", "TB375FC SCP SensorHub diagnostic status");

static int
tbscp_ulog_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char msg[240];
    if (!req->newptr) return 0;
    size_t len = req->newlen;
    if (len == 0) return 0;
    if (len >= sizeof(msg)) len = sizeof(msg) - 1;
    int err = SYSCTL_IN(req, msg, len);
    if (err) return err;
    msg[len] = 0;
    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r')) msg[--len] = 0;
    if (len > 0) printf("tb375fc-scp: user: %s\n", msg);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbscp_ulog, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, tbscp_ulog_sysctl, "A", "Userland orientation/motion log bridge");

static void
tbscp_thread(__unused void *param, __unused wait_result_t wr)
{
    /* Wait briefly for early boot & UFS/display settle */
    for (int i = 0; i < 30 && !tb_stopping; i++) IOSleep(100);
    if (tb_stopping) { scp_worker = 0; return; }

    tb_orient_reset(&scp_orient);
    if (tbscp_boot() == 0) {
        if (tb_display_awake) {
            if (tbscp_set_accel(true) == 0) {
                printf("tb375fc-scp: accelerometer enabled at 50 Hz (gain=%u)\n", scp_accel_gain);
            }
            if (tbscp_set_gyro(true) == 0) {
                printf("tb375fc-scp: gyroscope enabled at 50 Hz (gain=%u)\n", scp_gyro_gain);
            }
            if (tbscp_set_light(true) == 0) {
                printf("tb375fc-scp: ambient light enabled at 5 Hz (gain=%u)\n", scp_light_gain);
            }
        }
        while (!tb_stopping) {
            if (!tb_display_awake) {
                if (scp_accel_on || scp_gyro_on || scp_light_on) {
                    (void)tbscp_set_accel(false);
                    (void)tbscp_set_gyro(false);
                    (void)tbscp_set_light(false);
                    printf("tb375fc-scp: paused sensors on display sleep\n");
                }
                IOSleep(500);
                continue;
            }
            if (!scp_accel_on) {
                if (tbscp_set_accel(true) == 0) {
                    (void)tbscp_set_gyro(true);
                    (void)tbscp_set_light(true);
                    printf("tb375fc-scp: resumed sensors on display wake\n");
                } else {
                    IOSleep(500);
                    continue;
                }
            }
            tbscp_poll_ring();
            IOSleep(40);
        }
        if (scp_accel_on) (void)tbscp_set_accel(false);
        if (scp_gyro_on) (void)tbscp_set_gyro(false);
        if (scp_light_on) (void)tbscp_set_light(false);
        tbscp_clock_drop();
        printf("tb375fc-scp: stopped (accel=%u gyro=%u light=%u lux=%u orient=%d changes=%u)\n",
            scp_accel_samples, scp_gyro_samples, scp_light_samples, scp_light_lux,
            scp_orient.current, scp_orient_changes);
    } else {
        printf("tb375fc-scp: boot failed at %s (%d); staying idle\n", scp_last_step, scp_last_err);
    }
    scp_worker = 0;
}

static void
tbscp_start(void)
{
    uint32_t on = 1;
    uint32_t axes = 0;
    uint32_t force = 0;
    PE_parse_boot_argn("tbscp", &on, sizeof(on));
    PE_parse_boot_argn("tbscp_axes", &axes, sizeof(axes));
    PE_parse_boot_argn("tbscp_force", &force, sizeof(force));
    if (axes <= 3) tbscp_axes = (int)axes;
    if (force <= 6) tbscp_force = (int)force;
    if (!on) {
        printf("tb375fc-scp: tbscp=0, disabled\n");
        return;
    }
    scp_worker = 1;
    thread_t th;
    if (kernel_thread_start(tbscp_thread, NULL, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
        printf("tb375fc-scp: started worker (axes=%d force=%d)\n", tbscp_axes, tbscp_force);
    } else {
        scp_worker = 0;
        printf("tb375fc-scp: thread start failed\n");
    }
}

#endif /* TB375FC_SCP_H */
