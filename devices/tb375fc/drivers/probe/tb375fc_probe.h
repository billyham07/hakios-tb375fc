/*
 * TB375FC read-only hardware survey (tbprobe=1; default 0). Included by hakios.tb375fc_wdt.c.
 * Nothing here writes a device register. At tbprobe_at (default 60 s) and tbprobe_at2 (default 240 s):
 *  - CPU: per-core MIDR and an effective clock estimate (8 dependent ADDs per loop iteration, interrupts off,
 *    timed by mach_absolute_time); which cores get sampled is up to the scheduler.
 *  - MTK cpufreq-hw CSRAM performance domains 0x11bc10 + 0x120*d: LUT (MHz in [11:0]), ENABLE, PERF_STATE, HW_STATE.
 *  - therm_intf SRAM 0x114000 (MCUPM/SSPM-written): CPU temps 0x00, GPU 0x180, APU 0x190, CPU cur freq 0x210, max 0x220.
 *  - MT6685 TIA NTC raw words 0x1cc0354c..0x1cc03560.
 *  - GPU: SPM_XPU_PWR_STATUS 0x1c001fc0 (bit1 = MFG0); MFG_RPC 0x13f91200 only if MFG0 is on.
 *  - Wi-Fi stage 0: SPM POWERON_CONFIG_EN 0x1c001000, CONN_PWR_CON 0x1c001e04, infra bus sleep-protect
 *    0x1002c000/0c/1c0/1cc, GPIO MODE24/25, IOCFG_RT; CONN_CFG_IP_VERSION 0x18011000 only if conn_infra_on is
 *    powered, isolated off and AP2CONN protect released (else skipped: an access to a sleeping CONNSYS can hang the bus);
 *    consys EMI 0x8cc00000: header words and a scan of the 0x680000 read-only part for the MTK image magic
 *    0x58881688 and the firmware version string "t-neptune".
 */
#include <kern/cpu_number.h>
#include <mach/mach_time.h>

#define TBP_EMI_PHYS 0x8cc00000ULL
#define TBP_EMI_RO   0x680000u

static uint32_t p_level, p_at = 60, p_at2 = 240;

static vm_offset_t p_map(uint64_t pa, vm_size_t len) { return ml_io_map(pa & ~0xfffULL, ((pa & 0xfff) + len + 0xfff) & ~0xfffULL) + (pa & 0xfff); }
static uint32_t p_r32(vm_offset_t va, uint32_t o) { return *(volatile uint32_t *)(va + o); }

static void
p_cpu(void)
{
    uint64_t best_mhz[8] = {0}; uint32_t midr[8] = {0}, n[8] = {0};
    for (int s = 0; s < 96; s++) {
        boolean_t ie = ml_set_interrupts_enabled(FALSE);
        int c = cpu_number();
        uint64_t m, t0, t1, ns, it = 100000, x = 0;
        __asm__ volatile("mrs %0, midr_el1" : "=r"(m));
        t0 = mach_absolute_time();
        __asm__ volatile("1: add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n"
                         " add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n subs %1,%1,#1\n b.ne 1b"
                         : "+r"(x), "+r"(it) :: "cc");
        t1 = mach_absolute_time();
        int c2 = cpu_number();
        ml_set_interrupts_enabled(ie);
        absolutetime_to_nanoseconds(t1 - t0, &ns);
        if (c == c2 && c >= 0 && c < 8 && ns) {
            uint64_t mhz = 800000ULL * 1000 / ns;   /* 800000 cycles / ns -> MHz */
            if (mhz > best_mhz[c]) best_mhz[c] = mhz;
            midr[c] = (uint32_t)m; n[c]++;
        }
        IOSleep(2 + (s % 5));
    }
    for (int c = 0; c < 8; c++)
        printf("tb375fc-probe: cpu%d midr=0x%08x part=0x%03x samples=%u est_mhz=%llu\n", c, midr[c], (midr[c] >> 4) & 0xfff, n[c], best_mhz[c]);
}

static void
p_hvfs(void)
{
    vm_offset_t b = p_map(0x11bc10, 0x360);
    if (!b) return;
    for (int d = 0; d < 3; d++) {
        vm_offset_t r = b + 0x120 * d;
        char line[300]; unsigned o = 0;
        for (int i = 0; i < 32 && o < sizeof(line) - 8; i++) {
            uint32_t v = p_r32(r, 4 * i) & 0xfff;
            if (!v) break;
            o += snprintf(line + o, sizeof(line) - o, " %u", v);
        }
        printf("tb375fc-probe: hvfs domain%d enable=0x%x perf_state=%u hw_state=0x%x latency=0x%x lut_mhz:%s\n", d,
            p_r32(r, 0x84), p_r32(r, 0x88), p_r32(r, 0x8c), p_r32(r, 0x114), line);
    }
}

static void
p_thermal(void)
{
    vm_offset_t t = p_map(0x114000, 0x400);
    if (t) {
        char line[400]; unsigned o = 0;
        static const uint16_t offs[] = { 0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18, 0x1c, 0x84, 0x94, 0x100, 0x180, 0x184,
            0x190, 0x200, 0x204, 0x208, 0x210, 0x214, 0x218, 0x220, 0x224, 0x228, 0x39c };
        for (unsigned i = 0; i < sizeof(offs) / 2; i++)
            o += snprintf(line + o, sizeof(line) - o, " %03x=%d", offs[i], (int32_t)p_r32(t, offs[i]));
        printf("tb375fc-probe: therm_sram:%s\n", line);
    }
    vm_offset_t n = p_map(0x1cc0354c, 0x18);
    if (n) printf("tb375fc-probe: mt6685 ntc raw 54c=0x%x 554=0x%x 558=0x%x 55c=0x%x 560=0x%x\n",
        p_r32(n, 0), p_r32(n, 8), p_r32(n, 0xc), p_r32(n, 0x10), p_r32(n, 0x14));
}

static void
p_gpu(void)
{
    vm_offset_t s = p_map(0x1c001fc0, 4);
    if (!s) return;
    uint32_t x = p_r32(s, 0);
    printf("tb375fc-probe: gpu SPM_XPU_PWR_STATUS=0x%08x mfg0=%s\n", x, (x & 2) ? "on" : "off");
    if (x & 2) {
        vm_offset_t r = p_map(0x13f91200, 4);
        if (r) printf("tb375fc-probe: gpu MFG_RPC_PWR_CON_STATUS=0x%08x\n", p_r32(r, 0));
    }
}

static void
p_wifi(void)
{
    vm_offset_t spm = p_map(0x1c001000, 0x1000), ifr = p_map(0x1002c000, 0x200), gpio = p_map(0x10005000, 0x500),
        iocfg = p_map(0x11b20000, 0x100);
    uint32_t pwr = 0, rdy0 = ~0u, rdy14 = ~0u;
    if (spm) { pwr = p_r32(spm, 0xe04); printf("tb375fc-probe: wifi0 SPM poweron_cfg=0x%08x CONN_PWR_CON=0x%08x (on=%u on_s=%u ack=%u ack_s=%u iso=%u rst_b=%u clk_dis=%u)\n",
        p_r32(spm, 0), pwr, (pwr >> 2) & 1, (pwr >> 3) & 1, (pwr >> 30) & 1, (pwr >> 31) & 1, (pwr >> 1) & 1, pwr & 1, (pwr >> 4) & 1); }
    if (ifr) { rdy0 = p_r32(ifr, 0xc); rdy14 = p_r32(ifr, 0x1cc);
        printf("tb375fc-probe: wifi0 sleep-prot en0=0x%08x rdy0=0x%08x en14=0x%08x rdy14=0x%08x (ap2conn tx=%u rx=%u conn2ap rx=%u tx=%u)\n",
            p_r32(ifr, 0), rdy0, p_r32(ifr, 0x1c0), rdy14, (rdy0 >> 25) & 1, rdy14 & 1, (rdy0 >> 26) & 1, (rdy14 >> 1) & 1); }
    if (gpio) printf("tb375fc-probe: wifi0 gpio mode24=0x%08x mode25=0x%08x\n", p_r32(gpio, 0x480), p_r32(gpio, 0x490));
    if (iocfg) printf("tb375fc-probe: wifi0 iocfg_rt drv_cfg3=0x%08x pupd_cfg0=0x%08x\n", p_r32(iocfg, 0x30), p_r32(iocfg, 0xd0));
    if (((pwr >> 30) & 3) == 3 && !(pwr & 2) && (pwr & 1) && !((rdy0 >> 25) & 1) && !(rdy14 & 1)) {
        vm_offset_t c = p_map(0x18011000, 4);
        if (c) printf("tb375fc-probe: wifi0 CONN_CFG_IP_VERSION=0x%08x (expect 0x02050400)\n", p_r32(c, 0));
    } else printf("tb375fc-probe: wifi0 conn_infra off/protected: CONNSYS registers not touched\n");

    vm_offset_t e = p_map(TBP_EMI_PHYS, TBP_EMI_RO);
    if (!e) { printf("tb375fc-probe: wifi0 emi map refused\n"); return; }
    printf("tb375fc-probe: wifi0 emi+0: %08x %08x %08x %08x %08x %08x %08x %08x\n", p_r32(e, 0), p_r32(e, 4), p_r32(e, 8),
        p_r32(e, 12), p_r32(e, 16), p_r32(e, 20), p_r32(e, 24), p_r32(e, 28));
    static uint8_t buf[4096 + 16];
    unsigned magic = 0, nonzero = 0, found = 0;
    for (uint32_t off = 0; off < TBP_EMI_RO; off += 4096) {
        for (unsigned i = 0; i < 4096; i += 4) *(uint32_t *)(buf + i) = p_r32(e, off + i);
        for (unsigned i = 0; i < 4096; i += 4) {
            uint32_t w = *(uint32_t *)(buf + i);
            if (w) nonzero++;
            if (w == 0x58881688 && magic++ < 6) printf("tb375fc-probe: wifi0 emi magic 0x58881688 at +0x%x name=%.16s\n", off + i, (char *)buf + ((i + 8) & 4095));
        }
        for (unsigned i = 0; i + 9 < 4096 && found < 4; i++)
            if (buf[i] == 't' && !memcmp(buf + i, "t-neptune", 9)) {
                char s[72]; unsigned k = 0;
                while (k < 71 && i + k < 4096 && buf[i + k] >= 0x20 && buf[i + k] < 0x7f) { s[k] = buf[i + k]; k++; }
                s[k] = 0; printf("tb375fc-probe: wifi0 emi string at +0x%x: %s\n", off + i, s); found++;
            }
        if ((off & 0xfffff) == 0) printf("tb375fc-probe: wifi0 emi scan +0x%x nonzero_words=%u\n", off, nonzero);
    }
    printf("tb375fc-probe: wifi0 emi scan done: nonzero_words=%u of %u magic=%u strings=%u\n", nonzero, TBP_EMI_RO / 4, magic, found);
}

static void
p_thread(__unused void *a, __unused wait_result_t w)
{
    while (b_uptime_ms() / 1000 < p_at) IOSleep(500);
    printf("tb375fc-probe: pass 1 at %llus\n", b_uptime_ms() / 1000);
    p_hvfs(); p_thermal(); p_gpu(); p_cpu();
    if (p_level >= 1) p_wifi();
    while (b_uptime_ms() / 1000 < p_at2) IOSleep(500);
    printf("tb375fc-probe: pass 2 at %llus\n", b_uptime_ms() / 1000);
    p_hvfs(); p_thermal(); p_gpu(); p_cpu();
    printf("tb375fc-probe: done\n");
}

static void
tbprobe_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbprobe", &p_level, sizeof(p_level));
    PE_parse_boot_argn("tbprobe_at", &p_at, sizeof(p_at));
    PE_parse_boot_argn("tbprobe_at2", &p_at2, sizeof(p_at2));
    if (!p_level) return;
    if (p_at2 > 300) p_at2 = 300;
    if (kernel_thread_start(p_thread, NULL, &th) == KERN_SUCCESS) thread_deallocate(th);
}
