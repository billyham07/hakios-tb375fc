/* TB375FC Bluetooth: MT6897 CONNSYS BGFSYS + BEIF v0 shared-memory H4 HCI transport.
 *
 * References:
 *   - work/references/ipocos/ios16/kernel-hardware.patch (bsd/dev/hakios.mtk_bt.c + hakios.mtk_bt_beif.h)
 *   - work/references/buntos-TB375FC/kernel/tb375fc/patches/0086-Bluetooth-btmtkbeif-add-the-MediaTek-shared-memory-HCI-transport.patch
 *   - work/references/buntos-TB375FC/kernel/tb375fc/patches/0088-Bluetooth-btmtkbeif-keep-the-MCU-running-while-the-adapter-is-closed.patch
 *   - Live TB375FC DT (mblock-38-consys_emi_reserved): BT_EMI = 0x8cc00000 (size 0xd00000).
 *     LK preloads the signed BT firmware into consys EMI before XNU boots.
 *
 * Included from hakios.tb375fc_wdt.c after tb375fc_wifi.h (reuses CONNSYS power-on & w_smc()).
 * Keeps BGF MCU parked while Wi-Fi holds CONNSYS up (per buntOS 0088); tears down BGFSYS cleanly
 * in tbbt_stop_for_return() before tb_stopping triggers Wi-Fi CONNSYS power-down.
 */
#include <sys/select.h>
#include <sys/termios.h>
#include <sys/ttycom.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include "tb375fc_bt_hci.h"
#include "tb375fc_btsk.h"

extern int tb375fc_bt_publish(const uint8_t mac[6]);
extern void tb375fc_bt_unpublish(void);

#define TBBT_BIT(n)           (1u << (n))
#define TBBT_EMI              0x8cc00000u  /* TB375FC consys_emi_reserved (los.dts + live DT) */
#define TBBT_EMI_FW_VER       (TBBT_EMI + 0xb48024u)
#define TBBT_EMI_BEIF         (TBBT_EMI + 0xba0000u)

#define TBBT_WAKE             0x180601a8u
#define TBBT_RGU_POWER        0x18000020u
#define TBBT_MCU_RESET        0x18000124u
#define TBBT_SEMA_RESET       0x1800015cu
#define TBBT_PWR_ACK          0x18000424u
#define TBBT_FUNC_ENABLE      0x18001208u
#define TBBT_CFG_PWRCTRL1     0x18001210u
#define TBBT_CONN2BT          0x18001450u
#define TBBT_BT2CONN          0x18001460u
#define TBBT_TOP_CLOCK        0x18003128u
#define TBBT_CFG_VERSION      0x18011000u
#define TBBT_EMI_REQUEST      0x18011118u
#define TBBT_MCU_PC           0x18023a00u
#define TBBT_CCIF4_ACK        0x1803e014u
#define TBBT_DOORBELL         0x1803f00cu
#define TBBT_SW_IRQ_STATUS    0x1803f010u
#define TBBT_SW_IRQ_RESET     0x1803f014u
#define TBBT_SUBSYS_STATUS    0x18053834u
#define TBBT_OWNERSHIP        0x18060030u
#define TBBT_OWNERSHIP_IRQ    0x18060034u
#define TBBT_OWNERSHIP_IRQ2   0x1806003cu
#define TBBT_PWR_STATES       0x18060a10u
#define TBBT_MONFLG_OUT       0x18060c00u
#define TBBT_MONFLG_SEL       0x18060c04u

/* BEIF v0 layout (32 KiB shared memory at TBBT_EMI + 0xba0000) */
enum {
    TBBT_BEIF_BYTES = 32768,
    TBBT_RING_BYTES = 16304,
    TBBT_HOST_TX    = 32,
    TBBT_HOST_RX    = 36,
    TBBT_FW_TX      = 64,
    TBBT_FW_RX      = 68,
    TBBT_H2C        = 96,
    TBBT_C2H        = 16432
};

static const uint32_t tbbt_beif_hdr[] = {
    0x55665566u, 0u, TBBT_HOST_TX, TBBT_FW_TX,
    TBBT_H2C, TBBT_RING_BYTES, TBBT_C2H, TBBT_RING_BYTES
};

static LCK_GRP_DECLARE(tbbt_lck_grp, "tb375fc-bt");
static LCK_MTX_DECLARE(tbbt_lock, &tbbt_lck_grp);

static struct {
    uint32_t base, size;
    volatile uint8_t *map;
} tbbt_wins[] = {
    { 0x18000000u, 0x4000u, NULL },
    { 0x18010000u, 0x4000u, NULL },
    { 0x18020000u, 0x4000u, NULL },
    { 0x1803c000u, 0x4000u, NULL },
    { 0x18050000u, 0x4000u, NULL },
    { 0x18060000u, 0x4000u, NULL },
    { 0x18070000u, 0x4000u, NULL },
    { 0x18800000u, 0x4000u, NULL },
    { 0x18810000u, 0x4000u, NULL },
    { 0x18820000u, 0x4000u, NULL },
    { TBBT_EMI + 0xb48000u, 0x4000u, NULL },
    { TBBT_EMI_BEIF, TBBT_BEIF_BYTES, NULL },
};

static volatile uint8_t *tbbt_beif;
static volatile int bt_worker;
static uint32_t tbbt_mode = 2; /* 1 = hardware+6xHCI+/dev/hakios-bt, 2 = +Skywalk+bluetoothd bridge */
static uint32_t tbbt_quirks = BT_Q_DEFAULT;
static int tbbt_mapped, tbbt_powered, tbbt_reported, tbbt_ready, tbbt_broken, tbbt_stopping;
static int tbbt_opened, tbbt_dev_registered, tbbt_bridge_registered;
static volatile int tbbt_bridge_running, tbbt_ctl_connected;
static uint32_t tbbt_hci_ok;
static uint16_t tbbt_mfg, tbbt_hci_rev, tbbt_lmp_sub;
static uint8_t tbbt_hci_ver, tbbt_lmp_ver, tbbt_bdaddr[6];
static uint32_t tbbt_cal_st = 0xff, tbbt_cal_len;
static uint32_t tbbt_scan_reports, tbbt_scan_unique;
static int tbbt_scan_rssi_min, tbbt_scan_rssi_max;
static uint32_t tbbt_br_tx, tbbt_br_rx, tbbt_br_vsc, tbbt_br_trans, tbbt_br_drop;
static char tbbt_step[48] = "init";
static struct termios tbbt_serial;

/* TX byte queue from bluetoothd (Skywalk sync_tx / kern_ctl send) -> bridge thread */
static LCK_MTX_DECLARE(tbbt_txq_lock, &tbbt_lck_grp);
#define TBBT_TXQ_SIZE 16384u
static uint8_t tbbt_txq[TBBT_TXQ_SIZE];
static unsigned tbbt_txq_count;
static uint32_t tbbt_txq_dropped;
static kern_ctl_ref tbbt_ctl_ref;
static uint32_t tbbt_ctl_unit;

static void
tbbt_sk_tx_enqueue(const uint8_t *bytes, unsigned length)
{
    lck_mtx_lock(&tbbt_txq_lock);
    if (length <= TBBT_TXQ_SIZE - tbbt_txq_count) {
        memcpy(tbbt_txq + tbbt_txq_count, bytes, length);
        tbbt_txq_count += length;
    } else {
        tbbt_txq_dropped += length;
    }
    lck_mtx_unlock(&tbbt_txq_lock);
}

static inline void tbbt_barrier(void) { __asm__ volatile("dmb sy" ::: "memory"); }

static volatile uint32_t *
tbbt_regptr(uint32_t addr)
{
    for (unsigned i = 0; i < sizeof(tbbt_wins) / sizeof(tbbt_wins[0]); i++) {
        if (addr >= tbbt_wins[i].base && addr - tbbt_wins[i].base < tbbt_wins[i].size)
            return (volatile uint32_t *)(tbbt_wins[i].map + (addr - tbbt_wins[i].base));
    }
    panic("tb375fc-bt: unmapped reg 0x%x", addr);
}

static inline uint32_t tbbt_rd(uint32_t addr) { return *tbbt_regptr(addr); }
static inline void tbbt_wr(uint32_t addr, uint32_t v)
{
    *tbbt_regptr(addr) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}
static inline void tbbt_rmw(uint32_t addr, uint32_t mask, uint32_t bits)
{
    tbbt_wr(addr, (tbbt_rd(addr) & ~mask) | (bits & mask));
}

static bool
tbbt_wait(uint32_t addr, uint32_t mask, uint32_t want, unsigned ms, const char *what)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < ms; i++) {
        v = tbbt_rd(addr);
        if ((v & mask) == want) return true;
        IOSleep(1);
    }
    printf("tb375fc-bt: timeout %s addr=0x%08x val=0x%08x mask=0x%08x want=0x%08x\n",
        what, addr, v, mask, want);
    snprintf(tbbt_step, sizeof(tbbt_step), "timeout:%s", what);
    return false;
}

static bool
tbbt_gate(uint32_t addr, unsigned en_bit, unsigned ack_bit, bool protect, const char *what)
{
    uint32_t en = TBBT_BIT(en_bit), ack = TBBT_BIT(ack_bit);
    tbbt_rmw(addr, en, protect ? en : 0);
    return tbbt_wait(addr + 4, ack, protect ? ack : 0, 60, what);
}

static bool
tbbt_map_once(void)
{
    if (tbbt_mapped) return true;
    for (unsigned i = 0; i < sizeof(tbbt_wins) / sizeof(tbbt_wins[0]); i++) {
        if (!tbbt_wins[i].map) {
            tbbt_wins[i].map = (volatile uint8_t *)ml_io_map(tbbt_wins[i].base, tbbt_wins[i].size);
            if (!tbbt_wins[i].map) {
                printf("tb375fc-bt: ml_io_map failed at 0x%08x size=0x%x\n",
                    tbbt_wins[i].base, tbbt_wins[i].size);
                snprintf(tbbt_step, sizeof(tbbt_step), "map_fail");
                return false;
            }
        }
    }
    tbbt_beif = tbbt_wins[sizeof(tbbt_wins) / sizeof(tbbt_wins[0]) - 1].map;
    tbbt_mapped = 1;
    return true;
}

static void
tbbt_beif_init(void)
{
    volatile uint32_t *w = (volatile uint32_t *)tbbt_beif;
    for (unsigned i = 1; i < sizeof(tbbt_beif_hdr) / sizeof(tbbt_beif_hdr[0]); i++)
        w[i] = tbbt_beif_hdr[i];
    w[TBBT_HOST_TX / 4] = 0;
    w[TBBT_HOST_RX / 4] = 0;
    w[TBBT_FW_TX / 4] = 0;
    w[TBBT_FW_RX / 4] = 0;
    w[60 / 4] = 0xdeadbeefu;
    w[92 / 4] = 0xdeadbeefu;
    for (unsigned i = 0; i < 8; i++) {
        w[(TBBT_H2C + TBBT_RING_BYTES) / 4 + i] = 0xdeadbeefu;
        w[(TBBT_C2H + TBBT_RING_BYTES) / 4 + i] = 0xdeadbeefu;
    }
    tbbt_barrier();
    w[0] = tbbt_beif_hdr[0];
    tbbt_barrier();
}

static bool
tbbt_beif_valid(void)
{
    const volatile uint32_t *w = (const volatile uint32_t *)tbbt_beif;
    for (unsigned i = 0; i < sizeof(tbbt_beif_hdr) / sizeof(tbbt_beif_hdr[0]); i++)
        if (w[i] != tbbt_beif_hdr[i]) return false;
    return w[60 / 4] == 0xdeadbeefu && w[92 / 4] == 0xdeadbeefu &&
           w[(TBBT_H2C + TBBT_RING_BYTES) / 4] == 0xdeadbeefu &&
           w[(TBBT_C2H + TBBT_RING_BYTES) / 4] == 0xdeadbeefu;
}

static inline int
tbbt_ring_used(uint32_t prod, uint32_t cons)
{
    if (prod >= TBBT_RING_BYTES || cons >= TBBT_RING_BYTES) return -1;
    return prod >= cons ? (int)(prod - cons) : (int)(TBBT_RING_BYTES - cons + prod);
}

static int
tbbt_beif_send(const uint8_t *data, unsigned len)
{
    volatile uint32_t *w = (volatile uint32_t *)tbbt_beif;
    uint32_t head = w[TBBT_HOST_TX / 4];
    int used = tbbt_ring_used(head, w[TBBT_FW_RX / 4]);
    if (used < 0) return -1;
    if (len > (unsigned)(TBBT_RING_BYTES - 1 - used)) return 0;
    tbbt_barrier();
    for (unsigned i = 0; i < len; i++) {
        tbbt_beif[TBBT_H2C + head++] = data[i];
        if (head == TBBT_RING_BYTES) head = 0;
    }
    tbbt_barrier();
    w[TBBT_HOST_TX / 4] = head;
    tbbt_barrier();
    tbbt_wr(TBBT_DOORBELL, TBBT_BIT(0) | TBBT_BIT(1));
    return (int)len;
}

static int
tbbt_beif_recv(uint8_t *data, unsigned cap)
{
    volatile uint32_t *w = (volatile uint32_t *)tbbt_beif;
    uint32_t tail = w[TBBT_HOST_RX / 4];
    int used = tbbt_ring_used(w[TBBT_FW_TX / 4], tail);
    if (used < 0) return -1;
    unsigned len = (unsigned)used < cap ? (unsigned)used : cap;
    tbbt_barrier();
    for (unsigned i = 0; i < len; i++) {
        data[i] = tbbt_beif[TBBT_C2H + tail++];
        if (tail == TBBT_RING_BYTES) tail = 0;
    }
    tbbt_barrier();
    w[TBBT_HOST_RX / 4] = tail;
    tbbt_barrier();
    return (int)len;
}

static int
tbbt_h4_size(const uint8_t *p, unsigned len)
{
    if (!len) return 0;
    switch (p[0]) {
    case 1: case 3: return len >= 4 ? 4 + p[3] : 0;
    case 2: return len >= 5 ? 5 + p[3] + (p[4] << 8) : 0;
    case 4: return len >= 3 ? 3 + p[2] : 0;
    case 5: return len >= 5 ? 5 + p[3] + ((p[4] & 0x3f) << 8) : 0;
    default: return -1;
    }
}

static bool
tbbt_connsys_awake(void)
{
    tbbt_rmw(TBBT_WAKE, TBBT_BIT(0), TBBT_BIT(0));
    delay(250);
    return tbbt_wait(TBBT_CFG_VERSION, 0xffffffffu, 0x02050400u, 30, "conninfra_ver") &&
           tbbt_wait(TBBT_CFG_PWRCTRL1, TBBT_BIT(16), TBBT_BIT(16), 30, "conninfra_rdy");
}

static int
tbbt_conn_status(bool active)
{
    uint32_t before = tbbt_rd(TBBT_SUBSYS_STATUS);
    uint32_t after = active ? (before | 1u) : (before & ~1u);
    if (before == after) return 0;
    struct w_smc s = w_smc(TBW_SIP_CONN, 24, active ? 1 : 0, 0); /* SUBSYS_STATUS_UPDATE(active, BT=0) */
    if (s.a0) {
        printf("tb375fc-bt: SMC SUBSYS_STATUS_UPDATE(%d,0) err=0x%llx\n", active, s.a0);
        return (int)s.a0;
    }
    s = w_smc(TBW_SIP_CONN, 12, 0, 0); /* SPI_MASTER_CFG */
    if (!s.a0) s = w_smc(TBW_SIP_CONN, 17, before, after); /* LOW_POWER_SETTING */
    if (s.a0) {
        printf("tb375fc-bt: SMC SPI/LPM err=0x%llx (before=0x%x after=0x%x)\n", s.a0, before, after);
        (void)w_smc(TBW_SIP_CONN, 24, active ? 0 : 1, 0);
        (void)w_smc(TBW_SIP_CONN, 12, 0, 0);
        (void)w_smc(TBW_SIP_CONN, 17, after, before);
        return (int)s.a0;
    }
    printf("tb375fc-bt: SMC subsys BT=%d mask 0x%x->0x%x OK\n", active, before, after);
    return 0;
}

static void
tbbt_release_resources(void)
{
    tbbt_rmw(TBBT_TOP_CLOCK, TBBT_BIT(0), 0);
    if (!tbbt_wait(TBBT_TOP_CLOCK, TBBT_BIT(1), 0, 30, "top_clk_off"))
        tbbt_broken = 1;
    for (uint32_t addr = 0x18071200u; addr <= 0x18071260u; addr += 4)
        tbbt_wr(addr, 1u);
    tbbt_rmw(TBBT_SEMA_RESET, TBBT_BIT(0), 0);
    tbbt_rmw(TBBT_SEMA_RESET, TBBT_BIT(0), TBBT_BIT(0));
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(0), TBBT_BIT(0));
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(0), 0);
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(1), TBBT_BIT(1));
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(1) | TBBT_BIT(2) | TBBT_BIT(3), 0);
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(5), TBBT_BIT(5));
    tbbt_rmw(TBBT_EMI_REQUEST, TBBT_BIT(5), 0);
}

static void
tbbt_down(void)
{
    if (tbbt_powered) {
        bool safe = tbbt_connsys_awake();
        if (safe) {
            safe = tbbt_gate(TBBT_BT2CONN, 0, 23, true, "bt2conn_tx_on");
            safe = tbbt_gate(TBBT_BT2CONN, 4, 22, true, "bt2conn_rx_on") && safe;
            safe = tbbt_gate(TBBT_CONN2BT, 0, 23, true, "conn2bt_tx_on") && safe;
            safe = tbbt_gate(TBBT_CONN2BT, 4, 22, true, "conn2bt_rx_on") && safe;
        }
        if (safe) {
            tbbt_rmw(TBBT_FUNC_ENABLE, TBBT_BIT(0), 0);
            tbbt_wr(TBBT_RGU_POWER, 0x42540000u | (tbbt_rd(TBBT_RGU_POWER) & 0x0000ff7fu));
            tbbt_rmw(TBBT_MCU_RESET, TBBT_BIT(0), 0);
            IOSleep(1);
            uint32_t sw = tbbt_rd(TBBT_SW_IRQ_STATUS);
            if (sw & 0xfu) tbbt_rmw(TBBT_SW_IRQ_RESET, sw & 0xfu, sw & 0xfu);
            tbbt_release_resources();
            tbbt_powered = 0;
            printf("tb375fc-bt: BGFSYS powered off cleanly\n");
        } else {
            tbbt_broken = 1;
            printf("tb375fc-bt: BGFSYS isolation incomplete on power-off\n");
        }
    }
    if (tbbt_reported && !tbbt_powered) {
        if (tbbt_conn_status(false) == 0) tbbt_reported = 0;
        else tbbt_broken = 1;
    }
    if (tbbt_mapped) tbbt_rmw(TBBT_WAKE, TBBT_BIT(0), 0);
}

static bool
tbbt_up(void)
{
    if (!tbbt_connsys_awake()) return false;
    if (tbbt_conn_status(true) != 0) {
        snprintf(tbbt_step, sizeof(tbbt_step), "smc_subsys_fail");
        return false;
    }
    tbbt_reported = 1;
    uint32_t fw_ver_ofs = tbbt_rd(TBBT_EMI_FW_VER);
    printf("tb375fc-bt: connsys=0x02050400 LK fw_ver_ofs=0x%08x\n", fw_ver_ofs);

    tbbt_rmw(TBBT_MCU_RESET, TBBT_BIT(0), 0);
    tbbt_beif_init();
    tbbt_wr(TBBT_RGU_POWER, 0x42540080u | (tbbt_rd(TBBT_RGU_POWER) & 0x0000ff7fu));
    tbbt_powered = 1;
    if (!tbbt_wait(TBBT_PWR_STATES, 3u << 18, 1u << 18, 60, "bgf_iso")) return false;
    tbbt_rmw(TBBT_FUNC_ENABLE, TBBT_BIT(0), TBBT_BIT(0));
    const uint32_t ack = TBBT_BIT(24) | TBBT_BIT(0);
    if (!tbbt_wait(TBBT_PWR_ACK, ack, ack, 80, "bgf_pwr_ack")) return false;
    if (!tbbt_gate(TBBT_CONN2BT, 4, 22, false, "conn2bt_rx_off") ||
        !tbbt_gate(TBBT_CONN2BT, 0, 23, false, "conn2bt_tx_off") ||
        !tbbt_gate(TBBT_BT2CONN, 4, 22, false, "bt2conn_rx_off") ||
        !tbbt_gate(TBBT_BT2CONN, 0, 23, false, "bt2conn_tx_off"))
        return false;
    delay(420);

    uint32_t ver = tbbt_rd(0x18812000u);
    printf("tb375fc-bt: BGFSYS IP version=0x%08x\n", ver);
    if (ver != 0x02080000u) {
        snprintf(tbbt_step, sizeof(tbbt_step), "bad_ip_ver");
        return false;
    }

    tbbt_rmw(0x18800100u, TBBT_BIT(31), 0);
    tbbt_wr(0x18800104u, TBBT_BIT(2));
    tbbt_rmw(0x18820284u, 15u << 16, 8u << 16);
    tbbt_rmw(0x18812100u, TBBT_BIT(2), TBBT_BIT(2));

    uint32_t dbg = tbbt_rd(TBBT_MONFLG_SEL);
    tbbt_wr(TBBT_MONFLG_SEL, (dbg & 0xffc00000u) | 0x300001u);
    bool restored = tbbt_wait(TBBT_MONFLG_OUT, TBBT_BIT(15), TBBT_BIT(15), 80, "bgf_fw_restore");
    if (restored) {
        tbbt_wr(TBBT_OWNERSHIP_IRQ, TBBT_BIT(0));
        tbbt_wr(TBBT_OWNERSHIP_IRQ2, TBBT_BIT(0));
        tbbt_wr(TBBT_CCIF4_ACK, 0xffu);
        tbbt_rmw(TBBT_MCU_RESET, TBBT_BIT(0), TBBT_BIT(0));
    }
    tbbt_wr(TBBT_MONFLG_SEL, dbg);
    if (!restored) return false;

    tbbt_wr(TBBT_MCU_PC + 4, 0xc0010d2au);
    if (!tbbt_wait(0x1880016cu, 0xffffffffu, 0x1d1eu, 600, "bt_rom_idle")) {
        printf("tb375fc-bt: MCU PC=0x%08x\n", tbbt_rd(TBBT_MCU_PC));
        return false;
    }
    printf("tb375fc-bt: BT ROM idle (0x1d1e), MCU PC=0x%08x\n", tbbt_rd(TBBT_MCU_PC));
    tbbt_wr(TBBT_SW_IRQ_RESET, TBBT_BIT(0) | TBBT_BIT(1));

    tbbt_beif_init();
    if (!tbbt_beif_valid()) {
        snprintf(tbbt_step, sizeof(tbbt_step), "beif_invalid");
        return false;
    }
    tbbt_rmw(TBBT_WAKE, TBBT_BIT(0), 0);
    return true;
}

static bool
tbbt_claim_host(void)
{
    for (unsigned i = 0; i < 200; i++) {
        if ((i % 8) == 0) tbbt_wr(TBBT_OWNERSHIP, TBBT_BIT(1));
        uint32_t st = tbbt_rd(TBBT_OWNERSHIP);
        if (!(st & TBBT_BIT(2))) {
            tbbt_wr(TBBT_OWNERSHIP_IRQ, TBBT_BIT(0));
            printf("tb375fc-bt: host owns BGF (state=0x%08x after %u ms)\n", st, i);
            return true;
        }
        IOSleep(1);
    }
    printf("tb375fc-bt: driver own timeout (state=0x%08x PC=0x%08x)\n",
        tbbt_rd(TBBT_OWNERSHIP), tbbt_rd(TBBT_MCU_PC));
    snprintf(tbbt_step, sizeof(tbbt_step), "own_timeout");
    return false;
}

/* Send an H4 command and wait for a matching event prefix. Returns total event length or -1. */
static int
tbbt_cmd(const uint8_t *cmd, unsigned cmd_len, const uint8_t *prefix, unsigned prefix_len,
         uint8_t *evt_out, unsigned evt_cap, unsigned timeout_ms, const char *name)
{
    uint8_t buf[300];
    unsigned count = 0;

    if (tbbt_beif_send(cmd, cmd_len) != (int)cmd_len) {
        printf("tb375fc-bt: %s send failed\n", name);
        return -1;
    }
    for (unsigned t = 0; t < timeout_ms; t++) {
        int got = tbbt_beif_recv(buf + count, sizeof(buf) - count);
        if (got < 0) {
            printf("tb375fc-bt: %s ring error\n", name);
            return -1;
        }
        count += (unsigned)got;
        while (count) {
            int psz = tbbt_h4_size(buf, count);
            if (psz < 0 || psz > (int)sizeof(buf)) {
                printf("tb375fc-bt: %s bad H4 byte 0x%02x\n", name, buf[0]);
                return -1;
            }
            if (!psz || (unsigned)psz > count) break;
            if ((unsigned)psz >= prefix_len && !memcmp(buf, prefix, prefix_len)) {
                unsigned copy = (unsigned)psz < evt_cap ? (unsigned)psz : evt_cap;
                if (evt_out && copy) memcpy(evt_out, buf, copy);
                return psz;
            }
            count -= (unsigned)psz;
            if (count) memmove(buf, buf + psz, count);
        }
        IOSleep(1);
    }
    const volatile uint32_t *w = (const volatile uint32_t *)tbbt_beif;
    printf("tb375fc-bt: %s timeout (%u ms) pend=%u H2C=%u/%u C2H=%u/%u own=0x%x sw=0x%x\n",
        name, timeout_ms, count, w[TBBT_HOST_TX / 4], w[TBBT_FW_RX / 4],
        w[TBBT_FW_TX / 4], w[TBBT_HOST_RX / 4], tbbt_rd(TBBT_OWNERSHIP), tbbt_rd(TBBT_SW_IRQ_STATUS));
    return -1;
}

static bool
tbbt_wmt_func(bool on)
{
    const uint8_t cmd[] = { 1, 0x6f, 0xfc, 6, 1, 6, 2, 0, 0, (uint8_t)(on ? 1 : 0) };
    const uint8_t pfx[] = { 4, 0xe4, 5, 2, 6, 1, 0 };
    uint8_t evt[16] = {0};
    int n = tbbt_cmd(cmd, sizeof(cmd), pfx, sizeof(pfx), evt, sizeof(evt), 3500,
                     on ? "WMT_FUNC_ON" : "WMT_FUNC_OFF");
    if (n < 8) return false;
    printf("tb375fc-bt: WMT_FUNC_%s status=0x%02x\n", on ? "ON" : "OFF", evt[7]);
    return evt[7] == 0;
}

static void
tbbt_wmt_setup_extras(void)
{
    /* Optional antenna swap (0,0) before or after func on, and RF calibration status query (buntOS 0086). */
    const uint8_t ant_cmd[] = { 1, 0x6f, 0xfc, 7, 1, 0x55, 3, 0, 0, 0, 0 };
    const uint8_t ant_pfx[] = { 4, 0xe4 };
    uint8_t evt[32] = {0};
    int n = tbbt_cmd(ant_cmd, sizeof(ant_cmd), ant_pfx, sizeof(ant_pfx), evt, sizeof(evt), 500, "WMT_ANT");
    printf("tb375fc-bt: WMT_ANT len=%d st=0x%02x\n", n, n >= 8 ? evt[7] : 0xff);
}

static void
tbbt_query_rf_cal(void)
{
    const uint8_t cal_cmd[] = { 1, 0x6f, 0xfc, 5, 1, 0x14, 1, 0, 3 };
    const uint8_t cal_pfx[] = { 4, 0xe4 };
    uint8_t evt[32] = {0};
    int n = tbbt_cmd(cal_cmd, sizeof(cal_cmd), cal_pfx, sizeof(cal_pfx), evt, sizeof(evt), 800, "WMT_RF_CAL");
    if (n >= 16 && evt[4] == 0x14) {
        tbbt_cal_st = evt[7];
        tbbt_cal_len = (uint32_t)evt[13] | ((uint32_t)evt[14] << 8);
        printf("tb375fc-bt: WMT_RF_CAL status=%u sub=%u bytes=%u\n", tbbt_cal_st, evt[8], tbbt_cal_len);
    } else {
        printf("tb375fc-bt: WMT_RF_CAL len=%d\n", n);
    }
}

static unsigned
tbbt_probe_six_hci(void)
{
    unsigned ok = 0;
    uint8_t evt[32];
    int n;

    /* 1. HCI_Reset (0x0c03) */
    const uint8_t c1[] = { 1, 0x03, 0x0c, 0 };
    const uint8_t p1[] = { 4, 0x0e, 4, 1, 0x03, 0x0c };
    n = tbbt_cmd(c1, sizeof(c1), p1, sizeof(p1), evt, sizeof(evt), 1500, "HCI_Reset");
    if (n >= 7 && evt[6] == 0) { ok++; printf("tb375fc-bt: [1/6] HCI_Reset OK\n"); }

    /* Program stable BD_ADDR (= Wi-Fi MAC with last byte + 1) via MediaTek 0xfc1a (btmtk_set_bdaddr). */
    {
        uint8_t want[6];
        memcpy(want, w_mac, 6);
        want[5] = (uint8_t)(want[5] + 1);
        uint8_t set_cmd[10] = { 1, 0x1a, 0xfc, 6, want[5], want[4], want[3], want[2], want[1], want[0] };
        const uint8_t set_pfx[] = { 4, 0x0e, 4, 1, 0x1a, 0xfc };
        int sn = tbbt_cmd(set_cmd, sizeof(set_cmd), set_pfx, sizeof(set_pfx), evt, sizeof(evt), 1000, "MTK_SetBDAddr");
        printf("tb375fc-bt: MTK_SetBDAddr(%02x:%02x:%02x:%02x:%02x:%02x) len=%d st=0x%02x\n",
            want[0], want[1], want[2], want[3], want[4], want[5], sn, sn >= 7 ? evt[6] : 0xff);
    }

    /* 2. HCI_Read_Local_Version_Information (0x1001) */
    const uint8_t c2[] = { 1, 0x01, 0x10, 0 };
    const uint8_t p2[] = { 4, 0x0e, 12, 1, 0x01, 0x10 };
    n = tbbt_cmd(c2, sizeof(c2), p2, sizeof(p2), evt, sizeof(evt), 1500, "HCI_ReadLocalVersion");
    if (n >= 15 && evt[6] == 0) {
        ok++;
        tbbt_hci_ver = evt[7];
        tbbt_hci_rev = (uint16_t)(evt[8] | (evt[9] << 8));
        tbbt_lmp_ver = evt[10];
        tbbt_mfg     = (uint16_t)(evt[11] | (evt[12] << 8));
        tbbt_lmp_sub = (uint16_t)(evt[13] | (evt[14] << 8));
        printf("tb375fc-bt: [2/6] LocalVer hci=%u(rev=0x%04x) lmp=%u(sub=0x%04x) mfg=0x%04x\n",
            tbbt_hci_ver, tbbt_hci_rev, tbbt_lmp_ver, tbbt_lmp_sub, tbbt_mfg);
    }

    /* 3. HCI_Read_BD_ADDR (0x1009) */
    const uint8_t c3[] = { 1, 0x09, 0x10, 0 };
    const uint8_t p3[] = { 4, 0x0e, 10, 1, 0x09, 0x10 };
    n = tbbt_cmd(c3, sizeof(c3), p3, sizeof(p3), evt, sizeof(evt), 1500, "HCI_ReadBDAddr");
    if (n >= 13 && evt[6] == 0) {
        ok++;
        for (unsigned i = 0; i < 6; i++) tbbt_bdaddr[i] = evt[12 - i];
        printf("tb375fc-bt: [3/6] BD_ADDR=%02x:%02x:%02x:%02x:%02x:%02x\n",
            tbbt_bdaddr[0], tbbt_bdaddr[1], tbbt_bdaddr[2],
            tbbt_bdaddr[3], tbbt_bdaddr[4], tbbt_bdaddr[5]);
    }

    /* 4. HCI_Read_Local_Supported_Features (0x1003) */
    const uint8_t c4[] = { 1, 0x03, 0x10, 0 };
    const uint8_t p4[] = { 4, 0x0e, 12, 1, 0x03, 0x10 };
    n = tbbt_cmd(c4, sizeof(c4), p4, sizeof(p4), evt, sizeof(evt), 1500, "HCI_ReadFeatures");
    if (n >= 15 && evt[6] == 0) {
        ok++;
        printf("tb375fc-bt: [4/6] Features=%02x%02x%02x%02x%02x%02x%02x%02x\n",
            evt[7], evt[8], evt[9], evt[10], evt[11], evt[12], evt[13], evt[14]);
    }

    /* 5. HCI_Read_Buffer_Size (0x1005) */
    const uint8_t c5[] = { 1, 0x05, 0x10, 0 };
    const uint8_t p5[] = { 4, 0x0e, 11, 1, 0x05, 0x10 };
    n = tbbt_cmd(c5, sizeof(c5), p5, sizeof(p5), evt, sizeof(evt), 1500, "HCI_ReadBufSize");
    if (n >= 14 && evt[6] == 0) {
        ok++;
        uint16_t acl_len = (uint16_t)(evt[7] | (evt[8] << 8));
        uint16_t acl_num = (uint16_t)(evt[10] | (evt[11] << 8));
        printf("tb375fc-bt: [5/6] BufferSize acl=%ux%u sco=%ux%u\n",
            acl_len, acl_num, evt[9], (uint16_t)(evt[12] | (evt[13] << 8)));
    }

    /* 6. HCI_LE_Read_Buffer_Size (0x2002) */
    const uint8_t c6[] = { 1, 0x02, 0x20, 0 };
    const uint8_t p6[] = { 4, 0x0e, 7, 1, 0x02, 0x20 };
    n = tbbt_cmd(c6, sizeof(c6), p6, sizeof(p6), evt, sizeof(evt), 1500, "HCI_LEReadBufSize");
    if (n >= 10 && evt[6] == 0) {
        ok++;
        uint16_t le_len = (uint16_t)(evt[7] | (evt[8] << 8));
        printf("tb375fc-bt: [6/6] LEBufferSize=%ux%u\n", le_len, evt[9]);
    }

    return ok;
}

/* Run a passive BLE scan for `sec` seconds to verify live 2.4 GHz RF reception alongside Wi-Fi. */
static int
tbbt_run_ble_scan(unsigned sec)
{
    if (sec < 1) sec = 1;
    if (sec > 10) sec = 10;
    uint8_t evt[300];
    int n;

    /* Set Event Mask: enable LE Meta Event (bit 61) + standard events */
    const uint8_t em[] = { 1, 0x01, 0x0c, 8, 0xff, 0xff, 0xfb, 0xff, 0x07, 0xf8, 0xbf, 0x3d };
    const uint8_t emp[] = { 4, 0x0e, 4, 1, 0x01, 0x0c };
    n = tbbt_cmd(em, sizeof(em), emp, sizeof(emp), evt, sizeof(evt), 1000, "SetEventMask");
    if (n < 7 || evt[6] != 0) return EIO;

    /* LE Set Event Mask: enable Adv Report (bit 1) + Ext Adv Report (bit 12) */
    const uint8_t lem[] = { 1, 0x01, 0x20, 8, 0xff, 0x1f, 0, 0, 0, 0, 0, 0 };
    const uint8_t lemp[] = { 4, 0x0e, 4, 1, 0x01, 0x20 };
    n = tbbt_cmd(lem, sizeof(lem), lemp, sizeof(lemp), evt, sizeof(evt), 1000, "LESetEventMask");
    if (n < 7 || evt[6] != 0) return EIO;

    /* LE Set Scan Parameters: passive(0), interval=0x0060(60ms), window=0x0030(30ms), own=public(0), filter=all(0) */
    const uint8_t sp[] = { 1, 0x0b, 0x20, 7, 0x00, 0x60, 0x00, 0x30, 0x00, 0x00, 0x00 };
    const uint8_t spp[] = { 4, 0x0e, 4, 1, 0x0b, 0x20 };
    n = tbbt_cmd(sp, sizeof(sp), spp, sizeof(spp), evt, sizeof(evt), 1000, "LESetScanParams");
    if (n < 7 || evt[6] != 0) return EIO;

    /* LE Set Scan Enable: enable=1, filter_dups=0 */
    const uint8_t se_on[] = { 1, 0x0c, 0x20, 2, 0x01, 0x00 };
    const uint8_t sep[] = { 4, 0x0e, 4, 1, 0x0c, 0x20 };
    n = tbbt_cmd(se_on, sizeof(se_on), sep, sizeof(sep), evt, sizeof(evt), 1000, "LEScanOn");
    if (n < 7 || evt[6] != 0) return EIO;

    uint8_t seen_mac[32][6];
    unsigned seen_n = 0, reports = 0, logged = 0;
    int rssi_min = 127, rssi_max = -128;
    uint8_t buf[512];
    unsigned count = 0;
    uint64_t end = b_uptime_ms() + sec * 1000ULL;

    while (b_uptime_ms() < end && !tb_stopping && !tbbt_stopping) {
        int got = tbbt_beif_recv(buf + count, sizeof(buf) - count);
        if (got < 0) break;
        count += (unsigned)got;
        while (count) {
            int psz = tbbt_h4_size(buf, count);
            if (psz < 0 || psz > (int)sizeof(buf)) { count = 0; break; }
            if (!psz || (unsigned)psz > count) break;
            if (buf[0] == 4 && buf[1] == 0x3e && psz >= 14 && buf[3] == 0x02) {
                /* LE Advertising Report: [4]=num_reports, [5]=evt_type, [6]=addr_type, [7..12]=addr, [13]=dlen, [14+dlen]=rssi */
                uint8_t dlen = buf[13];
                if (14 + dlen < psz) {
                    int8_t rssi = (int8_t)buf[14 + dlen];
                    reports++;
                    if (rssi < rssi_min) rssi_min = rssi;
                    if (rssi > rssi_max) rssi_max = rssi;
                    bool dup = false;
                    for (unsigned k = 0; k < seen_n; k++) {
                        if (!memcmp(seen_mac[k], buf + 7, 6)) { dup = true; break; }
                    }
                    if (!dup && seen_n < 32) {
                        memcpy(seen_mac[seen_n++], buf + 7, 6);
                        if (logged < 6) {
                            logged++;
                            printf("tb375fc-bt: BLE adv #%u addr=%02x:%02x:%02x:%02x:%02x:%02x type=%u rssi=%d dlen=%u\n",
                                seen_n, buf[12], buf[11], buf[10], buf[9], buf[8], buf[7],
                                buf[6], rssi, dlen);
                        }
                    }
                }
            }
            count -= (unsigned)psz;
            if (count) memmove(buf, buf + psz, count);
        }
        IOSleep(5);
    }

    const uint8_t se_off[] = { 1, 0x0c, 0x20, 2, 0x00, 0x00 };
    (void)tbbt_cmd(se_off, sizeof(se_off), sep, sizeof(sep), evt, sizeof(evt), 1000, "LEScanOff");

    tbbt_scan_reports = reports;
    tbbt_scan_unique = seen_n;
    tbbt_scan_rssi_min = reports ? rssi_min : 0;
    tbbt_scan_rssi_max = reports ? rssi_max : 0;
    printf("tb375fc-bt: BLE passive scan (%us) done: reports=%u unique=%u rssi=[%d..%d]\n",
        sec, reports, seen_n, tbbt_scan_rssi_min, tbbt_scan_rssi_max);
    return 0;
}

/* Raw /dev/hakios-bt H4 device for userspace tools */
static int tbbt_dev_open(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
    lck_mtx_lock(&tbbt_lock);
    int err = (!tbbt_ready || tbbt_broken || tbbt_stopping) ? ENODEV : (tbbt_opened ? EBUSY : 0);
    if (!err) tbbt_opened = 1;
    lck_mtx_unlock(&tbbt_lock);
    return err;
}
static int tbbt_dev_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
    lck_mtx_lock(&tbbt_lock);
    tbbt_opened = 0;
    lck_mtx_unlock(&tbbt_lock);
    return 0;
}
static int tbbt_dev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
    uint8_t buf[1024];
    lck_mtx_lock(&tbbt_lock);
    if (!tbbt_opened || !tbbt_ready) { lck_mtx_unlock(&tbbt_lock); return EIO; }
    unsigned want = (unsigned)MIN((uint64_t)uio_resid(uio), sizeof(buf));
    int got = want ? tbbt_beif_recv(buf, want) : 0;
    lck_mtx_unlock(&tbbt_lock);
    if (got < 0) return EIO;
    return got ? uiomove((caddr_t)buf, got, uio) : 0;
}
static int tbbt_dev_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
    uint8_t buf[1024];
    unsigned want = (unsigned)MIN((uint64_t)uio_resid(uio), sizeof(buf));
    if (!want) return 0;
    int err = uiomove((caddr_t)buf, (int)want, uio);
    if (err) return err;
    lck_mtx_lock(&tbbt_lock);
    int sent = (tbbt_opened && tbbt_ready) ? tbbt_beif_send(buf, want) : -1;
    lck_mtx_unlock(&tbbt_lock);
    return sent == (int)want ? 0 : EIO;
}
static int tbbt_dev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flags, __unused struct proc *p)
{
    switch (cmd) {
    case TIOCGETA: *(struct termios *)data = tbbt_serial; return 0;
    case TIOCSETA: case TIOCSETAW: case TIOCSETAF: tbbt_serial = *(const struct termios *)data; return 0;
    case TIOCMGET: *(int *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR; return 0;
    case FIONBIO: case TIOCEXCL: case TIOCNXCL: case TIOCFLUSH: return 0;
    default: return ENOTTY;
    }
}
static const struct cdevsw tbbt_cdevsw = {
    .d_open = tbbt_dev_open, .d_close = tbbt_dev_close, .d_read = tbbt_dev_read, .d_write = tbbt_dev_write,
    .d_ioctl = tbbt_dev_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat,
};

/* ---- iPadOS 16.5 bluetoothd H4BC kernel control + /dev/bt{wake,reset,poweroff} + H4 bridge ---- */
static int
tbbt_node_open(dev_t dev, __unused int flags, __unused int type, __unused struct proc *p)
{
    static uint32_t said;
    if (said++ < 8) {
        char name[32] = "";
        proc_selfname(name, sizeof(name));
        printf("tb375fc-bt: node minor=%u opened by %s (pid %d)\n", minor(dev), name, proc_selfpid());
    }
    return 0;
}
static int tbbt_node_close(__unused dev_t dev, __unused int flags, __unused int type, __unused struct proc *p) { return 0; }
static int tbbt_node_read(__unused dev_t dev, __unused struct uio *uio, __unused int ioflag) { return 0; }
static int tbbt_node_write(__unused dev_t dev, struct uio *uio, __unused int ioflag) { uio_setresid(uio, 0); return 0; }
static int
tbbt_node_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int flag, __unused struct proc *p)
{
    switch (cmd) {
    case TIOCGETA: {
        struct termios *t = (struct termios *)(void *)data;
        bzero(t, sizeof(*t));
        t->c_cflag = CS8 | CREAD | CLOCAL | HUPCL;
        t->c_ispeed = t->c_ospeed = 3000000;
        return 0;
    }
    case TIOCSETA: case TIOCSETAW: case TIOCSETAF: case TIOCEXCL: case TIOCNXCL:
    case TIOCSDTR: case TIOCCDTR: case TIOCMBIS: case TIOCMBIC: case TIOCMSET:
    case TIOCFLUSH: case TIOCSBRK: case TIOCCBRK: case TIOCDRAIN: case FIONBIO: case FIOASYNC:
        return 0;
    case TIOCMGET: *(int *)(void *)data = TIOCM_CTS | TIOCM_DSR | TIOCM_CAR | TIOCM_RTS | TIOCM_DTR; return 0;
    case FIONREAD: *(int *)(void *)data = 0; return 0;
    default: return ENOTTY;
    }
}
static const struct cdevsw tbbt_node_cdevsw = {
    .d_open = tbbt_node_open, .d_close = tbbt_node_close, .d_read = tbbt_node_read, .d_write = tbbt_node_write,
    .d_ioctl = tbbt_node_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
    .d_mmap = eno_mmap, .d_strategy = eno_strat,
};

static errno_t
tbbt_ctl_connect(__unused kern_ctl_ref ref, struct sockaddr_ctl *sac, void **unitinfo)
{
    char name[32] = "";
    proc_selfname(name, sizeof(name));
    lck_mtx_lock(&tbbt_txq_lock);
    if (tbbt_ctl_connected) {
        lck_mtx_unlock(&tbbt_txq_lock);
        printf("tb375fc-bt: ctl busy, refused %s (pid %d)\n", name, proc_selfpid());
        return EBUSY;
    }
    tbbt_ctl_connected = 1;
    tbbt_ctl_unit = sac->sc_unit;
    tbbt_txq_count = 0;
    lck_mtx_unlock(&tbbt_txq_lock);
    tbbt_btsk_reset_rx();
    *unitinfo = &tbbt_ctl_ref;
    printf("tb375fc-bt: com.apple.uart.sk.bluetooth connected by %s (pid %d unit=%u)\n",
        name, proc_selfpid(), sac->sc_unit);
    return 0;
}

static errno_t
tbbt_ctl_disconnect(__unused kern_ctl_ref ref, u_int32_t unit, void *unitinfo)
{
    if (unitinfo == &tbbt_ctl_ref) {
        lck_mtx_lock(&tbbt_txq_lock);
        tbbt_ctl_connected = 0;
        tbbt_ctl_unit = 0;
        tbbt_txq_count = 0;
        lck_mtx_unlock(&tbbt_txq_lock);
        tbbt_btsk_reset_rx();
        printf("tb375fc-bt: com.apple.uart.sk.bluetooth unit=%u disconnected\n", unit);
    }
    return 0;
}

static errno_t
tbbt_ctl_send(__unused kern_ctl_ref ref, __unused u_int32_t unit, void *unitinfo, mbuf_t m, __unused int flags)
{
    errno_t err = 0;
    if (unitinfo != &tbbt_ctl_ref) { mbuf_freem(m); return ENOTCONN; }
    for (mbuf_t part = m; part != NULL; part = mbuf_next(part)) {
        tbbt_sk_tx_enqueue((const uint8_t *)mbuf_data(part), (unsigned)mbuf_len(part));
    }
    mbuf_freem(m);
    return err;
}

static errno_t
tbbt_ctl_setopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, void *unitinfo, int opt, __unused void *data, size_t len)
{
    if (unitinfo != &tbbt_ctl_ref) return ENOTCONN;
    static uint32_t said;
    if (said++ < 12) printf("tb375fc-bt: ctl setsockopt 0x%x len=%zu\n", (unsigned)opt, len);
    return 0;
}

static errno_t
tbbt_ctl_getopt(__unused kern_ctl_ref ref, __unused u_int32_t unit, void *unitinfo, int opt, void *data, size_t *len)
{
    if (unitinfo != &tbbt_ctl_ref) return ENOTCONN;
    uuid_t uuid;
    if ((unsigned)opt == 0x40105412u && data != NULL && *len >= sizeof(uuid_t) && tbbt_btsk_uuid(uuid)) {
        memcpy(data, uuid, sizeof(uuid_t));
        *len = sizeof(uuid_t);
        printf("tb375fc-bt: ctl getsockopt 0x%x -> Skywalk UUID\n", (unsigned)opt);
        return 0;
    }
    *len = 0;
    return 0;
}

static void
tbbt_bridge_thread(__unused void *arg, __unused wait_result_t wr)
{
    static uint8_t pkt[2048], tx_out[2048], synth[300], rx_buf[4096], held_evt[300];
    unsigned rx_have = 0, held_len = 0;
    uint16_t trans_orig = 0, trans_hci = 0;
    struct bt_adv adv;
    uint32_t log_tx = 0, log_rx = 0;
    bzero(&adv, sizeof(adv));

    tbbt_bridge_running = 1;
    printf("tb375fc-bt: H4BC Skywalk <-> BEIF bridge thread started\n");

    while (!tbbt_stopping && !tb_stopping && tbbt_ready && !tbbt_broken) {
        if (!tbbt_ctl_connected && !tbbt_sk_connected) {
            IOSleep(10);
            continue;
        }
        bool did_work = false;

        /* 1. Drain up to 8 H4 packets from BEIF -> bluetoothd (turns: never starve TX) */
        for (unsigned turn = 0; turn < 8; turn++) {
            lck_mtx_lock(&tbbt_lock);
            int got = (!tbbt_opened && tbbt_ready) ? tbbt_beif_recv(rx_buf + rx_have, (unsigned)(sizeof(rx_buf) - rx_have)) : 0;
            lck_mtx_unlock(&tbbt_lock);
            if (got < 0) {
                printf("tb375fc-bt: bridge BEIF RX ring error\n");
                tbbt_broken = 1;
                break;
            }
            if (got > 0) { rx_have += (unsigned)got; did_work = true; }
            if (!rx_have) break;
            int psz = tbbt_h4_size(rx_buf, rx_have);
            if (psz < 0 || psz > (int)sizeof(rx_buf)) {
                printf("tb375fc-bt: bridge bad RX H4 byte 0x%02x (resync)\n", rx_buf[0]);
                rx_have = 0;
                break;
            }
            if (!psz || (unsigned)psz > rx_have) break;

            unsigned plen = (unsigned)psz;
            memcpy(pkt, rx_buf, plen);
            rx_have -= plen;
            if (rx_have) memmove(rx_buf, rx_buf + plen, rx_have);

            /* Untranslate extended scan Command Complete back to Broadcom opcode */
            if (trans_hci && bt_untranslate(pkt, plen, trans_hci, trans_orig)) {
                trans_hci = trans_orig = 0;
            }
            /* Handle Core 5.x advertising set random address ordering */
            if (tbbt_quirks & BT_Q_ADV_ADDRESS) {
                uint8_t fix_cmd[32];
                unsigned fix_len = 0;
                int act = bt_adv_answer(&adv, pkt, plen, fix_cmd, sizeof(fix_cmd), &fix_len);
                if (act == BT_ADV_HOLD) {
                    if (plen <= sizeof(held_evt)) { memcpy(held_evt, pkt, plen); held_len = plen; }
                    lck_mtx_lock(&tbbt_lock);
                    (void)tbbt_beif_send(fix_cmd, fix_len);
                    lck_mtx_unlock(&tbbt_lock);
                    continue;
                } else if (act == BT_ADV_RELEASE) {
                    if (held_len) {
                        tbbt_btsk_deliver(held_evt, held_len);
                        tbbt_br_rx++;
                        held_len = 0;
                    }
                    continue;
                }
            }

            plen = bt_rewrite(pkt, plen, tbbt_quirks);
            if (!plen) { tbbt_br_drop++; continue; }

            if (log_rx < 35) {
                log_rx++;
                if (pkt[0] == 4 && pkt[1] == 0x0e && plen >= 7)
                    printf("tb375fc-bt: RX CC #%u op=0x%04x st=0x%02x len=%u\n",
                        log_rx, (unsigned)(pkt[4] | (pkt[5] << 8)), pkt[6], plen);
                else if (pkt[0] == 4 && pkt[1] == 0x0f && plen >= 7)
                    printf("tb375fc-bt: RX CS #%u op=0x%04x st=0x%02x len=%u\n",
                        log_rx, (unsigned)(pkt[5] | (pkt[6] << 8)), pkt[3], plen);
                else if (pkt[0] == 4 && pkt[1] == 0x3e && plen >= 4)
                    printf("tb375fc-bt: RX LE #%u sub=0x%02x len=%u\n", log_rx, pkt[3], plen);
            }
            tbbt_btsk_deliver(pkt, plen);
            tbbt_br_rx++;
        }

        /* 2. Drain whole H4 packets from bluetoothd TX queue -> controller (or synthetic answer) */
        for (unsigned turn = 0; turn < 8; turn++) {
            unsigned plen = 0;
            lck_mtx_lock(&tbbt_txq_lock);
            int want = bt_h4_from_host(tbbt_txq, tbbt_txq_count, TBBT_TXQ_SIZE);
            if (want < 0) {
                printf("tb375fc-bt: bridge bad TX H4 byte 0x%02x (drop %u)\n", tbbt_txq[0], tbbt_txq_count);
                tbbt_txq_count = 0;
            } else if (want > 0 && (unsigned)want <= sizeof(pkt)) {
                plen = (unsigned)want;
                memcpy(pkt, tbbt_txq, plen);
                tbbt_txq_count -= plen;
                if (tbbt_txq_count) memmove(tbbt_txq, tbbt_txq + plen, tbbt_txq_count);
            }
            lck_mtx_unlock(&tbbt_txq_lock);
            if (!plen) break;
            did_work = true;

            uint16_t op = bt_opcode(pkt, plen);
            if (log_tx < 45 && op) {
                log_tx++;
                printf("tb375fc-bt: TX CMD #%u op=0x%04x len=%u sub=0x%02x\n",
                    log_tx, op, plen, plen >= 5 ? pkt[4] : 0);
            }

            /* Translate Broadcom multi-core scan (0xfe37/0xfe29) -> HCI Extended Scan (0x2041/0x2042) */
            uint16_t orig = 0;
            unsigned tlen = bt_translate(pkt, plen, tbbt_quirks, tx_out, sizeof(tx_out), &orig);
            if (tlen) {
                trans_orig = orig;
                trans_hci = bt_opcode(tx_out, tlen);
                tbbt_br_trans++;
                lck_mtx_lock(&tbbt_lock);
                (void)tbbt_beif_send(tx_out, tlen);
                lck_mtx_unlock(&tbbt_lock);
                tbbt_br_tx++;
                continue;
            }

            /* Answer Broadcom/Apple VSCs & unsupported commands directly in kernel */
            unsigned slen = bt_answer_here(pkt, plen, tbbt_quirks, synth, sizeof(synth));
            if (slen) {
                tbbt_br_vsc++;
                tbbt_btsk_deliver(synth, slen);
                tbbt_br_rx++;
                continue;
            }

            if (tbbt_quirks & BT_Q_ADV_ADDRESS) bt_adv_sent(&adv, pkt, plen);
            lck_mtx_lock(&tbbt_lock);
            int sent = (!tbbt_opened && tbbt_ready) ? tbbt_beif_send(pkt, plen) : -1;
            lck_mtx_unlock(&tbbt_lock);
            if (sent == (int)plen) tbbt_br_tx++;
        }

        if (!did_work) IOSleep(2);
    }

    tbbt_bridge_running = 0;
    printf("tb375fc-bt: bridge thread stopped (tx=%u rx=%u vsc=%u trans=%u drop=%u)\n",
        tbbt_br_tx, tbbt_br_rx, tbbt_br_vsc, tbbt_br_trans, tbbt_br_drop);
}

static void
tbbt_register_darwin_bridge(void)
{
    if (tbbt_bridge_registered) return;
    if (!tbbt_btsk_init()) {
        snprintf(tbbt_step, sizeof(tbbt_step), "skywalk_fail");
        return;
    }

    /* Dummy UART control nodes opened by bluetoothd/BlueTool */
    int nmaj = cdevsw_add(-1, &tbbt_node_cdevsw);
    if (nmaj >= 0) {
        (void)devfs_make_node(makedev(nmaj, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btwake");
        (void)devfs_make_node(makedev(nmaj, 1), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btreset");
        (void)devfs_make_node(makedev(nmaj, 2), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btpoweroff");
    }

    struct kern_ctl_reg reg;
    bzero(&reg, sizeof(reg));
    strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
    reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
    reg.ctl_sendsize = 65536;
    reg.ctl_recvsize = 65536;
    reg.ctl_connect = tbbt_ctl_connect;
    reg.ctl_disconnect = tbbt_ctl_disconnect;
    reg.ctl_send = tbbt_ctl_send;
    reg.ctl_setopt = tbbt_ctl_setopt;
    reg.ctl_getopt = tbbt_ctl_getopt;
    errno_t err = ctl_register(&reg, &tbbt_ctl_ref);
    printf("tb375fc-bt: kern_ctl com.apple.uart.sk.bluetooth err=%d\n", err);
    if (err) {
        snprintf(tbbt_step, sizeof(tbbt_step), "ctl_err_%d", err);
        return;
    }

    thread_t br;
    if (kernel_thread_start(tbbt_bridge_thread, NULL, &br) == KERN_SUCCESS)
        thread_deallocate(br);

    /* Publish IOKit "bluetooth" service LAST so bluetoothd sees a live transport. */
    (void)tb375fc_bt_publish(tbbt_bdaddr);
    tbbt_bridge_registered = 1;
}

static int
tbbt_sysctl_status(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char buf[384];
    snprintf(buf, sizeof(buf),
        "ready=%d pwr=%d broken=%d step=%s hci=%u/6 ver=%u(0x%04x) mfg=0x%04x bdaddr=%02x:%02x:%02x:%02x:%02x:%02x cal=%u(%uB) br=%d ctl=%d ch=%d tx=%u rx=%u vsc=%u tr=%u scan=%u/%u[%d..%d]",
        tbbt_ready, tbbt_powered, tbbt_broken, tbbt_step, tbbt_hci_ok,
        tbbt_hci_ver, tbbt_hci_rev, tbbt_mfg,
        tbbt_bdaddr[0], tbbt_bdaddr[1], tbbt_bdaddr[2], tbbt_bdaddr[3], tbbt_bdaddr[4], tbbt_bdaddr[5],
        tbbt_cal_st, tbbt_cal_len, tbbt_bridge_registered, tbbt_ctl_connected, tbbt_sk_connected,
        tbbt_br_tx, tbbt_br_rx, tbbt_br_vsc, tbbt_br_trans,
        tbbt_scan_reports, tbbt_scan_unique, tbbt_scan_rssi_min, tbbt_scan_rssi_max);
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}
SYSCTL_PROC(_kern, OID_AUTO, tbbt_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, tbbt_sysctl_status, "A", "TB375FC Bluetooth BGFSYS/BEIF status");

static int
tbbt_sysctl_scan(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    int val = 0;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr || val <= 0) return err;
    lck_mtx_lock(&tbbt_lock);
    if (!tbbt_ready || tbbt_broken || tbbt_opened || tbbt_stopping) {
        lck_mtx_unlock(&tbbt_lock);
        return tbbt_opened ? EBUSY : ENODEV;
    }
    err = tbbt_run_ble_scan((unsigned)val);
    lck_mtx_unlock(&tbbt_lock);
    return err;
}
SYSCTL_PROC(_kern, OID_AUTO, tbbt_scan, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, tbbt_sysctl_scan, "I", "Run passive BLE scan for N seconds (1..10)");

static void
tbbt_stop_for_return(void)
{
    tbbt_stopping = 1;
    for (int i = 0; i < 100 && tbbt_bridge_running; i++) IOSleep(5);
    tb375fc_bt_unpublish();
    lck_mtx_lock(&tbbt_lock);
    tbbt_opened = 0;
    if (tbbt_powered) {
        printf("tb375fc-bt: shutting down BGFSYS before Wi-Fi CONNSYS teardown\n");
        if (tbbt_ready && !tbbt_broken) {
            (void)tbbt_wmt_func(false);
        }
        tbbt_down();
    }
    tbbt_ready = 0;
    lck_mtx_unlock(&tbbt_lock);
}

static void
tbbt_thread(__unused void *arg, __unused wait_result_t wr)
{
    /* Wait until Wi-Fi has powered up CONNSYS (w_ready == 1). */
    while (!tb_stopping && !tbbt_stopping && !w_ready) IOSleep(200);
    if (tb_stopping || tbbt_stopping) goto out;
    IOSleep(1500); /* let initial Wi-Fi scan/join settle */
    if (tb_stopping || tbbt_stopping || !w_ready) goto out;

    lck_mtx_lock(&tbbt_lock);
    if (tbbt_stopping || tb_stopping || !w_ready) { lck_mtx_unlock(&tbbt_lock); goto out; }

    snprintf(tbbt_step, sizeof(tbbt_step), "map");
    if (!tbbt_map_once()) { lck_mtx_unlock(&tbbt_lock); goto out; }

    snprintf(tbbt_step, sizeof(tbbt_step), "bgf_up");
    if (!tbbt_up() || !tbbt_claim_host()) {
        tbbt_down();
        tbbt_broken = 1;
        lck_mtx_unlock(&tbbt_lock);
        goto out;
    }

    snprintf(tbbt_step, sizeof(tbbt_step), "wmt_on");
    tbbt_wmt_setup_extras();
    if (!tbbt_wmt_func(true)) {
        snprintf(tbbt_step, sizeof(tbbt_step), "wmt_on_fail");
        tbbt_down();
        tbbt_broken = 1;
        lck_mtx_unlock(&tbbt_lock);
        goto out;
    }
    tbbt_query_rf_cal();

    snprintf(tbbt_step, sizeof(tbbt_step), "hci_probe");
    tbbt_hci_ok = tbbt_probe_six_hci();
    if (tbbt_hci_ok == 6) {
        tbbt_ready = 1;
        snprintf(tbbt_step, sizeof(tbbt_step), "ready");
        tbbt_serial.c_cflag = CS8 | CREAD | CLOCAL;
        tbbt_serial.c_ispeed = tbbt_serial.c_ospeed = B115200;
        if (!tbbt_dev_registered) {
            int major = cdevsw_add(-1, &tbbt_cdevsw);
            if (major >= 0 && devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-bt")) {
                tbbt_dev_registered = 1;
                printf("tb375fc-bt: 6/6 HCI OK, /dev/hakios-bt ready\n");
            }
        }
        lck_mtx_unlock(&tbbt_lock);
        if (tbbt_mode >= 2) tbbt_register_darwin_bridge();
        goto out;
    } else {
        snprintf(tbbt_step, sizeof(tbbt_step), "hci_%u_of_6", tbbt_hci_ok);
        printf("tb375fc-bt: only %u/6 HCI commands answered\n", tbbt_hci_ok);
    }
    lck_mtx_unlock(&tbbt_lock);
out:
    bt_worker = 0;
}

static void
tbbt_start(void)
{
    PE_parse_boot_argn("tbbt", &tbbt_mode, sizeof(tbbt_mode));
    PE_parse_boot_argn("tbbt_quirks", &tbbt_quirks, sizeof(tbbt_quirks));
    if (!tbbt_mode) return;
    bt_worker = 1;
    thread_t th;
    if (kernel_thread_start(tbbt_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
    else bt_worker = 0;
}
