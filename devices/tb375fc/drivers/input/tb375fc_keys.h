/*
 * TB375FC hardware keys for iPadOS: power and volume up (mt6363 PMIC "mt6363keys": power = KEY_POWER,
 * "home" = KEY_VOLUMEUP, on the SPMI bus) and volume down (SoC keypad 0x1c00e000, bit 0), posted as
 * HAKIOS_BUTTON_* records to /dev/hakios-touch; HakiOS's code in backboardd (userland inject.c,
 * "HakiOS buttons" consumer-control service) turns them into HID consumer key events
 * (power 0x30 = the lock button, 0xe9 volume up, 0xea volume down).
 *
 * READ-ONLY. The PMIC is read through the PMIF arbiter's AP software channel 2 (MT6897
 * "mediatek,mt6897-spmi", mt6xxx_regs: SWINF_2 ACC 0x880, RDATA 0x894, VLD_CLR 0x8a4, STA 0x8a8;
 * Linux spmi-mtk-pmif-core.c pmif_spmi_read_cmd): the only things written are the read command word
 * and the channel's "valid clear". Register: mt6363 (slave 4) TOPSTATUS 0x1e. Idle it reads 0x1e
 * (20261109T231900Z): bit 2 is the charger (CHRDET_DEB, Linux registers.h) and is 1 with the cable in;
 * bit 0 reads 0, so it is not the power key's debounce despite mtk-pmic-keys.c's mask (mt6363 uses
 * release interrupts there, the bit is never read). Taken here, as on MT6358/MT6359: bit 1 PWRKEY_DEB,
 * bit 3 HOMEKEY_DEB (= volume up), 1 while released. UNVERIFIED until a real press (tbkeys_raw=1 logs
 * every change of the whole register).
 * The keypad: KP_MEM0 (0x04) bit 0, 0 while pressed, KP_EN (0x24) must read 1 (as tb375fc_key.c).
 *
 * Polled every 20 ms, a change counts after two equal looks; a key seen held before it has ever been
 * seen released is not believed. Polling stops at tbkeys_until (default 320 s) -- a held key is then
 * released -- so no SPMI transfer is in flight at the timed return. What a power-key event can do in
 * iPadOS here: lock (display power requests are a no-op in MiniIOMobileFramebuffer, system sleep is
 * refused by HakiOS IOPMrootDomain), or, held, the power-off slider, whose shutdown ends in
 * halt_all_cpus() -> loader_return(): an early return to LOS, not a power-off.
 *
 * Boot-args: tbkeys=0 off, 1 init/read only, 2 (default) post events; tbkeys_test=S posts one volume-up
 * press (three) from the kernel at S s (checks the kernel -> backboardd path without a finger).
 * Included from hakios.tb375fc_wdt.c.
 */
#include <sys/hakios.input.h>

#define TBK_PMIF_PHYS  0x1cc04000u
#define TBK_KP_PHYS    0x1c00e000u
#define P_INIT_DONE    0x000
#define P_INF_EN       0x024
#define P_ACC          0x880
#define P_RDATA        0x894
#define P_VLDCLR       0x8a4
#define P_STA          0x8a8
#define SWINF(x)       (((x) >> 1) & 7)
#define TBK_SID        4u

static vm_offset_t k_pmif, k_kp;
static volatile int k_hold;   /* set by the Wi-Fi stage while it owns the SPMI channel */
static uint32_t k_level = 2, k_until = 320, k_test, k_errs, k_reads, k_events, k_raw = 1, k_last_top = 0x100;

static uint32_t k_rd(uint32_t o) { return *(volatile uint32_t *)(k_pmif + o); }
static void k_wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(k_pmif + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }

/* one byte from slave 4 register `addr`; -1 on any timeout (channel left as found where possible) */
static int
k_spmi_read(uint16_t addr, uint8_t *v)
{
    uint64_t t0 = b_uptime_ms();
    uint32_t sta;

    while (SWINF(sta = k_rd(P_STA)) != 0) {
        if (b_uptime_ms() - t0 > 2) {
            if (SWINF(sta) == 6) k_wr(P_VLDCLR, 1);
            if (k_errs++ < 8) printf("tb375fc-keys: spmi 0x%x: channel not idle sta=0x%x\n", addr, sta);
            return -1;
        }
        delay(5);
    }
    k_wr(P_ACC, (3u << 30) | (TBK_SID << 24) | (0u << 16) | addr);   /* PMIF_CMD_EXT_REG_LONG, read, 1 byte */
    t0 = b_uptime_ms();
    while (SWINF(sta = k_rd(P_STA)) != 6) {
        if (b_uptime_ms() - t0 > 2) {
            if (k_errs++ < 8) printf("tb375fc-keys: spmi 0x%x: no data sta=0x%x\n", addr, sta);
            return -1;
        }
        delay(5);
    }
    *v = (uint8_t)k_rd(P_RDATA);
    k_wr(P_VLDCLR, 1);
    k_reads++;
    return 0;
}

struct k_key { const char *name; uint32_t which; int seen, stable, believed; };
static struct k_key k_keys[3] = {
    { "power", HAKIOS_BUTTON_LOCK, -1, -1, 0 },
    { "volume-up", HAKIOS_BUTTON_VOLUME_UP, -1, -1, 0 },
    { "volume-down", HAKIOS_BUTTON_VOLUME_DOWN, -1, -1, 0 },
};

static void
k_look(struct k_key *k, int down)
{
    if (down != k->seen) { k->seen = down; return; }      /* the first look of a change */
    if (down == k->stable) return;
    if (k->stable < 0) { k->stable = down; if (!down) k->believed = 1; return; }   /* the first state: no event */
    k->stable = down;
    if (!down) k->believed = 1;                           /* seen released once: from now on believed */
    if (!k->believed) return;
    k_events++;
    printf("tb375fc-keys: %s %s at %llu ms\n", k->name, down ? "down" : "up", b_uptime_ms());
    if (k_level >= 2) hakios_touch_post(down ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP, k->which, 0, 0);
}

static volatile int k_worker;
static void
k_thread_run(__unused void *p, __unused wait_result_t w)
{
    uint8_t top;
    int test_done = 0;

    for (;;) {
        uint64_t now = b_uptime_ms();
        if (tb_stopping || (k_until && now / 1000 >= k_until)) {
            for (unsigned i = 0; i < 3; i++)
                if (k_keys[i].stable == 1 && k_keys[i].believed && k_level >= 2)
                    hakios_touch_post(HAKIOS_BUTTON_UP, k_keys[i].which, 0, 0);
            printf("tb375fc-keys: stopped at %llus (before the timed return): spmi reads=%u errors=%u events=%u\n",
                now / 1000, k_reads, k_errs, k_events);
            return;
        }
        if (k_pmif && !k_hold) {
            if (k_spmi_read(0x1e, &top) == 0) {
                if (k_raw && top != k_last_top) {
                    if (k_last_top != 0x100) printf("tb375fc-keys: TOPSTATUS 0x%02x -> 0x%02x at %llu ms\n", k_last_top, top, now);
                    k_last_top = top;
                }
                k_look(&k_keys[0], !(top & 2));
                k_look(&k_keys[1], !(top & 8));
            } else if (k_errs > 20) {
                printf("tb375fc-keys: spmi gave up (errors=%u); power/volume-up off\n", k_errs);
                k_pmif = 0;
            }
        }
        if (k_kp && *(volatile uint16_t *)(k_kp + 0x24) == 1)
            k_look(&k_keys[2], !(*(volatile uint16_t *)(k_kp + 0x04) & 1));
        if (k_test && !test_done && now / 1000 >= k_test) {
            test_done = 1;
            printf("tb375fc-keys: tbkeys_test: 3 volume-up presses posted by the kernel from %llu ms\n", now);
            for (int n = 0; n < 3; n++) {
                hakios_touch_post(HAKIOS_BUTTON_DOWN, HAKIOS_BUTTON_VOLUME_UP, 0, 0);
                IOSleep(120);
                hakios_touch_post(HAKIOS_BUTTON_UP, HAKIOS_BUTTON_VOLUME_UP, 0, 0);
                IOSleep(400);
            }
        }
        IOSleep(bl_applied_power ? 20 : 100);
    }
}

static void
k_thread(void *p, wait_result_t w)
{
    k_thread_run(p, w);
    k_worker = 0;
}
static void
tbkeys_start(void)
{
    thread_t th;
    uint8_t v[0x20];

    PE_parse_boot_argn("tbkeys", &k_level, sizeof(k_level));
    if (tb_resident) k_until = 0;
    PE_parse_boot_argn("tbkeys_until", &k_until, sizeof(k_until));
    PE_parse_boot_argn("tbkeys_test", &k_test, sizeof(k_test));
    PE_parse_boot_argn("tbkeys_raw", &k_raw, sizeof(k_raw));
    if (!k_level) return;
    k_pmif = ml_io_map(TBK_PMIF_PHYS, 0x1000);
    k_kp = ml_io_map(TBK_KP_PHYS, 0x1000);
    if (k_pmif) {
        uint32_t sta = k_rd(P_STA);
        printf("tb375fc-keys: pmif init_done=0x%x inf_en=0x%x swinf2 sta=0x%x\n", k_rd(P_INIT_DONE), k_rd(P_INF_EN), sta);
        if (SWINF(sta) != 0) { printf("tb375fc-keys: swinf2 not idle; power/volume-up off\n"); k_pmif = 0; }
    }
    if (k_pmif) {
        char line[160]; unsigned o = 0; int bad = 0;
        for (unsigned a = 0; a < 0x20 && !bad; a++) bad = k_spmi_read((uint16_t)a, &v[a]);
        if (bad) { printf("tb375fc-keys: mt6363 not readable; power/volume-up off\n"); k_pmif = 0; }
        else {
            for (unsigned a = 0; a < 0x20; a++) o += snprintf(line + o, sizeof(line) - o, " %02x", v[a]);
            printf("tb375fc-keys: mt6363 0x00-0x1f:%s\n", line);
            printf("tb375fc-keys: TOPSTATUS=0x%02x power=%s volume-up=%s charger=%u\n", v[0x1e],
                (v[0x1e] & 2) ? "released" : "HELD", (v[0x1e] & 8) ? "released" : "HELD", (v[0x1e] >> 2) & 1);
            {   /* read-only: CONNSYS supplies (mt6363-regulator.h): VCN13 EN 0x1d07 VOSEL 0x1b3f, VRFIO18 EN 0x1bcd VOSEL 0x1f2c */
                static const uint16_t ra[] = { 0x1d07, 0x1b3f, 0x1f88, 0x1d14, 0x1bcd, 0x1f2c, 0x1f2b, 0x1bd2 };
                char l2[160]; unsigned o2 = 0; uint8_t x;
                for (unsigned i = 0; i < sizeof(ra) / 2; i++)
                    o2 += snprintf(l2 + o2, sizeof(l2) - o2, k_spmi_read(ra[i], &x) ? " %04x=--" : " %04x=%02x", ra[i], x);
                printf("tb375fc-keys: mt6363 connsys ldo (vcn13 en,vosel,vocal,op_en; vrfio18 en,vosel,vocal,op_en):%s\n", l2);
            }
        }
    }
    if (k_kp) {
        uint16_t en = *(volatile uint16_t *)(k_kp + 0x24), m0 = *(volatile uint16_t *)(k_kp + 0x04);
        printf("tb375fc-keys: keypad en=0x%x mem0=0x%04x volume-down=%s\n", en, m0, en != 1 ? "?" : (m0 & 1) ? "released" : "HELD");
        if (en != 1) k_kp = 0;
    }
    if (!k_pmif && !k_kp && !k_test) return;
    k_worker = 1;
    if (kernel_thread_start(k_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
    else k_worker = 0;
}
