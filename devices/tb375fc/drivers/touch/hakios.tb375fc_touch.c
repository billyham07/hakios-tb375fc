/* TB375FC NT36532 touch, runtime half: stage0 identifies the IC and downloads its firmware
 * (stage0/touch_probe.c, protocol from UniXNU ShengNovatekTouch) and hands over in
 * /chosen/tb375fc-touch = {1, SPI2 base, GPIO base, event buffer, x_max, y_max}.
 * Here: MTK SPI2 in FIFO mode (spi-mt65xx.c, mt6985 compat, software CS). A kernel worker
 * (polling fallback from HelioDarwin 0192 sweet_touch.c) reads 64 bytes on an EINT wake or while GPIO9 is low
 * of the event buffer and decodes the point records. A frame whose decoded fingers equal the
 * previous one is dropped (the IC repeats a frame while INT stays low). Each changed frame goes
 * to /dev/tbtouch0 and to the digitizer IOHIDEventService (hakios.tb375fc_hid.cpp).
 * tbtouch_bridge=1 instead posts to HakiOS's /dev/hakios-touch queue, consumed by
 * userland/src/inject.c inside backboardd. tbtouch_rotate=0..3 rotates normalized
 * coordinates clockwise by quarter turns; standalone raw/HID coordinates stay unchanged.
 * Resident mode uses GPIO9's EINT (N instance, bit5, shared GIC INTID 341), with a
 * 100 ms backstop; timed-return mode retains the 2 ms poller. EINT layout and
 * mask/ack/type sequence: MT6897 vendor pinctrl/mediatek/mtk-eint.c. Routing comes
 * from this device's FDT mediatek,pins (9,3,5,1), not the GPIO number as a bit.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <sys/uio.h>
#include <sys/hakios.input.h>
#include <miscfs/devfs/devfs.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <machine/machine_routines.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include "tb375fc_touch.h"

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);
extern void IOSleep(unsigned int milliseconds);
extern kern_return_t kernel_thread_start(thread_continue_t, void *, thread_t *);
extern void thread_deallocate(thread_t);
extern int tb375fc_hid_touch_start(void);
extern int tb375fc_hid_touch_frame(uint32_t mask, const int *x, const int *y);
extern int tb375fc_framebuffer_map_touch(uint32_t panel_x, uint32_t panel_y, uint32_t *x, uint32_t *y);
#define SPI_CFG1 0x04
#define SPI_TX 0x10
#define SPI_RX 0x14
#define SPI_CMD 0x18
#define SPI_ST0 0x1c
#define SPI_ST1 0x20
#define SPI_PAD 0x24
#define SPI_CFG2 0x28
#define CMD_ACT (1u<<0)
#define CMD_RST (1u<<2)
#define CMD_DEASSERT (1u<<5)
#define CMD_SAMPLE (1u<<6)
#define CMD_CSPOL (1u<<7)
#define CMD_CPHA (1u<<8)
#define CMD_CPOL (1u<<9)
#define CMD_RXDMA (1u<<10)
#define CMD_TXDMA (1u<<11)
#define CMD_TXMSB (1u<<12)
#define CMD_RXMSB (1u<<13)
#define CMD_RXEND (1u<<14)
#define CMD_TXEND (1u<<15)
#define CMD_IE (3u<<16)
#define CMD_CSPIN (1u<<18)
#define CMD_NONIDLE (1u<<19)
#define CMD_LOOP (1u<<21)
#define GPIO_DOUT1_SET 0x114
#define GPIO_DOUT1_CLR 0x118
#define GPIO_DIN0 0x200
#define TP_INT_BIT (1u<<9)          /* GPIO9, low while the IC has an event */
#define TP_RST_BIT (1u<<28)         /* GPIO60 (bit 28 in bank 1, TP_RESX active-low) */
#define MAX_FINGERS 10

#include "NvtProtocol.h"
#define delay nvt_proto_delay
#include "NvtProtocol.inc"
#undef delay

static vm_offset_t spi, gpio;
static uint32_t event_buf, xmax, ymax;
static int ready;
static uint32_t sequence, down_mask, xfers, timeouts;
static uint32_t frames, repeats, hid_sent, hid_errors, last_hid_error;
static uint32_t input_bridge, input_rotation, bridged, bridge_logged, bridge_down, bridge_ignored;
static int last_x[MAX_FINGERS + 1], last_y[MAX_FINGERS + 1];
static struct tb_touch_event queue[32];
static unsigned qhead, qtail;
static LCK_GRP_DECLARE(touch_grp, "tb375fc-touch");
static LCK_MTX_DECLARE(touch_lock, &touch_grp);

extern bool gic_v3_spi_attach_allowed(void);
extern kern_return_t gic_v3_spi_attach(uint32_t, bool, void (*)(void *, uint32_t), void *);
extern void gic_v3_spi_mask(uint32_t);
#define TOUCH_INTID 341u
#define EINT_BIT (1u << 5)
#define E_STAT 0x000
#define E_ACK 0x040
#define E_MASK 0x080
#define E_MASK_SET 0x0c0
#define E_MASK_CLR 0x100
#define E_SENS 0x140
#define E_SENS_SET 0x180
#define E_SENS_CLR 0x1c0
#define E_SOFT 0x200
#define E_SOFT_SET 0x240
#define E_SOFT_CLR 0x280
#define E_POL 0x300
#define E_POL_SET 0x340
#define E_POL_CLR 0x380
#define E_DOM 0x400
#define E_DBNC 0x504            /* local pin5: byte1 in debounce word1 */
static const uint32_t eint_phys[5] = {0x11ce0000, 0x11de0000, 0x11e90000, 0x11fe0000, 0x1c01e000};
static const unsigned eint_ports[5] = {1, 2, 1, 1, 1};
static vm_offset_t eint[5];
static uint32_t eint_masks[5][2], eint_sens, eint_pol, eint_dom, eint_dbnc, eint_soft;
static uint32_t irq_use, irq_saved, polls, waits, irq_reads, max_contacts;
static volatile uint32_t irq_n, irq_seen, irq_fault, irq_tests;
static volatile int touch_stopping, touch_worker, touch_panel_off, touch_need_resume;
static uint32_t touch_resumes, touch_resume_errs, post_resume_ev_logged;
static uint32_t touch_wdt_cnt, touch_wdt_recovers, touch_wake_recovers;
static uint32_t touch_reload_mode = 1; /* 0=pause only, 1=no_ds+50ms_rst, 2=no_ds+500ms_rst, 3=ds+10ms_rst */
static int touch_reload_sysctl SYSCTL_HANDLER_ARGS {
    int v = (int)touch_reload_mode, err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr) return err;
    if (v < 0 || v > 3) return EINVAL;
    touch_reload_mode = (uint32_t)v;
    printf("tb375fc-touch: reload_mode=%u\n", touch_reload_mode);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbtouch_reload, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, touch_reload_sysctl, "I", "0=pause, 1=no_ds+50ms_rst, 2=no_ds+500ms_rst, 3=ds+10ms_rst");
static int touch_recover_sysctl SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_kern, OID_AUTO, tbtouch_recover, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, touch_recover_sysctl, "I", "Write 1 to force immediate NT36532 FW reload");
static uint8_t nvt_fw_buf[262144];
static uint8_t nvt_scratch[NVT_TRANSFER_LEN + 8];
static uint8_t nvt_rxbuf[NVT_READ_MAX + 2];
static struct nvt_bus nvt_bus_ops;
static struct nvt_chip nvt_chip_st;
static struct nvt_fw nvt_fw_st;
static int nvt_fw_ready;
static int touch_irq_test SYSCTL_HANDLER_ARGS;
static int touch_status SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_kern, OID_AUTO, tbtouch_irq_test, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, touch_irq_test, "I", "Write 1 to exercise the real EINT/GIC software interrupt");
SYSCTL_PROC(_kern, OID_AUTO, tbtouch_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, touch_status, "A", "TB375FC touch counters");

static uint32_t rd(vm_offset_t b, unsigned o) { return *(volatile uint32_t *)(b + o); }
static void wr(vm_offset_t b, unsigned o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void spi_cs(int on) {
    uint32_t c = rd(spi, SPI_CMD);
    if (on) { wr(spi, SPI_CMD, c | CMD_CSPOL); return; }
    wr(spi, SPI_CMD, c & ~CMD_CSPOL); c = rd(spi, SPI_CMD);
    wr(spi, SPI_CMD, c | CMD_RST); wr(spi, SPI_CMD, c & ~CMD_RST);
}
/* The shared parent must not deliver an unowned LK source while we own it. Save
 * all six mask words, enable only GPIO9, and restore the complete entry masks. */
static void touch_irq(__unused void *ctx, __unused uint32_t intid) {
    vm_offset_t e = eint[3];
    /* STAT is the masked status: snapshot it BEFORE masking, as mtk_eint_irq_handler does. */
    uint32_t pending = rd(e, E_STAT), soft = rd(e, E_SOFT);
    wr(e, E_MASK_SET, EINT_BIT);
    if (pending & EINT_BIT) {
        if (soft & EINT_BIT) { irq_tests++; wr(e, E_SOFT_CLR, EINT_BIT); }
        wr(e, E_ACK, EINT_BIT);
    } else {
        irq_fault = 1; gic_v3_spi_mask(TOUCH_INTID);
    }
    if (++irq_n - irq_seen > 64) { irq_fault = 2; gic_v3_spi_mask(TOUCH_INTID); }
    thread_wakeup((event_t)&irq_n);
}
static void touch_irq_restore(void) {
    if (!irq_saved) return;
    vm_offset_t e = eint[3];
    wr(e, E_MASK_SET, EINT_BIT);
    gic_v3_spi_mask(TOUCH_INTID); /* slot retained: GIC quiesce restores its original config/route */
    wr(e, E_SOFT_CLR, EINT_BIT); wr(e, E_ACK, EINT_BIT);
    wr(e, eint_sens ? E_SENS_SET : E_SENS_CLR, EINT_BIT);
    wr(e, eint_pol ? E_POL_SET : E_POL_CLR, EINT_BIT);
    wr(e, E_DOM, (rd(e, E_DOM) & ~EINT_BIT) | eint_dom);
    wr(e, E_DBNC + 0x200, 0xff00); /* debounce CLR alias */
    wr(e, E_DBNC + 0x100, eint_dbnc);
    if (eint_soft) wr(e, E_SOFT_SET, EINT_BIT);
    unsigned mismatches = 0;
    for (unsigned i = 0; i < 5; i++) for (unsigned p = 0; p < eint_ports[i]; p++) {
        wr(eint[i], E_MASK_SET + p * 4, ~0u);
        wr(eint[i], E_MASK_CLR + p * 4, ~eint_masks[i][p]);
        if (rd(eint[i], E_MASK + p * 4) != eint_masks[i][p]) mismatches++;
    }
    mismatches += (rd(e, E_SENS) & EINT_BIT) != eint_sens;
    mismatches += (rd(e, E_POL) & EINT_BIT) != eint_pol;
    mismatches += (rd(e, E_DOM) & EINT_BIT) != eint_dom;
    mismatches += (rd(e, E_DBNC) & 0xff00) != eint_dbnc;
    printf("tb375fc-touch: EINT restored mismatches=%u irqs=%u tests=%u fault=%u polls=%u waits=%u irq_reads=%u max_contacts=%u\n",
        mismatches, irq_n, irq_tests, irq_fault, polls, waits, irq_reads, max_contacts);
    irq_saved = 0;
}
static void touch_irq_start(void) {
    if (!irq_use || !gic_v3_spi_attach_allowed()) { irq_use = 0; return; }
    for (unsigned i = 0; i < 5; i++) {
        eint[i] = ml_io_map(eint_phys[i], 0x1000);
        if (!eint[i]) { irq_use = 0; return; }
    }
    vm_offset_t e = eint[3];
    eint_sens = rd(e, E_SENS) & EINT_BIT; eint_pol = rd(e, E_POL) & EINT_BIT;
    eint_dom = rd(e, E_DOM) & EINT_BIT; eint_dbnc = rd(e, E_DBNC) & 0xff00;
    eint_soft = rd(e, E_SOFT) & EINT_BIT;
    for (unsigned i = 0; i < 5; i++) for (unsigned p = 0; p < eint_ports[i]; p++) {
        eint_masks[i][p] = rd(eint[i], E_MASK + p * 4);
        wr(eint[i], E_MASK_SET + p * 4, ~0u);
    }
    /* LOS NVT-ts requests rising edge. Read the event even when DIN is already high. */
    wr(e, E_POL_SET, EINT_BIT); wr(e, E_SENS_CLR, EINT_BIT);
    wr(e, E_DBNC + 0x200, 0xff00);
    wr(e, E_DOM, rd(e, E_DOM) | EINT_BIT);
    wr(e, E_SOFT_CLR, EINT_BIT); wr(e, E_ACK, EINT_BIT);
    kern_return_t kr = gic_v3_spi_attach(TOUCH_INTID, false, touch_irq, NULL);
    printf("tb375fc-touch: EINT-N bit5 GPIO9 -> INTID %u attach=%d old sens=%x pol=%x dom=%x dbnc=%x mask=%x\n",
        TOUCH_INTID, kr, eint_sens, eint_pol, eint_dom, eint_dbnc, eint_masks[3][0]);
    if (kr != KERN_SUCCESS) {
        /* No GIC slot exists, so restore just the peripheral state. */
        wr(e, eint_sens ? E_SENS_SET : E_SENS_CLR, EINT_BIT);
        wr(e, eint_pol ? E_POL_SET : E_POL_CLR, EINT_BIT);
        wr(e, E_DOM, (rd(e, E_DOM) & ~EINT_BIT) | eint_dom);
        wr(e, E_DBNC + 0x100, eint_dbnc);
        if (eint_soft) wr(e, E_SOFT_SET, EINT_BIT);
        for (unsigned i = 0; i < 5; i++) for (unsigned p = 0; p < eint_ports[i]; p++)
            wr(eint[i], E_MASK_CLR + p * 4, ~eint_masks[i][p]);
        irq_use = 0; return;
    }
    irq_saved = 1;
}
static int touch_recover_sysctl SYSCTL_HANDLER_ARGS {
    int v = 0, err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr) return err;
    if (v != 1) return EINVAL;
    lck_mtx_lock(&touch_lock);
    if (!ready || touch_stopping || touch_panel_off) err = ENXIO;
    else {
        touch_wdt_cnt = 0;
        touch_wake_recovers = 0;
        touch_need_resume = 1;
        if (irq_saved) wr(eint[3], E_MASK_SET, EINT_BIT);
    }
    lck_mtx_unlock(&touch_lock);
    if (!err) thread_wakeup((event_t)&irq_n);
    return err;
}
static int touch_irq_test SYSCTL_HANDLER_ARGS {
    int value = 0, error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value != 1) return EINVAL;
    lck_mtx_lock(&touch_lock);
    if (!irq_saved || touch_stopping || irq_fault) error = ENXIO;
    else wr(eint[3], E_SOFT_SET, EINT_BIT);
    lck_mtx_unlock(&touch_lock);
    return error;
}
static int touch_status SYSCTL_HANDLER_ARGS {
    char line[384];
    lck_mtx_lock(&touch_lock);
    snprintf(line, sizeof(line), "irq=%u irqs=%u tests=%u fault=%u polls=%u waits=%u irq_reads=%u frames=%u repeats=%u events=%u max_contacts=%u bridged=%u timeouts=%u panel_off=%d fw=%d resumes=%u rerr=%u",
        irq_use, irq_n, irq_tests, irq_fault, polls, waits, irq_reads, frames, repeats, sequence, max_contacts, bridged, timeouts,
        touch_panel_off, nvt_fw_ready, touch_resumes, touch_resume_errs);
    lck_mtx_unlock(&touch_lock);
    return sysctl_handle_string(oidp, line, sizeof(line), req);
}
int tb375fc_touch_stop(void);
int tb375fc_touch_stop(void) {
    touch_stopping = 1;
    thread_wakeup((event_t)&irq_n);
    for (unsigned i = 0; touch_worker && i < 200; i++) IOSleep(10);
    return touch_worker;
}
/* Full duplex, CS held across 32-byte FIFO packets (stage0 configured CMD/CFG2/PAD). */
static int spi_xfer(const uint8_t *tx, uint8_t *rx, unsigned len) {
    xfers++;
    spi_cs(1);
    for (unsigned done = 0; done < len;) {
        unsigned n = len - done > 32 ? 32 : len - done;
        uint32_t c1 = rd(spi, SPI_CFG1) & ~(0xffff0000u | 0xff00u);
        wr(spi, SPI_CFG1, c1 | ((n - 1) << 16));
        for (unsigned i = 0; i < n; i += 4) {
            uint32_t w = 0;
            for (unsigned b = 0; b < 4 && i + b < n; b++) w |= (uint32_t)(tx ? tx[done + i + b] : 0) << (8 * b);
            wr(spi, SPI_TX, w);
        }
        wr(spi, SPI_CMD, rd(spi, SPI_CMD) | CMD_ACT);
        unsigned spins = 0;
        while (!rd(spi, SPI_ST1)) {
            if (++spins > 100000) { timeouts++; spi_cs(0); return EIO; }
            delay(1);
        }
        (void)rd(spi, SPI_ST0);
        for (unsigned i = 0; i < n; i += 4) {
            uint32_t w = rd(spi, SPI_RX);
            if (rx) for (unsigned b = 0; b < 4 && i + b < n; b++) rx[done + i + b] = (uint8_t)(w >> (8 * b));
        }
        done += n;
    }
    spi_cs(0);
    return 0;
}
static void spi_init(uint32_t sck_half) {
    uint32_t c = rd(spi, SPI_CMD);
    c |= CMD_RST; wr(spi, SPI_CMD, c); c &= ~CMD_RST;
    c |= CMD_NONIDLE | CMD_CSPIN | CMD_TXMSB | CMD_RXMSB;
    c &= ~(CMD_LOOP | CMD_CPHA | CMD_CPOL | CMD_TXEND | CMD_RXEND | CMD_CSPOL |
           CMD_SAMPLE | CMD_TXDMA | CMD_RXDMA | CMD_DEASSERT | CMD_IE);
    c = (c & ~(7u << 22)) | (3u << 22); /* FDT mediatek,tickdly = <3 ...> */
    wr(spi, SPI_CMD, c);
    wr(spi, SPI_PAD, 0);
    wr(spi, SPI_CFG2, (sck_half << 16) | sck_half);
}
/* NT36532 register read: page select (0xff, addr>>15, addr>>7), then [addr&0x7f, dummy] + data. */
static int tb_nvt_read(uint32_t addr, uint8_t *out, unsigned n) {
    uint8_t tx[66] = {0}, rx[66];
    tx[0] = 0xff; tx[1] = (uint8_t)(addr >> 15); tx[2] = (uint8_t)(addr >> 7);
    int e = spi_xfer(tx, NULL, 3);
    if (e) return e;
    bzero(tx, sizeof(tx)); tx[0] = (uint8_t)(addr & 0x7f);
    if ((e = spi_xfer(tx, rx, n + 2))) return e;
    bcopy(rx + 2, out, n);
    return 0;
}
static int tb_nvt_write_byte(uint32_t addr, uint8_t v) {
    uint8_t tx[3] = {0xff, (uint8_t)(addr >> 15), (uint8_t)(addr >> 7)};
    int e = spi_xfer(tx, NULL, 3);
    if (e) return e;
    uint8_t wrbuf[2] = {(uint8_t)((addr & 0x7f) | 0x80), v};
    return spi_xfer(wrbuf, NULL, 2);
}
static int nvt_bus_xfer(__unused void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    return spi_xfer(tx, rx, (unsigned)len);
}
static void nvt_bus_delay(__unused void *ctx, unsigned ms) {
    IOSleep(ms);
}
static void push(uint32_t id, uint32_t status, uint32_t x, uint32_t y, uint32_t w, uint32_t p) {
    unsigned next = (qtail + 1) % 32;
    if (next == qhead) qhead = (qhead + 1) % 32;   /* full: drop the oldest */
    queue[qtail] = (struct tb_touch_event){TB_TOUCH_VERSION, ++sequence, id, status, x, y, w, p};
    qtail = next;
    if (input_bridge) {
        /* HakiOS UP retains the last position; the raw ABI's UP still has x=y=0. */
        uint32_t px = status ? x : (uint32_t)last_x[id], py = status ? y : (uint32_t)last_y[id];
        uint32_t nx = (uint32_t)((uint64_t)px * 65535 / (xmax / 10 - 1));
        uint32_t ny = (uint32_t)((uint64_t)py * 65535 / (ymax / 10 - 1));
        uint32_t bx = nx, by = ny;
        switch (input_rotation) {
        case 1: bx = 65535 - ny; by = nx; break;
        case 2: bx = 65535 - nx; by = 65535 - ny; break;
        case 3: bx = ny; by = 65535 - nx; break;
        }
        int inside = tb375fc_framebuffer_map_touch(bx, by, &bx, &by);
        uint32_t bit = 1u << (id - 1);
        if (status == 1) {
            if (!inside) { bridge_ignored++; return; } /* black bars are not part of the display */
            bridge_down |= bit;
        } else if (!(bridge_down & bit)) {
            return; /* a stroke that began outside does not become a new touch on entry */
        }
        if (!status) bridge_down &= ~bit;
        /* An accepted stroke leaving the viewport is clamped, including its UP: no stuck finger. */
        uint32_t type = status == 1 ? HAKIOS_TOUCH_DOWN : status == 2 ? HAKIOS_TOUCH_MOVE : HAKIOS_TOUCH_UP;
        hakios_touch_post(type, id - 1, bx, by);
        bridged++;
        if (status != 2 && bridge_logged++ < 48)
            printf("tb375fc-touch: bridge type=%u finger=%u raw=%u,%u normalized=%u,%u rotate=%u\n",
                type, id - 1, px, py, bx, by, input_rotation);
    }
}
/* One poll (touch_lock held): if the IC has an event, decode it; 1 when the fingers changed. */
static int poll_ic(int force) {
    if (!force && (rd(gpio, GPIO_DIN0) & TP_INT_BIT)) return 0;
    uint8_t ev[64];
    int e = tb_nvt_read(event_buf, ev, sizeof(ev));
    if (e) return -e;
    if (touch_resumes && force && post_resume_ev_logged < 4) {
        post_resume_ev_logged++;
        printf("tb375fc-touch: post-resume irq ev=%02x %02x %02x %02x %02x %02x %02x %02x din=%u\n",
            ev[0], ev[1], ev[2], ev[3], ev[4], ev[5], ev[6], ev[7],
            (rd(gpio, GPIO_DIN0) & TP_INT_BIT) ? 1u : 0u);
    }
    /* buntOS 0031 nvt_spi_is_wdt_report: 6 bytes of 0xfd/0xfe means the NT36532
     * watchdog reset the firmware; trigger clean TP_RESX + FW reload recovery. */
    int is_wdt = 1;
    for (unsigned i = 0; i < 6; i++)
        if (ev[i] != 0xfd && ev[i] != 0xfe) { is_wdt = 0; break; }
    if (is_wdt) {
        if (++touch_wdt_cnt >= 10 && touch_reload_mode && nvt_fw_ready && touch_wake_recovers < 3) {
            if (touch_wake_recovers == 0) {
                uint8_t hm[16] = {0}, hs[16] = {0};
                (void)tb_nvt_read(0x121AFC, hm, sizeof(hm));
                (void)tb_nvt_read(0x121B80, hs, sizeof(hs));
                printf("tb375fc-touch: WDT hist ICM=%02x%02x%02x%02x %02x%02x%02x%02x ICS=%02x%02x%02x%02x %02x%02x%02x%02x\n",
                    hm[0], hm[1], hm[2], hm[3], hm[4], hm[5], hm[6], hm[7],
                    hs[0], hs[1], hs[2], hs[3], hs[4], hs[5], hs[6], hs[7]);
            }
            touch_wdt_cnt = 0;
            touch_wdt_recovers++;
            touch_wake_recovers++;
            touch_need_resume = 1;
            if (irq_saved) wr(eint[3], E_MASK_SET, EINT_BIT);
            printf("tb375fc-touch: WDT report (0x%02x) -> auto-recover #%u\n", ev[0], touch_wdt_recovers);
        }
        return 0;
    }
    touch_wdt_cnt = 0;
    uint32_t seen = 0;
    int x[MAX_FINGERS + 1] = {0}, y[MAX_FINGERS + 1] = {0}, p[MAX_FINGERS + 1] = {0};
    for (unsigned i = 0; i < MAX_FINGERS; i++) {
        const uint8_t *r = ev + 6 * i;
        uint32_t id = r[0] >> 3, st = r[0] & 7;
        if (!id || id > MAX_FINGERS || (st != 1 && st != 2)) continue;
        /* This firmware's record: [id<<3|status][x 16-bit BE][y 16-bit BE][pressure], x/y in units
         * of 1/10 pixel (fw_info range 18400x29440). Not the classic nt36xxx 12-bit packing: a
         * slide moved y 0x00fa..0x45dc in ~7 ms frames (devloop 20261107T181304Z). */
        uint32_t xr = ((uint32_t)r[1] << 8) | r[2], yr = ((uint32_t)r[3] << 8) | r[4];
        if (xr >= xmax || yr >= ymax) continue;
        seen |= 1u << id;
        x[id] = (int)(xr / 10); y[id] = (int)(yr / 10); p[id] = r[5];
    }
    frames++;
    unsigned contacts = (unsigned)__builtin_popcount(seen);
    if (contacts > max_contacts) max_contacts = contacts;
    /* Same fingers at the same pixels as the last frame: nothing happened (pressure alone is not a move). */
    int same = seen == down_mask;
    for (unsigned id = 1; same && id <= MAX_FINGERS; id++)
        if ((seen & (1u << id)) && (x[id] != last_x[id] || y[id] != last_y[id])) same = 0;
    if (same) { repeats++; return 0; }
    for (unsigned id = 1; id <= MAX_FINGERS; id++) {
        if (seen & (1u << id)) {
            int held = (down_mask & (1u << id)) != 0;
            if (held && x[id] == last_x[id] && y[id] == last_y[id]) continue;   /* another finger moved */
            push(id, held ? 2 : 1, (uint32_t)x[id], (uint32_t)y[id], 0, (uint32_t)p[id]);
            last_x[id] = x[id]; last_y[id] = y[id];
        } else if (down_mask & (1u << id)) {
            push(id, 0, 0, 0, 0, 0);
        }
    }
    down_mask = seen;
    /* HID finger slots 0..9 are firmware ids 1..10. */
    if (!input_bridge) {
        int r = tb375fc_hid_touch_frame(seen >> 1, x + 1, y + 1);
        if (r) { hid_errors++; last_hid_error = (uint32_t)r; } else hid_sent++;
    }
    return 1;
}

extern volatile int tb_display_awake __attribute__((weak));

/* Called by tb375fc_backlight.h around panel DISPOFF/SLPIN and SLPOUT/DISPON
 * (buntOS 0183 / vendor nt36xxx.c: NT36532 TDDI stops/loses touch firmware on
 * panel sleep and needs SPI2 re-init + firmware download once the panel is on). */
void tb375fc_touch_panel_power(int on);
void tb375fc_touch_panel_power(int on) {
    if (!ready || touch_stopping) return;
    lck_mtx_lock(&touch_lock);
    if (!on) {
        touch_panel_off = 1;
        touch_need_resume = 0;
        if (irq_saved) {
            wr(eint[3], E_MASK_SET, EINT_BIT);
            wr(eint[3], E_ACK, EINT_BIT);
        }
        int de = -1;
        if (touch_reload_mode == 3) {
            /* NVT_CMD_DEEP_SLEEP (0x11) + 50 ms settle (vendor nt36xxx.c:3559). */
            spi_init(49u);
            de = tb_nvt_write_byte(event_buf + NVT_EVENT_HOST_CMD, 0x11);
            IOSleep(50);
        }
        for (unsigned id = 1; id <= MAX_FINGERS; id++)
            if (down_mask & (1u << id)) push(id, 0, 0, 0, 0, 0);
        down_mask = 0;
        printf("tb375fc-touch: panel_off mode=%u deep_sleep=%d irqs=%u polls=%u\n",
            touch_reload_mode, de, irq_n, polls);
    } else {
        touch_panel_off = 0;
        touch_need_resume = 1;
        touch_wdt_cnt = 0;
        touch_wake_recovers = 0;
    }
    lck_mtx_unlock(&touch_lock);
    thread_wakeup((event_t)&irq_n);
}

/* Re-initialize SPI2 and reload NT36532 SRAM firmware after panel resume (touch_lock held).
 * Follows buntOS 0031 nvt_spi_power_on() + nvt_spi_boot():
 *   TP_RESX(GPIO60) low -> ENG_RST (0x7FFF80 <- 0x5A) while TP_RESX is still low ->
 *   TP_RESX high + 12 ms -> bootloader_reset (0x69) + download + wait REK (>=0xa1) + fw_info. */
static void touch_resume_locked(void) {
    touch_need_resume = 0;
    uint64_t t0 = mach_absolute_time(), ns = 0;
    uint32_t mode = touch_reload_mode;
    uint8_t post_rst = 0, ev8[8] = {0};
    int eng_rc = -99, dl_rc = -99, rek_rc = -99, info_rc = -99;
    struct nvt_fw_info info;
    bzero(&info, sizeof(info));
    if (!mode) {
        spi_init(49u);
        (void)tb_nvt_read(event_buf + 0x60, &post_rst, 1);
        info_rc = nvt_fw_ready ? nvt_get_fw_info(&nvt_chip_st, &info) : -1;
        (void)tb_nvt_read(event_buf, ev8, sizeof(ev8));
        touch_resumes++;
    } else if (nvt_fw_ready) {
        /* Let NT36532 display video & internal TP_SYNC settle after SLPOUT/DISPON before
         * resetting the touch MCU (async on touch_thread; does not delay display wake). */
        IOSleep(150);
        if (touch_panel_off || touch_stopping) return;
        spi_init(49u); /* 2 MHz for reset commands */
        if (mode == 1 || mode == 2) {
            /* sw_reset_idle (0x1FB43E <- 0xA5) + clear ACI error flag (0x1FB605 <- 0xA5) */
            (void)tb_nvt_write_byte(0x1FB43E, 0xA5);
            IOSleep(2);
            (void)tb_nvt_write_byte(0x1FB605, 0xA5);
            IOSleep(2);
        }
        unsigned rst_ms = (mode == 2) ? 500u : (mode == 1 ? 50u : 10u);
        wr(gpio, GPIO_DOUT1_CLR, TP_RST_BIT); /* TP_RESX low */
        IOSleep(rst_ms);
        eng_rc = tb_nvt_write_byte(0x7FFF80, 0x5A);
        IOSleep(2);
        wr(gpio, GPIO_DOUT1_SET, TP_RST_BIT); /* TP_RESX high */
        IOSleep(12);
        /* Try ~6.5 MHz (~350-500 ms) first; fall back to stage0's 2 MHz if needed. */
        spi_init(15u);
        dl_rc = nvt_download_firmware(&nvt_chip_st, &nvt_fw_st);
        if (dl_rc) {
            spi_init(49u);
            dl_rc = nvt_download_firmware(&nvt_chip_st, &nvt_fw_st);
        }
        if (!dl_rc) {
            /* Wait up to 500 ms for baseline REK (>=0xa1, buntOS 0031 nvt_spi_boot). */
            for (unsigned i = 0; i <= 50; i++) {
                if (tb_nvt_read(event_buf + 0x60, &post_rst, 1) == 0 &&
                    post_rst >= 0xa1 && post_rst <= 0xaf) {
                    rek_rc = 0;
                    break;
                }
                IOSleep(10);
            }
            info_rc = nvt_get_fw_info(&nvt_chip_st, &info);
            spi_init(49u); /* restore stage0 2 MHz for normal event reads */
            (void)tb_nvt_read(event_buf, ev8, sizeof(ev8));
        }
        if (!dl_rc && !info_rc) {
            touch_resumes++;
        } else {
            touch_resume_errs++;
        }
    }
    if (irq_saved) {
        wr(eint[3], E_ACK, EINT_BIT);
        irq_seen = irq_n;
    }
    post_resume_ev_logged = 0;
    /* Log the first few physical touch events after resume to confirm hardware input. */
    if (bridge_logged > 40) bridge_logged = 40;
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    printf("tb375fc-touch: resumed #%u mode=%u eng=%d dl=%d(st=%u,att=%u) rek=%d(0x%02x) info=%d fw=0x%02x pid=0x%04x ev=%02x%02x%02x%02x din=%u irqs=%u ms=%u\n",
        touch_resumes, mode, eng_rc, dl_rc,
        nvt_chip_st.dl_stage, nvt_chip_st.dl_attempt, rek_rc, post_rst, info_rc, info.fw_ver, info.pid,
        ev8[0], ev8[1], ev8[2], ev8[3], (rd(gpio, GPIO_DIN0) & TP_INT_BIT) ? 1u : 0u,
        irq_n, (unsigned)(ns / NSEC_PER_MSEC));
}

/* No SPI work in interrupt context. Assert the wait before unmasking, so a
 * pending frame cannot wake us between the predicate and going to sleep. */
static void touch_thread(__unused void *param, __unused wait_result_t result) {
    touch_irq_start();
    while (!touch_stopping) {
        if (touch_panel_off) {
            assert_wait_timeout((event_t)&irq_n, THREAD_UNINT, 500, NSEC_PER_MSEC);
            if (touch_stopping || !touch_panel_off)
                clear_wait(current_thread(), THREAD_AWAKENED);
            else
                thread_block(THREAD_CONTINUE_NULL);
            continue;
        }
        int awake = (&tb_display_awake != NULL) ? tb_display_awake : 1;
        lck_mtx_lock(&touch_lock);
        if (touch_panel_off) {
            lck_mtx_unlock(&touch_lock);
            continue;
        }
        if (touch_need_resume) touch_resume_locked();
        uint32_t n = irq_n;
        int from_irq = n != irq_seen;
        int r = (awake || from_irq) ? poll_ic(from_irq) : 0;
        if (from_irq) irq_reads++;
        irq_seen = n;
        if (awake || from_irq) polls++;
        int active = down_mask != 0; /* this firmware idles with GPIO low between rising pulses */
        lck_mtx_unlock(&touch_lock);
        if (touch_panel_off) continue;
        if (irq_use && !irq_fault) {
            assert_wait_timeout((event_t)&irq_n, THREAD_UNINT, active ? 16 : (awake ? 100 : 1000), 1000 * NSEC_PER_USEC);
            if (!touch_panel_off) wr(eint[3], E_MASK_CLR, EINT_BIT);
            if (touch_stopping || touch_panel_off || touch_need_resume || irq_n != irq_seen) thread_wakeup((event_t)&irq_n);
            thread_block(THREAD_CONTINUE_NULL);
            waits++;
        } else IOSleep(awake ? (r > 0 ? 1 : 2) : 200);
    }
    lck_mtx_lock(&touch_lock);
    for (unsigned id = 1; id <= MAX_FINGERS; id++)
        if (down_mask & (1u << id)) push(id, 0, 0, 0, 0, 0);
    down_mask = 0;
    touch_irq_restore();
    lck_mtx_unlock(&touch_lock);
    touch_worker = 0;
}

static int touch_open(dev_t d, int f, __unused int t, __unused proc_t p) {
    if (minor(d) || !ready) return ENXIO;
    return (f & FWRITE) ? EROFS : 0;
}
static int touch_close(__unused dev_t d, __unused int f, __unused int t, __unused proc_t p) { return 0; }
/* Returns whole events; EWOULDBLOCK when there is none yet (callers poll, as /dev/tbkey0). */
static int touch_read(dev_t d, struct uio *u, __unused int f) {
    int error = 0;
    if (minor(d) || !ready) return ENXIO;
    if (uio_resid(u) < (user_ssize_t)sizeof(struct tb_touch_event)) return EINVAL;
    lck_mtx_lock(&touch_lock);
    if (qhead == qtail) error = EWOULDBLOCK;
    while (!error && qhead != qtail && uio_resid(u) >= (user_ssize_t)sizeof(struct tb_touch_event)) {
        struct tb_touch_event e = queue[qhead];
        error = uiomove((caddr_t)&e, sizeof(e), u);
        if (!error) {
            qhead = (qhead + 1) % 32;
            if (e.sequence <= 3) printf("tb375fc-touch: event seq=%u id=%u status=%u x=%u y=%u\n", e.sequence, e.id, e.status, e.x, e.y);
        }
    }
    lck_mtx_unlock(&touch_lock);
    return error;
}
static int touch_write(__unused dev_t d, __unused struct uio *u, __unused int f) { return EROFS; }
static int touch_ioctl(__unused dev_t d, __unused u_long c, __unused caddr_t a, __unused int f, __unused proc_t p) { return ENOTTY; }
static const struct cdevsw touch_cdev = {
    .d_open = touch_open, .d_close = touch_close, .d_read = touch_read, .d_write = touch_write,
    .d_ioctl = touch_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_ttys = NULL,
    .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat,
    .d_reserved_1 = eno_getc, .d_reserved_2 = eno_putc, .d_type = D_TTY,
};

void tb375fc_touch_init(void);
void
tb375fc_touch_init(void)
{
    DTEntry chosen, armio;
    const void *raw, *kind; unsigned bytes, kbytes; uint64_t h[6];
    if (SecureDTLookupEntry(NULL, "/chosen", &chosen) != kSuccess ||
        SecureDTGetProperty(chosen, "tb375fc-touch", &raw, &bytes) != kSuccess) {
        printf("tb375fc-touch: no handoff (stage0 firmware download failed or not built with --touch)\n");
        return;
    }
    if (bytes != sizeof(h)) goto bad;
    bcopy(raw, h, sizeof(h));
    if (SecureDTLookupEntry(NULL, "/arm-io", &armio) != kSuccess ||
        SecureDTGetProperty(armio, "device_type", &kind, &kbytes) != kSuccess ||
        kbytes != 7 || memcmp(kind, "mt6897", 7) ||
        h[0] != 1 || h[1] != 0x11012000 || h[2] != 0x10005000 || !h[3] || !h[4] || !h[5]) goto bad;
    spi = ml_io_map(h[1], 0x1000);
    gpio = ml_io_map(h[2], 0x1000);
    event_buf = (uint32_t)h[3]; xmax = (uint32_t)h[4]; ymax = (uint32_t)h[5];
    /* Optional firmware copy from stage0 payload for post-DISPOFF/SLPIN reload. */
    const void *fw_raw; unsigned fw_bytes;
    if (SecureDTGetProperty(chosen, "tb375fc-touch-fw", &fw_raw, &fw_bytes) == kSuccess &&
        fw_bytes == 16) {
        uint64_t tfw[2];
        bcopy(fw_raw, tfw, sizeof(tfw));
        if (tfw[0] && tfw[1] > 0x40 && tfw[1] <= sizeof(nvt_fw_buf)) {
            uint64_t pa_page = tfw[0] & ~0xfffULL;
            size_t off = (size_t)(tfw[0] - pa_page);
            size_t map_len = (off + (size_t)tfw[1] + 0xfffULL) & ~0xfffULL;
            vm_offset_t fw_va = ml_io_map(pa_page, map_len);
            if (fw_va) {
                const volatile uint8_t *src = (const volatile uint8_t *)(fw_va + off);
                for (size_t i = 0; i < (size_t)tfw[1]; i++) nvt_fw_buf[i] = src[i];
                if (nvt_fw_parse(&nvt_fw_st, nvt_fw_buf, (size_t)tfw[1]) == 0) {
                    nvt_bus_ops.ctx = NULL;
                    nvt_bus_ops.xfer = nvt_bus_xfer;
                    nvt_bus_ops.delay_ms = nvt_bus_delay;
                    nvt_chip_st.bus = &nvt_bus_ops;
                    nvt_chip_st.scratch = nvt_scratch;
                    nvt_chip_st.rxbuf = nvt_rxbuf;
                    nvt_chip_st.chip_ver_trim = 0x1FB104;
                    nvt_chip_st.swrst_sif = 0x1FB43E;
                    nvt_chip_st.hw_crc_len = 3;
                    nvt_chip_st.cascade = 1;
                    nvt_chip_st.map = (event_buf == 0x11C400) ? &map_e_cascade : &map_cascade;
                    nvt_fw_ready = 1;
                    printf("tb375fc-touch: cached fw %llu bytes (%u parts) from pa=0x%llx\n",
                        tfw[1], nvt_fw_st.count, tfw[0]);
                }
            }
        }
    }
    PE_parse_boot_argn("tbtouch_bridge", &input_bridge, sizeof(input_bridge));
    PE_parse_boot_argn("tbtouch_rotate", &input_rotation, sizeof(input_rotation));
    PE_parse_boot_argn("tbresident", &irq_use, sizeof(irq_use));
    PE_parse_boot_argn("tbtouch_irq", &irq_use, sizeof(irq_use));
    if (!spi || !gpio || input_rotation > 3 || (input_bridge && (xmax < 20 || ymax < 20))) goto bad;
    int major = cdevsw_add(-1, &touch_cdev);
    if (major < 0) goto bad;
    if (!devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0400, "tbtouch0")) {
        cdevsw_remove(major, &touch_cdev); goto bad;
    }
    ready = 1;
    /* The userland bridge creates its own digitizer: do not publish a competing one. */
    int hid = input_bridge ? 0 : tb375fc_hid_touch_start();
    thread_t thread;
    touch_worker = 1;
    if (kernel_thread_start(touch_thread, NULL, &thread) != KERN_SUCCESS) {
        touch_worker = 0;
        printf("tb375fc-touch: poll thread refused\n");
        ready = 0;
        return;
    }
    thread_deallocate(thread);
    printf("tb375fc-touch: published /dev/tbtouch0 event_buf=0x%x panel=%ux%u worker spi=fifo hid=%d bridge=%u rotate=%u\n",
        event_buf, xmax / 10, ymax / 10, hid, input_bridge, input_rotation);
    return;
 bad:
    printf("tb375fc-touch: init refused\n");
}
