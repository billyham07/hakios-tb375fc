/* TB375FC M4 Wi-Fi/USB phase 1: what state LK/stage0 leave the SSUSB (MTU3, 0x11201000) in, read only.
 * Included by hakios.tb375fc_wdt.c (no extra build plumbing); boot-arg tbusb=N (default 0 = off) and
 * tbusb_at=S (seconds after start, default 300, so the lines land in the msgbuf tail the log keeps).
 *   N>=1  clock muxes/gates only: topckgen CLK_CFG_7 (usb_sel pdn bit 23, ssusb_xhci_sel pdn bit 31),
 *         pericfg_ao PERAO1 CG status (+0x14, bit 4 = ssusb0_frmcnt gated). Always-on blocks.
 *   N>=2  IPPC (0x11203e00) power/caps/port control, only if usb_sel is not powered down.
 *   N>=3  four MAC registers, only if IPPC says the IP's PLL is stable and the device MAC not in reset.
 *   N>=4  EP0-only USB 2.0 device (polled, no IRQ): soft-connect, answer enumeration as a vendor-class device
 *         1209:0001 "TB375FC iPadOS" with no endpoints, vendor IN request 0xF0 = a status line; disconnect at
 *         tbusb_until (default 320 s). Follows mtu3_gadget_ep0.c / mtu3_core.c. Writes USB MAC registers only.
 *   N>=5  first redo what Linux's ssusb/xsphy probe does before pull-up: xsphy u2port0 (0x11e40000)
 *         u2_phy_instance_power_on + set_mode(DEVICE), IPPC U2 port force-device IDDIG, USB3_EN off
 *         (HS-only), then as N=4. Everything is snapshotted before/after and the summary (with the first
 *         setups) printed at the end, since the saved msgbuf only reaches back ~60 s before the return.
 *   N>=6  plus bulk endpoints in PIO mode (no QMU/DMA): EP1 OUT 0x01 + EP1 IN 0x81 = loopback through a 16 KiB
 *         ring (vendor OUT 0xF2 wValue: 0 loopback, 1 source = incrementing 32-bit counter, 2 sink), EP2 IN
 *         0x82 = live stream of the kernel msgbuf (whole buffer first, then new text). Vendor IN 0xF3 = stats.
 *         Since 2026-11-10 the msgbuf stream is on as soon as the host configures the device (tbusb_log=0 turns it
 *         off) and the loop sleeps: it spins (20 us steps) only while the latched EPISR/U2 interrupt-status flags
 *         or the endpoints show work, and after ~4 ms without any it waits in IOSleep(1) steps, checking the
 *         flags on each wake. Then (same day) the real interrupt: SSUSB = GIC SPI 160 (INTID 192, level high,
 *         mt6897.dts usb0@11201000), attached with gic_v3_spi_attach(). The handler only quiets the source
 *         (LV1IECR = all) and wakes the thread; the thread re-arms LV1IESR (BMU | MAC2) right before it
 *         blocks, so at most one interrupt per wait. Waits are assert_wait_timeout() with a backstop (10 ms
 *         once interrupts are seen, 1 ms before / without: tbusb_irq=0), after tbusb_spin (default 50) idle
 *         20 us steps. Counters: spins, waits, irqs, irq wakes.
 * Each register block is announced and the flight recorder given 1 s to save the line before it is read:
 * a read of a clock-gated block can stall the bus, and then the watchdog takes the SoC back to LOS.
 * Addresses and fields: mtk-kernel-modules-6.1 drivers/clk/mediatek/clk-mt6897{,-peri}.c,
 * drivers/usb/mtu3/mtu3_hw_regs.h, arch/arm64/boot/dts/mediatek/mt6897.dts (ssusb). Writes: none.
 */
#include <kern/clock.h>
#include <sys/msgbuf.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
extern void gic_v3_spi_mask(uint32_t intid);
extern bool gic_v3_spi_attach_allowed(void);
#define TBUSB_TOPCK   0x10000000u
#define TBUSB_PERAO   0x11036000u
#define TBUSB_MAC     0x11201000u
#define TBUSB_IPPC    0x11203e00u
#define TBUSB_XSPHY   0x11e40000u
static uint32_t tbusb_level;
static uint32_t
tbusb_rd(vm_offset_t base, uint32_t off)
{
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ volatile("dsb sy" ::: "memory");
    return v;
}
static void
tbusb_announce(const char *what)
{
    printf("tb375fc-usb: about to read %s\n", what);
    IOSleep(1000);
}

/* ---- level 4: EP0 gadget, polled ---- */
#define M_LV1ISR 0x0000
#define M_EPISR 0x0080
#define M_EPIESR 0x0088
#define M_EP0CSR 0x0100
#define M_RXCOUNT0 0x0108
#define M_FIFO0 0x0300
#define M_DEVCONF 0x0800
#define M_EPRST 0x0804
#define M_PWRMGMT 0x2404
#define M_U2INTR_EN 0x2418
#define M_U2INTR 0x241c
#define EP0ISR_ (1u << 0)
#define SETUPEND_ (1u << 16)
#define C_SENDSTALL (1u << 25)
#define C_FIFOFULL (1u << 23)
#define C_SENTSTALL (1u << 22)
#define C_DPHTX (1u << 20)
#define C_DATAEND (1u << 19)
#define C_TXPKTRDY (1u << 18)
#define C_SETUPPKTRDY (1u << 17)
#define C_RXPKTRDY (1u << 16)
#define C_W1C (~(C_RXPKTRDY | C_SETUPPKTRDY | C_SENTSTALL))
static vm_offset_t g_mac; static int g_activity;
static uint32_t g_resets, g_setups, g_stalls, g_addr, g_config, g_vendor, g_bad;
static uint8_t g_req[8];
static const uint8_t *g_tx; static uint32_t g_txlen, g_txoff;
static int g_state;   /* 0 setup, 1 tx, 2 tx_end */
static int g_ep0irq;  /* EP0ISR seen since our last TXPKTRDY (mtu3 advances TX/TX_END on that irq) */
static uint32_t g_ep0_early;
static char g_status[400];
static const uint8_t g_dev_desc[18] = { 18, 1, 0x00, 0x02, 0xff, 0x00, 0x00, 64, 0x09, 0x12, 0x01, 0x00,
    0x01, 0x00, 1, 2, 0, 1 };
static const uint8_t g_cfg_desc[18] = { 9, 2, 18, 0, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 0, 0xff, 0x00, 0x00, 0 };
static const uint8_t g_cfg_desc6[39] = { 9, 2, 39, 0, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 3, 0xff, 0x00, 0x00, 0,
    7, 5, 0x01, 2, 0x00, 0x02, 0,
    7, 5, 0x81, 2, 0x00, 0x02, 0,
    7, 5, 0x82, 2, 0x00, 0x02, 0 };
static uint8_t g_str[3][64];
static char g_log[1200]; static uint32_t g_logn;
static uint32_t g_u2seen, g_lv1seen, g_mon_or, g_mon_and = ~0u;
static void
g_logf(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e)
{
    if (g_logn + 48 >= sizeof(g_log)) return;
    g_logn += (uint32_t)snprintf(g_log + g_logn, sizeof(g_log) - g_logn, fmt, a, b, c, d, e);
}
static void g_wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_mac + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static uint32_t g_rd(uint32_t o) { return tbusb_rd(g_mac, o); }
static void
g_mkstr(int i, const char *a)
{
    unsigned n = 0;
    while (a[n] && n < 30) { g_str[i][2 + 2 * n] = (uint8_t)a[n]; g_str[i][3 + 2 * n] = 0; n++; }
    g_str[i][0] = (uint8_t)(2 + 2 * n); g_str[i][1] = 3;
}
static void
g_fifo_write(const uint8_t *p, uint32_t n)
{
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) g_wr(M_FIFO0, (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24);
    if (n - i >= 2) { *(volatile uint16_t *)(g_mac + M_FIFO0) = (uint16_t)(p[i] | p[i + 1] << 8); i += 2; }
    if (n - i == 1) *(volatile uint8_t *)(g_mac + M_FIFO0) = p[i];
    __asm__ volatile("dsb sy" ::: "memory");
}
/* ---- level 6: bulk endpoints, PIO ---- */
#define M_TXCR0(n) (0x110u + ((n) - 1) * 0x10u)
#define M_RXCR0(n) (0x210u + ((n) - 1) * 0x10u)
#define M_EPFIFO(n) (0x300u + (n) * 0x10u)
#define T_FIFOFULL (1u << 25)
#define T_SENTSTALL (1u << 22)
#define T_TXPKTRDY (1u << 16)
#define R_SENTSTALL (1u << 22)
#define R_RXPKTRDY (1u << 16)
#define G_RING 16384u
static uint32_t g_log_default = 1, g_epflags; static uint64_t g_spins, g_sleeps;
static uint32_t g_irq_use = 0, g_spin_n = 2000, g_irq_ok;   /* resident default 1 (tbusb_irq overrides); refused under the timed rtclock return */ static volatile uint32_t g_irq_n, g_irq_seen;
static uint64_t g_irq_wakes;
static int g_bulk_on, g_engine; static uint32_t g_mode, g_modes, g_diag_cfg[8], g_txw[4], g_txwn, g_txbusy;
static uint8_t g_ring[G_RING]; static uint32_t g_rh, g_rt;        /* free-running write/read counters */
static uint64_t g_rx_bytes, g_tx_bytes, g_log_bytes; static uint32_t g_rx_pkts, g_tx_pkts, g_c3[4], g_src_seq;
static uint32_t g_log_pos, g_log_x, g_log_pend, g_log_ovf; static int g_log_init;
static uint8_t g_pkt[512];
static void
g_ep_config(void)
{
    /* mtu3_config_ep for an SSUSB (U3-capable) IP: TX and RX FIFOs both start at 0, slot 2; 512 B segments */
    g_wr(M_TXCR0(1), 512); g_wr(M_TXCR0(1) + 4, (2u << 8)); g_wr(M_TXCR0(1) + 8, (0u >> 4) | (9u << 16));
    g_wr(M_TXCR0(2), 512); g_wr(M_TXCR0(2) + 4, (2u << 8)); g_wr(M_TXCR0(2) + 8, (2048u >> 4) | (9u << 16));   /* slot 2 = 3 x 512 B per EP */
    g_wr(M_RXCR0(1), 512); g_wr(M_RXCR0(1) + 4, (2u << 8)); g_wr(M_RXCR0(1) + 8, (0u >> 4) | (9u << 16));
    g_wr(M_EPRST, (1u << 17) | (1u << 18) | (1u << 1)); g_wr(M_EPRST, 0);   /* data toggles */
    g_rh = g_rt = 0; g_log_init = 0; g_bulk_on = 1;
    g_mode = g_log_default ? 0x10 : 0; g_engine = 1;           /* loopback ready + msgbuf stream by default */
    if (g_irq_use)                                             /* EP1/EP2 TX, EP1 RX status: only needed as IRQ sources */
        g_wr(M_EPIESR, EP0ISR_ | SETUPEND_ | (1u << 1) | (1u << 2) | (1u << 17));
    g_diag_cfg[0] = g_rd(M_TXCR0(1)); g_diag_cfg[1] = g_rd(M_TXCR0(1) + 4); g_diag_cfg[2] = g_rd(M_TXCR0(1) + 8);
    g_diag_cfg[3] = g_rd(M_RXCR0(1)); g_diag_cfg[4] = g_rd(M_RXCR0(1) + 4); g_diag_cfg[5] = g_rd(M_RXCR0(1) + 8);
    g_diag_cfg[6] = g_rd(M_TXCR0(2)); g_diag_cfg[7] = g_rd(M_TXCR0(2) + 8);
}
static void
g_ep_write(uint32_t n, const uint8_t *p, uint32_t len)
{
    uint32_t i = 0, o = M_EPFIFO(n);
    for (; i + 4 <= len; i += 4) *(volatile uint32_t *)(g_mac + o) = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
    if (len - i >= 2) { *(volatile uint16_t *)(g_mac + o) = (uint16_t)(p[i] | p[i + 1] << 8); i += 2; }
    if (len - i == 1) *(volatile uint8_t *)(g_mac + o) = p[i];
    __asm__ volatile("dsb sy" ::: "memory");
    g_wr(M_TXCR0(n), 512u | T_TXPKTRDY);          /* CSR0 = maxp | TXPKTRDY (no read-modify-write: MMIO reads are slow) */
    if (g_txwn < 4) g_txw[g_txwn++] = (n << 28) | (g_rd(M_TXCR0(n)) & 0x0fffffff);
}
static int
g_bulk_poll(void)
{
    int work = 0;
    if (!g_engine) return 0;
    g_epflags = 0;          /* flags are only a wake hint; the CSRs below decide */
    uint32_t rc = g_rd(M_RXCR0(1));
    if (rc & R_SENTSTALL) g_wr(M_RXCR0(1), (rc & ~R_RXPKTRDY) | R_SENTSTALL);
    if (rc & R_RXPKTRDY) {
        uint32_t c3 = g_rd(M_RXCR0(1) + 0xc), cnt = (c3 >> 16) & 0x7ff;   /* RXnCSR3[31:16] = byte count (measured) */
        if (cnt > 512) cnt = 512;
        if ((g_mode & 0xf) != 0 || G_RING - (g_rh - g_rt) >= cnt) {
            if (g_rx_pkts < 4) g_c3[g_rx_pkts] = c3;
            for (uint32_t i = 0; i < cnt; i += 4) {
                uint32_t w = g_rd(M_EPFIFO(1));
                if ((g_mode & 0xf) == 0)
                    for (uint32_t k = 0; k < 4 && i + k < cnt; k++) g_ring[(g_rh + i + k) % G_RING] = (uint8_t)(w >> (8 * k));
            }
            if ((g_mode & 0xf) == 0) g_rh += cnt;
            g_wr(M_RXCR0(1), (g_rd(M_RXCR0(1)) & ~R_SENTSTALL) | R_RXPKTRDY);
            g_rx_bytes += cnt; g_rx_pkts++; work = 1;
        }
    }
    for (int k = 0; k < 3; k++) {                 /* up to the 3 slots per pass */
    uint32_t tc = g_rd(M_TXCR0(1));
    if (tc & T_SENTSTALL) g_wr(M_TXCR0(1), tc | T_SENTSTALL);
    /* TXPKTRDY self-clears while a slot is free (reads back 0 right after the write); FIFOFULL is the busy flag */
    if (tc & (T_TXPKTRDY | T_FIFOFULL)) g_txbusy++;
    if (!(tc & (T_TXPKTRDY | T_FIFOFULL))) {
        uint32_t n = 0;
        if ((g_mode & 0xf) == 1) {
            for (; n < 512; n += 4) { uint32_t v = g_src_seq++; g_pkt[n] = (uint8_t)v; g_pkt[n + 1] = (uint8_t)(v >> 8); g_pkt[n + 2] = (uint8_t)(v >> 16); g_pkt[n + 3] = (uint8_t)(v >> 24); }
        } else if ((g_mode & 0xf) == 0 && g_rh != g_rt) {
            n = g_rh - g_rt; if (n > 512) n = 512;
            for (uint32_t i = 0; i < n; i++) g_pkt[i] = g_ring[(g_rt + i) % G_RING];
            g_rt += n;
        }
        if (n) { g_ep_write(1, g_pkt, n); g_tx_bytes += n; g_tx_pkts++; work = 1; } else break;
    } else break;
    }
    /* EP2 IN: kernel msgbuf stream */
    struct msgbuf *mb = msgbufp;
    if ((g_mode & 0x10) && mb && mb->msg_magic == MSG_MAGIC && mb->msg_size > 0 && mb->msg_bufc) {
        uint32_t size = (uint32_t)mb->msg_size, x = (uint32_t)mb->msg_bufx;
        if (x >= size) x = 0;
        if (!g_log_init) { g_log_pos = x; g_log_x = x; g_log_pend = size; g_log_init = 1; }
        uint32_t d = (x + size - g_log_x) % size;
        g_log_x = x; g_log_pend += d;
        if (g_log_pend > size) { g_log_pend = size; g_log_pos = x; g_log_ovf++; }
        uint32_t t2 = g_rd(M_TXCR0(2));
        if (g_log_pend && !(t2 & (T_TXPKTRDY | T_FIFOFULL))) {
            uint32_t take = g_log_pend, n = 0;
            if (take > size - g_log_pos) take = size - g_log_pos;
            uint32_t i = 0;
            for (; i < take && n < 512; i++) { char c = mb->msg_bufc[g_log_pos + i]; if (c) g_pkt[n++] = (uint8_t)c; }
            g_log_pos = (g_log_pos + i) % size; g_log_pend -= i;
            if (n) { g_ep_write(2, g_pkt, n); g_log_bytes += n; work = 1; }
        }
    }
    return work;
}
static void
g_stall(int no_data)
{
    uint32_t csr = g_rd(M_EP0CSR) & C_W1C;
    g_wr(M_EP0CSR, csr | C_SENDSTALL | (no_data ? C_SETUPPKTRDY : 0));
    g_state = 0; g_stalls++;
}
static void
g_status_stage(void)
{
    g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & C_W1C) | C_SETUPPKTRDY | C_DATAEND);
}
static void
g_tx_next(void)
{
    uint32_t n = g_txlen - g_txoff; if (n > 64) n = 64;
    if (n) g_fifo_write(g_tx + g_txoff, n);
    g_txoff += n;
    if (n < 64 || g_txoff == g_txlen) g_state = 2;
    g_ep0irq = 0;
    g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & C_W1C) | C_TXPKTRDY);
}
static int tbwifi_pmk_word(uint16_t index, uint16_t value);
static void tbwifi_usb_status(char *out, size_t room);
static void
g_setup(void)
{
    uint32_t cnt = g_rd(M_RXCOUNT0), w0, w1;
    if (cnt != 8) { g_bad++; }
    w0 = g_rd(M_FIFO0); w1 = g_rd(M_FIFO0);
    for (int i = 0; i < 4; i++) { g_req[i] = (uint8_t)(w0 >> (8 * i)); g_req[4 + i] = (uint8_t)(w1 >> (8 * i)); }
    uint8_t type = g_req[0], req = g_req[1];
    if (req != 0xf6) g_setups++;  /* 0xf6 setup values contain credentials */
    uint16_t val = (uint16_t)(g_req[2] | g_req[3] << 8), len = (uint16_t)(g_req[6] | g_req[7] << 8);
    const uint8_t *data = NULL; uint32_t dlen = 0;
    static uint8_t zero2[2];
    if (req != 0xf6 && g_setups <= 20)
        g_logf(" %02x.%02x.%04x.%02x.%u", type, req, val, g_req[4], len);
    if (type == 0x40 && req == 0xf9 && val == 0x4c4f && len == 0) {
        g_status_stage();
        loader_return_early("USB host requested LOS");
        return;
    }
    if (type == 0x40 && req == 0xfb && val == 0x574b && len == 0) {
        g_status_stage();
        return;
    }
    if (type == 0x40 && req == 0xf8 && len == 0) {
        /* No RTC driver yet: use the connected development host's UTC for certificate validity. */
        uint32_t seconds = val | ((uint32_t)(g_req[4] | g_req[5] << 8) << 16);
        clock_set_calendar_microtime((clock_sec_t)seconds, 0);
        printf("tb375fc-usb: wall-clock synchronized from host, UTC epoch %u\n", seconds);
        g_status_stage(); return;
    }
    if (type == 0x40 && req == 0xf6 && len == 0) {
        uint16_t index = g_req[4] | g_req[5] << 8;
        if (tbwifi_pmk_word(index, val)) g_stall(1); else g_status_stage();
        return;
    }
    if (type == 0xc0 && req == 0xfa) {
        uint64_t up, ns;
        clock_get_uptime(&up); absolutetime_to_nanoseconds(up, &ns);
        snprintf(g_status, sizeof(g_status), "uptime=%llu resident=%u stopping=%d", ns / 1000000000ull, tb_resident, tb_stopping);
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status);
    } else if (type == 0xc0 && req == 0xf7) {
        tbwifi_usb_status(g_status, sizeof(g_status));
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status);
    } else if ((type & 0x60) == 0) {           /* standard */
        switch (req) {
        case 5:                          /* SET_ADDRESS */
            g_addr = val & 0x7f;
            g_wr(M_DEVCONF, (g_rd(M_DEVCONF) & ~(0x7fu << 24)) | (g_addr << 24));
            g_status_stage(); return;
        case 9: g_config = val; if (tbusb_level >= 6 && val == 1) g_ep_config(); else g_bulk_on = 0;
            g_status_stage(); return;     /* SET_CONFIGURATION */
        case 1: case 3: case 11: g_status_stage(); return;     /* CLEAR/SET_FEATURE, SET_INTERFACE */
        case 0: data = zero2; dlen = 2; break;                 /* GET_STATUS */
        case 8: { static uint8_t c; c = (uint8_t)g_config; data = &c; dlen = 1; break; }
        case 6:                          /* GET_DESCRIPTOR */
            switch (val >> 8) {
            case 1: data = g_dev_desc; dlen = 18; break;
            case 2: if (tbusb_level >= 6) { data = g_cfg_desc6; dlen = 39; } else { data = g_cfg_desc; dlen = 18; } break;
            case 3: if ((val & 0xff) < 3) { data = g_str[val & 0xff]; dlen = g_str[val & 0xff][0]; } break;
            }
            break;
        }
    } else if ((type & 0x60) == 0x40 && !(type & 0x80) && req == 0xf2) {  /* vendor OUT: bulk mode */
        g_mode = val; g_rh = g_rt = 0; g_src_seq = 0; g_modes++; g_engine = (val & 0x100) != 0;
        g_status_stage(); return;
    } else if ((type & 0x60) == 0x40 && (type & 0x80) && req == 0xf3) {   /* vendor IN: bulk stats */
        snprintf(g_status, sizeof(g_status), "mode=%u rx=%llu/%u tx=%llu/%u log=%llu c3=%x,%x,%x,%x ovf=%u",
            g_mode, g_rx_bytes, g_rx_pkts, g_tx_bytes, g_tx_pkts, g_log_bytes, g_c3[0], g_c3[1], g_c3[2], g_c3[3], g_log_ovf);
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status); g_vendor++;
    } else if ((type & 0x60) == 0x40 && (type & 0x80) && req == 0xf5) {   /* vendor IN: loop counters */
        snprintf(g_status, sizeof(g_status), "spins=%llu waits=%llu irqs=%u irq_wakes=%llu irq=%u",
            g_spins, g_sleeps, g_irq_n, g_irq_wakes, g_irq_ok);
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status); g_vendor++;
    } else if ((type & 0x60) == 0x40 && (type & 0x80) && req == 0xf4) {   /* vendor IN: register diag */
        snprintf(g_status, sizeof(g_status), "cap ep0=%x tx=%x rx=%x info=%x cfg %x %x %x | %x %x %x | %x %x txw %x %x %x %x busy=%u now tx1=%x rx1=%x tx2=%x ep0=%x",
            g_rd(0xc04), g_rd(0xc08), g_rd(0xc0c), g_rd(0xc10), g_diag_cfg[0], g_diag_cfg[1], g_diag_cfg[2], g_diag_cfg[3], g_diag_cfg[4],
            g_diag_cfg[5], g_diag_cfg[6], g_diag_cfg[7], g_txw[0], g_txw[1], g_txw[2], g_txw[3], g_txbusy,
            g_rd(M_TXCR0(1)), g_rd(M_RXCR0(1)), g_rd(M_TXCR0(2)), g_rd(M_EP0CSR));
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status); g_vendor++;
    } else if ((type & 0x60) == 0x40 && (type & 0x80) && req == 0xf0) {   /* vendor IN: status */
        uint64_t t, ns; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns);
        snprintf(g_status, sizeof(g_status), "TB375FC iPadOS XNU uptime=%llus setups=%u resets=%u",
            ns / 1000000000ull, g_setups, g_resets);
        data = (const uint8_t *)g_status; dlen = (uint32_t)strlen(g_status); g_vendor++;
    }
    if (!data) { g_stall(len == 0); return; }
    if (dlen > len) dlen = len;
    g_tx = data; g_txlen = dlen; g_txoff = 0;
    g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & C_W1C) | C_SETUPPKTRDY | C_DPHTX);
    g_state = 1; g_ep0irq = 1;      /* first packet may go at once (FIFO empty) */
}
static void
g_poll(void)
{
    uint32_t u2 = g_rd(M_U2INTR);
    if (u2) g_wr(M_U2INTR, u2);
    uint32_t all = g_rd(M_EPISR);                 /* one read, one W1C write for all latched EP flags */
    g_epflags |= all & ~(EP0ISR_ | SETUPEND_);
    if (all) g_wr(M_EPISR, all);
    g_activity = (u2 != 0) || (all != 0);
    g_u2seen |= u2;
    if (u2 & (1u << 2)) {               /* bus reset */
        g_resets++; g_state = 0; g_addr = 0; g_config = 0; g_bulk_on = 0;
        g_wr(M_DEVCONF, g_rd(M_DEVCONF) & ~(0x7fu << 24));
        g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & ~0x3ffu & C_W1C) | 64);
        if (g_resets <= 4) g_logf(" R%u/s%u", g_resets, g_setups, 0, 0, 0);
    }
    uint32_t is = all & (EP0ISR_ | SETUPEND_);
    if (is & SETUPEND_) g_state = 0;
    if (is & EP0ISR_) g_ep0irq = 1;
    uint32_t csr = g_rd(M_EP0CSR);
    if (csr & C_SETUPPKTRDY) g_activity = 1;
    if (csr & C_SENTSTALL) { g_wr(M_EP0CSR, (csr & C_W1C & ~C_SENDSTALL) | C_SENTSTALL); csr = g_rd(M_EP0CSR); }
    switch (g_state) {
    case 1: if (g_ep0irq && !(csr & C_FIFOFULL) && !(csr & C_TXPKTRDY)) g_tx_next(); break;
    case 2:
        if (!(csr & C_TXPKTRDY) && !g_ep0irq) g_ep0_early++;
        if (g_ep0irq && !(csr & C_TXPKTRDY)) { g_wr(M_EP0CSR, (csr & C_W1C) | C_DATAEND); g_state = 0; }
        break;
    default: if (csr & C_SETUPPKTRDY) g_setup(); break;
    }
}

/* Lockless, interrupt-free USB EP0 poller safe to call from psci_smp_sleep_boot_cpu() (syssleep=1).
 * Keeps host 0xfa heartbeats alive during deep sleep and wakes CPU0 immediately on 0xf9 (return)
 * or 0xfb/0x574b (wake without return). */
static bool
tb375fc_usb_sleep_poll(bool *want_return)
{
    if (!g_mac) return false;
    bool wake = false;
    for (int iter = 0; iter < 40; iter++) {
        uint32_t u2 = g_rd(M_U2INTR);
        if (u2) g_wr(M_U2INTR, u2);
        uint32_t all = g_rd(M_EPISR);
        if (all) g_wr(M_EPISR, all);
        if (u2 & (1u << 2)) {
            g_resets++; g_state = 0; g_addr = 0; g_config = 0; g_bulk_on = 0;
            g_wr(M_DEVCONF, g_rd(M_DEVCONF) & ~(0x7fu << 24));
            g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & ~0x3ffu & C_W1C) | 64);
        }
        uint32_t is = all & (EP0ISR_ | SETUPEND_);
        if (is & SETUPEND_) g_state = 0;
        if (is & EP0ISR_) g_ep0irq = 1;
        uint32_t csr = g_rd(M_EP0CSR);
        if (csr & C_SENTSTALL) {
            g_wr(M_EP0CSR, (csr & C_W1C & ~C_SENDSTALL) | C_SENTSTALL);
            csr = g_rd(M_EP0CSR);
        }
        if (g_state == 1) {
            if (g_ep0irq && !(csr & C_FIFOFULL) && !(csr & C_TXPKTRDY)) g_tx_next();
        } else if (g_state == 2) {
            if (g_ep0irq && !(csr & C_TXPKTRDY)) {
                g_wr(M_EP0CSR, (csr & C_W1C) | C_DATAEND);
                g_state = 0;
            }
        } else if (csr & C_SETUPPKTRDY) {
            uint32_t w0 = g_rd(M_FIFO0), w1 = g_rd(M_FIFO0);
            uint8_t reqbuf[8];
            for (int i = 0; i < 4; i++) {
                reqbuf[i] = (uint8_t)(w0 >> (8 * i));
                reqbuf[4 + i] = (uint8_t)(w1 >> (8 * i));
            }
            uint8_t type = reqbuf[0], req = reqbuf[1];
            uint16_t val = (uint16_t)(reqbuf[2] | (reqbuf[3] << 8));
            uint16_t len = (uint16_t)(reqbuf[6] | (reqbuf[7] << 8));
            if (type == 0x40 && req == 0xf9 && val == 0x4c4f && len == 0) {
                g_status_stage();
                if (want_return) *want_return = true;
                wake = true;
            } else if (type == 0x40 && req == 0xfb && val == 0x574b && len == 0) {
                g_status_stage();
                wake = true;
            } else if (type == 0xc0 && req == 0xfa) {
                uint64_t cnt = 0, freq = 0;
                __asm__ volatile("mrs %0, cntvct_el0" : "=r"(cnt));
                __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
                uint64_t sec = freq ? (cnt / freq) : 0;
                snprintf(g_status, sizeof(g_status), "uptime=%llu resident=%u stopping=%d sleeping=1",
                    sec, tb_resident, tb_stopping);
                uint32_t dlen = (uint32_t)strlen(g_status);
                if (dlen > len) dlen = len;
                g_tx = (const uint8_t *)g_status; g_txlen = dlen; g_txoff = 0;
                g_state = 1; g_ep0irq = 1;
                g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & C_W1C) | C_SETUPPKTRDY);
                g_tx_next();
            } else if ((type & 0x60) == 0 && req == 5) {
                g_addr = val & 0x7f;
                g_wr(M_DEVCONF, (g_rd(M_DEVCONF) & ~(0x7fu << 24)) | (g_addr << 24));
                g_status_stage();
            } else if ((type & 0x60) == 0 && (req == 9 || req == 1 || req == 3 || req == 11)) {
                if (req == 9) g_config = val;
                g_status_stage();
            } else {
                g_stall(1);
            }
        }
        if (wake || g_state == 0) break;
        delay(100);
    }
    return wake;
}
static vm_offset_t g_phy, g_ippc;
#define X_DTM0 0x368
#define X_DTM1 0x36c
#define X_ACR0 0x300
#define X_ACR3 0x31c
#define X_ACR4 0x320
#define X_ACR6 0x318
#define X_MON0 0x324
#define M_USB3CFG 0x141c
#define M_MISC 0x0c84
static void x_wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(g_phy + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static uint32_t x_rd(uint32_t o) { return tbusb_rd(g_phy, o); }
static void x_set(uint32_t o, uint32_t m) { x_wr(o, x_rd(o) | m); }
static void x_clr(uint32_t o, uint32_t m) { x_wr(o, x_rd(o) & ~m); }
static char g_snap[2][200];
static void
g_snapshot(int i)
{
    snprintf(g_snap[i], sizeof(g_snap[i]),
        "dtm0=0x%x dtm1=0x%x acr0=0x%x acr3=0x%x acr4=0x%x acr6=0x%x mon0=0x%x u2ctl=0x%x usb3cfg=0x%x pm=0x%x misc=0x%x",
        g_phy ? x_rd(X_DTM0) : 0, g_phy ? x_rd(X_DTM1) : 0, g_phy ? x_rd(X_ACR0) : 0, g_phy ? x_rd(X_ACR3) : 0,
        g_phy ? x_rd(X_ACR4) : 0, g_phy ? x_rd(X_ACR6) : 0, g_phy ? x_rd(X_MON0) : 0,
        tbusb_rd(g_ippc, 0x50), g_rd(M_USB3CFG), g_rd(M_PWRMGMT), g_rd(M_MISC));
}
static void
g_phy_device_on(void)
{
    /* xsphy u2_phy_instance_init + u2_phy_instance_power_on + set_mode(PHY_MODE_USB_DEVICE) */
    x_clr(X_ACR6, 1u << 23);                                   /* BC11_SW_EN off */
    x_set(X_ACR0, 1u << 5);                                    /* INTR_EN */
    x_set(X_DTM0, 1u << 18); x_clr(X_DTM0, 1u << 3); x_set(X_DTM0, 1u << 3); delay(30);
    x_clr(X_DTM0, 1u << 18); x_clr(X_DTM0, 1u << 3);
    x_clr(X_DTM0, 1u << 26); x_clr(X_DTM1, 1u << 16);          /* UART off */
    x_clr(X_ACR4, (1u << 9) | (1u << 8));                      /* GPIO mode off */
    x_clr(X_DTM0, (3u << 4) | (0xfu << 10) |
        ((1u << 23) | (1u << 21) | (1u << 20) | (1u << 19) | (1u << 18) | (1u << 17) | (1u << 7) | (1u << 6) | (1u << 2)));
    x_clr(X_ACR6, 1u << 23);
    x_set(X_ACR6, 1u << 20);                                   /* OTG_VBUSCMP_EN */
    x_wr(X_DTM1, (x_rd(X_DTM1) & ~((1u << 5) | (1u << 2) | (1u << 4))) | (1u << 5) | (1u << 2)); /* VBUSVALID|AVALID */
    x_clr(X_ACR0, 7u << 24);
    x_wr(X_ACR6, (x_rd(X_ACR6) & ~((3u << 30) | (1u << 25))) | (1u << 30));
    delay(800);
    x_set(X_DTM1, (1u << 9) | (1u << 1));                      /* FORCE_IDDIG | RG_IDDIG: device */
    /* mtu3: IPPC U2 port force device, power up; HS only */
    *(volatile uint32_t *)(g_ippc + 0x50) = (tbusb_rd(g_ippc, 0x50) & ~((1u << 1) | (1u << 0) | (1u << 2))) | (1u << 11) | (1u << 12);
    __asm__ volatile("dsb sy" ::: "memory");
    g_wr(M_USB3CFG, g_rd(M_USB3CFG) & ~1u);
    g_wr(M_PWRMGMT, g_rd(M_PWRMGMT) | (1u << 5));              /* HS_ENABLE */
    delay(1000);
}
#define M_LV1IESR 0x0008
#define M_LV1IECR 0x000c
#define TBUSB_INTID 192u                 /* GIC_SPI 160 */
static void
g_irq(__unused void *ctx, __unused uint32_t intid)
{
    *(volatile uint32_t *)(g_mac + M_LV1IECR) = ~0u;     /* quiet the level source; the thread re-arms */
    __asm__ volatile("dsb sy" ::: "memory");
    g_irq_n++;
    if (g_irq_n - g_irq_seen > 64) { gic_v3_spi_mask(TBUSB_INTID); g_irq_ok = 2; }   /* storm guard */
    thread_wakeup((event_t)&g_irq_n);
}
#include <sys/sysctl.h>
static uint32_t g_backstop_ms = 10;
SYSCTL_UINT(_kern, OID_AUTO, tbusb_backstop_ms, CTLFLAG_RW | CTLFLAG_LOCKED,
    &g_backstop_ms, 0, "USB IRQ wait backstop timeout ms");
static void
g_wait(void)
{
    uint32_t before = g_irq_n;
    uint32_t bs = g_backstop_ms ? g_backstop_ms : 10;
    if (!tb_display_awake && tb_lpm_quiet && bs < 100) bs = 100;
    assert_wait_timeout((event_t)&g_irq_n, THREAD_UNINT, (g_irq_ok == 1 && g_irq_n) ? bs : 1, 1000 * NSEC_PER_USEC);
    /* mtu3_irq(): EPISR (EP0 and the PIO endpoints) arrives as BMU_INTR (bit 0). EP_CTRL_INTR (bit 5) is
     * U3D_DEV_LINK_INTR (speed change) only; LK leaves it enabled and latched, and arming it kept the line
     * up: every wait woke at once, EPISR&EPIER=0 (20261110T124137Z). BMU|MAC2: 460 IRQs in 300 s (130411Z). */
    if (g_irq_ok == 1) g_wr(M_LV1IESR, (1u << 0) | (1u << 4));   /* BMU_INTR | MAC2_INTR */
    thread_block(THREAD_CONTINUE_NULL);
    g_sleeps++;
    if (g_irq_n != before) g_irq_wakes++;
    g_irq_seen = g_irq_n;
}
static volatile uint64_t g_health_ms;
static void
tbusb_gadget(vm_offset_t mac)
{
    uint32_t until = tb_resident ? 0 : 320;
    uint64_t t, ns;
    PE_parse_boot_argn("tbusb_until", &until, sizeof(until));
    g_mac = mac;
    g_mkstr(0, ""); g_str[0][0] = 4; g_str[0][2] = 0x09; g_str[0][3] = 0x04;    /* LANGID en-US */
    g_mkstr(1, "HakiOS"); g_mkstr(2, "TB375FC iPadOS");
    g_ippc = ml_io_map(TBUSB_IPPC, 0x100);
    if (tbusb_level >= 5) { tbusb_announce("xsphy u2port0 0x11e40000"); g_phy = ml_io_map(TBUSB_XSPHY, 0x1000); }
    g_snapshot(0);
    printf("tb375fc-usb: pre %s\n", g_snap[0]);
    if (tbusb_level >= 5 && g_phy) g_phy_device_on();
    g_wr(M_DEVCONF, 0);                                     /* address 0, speed by HW */
    g_wr(M_EP0CSR, (g_rd(M_EP0CSR) & ~0x3ffu & C_W1C) | 64);
    g_wr(M_EPIESR, EP0ISR_ | SETUPEND_);
    g_wr(M_U2INTR_EN, (1u << 2) | (1u << 1) | (1u << 0));
    g_wr(M_U2INTR, g_rd(M_U2INTR));
    g_wr(M_EPISR, g_rd(M_EPISR));
    g_wr(M_PWRMGMT, g_rd(M_PWRMGMT) | (1u << 6) | (1u << 0));   /* SOFT_CONN | SUSPENDM_ENABLE */
    printf("tb375fc-usb: gadget: soft-connect, pwrmgmt=0x%x devconf=0x%x ep0csr=0x%x; polling until %u s\n",
        g_rd(M_PWRMGMT), g_rd(M_DEVCONF), g_rd(M_EP0CSR), until);
    PE_parse_boot_argn("tbusb_log", &g_log_default, sizeof(g_log_default));
    g_irq_use = tb_resident ? 1u : 0u;
    PE_parse_boot_argn("tbusb_irq", &g_irq_use, sizeof(g_irq_use));
    PE_parse_boot_argn("tbusb_spin", &g_spin_n, sizeof(g_spin_n));
    g_wr(M_LV1IECR, ~0u);
    g_wr(0x0854, ~0u);                                     /* U3D_DEV_LINK_INTR W1C, as mtu3_intr_status_clear() */
    if (g_irq_use && !gic_v3_spi_attach_allowed()) {
        /* devloop's bounded return: no distributor writes, PMR 0x90 (20261109T222930Z: attach panicked) */
        printf("tb375fc-usb: irq refused: rtclock-return contract (dist-writes=0); adaptive wait instead\n");
        g_irq_use = 0;
    }
    if (g_irq_use) {
        kern_return_t kr = gic_v3_spi_attach(TBUSB_INTID, false, g_irq, NULL);
        g_irq_ok = kr == KERN_SUCCESS;
        printf("tb375fc-usb: GIC SPI 160 (INTID %u, level) attach kr=%d\n", TBUSB_INTID, kr);
    }
    unsigned idle = 0; int bulk_busy = 0;
    for (unsigned n = 0;; n++) {
        if (!bulk_busy || !(n & 7)) g_poll(); else g_activity = 0;   /* streaming: EP0/reset housekeeping every 8th pass */
        bulk_busy = g_bulk_on ? g_bulk_poll() : 0;
        int busy = bulk_busy || g_activity || g_state != 0;
        if (!(n & 1023)) g_lv1seen |= g_rd(M_LV1ISR);
        idle = busy ? 0 : idle + 1;
        if (g_phy && !(n & 1023)) { uint32_t m = x_rd(X_MON0); g_mon_or |= m; g_mon_and &= m; }
        if (n == 5000) g_snapshot(1);
        if (!(n & 1023) || idle > g_spin_n) {
            clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns);
            g_health_ms = ns / 1000000ull;
            if (tb_usb_stop || (until && ns / 1000000000ull >= until)) break;
        }
        if (busy) { g_spins++; continue; }
        if (idle > g_spin_n) g_wait();                          /* quiet: block until the IRQ or the backstop */
        else { g_spins++; delay(20); }
    }
    g_wr(M_LV1IECR, ~0u); g_irq_ok = 0;     /* no more SSUSB interrupts; the SPI stays attached (quiesced at return) */
    g_wr(M_PWRMGMT, g_rd(M_PWRMGMT) & ~((1u << 6) | (1u << 0)));
    printf("tb375fc-usb: gadget: disconnected; resets=%u setups=%u stalls=%u addr=%u config=%u vendor=%u bad=%u\n",
        g_resets, g_setups, g_stalls, g_addr, g_config, g_vendor, g_bad);
    printf("tb375fc-usb: pre  %s\n", g_snap[0]);
    printf("tb375fc-usb: live %s\n", g_snap[1]);
    printf("tb375fc-usb: loop spins=%llu waits=%llu irqs=%u irq_wakes=%llu spin_n=%u irq_use=%u\n", g_spins, g_sleeps, g_irq_n,
        g_irq_wakes, g_spin_n, g_irq_use);
    printf("tb375fc-usb: ep0 tx_end polls before EP0ISR=%u\n", g_ep0_early);
    printf("tb375fc-usb: seen u2intr|=0x%x lv1isr|=0x%x linestate(mon0) or=0x%x and=0x%x\n", g_u2seen, g_lv1seen, g_mon_or, g_mon_and);
    printf("tb375fc-usb: events:%s\n", g_logn ? g_log : " none");
    if (tbusb_level >= 6)
        printf("tb375fc-usb: bulk cfg %x %x %x | %x %x %x | %x %x txw %x %x %x %x busy=%u cap %x %x %x %x\n",
            g_diag_cfg[0], g_diag_cfg[1], g_diag_cfg[2], g_diag_cfg[3], g_diag_cfg[4], g_diag_cfg[5], g_diag_cfg[6], g_diag_cfg[7],
            g_txw[0], g_txw[1], g_txw[2], g_txw[3], g_txbusy, g_rd(0xc04), g_rd(0xc08), g_rd(0xc0c), g_rd(0xc10));
    if (tbusb_level >= 6)
        printf("tb375fc-usb: bulk modes=%u rx=%llu B/%u pkts tx=%llu B/%u pkts log=%llu B ovf=%u rx_csr3=%x,%x,%x,%x\n",
            g_modes, g_rx_bytes, g_rx_pkts, g_tx_bytes, g_tx_pkts, g_log_bytes, g_log_ovf, g_c3[0], g_c3[1], g_c3[2], g_c3[3]);
}
static volatile int u_worker;
static void
tbusb_thread_run(__unused void *param, __unused wait_result_t wr)
{
    uint32_t at = 300;
    PE_parse_boot_argn("tbusb_at", &at, sizeof(at));
    for (uint32_t slept = 0; slept < at * 1000 && !tb_stopping; slept += 100) IOSleep(100);
    if (tb_stopping) return;
    tbusb_announce("clocks (topckgen 0x10000080, pericfg_ao 0x11036014)");
    vm_offset_t top = ml_io_map(TBUSB_TOPCK, 0x1000), per = ml_io_map(TBUSB_PERAO, 0x1000);
    if (!top || !per) { printf("tb375fc-usb: map refused\n"); return; }
    uint32_t cfg7 = tbusb_rd(top, 0x80), cg1 = tbusb_rd(per, 0x14);
    int usb_on = !(cfg7 & (1u << 23)), xhci_on = !(cfg7 & (1u << 31)), frm_on = !(cg1 & (1u << 4));
    printf("tb375fc-usb: clk_cfg_7=0x%08x usb_sel=%s(parent %u) ssusb_xhci_sel=%s(parent %u) perao1_cg=0x%08x frmcnt=%s\n",
        cfg7, usb_on ? "on" : "pdn", (cfg7 >> 16) & 3, xhci_on ? "on" : "pdn", (cfg7 >> 24) & 3, cg1,
        frm_on ? "on" : "gated");
    if (tbusb_level < 2) return;
    if (!usb_on) { printf("tb375fc-usb: usb_sel powered down: IPPC/MAC not read\n"); return; }
    tbusb_announce("IPPC 0x11203e00");
    vm_offset_t ippc = ml_io_map(TBUSB_IPPC, 0x100);
    if (!ippc) { printf("tb375fc-usb: ippc map refused\n"); return; }
    static const uint32_t offs[] = { 0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x24, 0x28, 0x30, 0x50, 0x98, 0xa0, 0xa4 };
    uint32_t v[13];
    for (unsigned i = 0; i < 13; i++) v[i] = tbusb_rd(ippc, offs[i]);
    printf("tb375fc-usb: ippc pw_ctrl0-3=0x%x 0x%x 0x%x 0x%x pw_sts1=0x%x pw_sts2=0x%x xhci_cap=0x%x dev_cap=0x%x "
        "u3_ctrl_0p=0x%x u2_ctrl_0p=0x%x dev_rst_ctrl=0x%x hw_id=0x%x hw_sub_id=0x%x\n",
        v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12]);
    /* PW_STS1: bit0 SYSPLL_STABLE; PW_CTRL2 bit0 = IP_DEV_PDN; DEV_RST_CTRL bit0 = device sw reset */
    if (tbusb_level < 3) return;
    if (!(v[4] & 1) || (v[2] & 1) || (v[10] & 1)) {
        printf("tb375fc-usb: IP PLL not stable or device MAC powered down/in reset: MAC not read\n");
        return;
    }
    tbusb_announce("MAC 0x11201000");
    vm_offset_t mac = ml_io_map(TBUSB_MAC, 0x3000);
    if (!mac) { printf("tb375fc-usb: mac map refused\n"); return; }
    printf("tb375fc-usb: mac lv1isr=0x%x device_conf=0x%x power_management=0x%x device_control=0x%x misc_ctrl=0x%x\n",
        tbusb_rd(mac, 0x0000), tbusb_rd(mac, 0x0800), tbusb_rd(mac, 0x2404), tbusb_rd(mac, 0x240c), tbusb_rd(mac, 0x0c84));
    if (tbusb_level >= 4) tbusb_gadget(mac);
}
static void
tbusb_thread(void *p, wait_result_t w)
{
    tbusb_thread_run(p, w);
    u_worker = 0;
}
static void
tbusb_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbusb", &tbusb_level, sizeof(tbusb_level));
    if (!tbusb_level) return;
    u_worker = 1;
    if (kernel_thread_start_priority(tbusb_thread, NULL, 80, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
        printf("tb375fc-usb: SSUSB level %u armed\n", tbusb_level);
    } else u_worker = 0;
}
