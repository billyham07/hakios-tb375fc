/* TB375FC dual SGM37604A, i2c13/3 @ 0x36 (FDT).
 * Reference: kquieter-debug/android_kernel_modules_tb375fc a98f4c8810aabf14b6abcc0fe59ccf5774b44af6,
 * kernel_device_modules-6.1/drivers/misc/mediatek/gate_ic/sgm37604a{,_second}.c;
 * SG Micro SGM37604A datasheet tables 3-6. 0x10 bit0 enables the device,
 * 0x11[6:5]=00 selects I2C dimming, 0x19/0x1a[3:0] are a 12-bit code.
 * LED current/boost voltage are never changed. Full scale is each chip's LK code.
 * Included AFTER tb375fc_batt.h for I2C register definitions, but uses independent
 * controller state: the battery worker may run concurrently. All bus accesses belong
 * to this worker; framebuffer/sysctl callbacks only publish requested state.
 */
#include <sys/sysctl.h>
#include <kern/sched_prim.h>

extern int tb375fc_panel_set_power(int on) __attribute__((weak));
extern void tb375fc_touch_panel_power(int on) __attribute__((weak));

static vm_offset_t bl_bus[2];
static const uint8_t bl_regs[] = {0x10, 0x11, 0x19, 0x1a};
static uint8_t bl_lk[2][4];
static volatile int bl_worker, bl_ready, bl_level = 4095, bl_power = 1;
static int bl_applied = -1, bl_applied_power = -1, bl_error, bl_restored;
static int bl_code[2], bl_enable[2];
static int bl_event;
static uint32_t bl_mode = 2, bl_until = 320, bl_writes;

static uint16_t bl_rd(unsigned c, unsigned o) { return *(volatile uint16_t *)(bl_bus[c] + o); }
static void bl_wr(unsigned c, unsigned o, uint16_t v)
{
    *(volatile uint16_t *)(bl_bus[c] + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int
bl_xfer(unsigned c, uint8_t reg, uint8_t *value, bool read)
{
    uint16_t status;
    uint64_t end = b_uptime_ms() + 25;
    bl_wr(c, I_CTRL, (bl_rd(c, I_CTRL) & ~(IC_DIRCHG | IC_RS | IC_DMA | IC_DMAACK | IC_ASYNC)) |
        (read ? IC_DIRCHG | IC_RS : 0));
    bl_wr(c, I_SLAVE1, 0x36 << 1);
    bl_wr(c, I_ISTAT, 0x21f);
    bl_wr(c, I_FIFOCLR, 1);
    bl_wr(c, I_IMASK, 0);
    bl_wr(c, I_TLEN, read ? 1 : 2);
    bl_wr(c, I_TLENAUX, read ? 1 : 0);
    bl_wr(c, I_TACLEN, read ? 2 : 1);
    *(volatile uint8_t *)(bl_bus[c] + I_DATA) = reg;
    if (!read) *(volatile uint8_t *)(bl_bus[c] + I_DATA) = *value;
    __asm__ volatile("dsb sy" ::: "memory");
    bl_wr(c, I_START, 1);
    for (;;) {
        status = bl_rd(c, I_ISTAT);
        if (status & (IS_COMP | IS_ACKERR | IS_HSNACK | IS_ARB)) break;
        if (b_uptime_ms() >= end) {
            printf("tb375fc-bl: bus%u reg=0x%x timeout status=0x%x start=0x%x\n", c, reg, status, bl_rd(c, I_START));
            return ETIMEDOUT;
        }
        delay(50);
    }
    bl_wr(c, I_ISTAT, status);
    if (status & (IS_ACKERR | IS_HSNACK | IS_ARB)) {
        printf("tb375fc-bl: bus%u reg=0x%x error=0x%x\n", c, reg, status);
        return EIO;
    }
    if (read) *value = *(volatile uint8_t *)(bl_bus[c] + I_DATA);
    else bl_writes++;
    return 0;
}

static int
bl_set(unsigned c, uint8_t reg, uint8_t value)
{
    uint8_t rb = 0;
    int r = bl_xfer(c, reg, &value, false);
    if (!r) r = bl_xfer(c, reg, &rb, true);
    if (!r && rb != value) r = EIO;
    if (r) printf("tb375fc-bl: bus%u reg=0x%x write=0x%x read=0x%x r=%d\n", c, reg, value, rb, r);
    return r;
}

static void
bl_restore(void)
{
    int r = 0;
    /* Hide intermediate codes, then restore original mode, code and enable. */
    for (unsigned c = 0; c < 2; c++) {
        r |= bl_set(c, 0x10, bl_lk[c][0] & ~1u);
        for (unsigned j = 1; j < 4; j++) r |= bl_set(c, bl_regs[j], bl_lk[c][j]);
        r |= bl_set(c, 0x10, bl_lk[c][0]);
    }
    bl_restored = !r;
    printf("tb375fc-bl: LK state restored r=%d writes=%u\n", r, bl_writes);
}

/* Called by MiniIOMobileFramebuffer selector 12, not from an interrupt. */
void tb375fc_display_power(unsigned state);
void tb375fc_display_power(unsigned state)
{
    if (state > 1 || tb_stopping) return;
    bl_power = (int)state;
    thread_wakeup((event_t)&bl_event);
    printf("tb375fc-bl: IOMFB power=%u\n", state);
}

static int
bl_sysctl SYSCTL_HANDLER_ARGS
{
    int *target = (int *)arg1;
    int value = *target;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value < 0 || value > arg2) return EINVAL;
    if (!bl_ready || tb_stopping) return ENXIO;
    *target = value;
    thread_wakeup((event_t)&bl_event);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbbl_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    (void *)&bl_mode, 2, bl_sysctl, "I", "0 stop, 1 read-only, 2 control");
SYSCTL_PROC(_kern, OID_AUTO, tbbl_level, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    (void *)&bl_level, 4095, bl_sysctl, "I", "Requested backlight 0..4095 (LK full scale)");
SYSCTL_PROC(_kern, OID_AUTO, tbbl_power, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    (void *)&bl_power, 1, bl_sysctl, "I", "Display backlight power");
SYSCTL_INT(_kern, OID_AUTO, tbbl_ready, CTLFLAG_RD | CTLFLAG_LOCKED, (int *)&bl_ready, 0, "Both chips ready");
SYSCTL_INT(_kern, OID_AUTO, tbbl_applied, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_applied, 0, "Applied level");
SYSCTL_INT(_kern, OID_AUTO, tbbl_error, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_error, 0, "Last bus error");
SYSCTL_INT(_kern, OID_AUTO, tbbl_applied_power, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_applied_power, 0, "Applied power");
SYSCTL_INT(_kern, OID_AUTO, tbbl_code0, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_code[0], 0, "Chip 0 brightness code readback");
SYSCTL_INT(_kern, OID_AUTO, tbbl_code1, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_code[1], 0, "Chip 1 brightness code readback");
SYSCTL_INT(_kern, OID_AUTO, tbbl_enable0, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_enable[0], 0, "Chip 0 enable readback");
SYSCTL_INT(_kern, OID_AUTO, tbbl_enable1, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_enable[1], 0, "Chip 1 enable readback");
SYSCTL_INT(_kern, OID_AUTO, tbbl_restored, CTLFLAG_RD | CTLFLAG_LOCKED, &bl_restored, 0, "LK restore verified");

static int
bl_apply(int level, int power)
{
    int prev_power = bl_applied_power;
    if (power && prev_power == 0) {
        /* Wake touch/LPM in parallel with SLPOUT, then resume panel BEFORE enabling backlight. */
        tb_display_awake = 1;
        if (tb_awake_hook) tb_awake_hook(1);
        if (tb375fc_panel_set_power) (void)tb375fc_panel_set_power(1);
    }
    for (unsigned c = 0; c < 2; c++) {
        unsigned maximum = (bl_lk[c][2] << 4) | (bl_lk[c][3] & 15);
        unsigned code = (maximum * (unsigned)level + 2047) / 4095;
        int r;
        if (!power || !level) {
            if ((r = bl_set(c, 0x10, bl_lk[c][0] & ~1u))) return r;
        } else {
            if ((r = bl_set(c, 0x19, code >> 4)) ||
                (r = bl_set(c, 0x1a, (bl_lk[c][3] & 0xf0) | (code & 15))) ||
                (r = bl_set(c, 0x11, bl_lk[c][1] & ~0x60u)) ||
                (r = bl_set(c, 0x10, bl_lk[c][0]))) return r;
        }
    }
    for (unsigned c = 0; c < 2; c++) {
        uint8_t en, hi, lo;
        int r = bl_xfer(c, 0x10, &en, true) | bl_xfer(c, 0x19, &hi, true) | bl_xfer(c, 0x1a, &lo, true);
        if (r) return r;
        bl_code[c] = (hi << 4) | (lo & 15); bl_enable[c] = en;
    }
    bl_applied = level; bl_applied_power = power;
    tb_display_awake = power;
    if (!power && prev_power != 0) {
        /* Stop NT36532 touch while SPI2 clock is still ungated, before panel DISPOFF/SLPIN. */
        if (tb375fc_touch_panel_power) tb375fc_touch_panel_power(0);
    }
    if (tb_awake_hook) tb_awake_hook(power);
    printf("tb375fc-bl: applied level=%d power=%d readback=ok\n", level, power);
    if (!power && prev_power != 0) {
        /* Backlight is now off; put NT36532 panel into DISPOFF/SLPIN & stop dual DSI. */
        if (tb375fc_panel_set_power) (void)tb375fc_panel_set_power(0);
    } else if (power && prev_power == 0) {
        /* Panel & SPI2 clock are back on: reload NT36532 touch firmware asynchronously. */
        if (tb375fc_touch_panel_power) tb375fc_touch_panel_power(1);
    }
    return 0;
}

static void
bl_thread(__unused void *p, __unused wait_result_t w)
{
    unsigned have = 0;
    /* Make the first MMIO access observable over USB, including a stalled mapping.
     * tbbl=1 keeps the worker read-only for online diagnostics. */
    while (!tb_stopping && b_uptime_ms() < 60000) IOSleep(100);
    if (tb_stopping || !g_health_ms || b_uptime_ms() - g_health_ms > 30000) goto done;
    for (unsigned c = 0; c < 2; c++) {
        unsigned phys = c ? 0x11f00000u : 0x11cc3000u;
        printf("tb375fc-bl: mapping i2c%u phys=0x%x\n", c ? 3 : 13, phys);
        bl_bus[c] = ml_io_map(phys, 0x1000);
        if (!bl_bus[c]) goto done;
        printf("tb375fc-bl: mapped i2c%u, reading controller\n", c ? 3 : 13);
        printf("tb375fc-bl: i2c%u timing=0x%x ltiming=0x%x ctrl=0x%x start=0x%x\n",
            c ? 3 : 13, bl_rd(c, I_TIMING), bl_rd(c, I_LTIM), bl_rd(c, I_CTRL), bl_rd(c, I_START));
        if (!bl_rd(c, I_TIMING) || (bl_rd(c, I_START) & 1)) goto done;
        for (unsigned j = 0; j < 4; j++)
            if ((bl_error = bl_xfer(c, bl_regs[j], &bl_lk[c][j], true))) goto done;
        have++;
        printf("tb375fc-bl: chip%u LK enable=%02x mode=%02x msb=%02x lsb=%02x\n",
            c, bl_lk[c][0], bl_lk[c][1], bl_lk[c][2], bl_lk[c][3]);
    }
    bl_ready = 1; /* tbbl=1 remains read-only until SSH sets kern.tbbl_mode=2 */
    while (!tb_stopping && bl_mode && (!bl_until || b_uptime_ms() < (uint64_t)bl_until * 1000)) {
        int level = bl_level, power = bl_power;
        if (bl_mode >= 2 && (level != bl_applied || power != bl_applied_power)) {
            bl_error = bl_apply(level, power);
            if (bl_error) break;
        }
        assert_wait_timeout((event_t)&bl_event, THREAD_UNINT, bl_applied_power ? 20 : 200, NSEC_PER_MSEC);
        if (tb_stopping || bl_power != bl_applied_power || bl_level != bl_applied)
            clear_wait(current_thread(), THREAD_AWAKENED);
        else
            thread_block(THREAD_CONTINUE_NULL);
    }
    bl_ready = 0;
    tb_display_awake = 1;
    if (tb_awake_hook) tb_awake_hook(1);
    if (tb375fc_panel_set_power) (void)tb375fc_panel_set_power(1);
    if (have == 2 && bl_writes) bl_restore();
done:
    bl_ready = 0;
    bl_worker = 0;
}

static void
tbbl_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbbl", &bl_mode, sizeof(bl_mode));
    if (!bl_mode) return;
    if (tb_resident) bl_until = 0;
    PE_parse_boot_argn("tbbl_until", &bl_until, sizeof(bl_until));
    bl_worker = 1;
    if (kernel_thread_start(bl_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
    else bl_worker = 0;
}
