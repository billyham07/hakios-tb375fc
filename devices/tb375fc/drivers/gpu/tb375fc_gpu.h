/*
 * TB375FC: power the idle Mali-G615 off (user-approved; boot-arg tbgpu=1, default 0). Included after tb375fc_therm.h.
 * There is no GPU driver; LK leaves MFG0 (SPM_XPU_PWR_STATUS bit1) and the GPU rails on, MFG1..14 already off.
 * LOS (gpufreq v2 mt6897, GPUEB) when idle: VGPU = MT6368 (SPMI sid 5) VBUCK2 off, VSRAM = MT6363 (sid 4) VSRAM_MDFE off.
 * Off, the order of __gpufreq_power_control(OFF) after MTCMOS: only if MFG1..14 are off --
 *   SPM_SOC_BUCK_ISO_CON_SET 0x1c001fa8: bit10 (SRAM latch), 1 us, bit9 (SRAM iso), bit8 (VGPU iso)
 *   VGPU off: MT6368 0x242 (0x240 CLR) = bit2;  VSRAM off: MT6363 0x245 (0x243 CLR) = bit5
 * Restore (LK's values), at tbgpu_until (default 300 s; 0 in resident mode), orderly shutdown or a thermal emergency:
 *   VSRAM on (0x244 SET), VGPU on (0x241 SET), 50 us, then clear only the ISO bits we set (0x1c001fac), reverse order.
 */
static uint32_t g_level, g_at = 90, g_until = 300;
static int g_off, g_vgpu_was, g_vsram_was;
static uint32_t g_iso_lk;
static vm_offset_t g_spm;

static void
gpu_state(const char *tag)
{
    uint8_t vg = 0xee, vs = 0xee, vgv = 0xee, vsv = 0xee;
    w_spmi_rd(5, 0x240, &vg); w_spmi_rd(5, 0x24e, &vgv); w_spmi_rd(4, 0x243, &vs); w_spmi_rd(4, 0x259, &vsv);
    printf("tb375fc-gpu: %s xpu_pwr=0x%x mfg0_pwr_con=0x%08x buck_iso=0x%x | mt6368 vbuck2 en=0x%02x vosel=0x%02x | mt6363 vsram_mdfe en=0x%02x vosel=0x%02x\n",
        tag, p_r32(g_spm, 0xfc0), p_r32(g_spm, 0xf00), p_r32(g_spm, 0xfa4), vg, vgv, vs, vsv);
}

static void
g_restore(const char *why)
{
    if (!g_off) return;
    int hold = k_hold; k_hold = 1; if (!hold) IOSleep(60);
    if (g_vsram_was) w_spmi_wr_raw(4, 0x244, 1u << 5);
    delay(50);
    if (g_vgpu_was) w_spmi_wr_raw(5, 0x241, 1u << 2);
    delay(200);
    uint32_t ours = (~g_iso_lk) & 0x700u;
    if (ours & 0x100) *(volatile uint32_t *)(g_spm + 0xfac) = 0x100;
    if (ours & 0x200) *(volatile uint32_t *)(g_spm + 0xfac) = 0x200;
    delay(1);
    if (ours & 0x400) *(volatile uint32_t *)(g_spm + 0xfac) = 0x400;
    __asm__ volatile("dsb sy" ::: "memory");
    g_off = 0;
    gpu_state(why);
    if (!hold) k_hold = 0;
}

static volatile int gpu_worker;
static void
g_thread_run(__unused void *a, __unused wait_result_t w)
{
    uint8_t vg = 0, vs = 0;
    while (!tb_stopping && b_uptime_ms() / 1000 < g_at) IOSleep(500);
    if (tb_stopping) return;
    k_hold = 1; IOSleep(60);
    gpu_state("LK state");
    uint32_t xpu = p_r32(g_spm, 0xfc0);
    vm_offset_t rpc = (xpu & 2) ? p_map(0x13f91200, 4) : 0;
    uint32_t mfgs = rpc ? p_r32(rpc, 0) : 0;
    if (w_spmi_rd(5, 0x240, &vg) || w_spmi_rd(4, 0x243, &vs)) { printf("tb375fc-gpu: spmi read failed; nothing done\n"); k_hold = 0; return; }
    if (mfgs & 0x7edeu) { printf("tb375fc-gpu: MFG1..14 not all off (rpc status 0x%x); nothing done\n", mfgs); k_hold = 0; return; }
    printf("tb375fc-gpu: MFG_RPC_PWR_CON_STATUS=0x%08x (MFG1..14 off); powering the GPU rails off\n", mfgs);
    g_iso_lk = p_r32(g_spm, 0xfa4);
    g_vgpu_was = (vg >> 2) & 1; g_vsram_was = (vs >> 5) & 1;
    g_off = 1;
    *(volatile uint32_t *)(g_spm + 0xfa8) = 0x400; __asm__ volatile("dsb sy" ::: "memory"); delay(1);
    *(volatile uint32_t *)(g_spm + 0xfa8) = 0x200;
    *(volatile uint32_t *)(g_spm + 0xfa8) = 0x100; __asm__ volatile("dsb sy" ::: "memory");
    if (g_vgpu_was) w_spmi_wr_raw(5, 0x242, 1u << 2);
    delay(50);
    if (g_vsram_was) w_spmi_wr_raw(4, 0x245, 1u << 5);
    delay(500);
    gpu_state("GPU rails off");
    k_hold = 0;
    while (!tb_stopping && (!g_until || b_uptime_ms() / 1000 < g_until) && g_off) IOSleep(500);
    g_restore("restored LK values");
}

/*
 * G1 (docs/gpu.md): MFG power through GPUEB and the Mali's ID registers. boot-arg tbmali=1 reads GPUEB/mailbox/MFG
 * state only; tbmali=2 adds one harmless CMD_GET_FREQ_BY_IDX(0) with a status-bit timeline; tbmali=3 also sends CMD_INIT_SHARED_MEM + CMD_POWER_CONTROL(ON), reads the GPU's ID and feature
 * registers, holds tbmali_hold seconds (default 5) and sends CMD_POWER_CONTROL(OFF). Started at tbmali_at (default 60 s).
 * tbmali overrides tbgpu (which turns the rails off instead).
 * LOS runs gpufreq v2 in EB mode (DT gpueb-support=1): gpufreq_power_control() is one IPI to GPUEB, which owns the
 * rails, MTCMOS and PLLs (vendor gpufreq_v2.c gpufreq_ipi_to_gpueb, mtk_tinysys_ipi/mtk-mbox polling path).
 * Mailbox 0 (DT gpueb@13c00000): slots at 0x13c2fd80 (160 x 4 B), SEND status 0x13c62000, SET 0x13c62004,
 * CLR 0x13c62074, RECV status 0x13c62078. Pins (send-table/recv-table, offsets accumulate per mbox, sends first):
 * IPI_ID_GPUFREQ = pin 1, send slot 4 (8 slots), reply slot 58 (8 slots, recv_opt 1 = response).
 * struct gpufreq_ipi_data (gpufreq_ipi.h): u32 cmd_id, u32 target, union at +8 (u64 base, u32 size) = 6 words.
 * Shared memory: MEM_ID_GPUFREQ, first 0x4000 B of me_GPUEB_SHARED 0x7fe70000 (no-map, outside XNU's RAM).
 */
extern void loader_log_line(const char *line);
extern void mali_start(unsigned level);   /* tb375fc_mali.cpp (iokit/Kernel), Ken-u/Mali port */
extern void mali_stop(void);
extern void mali_set_power_cb(int (*cb)(int on));
extern int mali_suspend(void);
extern int mali_resume(void);
extern int mali_is_suspended(void);
extern void mali_busy_sample(uint64_t *busy, uint64_t *now, uint64_t *submits, int *pending);
extern void mali_busy_set_wake(void (*fn)(void));
extern uint64_t mach_absolute_time(void);
extern void absolutetime_to_nanoseconds(uint64_t, uint64_t *);
#define MALI_PHYS        0x13000000ULL
#define EB_SLOTS_PHYS    0x13c2f000ULL      /* page: GPR 0xd1c, slots 0xd80.. */
#define EB_MBREG_PHYS    0x13c62000ULL
#define EB_GF_PIN        (1u << 1)
#define EB_GF_SEND       4
#define EB_GF_RECV       58
#include <IOKit/IOLocks.h>
static uint32_t m_level, m_at = 60, m_hold = 5, m_freq = 1400000;   /* kHz; default since the 2026-11-14 A/B (docs/performance.md), the thermal ladder steps down from it; tbmali_freq=0 keeps LK clocks */
static int m_lad_idx[16], m_lad_n, m_rung; static uint32_t m_lad_khz[16], m_gov_ms = 2000, m_up_s = 10; static uint64_t m_res_ms[16];
static int m_on, m_active, m_lk_idx = -1, m_cur_idx = -1, m_target_idx = -1;
static vm_offset_t m_eb, m_mb, m_gpu, m_shm, m_pll, m_top;
static IOLock *m_power_lock;
/* Load DVFS (tbmali_dvfs=1, default): see m_thread_run. m_quiet: no log line per IPI while the governor commits. */
static uint32_t m_dvfs = 1, m_win_ms = 16, m_rest_ms = 200, m_quiet;
static int m_gov_event, m_gov_resting;
static uint64_t m_boost_until;
static uint32_t m_boost_hits;
static void m_gov_wake(void) { if (m_gov_resting) thread_wakeup((event_t)&m_gov_event); }
static void tb375fc_gpu_input_boost(uint32_t ms)
{
    if (!m_on || !m_dvfs || !ms || !tb_display_awake) return;
    uint64_t until = b_uptime_ms() + ms;
    uint64_t prev = __atomic_load_n(&m_boost_until, __ATOMIC_RELAXED);
    if (until > prev) __atomic_store_n(&m_boost_until, until, __ATOMIC_RELAXED);
    __atomic_fetch_add(&m_boost_hits, 1, __ATOMIC_RELAXED);
    if (m_gov_resting || (m_lad_n > 0 && m_cur_idx != m_lad_idx[m_rung]))
        thread_wakeup((event_t)&m_gov_event);
}
/* load windows to the DRAM floor policy (tb375fc_dvfsrc.h sets it): work = this 16 ms window was >= 30 % busy or ran at >= 600 MHz */
static void (*m_dram_hook)(int work, uint64_t now_ms);

static uint32_t mb_r(uint32_t o) { return p_r32(m_mb, o); }
static void mb_w(uint32_t o, uint32_t v) { *(volatile uint32_t *)(m_mb + o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static uint32_t slot_r(uint32_t s) { return p_r32(m_eb, 0xd80 + 4 * s); }

static void
m_state(const char *tag)
{
    uint32_t rpc = 0;
    if (p_r32(g_spm, 0xfc0) & 2) { vm_offset_t r = p_map(0x13f91200, 4); if (r) rpc = p_r32(r, 0); }
    printf("tb375fc-mali: %s xpu_pwr=0x%x mfg_rpc_status=0x%08x buck_iso=0x%x mbox send=0x%x set=0x%x recv=0x%x clr=0x%x\n",
        tag, p_r32(g_spm, 0xfc0), rpc, p_r32(g_spm, 0xfa4), mb_r(0x0), mb_r(0x4), mb_r(0x78), mb_r(0x74));
}

static vm_offset_t m_ebreg;   /* gpueb_reg_base 0x13c60000: INTC, CFGREG (vendor gpueb_debug.c gpueb_status) */
static void
m_eb_status(const char *tag)
{
    if (!m_ebreg) m_ebreg = p_map(0x13c60000, 0x1000);
    if (!m_ebreg) return;
    uint32_t pc0 = p_r32(m_ebreg, 0x71c);
    delay(50);
    printf("tb375fc-mali: %s eb irq_en=0x%x irq_sta=0x%x raw=0x%x grp2=0x%x axi_cfg=0x%x axi_sta=0x%x wdt_con=0x%x wdt_kick=0x%x mdsp=0x%x pc=0x%x,0x%x lr=0x%x sp=0x%x lp_fp=0x%x gf_fp=0x%x dram_res=0x%x diag=0x%x\n",
        tag, p_r32(m_ebreg, 0x300), p_r32(m_ebreg, 0x338), p_r32(m_ebreg, 0x33c), p_r32(m_ebreg, 0x348),
        p_r32(m_ebreg, 0x60c), p_r32(m_ebreg, 0x610), p_r32(m_ebreg, 0x618), p_r32(m_ebreg, 0x61c), p_r32(m_ebreg, 0x634),
        pc0, p_r32(m_ebreg, 0x71c), p_r32(m_ebreg, 0x720), p_r32(m_ebreg, 0x724),
        p_r32(m_eb, 0xd1c + 0x14), p_r32(m_eb, 0xd1c + 0x44), p_r32(m_eb, 0xd1c + 0x40), p_r32(m_eb, 0xd1c + 0x48));
}

static void
m_dump_eb(void)
{
    printf("tb375fc-mali: gpueb gpr 0x13c2fd1c:");
    for (int i = 0; i < 25; i++) printf(" %08x", p_r32(m_eb, 0xd1c + 4 * i));
    printf("\n");
    for (int s = 0; s < 88; s += 8)
        printf("tb375fc-mali: slots %2d: %08x %08x %08x %08x %08x %08x %08x %08x\n", s,
            slot_r(s), slot_r(s + 1), slot_r(s + 2), slot_r(s + 3), slot_r(s + 4), slot_r(s + 5), slot_r(s + 6), slot_r(s + 7));
}

/* one gpufreq IPI, polling like IPI_SEND_POLLING; returns 0 and the 8-slot reply, or -1 (send busy) / -2 (no reply) */
static int
m_ipi(const uint32_t msg[8], uint32_t rep[8], uint32_t ms)
{
    uint64_t end = b_uptime_ms() + ms;
    while (mb_r(0x0) & EB_GF_PIN) { if (b_uptime_ms() > end) return -1; delay(20); }
    if (mb_r(0x78) & EB_GF_PIN) { printf("tb375fc-mali: stale reply bit; cleared\n"); mb_w(0x74, EB_GF_PIN); }
    for (int i = 0; i < 8; i++) *(volatile uint32_t *)(m_eb + 0xd80 + 4 * (EB_GF_SEND + i)) = msg[i];
    __asm__ volatile("dsb sy" ::: "memory");
    mb_w(0x4, EB_GF_PIN);
    /* timeline: every change of SEND / RECV status for up to 2 ms */
    {
        uint64_t t0 = mach_absolute_time(), ns;
        uint32_t ps = ~0u, pr = ~0u;
        for (int n = 0, k = 0; n < 4000 && k < 12; n++) {
            uint32_t s = mb_r(0x0), r = mb_r(0x78);
            if (s != ps || r != pr) {
                absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
                if (!m_quiet) printf("tb375fc-mali: ipi t+%llu ns send=0x%x recv=0x%x\n", ns, s, r);
                ps = s; pr = r; k++;
            }
            if (r & EB_GF_PIN) break;
            delay(0);
        }
    }
    end = b_uptime_ms() + ms;
    while (!(mb_r(0x78) & EB_GF_PIN)) { if (b_uptime_ms() > end) return -2; delay(20); }
    delay(200);
    mb_w(0x74, EB_GF_PIN);
    for (int i = 0; i < 8; i++) rep[i] = slot_r(EB_GF_RECV + i);
    return 0;
}

static int
m_cmd(const char *name, uint32_t cmd, uint32_t target, uint32_t w2, uint32_t w3, uint32_t w4)
{
    /* The device's GPUEB firmware speaks the newer layout (upstream mtk-mfg-pmdomain.c struct mtk_mfg_ipi_msg, 8 words):
     * magic (GPR+0x34), cmd, target, reserved, union at word 4. Rounds mali1-3 sent the 6-word vendor-6.1 layout and got
     * return_value -1 (word 4) with our cmd field read as the magic. */
    uint32_t magic = p_r32(m_eb, 0xd1c + 0x34);
    uint32_t msg[8] = { magic, cmd, target, 0, w2, w3, w4, 0 }, rep[8] = { 0 };
    uint64_t t0 = b_uptime_ms();
    int r = m_ipi(msg, rep, 500);
    if (!m_quiet || r) printf("tb375fc-mali: %s (magic 0x%x) -> %s (%llu ms) reply %08x %08x %08x %08x %08x %08x %08x %08x\n", name, magic,
        r == 0 ? "ok" : r == -1 ? "SEND BUSY" : "NO REPLY", b_uptime_ms() - t0,
        rep[0], rep[1], rep[2], rep[3], rep[4], rep[5], rep[6], rep[7]);
    return r ? r : (int)rep[4];
}

static void
m_ids(void)
{
    static const struct { uint16_t o; const char *n; } r[] = {
        { 0x000, "GPU_ID" }, { 0x004, "L2_FEATURES" }, { 0x008, "CORE_FEATURES" }, { 0x00c, "TILER_FEATURES" },
        { 0x010, "MEM_FEATURES" }, { 0x014, "MMU_FEATURES" }, { 0x018, "AS_PRESENT" }, { 0x01c, "CSF_ID" },
        { 0x020, "GPU_IRQ_RAWSTAT" }, { 0x034, "GPU_STATUS" }, { 0x100, "SHADER_PRESENT_LO" }, { 0x104, "SHADER_PRESENT_HI" },
        { 0x110, "TILER_PRESENT" }, { 0x120, "L2_PRESENT" }, { 0x140, "SHADER_READY_LO" }, { 0x160, "L2_READY" },
        { 0x700, "MCU_CONTROL" }, { 0x704, "MCU_STATUS" },
    };
    if (!m_gpu) m_gpu = p_map(MALI_PHYS, 0x4000);   /* control, job 0x1000, MMU 0x2000, AS 0x2400.. */
    if (!m_gpu) { printf("tb375fc-mali: map 0x13000000 refused\n"); return; }
    for (unsigned i = 0; i < sizeof(r) / sizeof(r[0]); i++)
        printf("tb375fc-mali: %-18s [0x%03x] = 0x%08x\n", r[i].n, r[i].o, p_r32(m_gpu, r[i].o));
}

/*
 * G2 (tbmali=4): soft reset, L2 up, CSF firmware into the MCU's address space (AS0, own AArch64 4 KiB tables), MCU start,
 * global interface config + ping. Follows Ken-u/Mali Mali.cpp M0/M1 (G610 on RK3588) and Linux Panthor panthor_fw.c.
 * Memory: kmem_alloc pages switched to write-combine (VM_WIMG_WCOMB 6) -- CPU and GPU see the same bytes without cache
 * maintenance; sections need no physical contiguity (mapped page by page). Never freed (an experiment; the GPU is powered
 * off afterwards, so nothing reads them again).
 */
#include <vm/vm_kern.h>
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void pmap_set_cache_attributes(unsigned int pn, unsigned int cacheattr);
static const unsigned char tb_csffw[] = {
#include "tb375fc_csffw.inc"     /* generated on the build host from /vendor/firmware/mali_csffw.bin (290816 B) */
};
#define G_REG(o)   (*(volatile uint32_t *)(m_gpu + (o)))
static void g_w(uint32_t o, uint32_t v) { G_REG(o) = v; __asm__ volatile("dsb sy" ::: "memory"); }
static void g_w64(uint32_t o, uint64_t v) { g_w(o, (uint32_t)v); g_w(o + 4, (uint32_t)(v >> 32)); }
static int g2_wait(uint32_t us, uint32_t o, uint32_t mask, uint32_t want)
{
    for (uint32_t t = 0; t <= us; t += 10) { if ((G_REG(o) & mask) == want) return 1; delay(10); }
    return 0;
}

static vm_offset_t
g2_alloc(vm_size_t size)
{
    vm_offset_t a = 0;
    size = (size + 0xfff) & ~(vm_size_t)0xfff;
    if (kmem_alloc(kernel_map, &a, size, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return 0;
    FlushPoC_DcacheRegion(a, size);
    for (vm_size_t o = 0; o < size; o += 0x1000) pmap_set_cache_attributes((unsigned int)(kvtophys(a + o) >> 12), 6);
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
    return a;
}

/* MCU page table (Ken-u ptMap): 64 pages, page 0 the root; table pa -> kva by scanning the pool */
#define PT_PAGES 64
static vm_offset_t g2_pt; static uint64_t g2_pt_pa[PT_PAGES]; static unsigned g2_pt_used;
static uint64_t *g2_tkva(uint64_t pa) { for (unsigned i = 0; i < g2_pt_used; i++) if (g2_pt_pa[i] == pa) return (uint64_t *)(g2_pt + 0x1000 * i); return NULL; }
static int
g2_map(uint64_t va, uint64_t pa, uint64_t leaf)
{
    uint64_t *t = (uint64_t *)g2_pt;
    for (int lv = 0; lv < 3; lv++) {
        unsigned ix = (va >> (39 - 9 * lv)) & 0x1ff;
        if (!(t[ix] & 1)) {
            if (g2_pt_used >= PT_PAGES) return 0;
            t[ix] = g2_pt_pa[g2_pt_used++] | 3;
        }
        t = g2_tkva(t[ix] & 0x0000fffffffff000ULL);
        if (!t) return 0;
    }
    t[(va >> 12) & 0x1ff] = pa | 3 | leaf;
    return 1;
}
#define PTE_UNPRIV (1ULL << 6)
#define PTE_RDONLY (1ULL << 7)
#define PTE_SH_OS  (2ULL << 8)
#define PTE_SH_IS  (3ULL << 8)
#define PTE_AF     (1ULL << 10)
#define PTE_NG     (1ULL << 11)
#define PTE_XN     (1ULL << 54)
#define MEMATTR_AS 0x4c4c4c4c9c4c9f4cULL   /* io-pgtable MAIR via Panthor mair_to_memattr: idx0 NC, idx1 WB */
static uint32_t g2_le32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static vm_offset_t g2_shared;   /* kva of the 0x04000000 interface section */
static uint32_t g2_shared_size;
static vm_offset_t g2_sh[16];   /* uncached (ml_io_map) alias of each of its pages */
static volatile uint32_t *g2_sp(uint32_t off) { return (volatile uint32_t *)(g2_sh[off >> 12] + (off & 0xfff)); }

static int
g2_load_fw(void)
{
    const unsigned char *fw = tb_csffw;
    uint32_t total = sizeof(tb_csffw), end = g2_le32(fw + 16), off = 20, n = 0;
    if (g2_le32(fw) != 0xc3f13a6eu || end > total) { printf("tb375fc-mali: g2: bad firmware header\n"); return 0; }
    printf("tb375fc-mali: g2: firmware header %u.%u hash 0x%x, %u bytes, entries end at %u\n", fw[5], fw[4], g2_le32(fw + 8), total, end);
    g2_pt = g2_alloc(PT_PAGES * 0x1000);
    if (!g2_pt) { printf("tb375fc-mali: g2: no page table memory\n"); return 0; }
    for (unsigned i = 0; i < PT_PAGES; i++) g2_pt_pa[i] = kvtophys(g2_pt + 0x1000 * i);
    g2_pt_used = 1;
    while (off + 4 <= end) {
        uint32_t h = g2_le32(fw + off), type = h & 0xff, es = (h >> 8) & 0xff;
        if (es < 4 || (es & 3) || off + es > end) { printf("tb375fc-mali: g2: bad entry at %u (0x%x)\n", off, h); return 0; }
        if (type == 0 && es >= 24) {
            const unsigned char *e = fw + off + 4;
            uint32_t fl = g2_le32(e), vs = g2_le32(e + 4), ve = g2_le32(e + 8), ds = g2_le32(e + 12), de = g2_le32(e + 16);
            if (ve < vs || de < ds || de > total || (vs & 0xfff) || (ve & 0xfff)) { printf("tb375fc-mali: g2: corrupt section\n"); return 0; }
            if (fl & (1u << 5)) {
                printf("tb375fc-mali: g2: section 0x%x-0x%x protected-mode only, skipped\n", vs, ve);
            } else if (ve > vs) {
                vm_offset_t m = g2_alloc(ve - vs);
                if (!m) { printf("tb375fc-mali: g2: no memory for section 0x%x-0x%x\n", vs, ve); return 0; }
                memcpy((void *)m, fw + ds, de - ds);
                FlushPoC_DcacheRegion(m, ve - vs);   /* mali5: MCU fetched zeros -- the CPU's copy was still in its cache */
                int cached = ((fl >> 3) & 3) == 1;
                uint64_t leaf = PTE_AF | PTE_NG | PTE_UNPRIV | (cached ? PTE_SH_IS : PTE_SH_OS) | ((uint64_t)(cached ? 1 : 0) << 2);
                if (!(fl & 2)) leaf |= PTE_RDONLY;
                if (!(fl & 4)) leaf |= PTE_XN;
                for (uint32_t va = vs; va < ve; va += 0x1000)
                    if (!g2_map(va, kvtophys(m + (va - vs)), leaf)) { printf("tb375fc-mali: g2: out of page tables\n"); return 0; }
                if (vs == 0x04000000) {
                    if (!(fl & (1u << 30))) { printf("tb375fc-mali: g2: interface section not shared\n"); return 0; }
                    g2_shared = m; g2_shared_size = ve - vs;
                }
                printf("tb375fc-mali: g2: section %u va 0x%08x-0x%08x flags 0x%08x %c%c%c %s data %u B -> pa 0x%llx\n", n++, vs, ve, fl,
                    (fl & 1) ? 'r' : '-', (fl & 2) ? 'w' : '-', (fl & 4) ? 'x' : '-', cached ? "cached" : "nc", de - ds, kvtophys(m));
            }
        }
        off += es;
    }
    FlushPoC_DcacheRegion(g2_pt, PT_PAGES * 0x1000);
    __asm__ volatile("dsb sy" ::: "memory");
    if (!g2_shared) { printf("tb375fc-mali: g2: no interface section at 0x04000000\n"); return 0; }
    /* from here on the CPU touches the interface only through uncached aliases of its pages (never the cached kva again) */
    for (uint32_t o = 0; o < g2_shared_size && o / 0x1000 < 16; o += 0x1000) {
        g2_sh[o / 0x1000] = p_map(kvtophys(g2_shared + o), 0x1000);
        if (!g2_sh[o / 0x1000]) { printf("tb375fc-mali: g2: uncached alias refused\n"); return 0; }
    }
    printf("tb375fc-mali: g2: %u sections, %u page-table pages, root 0x%llx\n", n, g2_pt_used, g2_pt_pa[0]);
    return 1;
}

#define AS_REG(as, o) (0x2400 + ((as) << 6) + (o))
static int g2_as_cmd(unsigned as, uint32_t c)
{
    if (!g2_wait(100000, AS_REG(as, 0x28), 1, 0)) return 0;
    g_w(AS_REG(as, 0x18), c);
    return 1;
}
static void
g2_faults(void)
{
    printf("tb375fc-mali: g2: MCU status %u, job raw 0x%x, mmu raw 0x%x, gpu raw 0x%x, gpu fault 0x%x at 0x%x%08x\n",
        G_REG(0x704), G_REG(0x1000), G_REG(0x2000), G_REG(0x20), G_REG(0x3c), G_REG(0x44), G_REG(0x40));
    for (unsigned as = 0; as < 2; as++)
        printf("tb375fc-mali: g2: AS%u fault status 0x%x addr 0x%x%08x status 0x%x\n", as, G_REG(AS_REG(as, 0x1c)),
            G_REG(AS_REG(as, 0x24)), G_REG(AS_REG(as, 0x20)), G_REG(AS_REG(as, 0x28)));
}

/*
 * G3 (tbmali=5): one group + one queue (CSG 0 / CS 0), a command stream that stores two words, then RUN_COMPUTE with a
 * hand-assembled one-thread Valhall shader that stores a word (Ken-u Mali.cpp m2()/M2b; Panthor cs_slot_prog_locked /
 * csg_slot_prog_locked / prepare_job_instrs). Mesa genxml v11 vs v10: the opcodes, RUN_COMPUTE, SPD/TSD and the compute
 * staging registers used here are the same (v11 only adds fields that default to 0).
 * MCU-side queue interface and suspend buffers inside the shared region 0x04000000..0x08000000 (Ken-u: firmware masks
 * addresses above it). All CPU access to GPU-visible pages through uncached ml_io_map aliases (the mali5 lesson).
 */
struct g_ptp { vm_offset_t base; uint64_t pa[PT_PAGES]; unsigned used; };
static struct g_ptp g3_vm;
static uint64_t *g_ptkva(struct g_ptp *p, uint64_t pa) { for (unsigned i = 0; i < p->used; i++) if (p->pa[i] == pa) return (uint64_t *)(p->base + 0x1000 * i); return NULL; }
static int
g_ptmap(struct g_ptp *p, uint64_t va, uint64_t pa, uint64_t leaf)
{
    uint64_t *t = (uint64_t *)p->base;
    for (int lv = 0; lv < 3; lv++) {
        unsigned ix = (va >> (39 - 9 * lv)) & 0x1ff;
        if (!(t[ix] & 1)) { if (p->used >= PT_PAGES) return 0; t[ix] = p->pa[p->used++] | 3; }
        t = g_ptkva(p, t[ix] & 0x0000fffffffff000ULL);
        if (!t) return 0;
    }
    t[(va >> 12) & 0x1ff] = pa | 3 | leaf;
    return 1;
}
static int
g3_mapbuf(int mcu, uint64_t va, vm_offset_t kva, vm_size_t size, uint64_t leaf)
{
    for (vm_size_t o = 0; o < size; o += 0x1000)
        if (!(mcu ? g2_map(va + o, kvtophys(kva + o), leaf) : g_ptmap(&g3_vm, va + o, kvtophys(kva + o), leaf))) return 0;
    return 1;
}
static volatile uint32_t *g3_uc(vm_offset_t kva, vm_size_t off) { return (volatile uint32_t *)p_map(kvtophys(kva + off), 0x1000); }

#define LEAF_DATA   (PTE_AF | PTE_NG | PTE_UNPRIV | PTE_SH_OS | (0ULL << 2) | PTE_XN)
#define LEAF_CACHED (PTE_AF | PTE_NG | PTE_UNPRIV | PTE_SH_IS | (1ULL << 2) | PTE_XN)
#define CS_MOVE48(d, imm)  ((1ULL << 56) | ((uint64_t)(d) << 48) | ((imm) & 0xffffffffffffULL))
#define CS_MOVE32(d, imm)  ((2ULL << 56) | ((uint64_t)(d) << 48) | (uint32_t)(imm))
#define CS_WAIT(mask)      ((3ULL << 56) | ((uint64_t)(mask) << 16))
#define CS_STORE(b, a, mask, off) ((21ULL << 56) | ((uint64_t)(b) << 48) | ((uint64_t)(a) << 40) | ((uint64_t)(mask) << 16) | ((off) & 0xffff))
#define CS_SETSB(ep, other) ((23ULL << 56) | (ep) | ((other) << 4))
#define CS_REQRES(mask)    ((34ULL << 56) | (mask))
#define CS_FLUSH2(l2, lsc, oth, idreg, slot) ((36ULL << 56) | (l2) | ((lsc) << 4) | ((oth) << 8) | ((uint64_t)(idreg) << 40) | ((uint64_t)(slot) << 48))
#define CS_RUNCOMP(inc, axis) ((4ULL << 56) | ((inc) & 0x3fff) | ((uint64_t)(axis) << 14))
/* Valhall: IADD_IMM.i32 rD, 0x0, #imm ; STORE.i32.slot0.end @r0, ^r2 (Ken-u shader/store.asm, Mesa valhall asm) */
#define VA_IADD_IMM(d, imm) (0xc0ULL | ((uint64_t)(uint32_t)(imm) << 8) | ((uint64_t)(0xc0 + (d)) << 40) | (0x10ULL << 48) | (0x01ULL << 56))
#define VA_STORE_END 0x7861400218000042ULL

static void
g3_run(volatile uint32_t *ctl, volatile uint32_t *gin, volatile uint32_t *gout)
{
    const uint64_t RING = 0x20000000, DATA = 0x20010000, CODE = 0x20020000, DESC = 0x20030000, DATA2 = 0x20040000;
    const uint32_t QUEUE = 0x04100000, SUSP = 0x04110000, PROTM = 0x04200000;
    const unsigned csg = 0, cs = 0;
    uint32_t csgoff = 0x1000 + csg * ctl[5];
    volatile uint32_t *csgc = g2_sp(csgoff);
    volatile uint32_t *csc = g2_sp(csgoff + 0x40 + cs * csgc[6]);
    if (csgc[1] < 0x04000000 || csgc[2] < 0x04000000 || csc[1] < 0x04000000 || csc[2] < 0x04000000) { printf("tb375fc-mali: g3: interface outside shared\n"); return; }
    volatile uint32_t *cg = g2_sp(csgc[1] - 0x04000000), *cgo = g2_sp(csgc[2] - 0x04000000);
    volatile uint32_t *ci = g2_sp(csc[1] - 0x04000000), *co = g2_sp(csc[2] - 0x04000000);
    uint32_t susp = csgc[3] ? csgc[3] : 0x1000, protm = csgc[4];
    printf("tb375fc-mali: g3: csg %u in 0x%x out 0x%x, cs %u in 0x%x out 0x%x, suspend %u protm %u\n", csg, csgc[1], csgc[2], cs, csc[1], csc[2], susp, protm);

    vm_offset_t ring = g2_alloc(0x1000), data = g2_alloc(0x1000), data2 = g2_alloc(0x1000), code = g2_alloc(0x1000), desc = g2_alloc(0x1000);
    vm_offset_t queue = g2_alloc(0x2000), sus = g2_alloc(susp), pro = protm ? g2_alloc(protm) : 0;
    g3_vm.base = g2_alloc(PT_PAGES * 0x1000);
    if (!ring || !data || !data2 || !code || !desc || !queue || !sus || (protm && !pro) || !g3_vm.base) { printf("tb375fc-mali: g3: out of memory\n"); return; }
    for (unsigned i = 0; i < PT_PAGES; i++) g3_vm.pa[i] = kvtophys(g3_vm.base + 0x1000 * i);
    g3_vm.used = 1;
    if (!g3_mapbuf(0, RING, ring, 0x1000, LEAF_DATA) || !g3_mapbuf(0, DATA, data, 0x1000, LEAF_DATA) || !g3_mapbuf(0, DATA2, data2, 0x1000, LEAF_CACHED) ||
        !g3_mapbuf(0, CODE, code, 0x1000, LEAF_DATA & ~PTE_XN) || !g3_mapbuf(0, DESC, desc, 0x1000, LEAF_DATA) ||
        !g3_mapbuf(1, QUEUE, queue, 0x2000, LEAF_DATA) || !g3_mapbuf(1, SUSP, sus, (susp + 0xfff) & ~0xfffu, LEAF_DATA) ||
        (protm && !g3_mapbuf(1, PROTM, pro, (protm + 0xfff) & ~0xfffu, LEAF_DATA))) { printf("tb375fc-mali: g3: out of page tables\n"); return; }
    FlushPoC_DcacheRegion(g2_pt, PT_PAGES * 0x1000);
    FlushPoC_DcacheRegion(g3_vm.base, PT_PAGES * 0x1000);
    volatile uint32_t *w = g3_uc(data, 0), *w2 = g3_uc(data2, 0), *ri = g3_uc(queue, 0), *ro = g3_uc(queue, 0x1000);
    volatile uint64_t *rb = (volatile uint64_t *)g3_uc(ring, 0), *sh = (volatile uint64_t *)g3_uc(code, 0);
    volatile uint32_t *dsc = g3_uc(desc, 0);
    vm_offset_t dbq = p_map(MALI_PHYS + 0x80000 + 0x10000 * (csg + 1), 0x1000), db0 = p_map(MALI_PHYS + 0x80000, 0x1000);
    if (!w || !w2 || !ri || !ro || !rb || !sh || !dsc || !dbq || !db0) { printf("tb375fc-mali: g3: alias map refused\n"); return; }
    for (unsigned i = 0; i < 1024; i++) { w[i] = 0xdeadbeef; w2[i] = 0xdeadbeef; }
    __asm__ volatile("dsb sy" ::: "memory");
    /* AS0 picks up the new MCU mappings; AS1 for the group */
    g_w64(AS_REG(0, 0x10), 63);
    if (!g2_as_cmd(0, 2) || !g2_as_cmd(0, 5) || !g2_wait(100000, AS_REG(0, 0x28), 1, 0)) { printf("tb375fc-mali: g3: AS0 flush stuck\n"); g2_faults(); return; }
    g_w(0x2004, 0xffffffffu);
    unsigned vab = G_REG(0x14) & 0xff;
    g_w64(AS_REG(1, 0x10), 63);
    if (!g2_as_cmd(1, 2) || !g2_as_cmd(1, 5) || !g2_wait(100000, AS_REG(1, 0x28), 1, 0)) { printf("tb375fc-mali: g3: AS1 stuck\n"); g2_faults(); return; }
    g_w64(AS_REG(1, 0x00), g3_vm.pa[0]);
    g_w64(AS_REG(1, 0x08), MEMATTR_AS);
    g_w64(AS_REG(1, 0x30), (2ULL << 24) | (1ULL << 30) | 6 | ((uint64_t)(55 - vab) << 6));
    if (!g2_as_cmd(1, 1) || !g2_wait(100000, AS_REG(1, 0x28), 1, 0)) { printf("tb375fc-mali: g3: AS1 update failed\n"); g2_faults(); return; }
    printf("tb375fc-mali: g3: AS1 enabled (root 0x%llx); ring pa 0x%llx data pa 0x%llx queue pa 0x%llx; mmu raw 0x%x\n", g3_vm.pa[0], kvtophys(ring), kvtophys(data), kvtophys(queue), G_REG(0x2000));

    /* ring interface: input page {insert, extract}, output page {extract, active} */
    ri[0] = 0; ri[1] = 0; ri[2] = ro[0]; ri[3] = ro[1];
    /* cs_slot_prog_locked: ringbuf base @16, size @24, input @48, output @56, config @4, ack_irq_mask @12, req @0 */
    ci[4] = (uint32_t)RING; ci[5] = (uint32_t)(RING >> 32); ci[6] = 0x1000;
    ci[12] = QUEUE; ci[13] = 0; ci[14] = QUEUE + 0x1000; ci[15] = 0;
    ci[1] = (csg + 1) << 8;
    ci[3] = ~0u;
    uint32_t csm = (1u << 8) | (1u << 10) | 7u | (1u << 4);
    ci[0] = (ci[0] & ~csm) | (((1u << 8) | (1u << 10) | 1u | (1u << 4)) & csm);
    /* csg_slot_prog_locked: allow_compute @32, allow_fragment @40, allow_other @48, endpoint_req @52, suspend @64, protm @72, config @80 */
    uint32_t sp = G_REG(0x100);
    cg[8] = sp; cg[9] = G_REG(0x104); cg[10] = 0; cg[11] = 0; cg[12] = G_REG(0x110);
    cg[13] = (uint32_t)__builtin_popcount(sp) | (0u << 8) | (1u << 16) | (15u << 28);
    cg[16] = SUSP; cg[17] = 0; cg[18] = protm ? PROTM : 0; cg[19] = 0;
    cg[20] = 1;
    cg[1] = ~0u;
    cg[2] = (cg[2] & ~1u) | ((~cgo[2]) & 1u);
    __asm__ volatile("dsb sy" ::: "memory");
    cg[0] = (cg[0] & ~(7u | (1u << 4))) | 1u | ((cgo[0] ^ (1u << 4)) & (1u << 4));
    gin[2] = (gin[2] & ~(1u << csg)) | ((~gout[2]) & (1u << csg));
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)db0 = 1;
    __asm__ volatile("dsb sy" ::: "memory");
    int ok = 0;
    for (int t = 0; t < 100000 && !ok; t++) { if ((cgo[0] & (7u | (1u << 4))) == (1u | (cg[0] & (1u << 4)))) ok = 1; else delay(10); }
    printf("tb375fc-mali: g3: group %s (csg req 0x%x ack 0x%x, cs req 0x%x ack 0x%x, job raw 0x%x)\n", ok ? "STARTED" : "did NOT start", cg[0], cgo[0], ci[0], co[0], G_REG(0x1000));
    if (!ok) { g2_faults(); return; }
    ok = 0;
    for (int t = 0; t < 30000 && !ok; t++) { if ((co[0] & 7u) == 1u) ok = 1; else delay(10); }
    printf("tb375fc-mali: g3: stream %s (cs req 0x%x ack 0x%x, csg ack 0x%x irq req 0x%x, mmu raw 0x%x, job raw 0x%x)\n", ok ? "STARTED" : "did NOT start",
        ci[0], co[0], cgo[0], cgo[3], G_REG(0x2000), G_REG(0x1000));
    if (!ok) { g2_faults(); return; }

    /* two command-stream jobs, 64 B each: set scoreboard entries, address, two values, STORE_MULTIPLE, WAIT */
    int all = 1;
    for (unsigned r = 0; r < 2 && all; r++) {
        uint64_t at = r * 64, tgt = DATA + r * 16;
        uint32_t v0 = 0x600dcafe + r, v1 = 0x12345678 + r * 0x11111111;
        uint64_t prog[8] = { CS_SETSB(3, 0), CS_MOVE48(0, tgt), CS_MOVE32(2, v0), CS_MOVE32(3, v1), CS_STORE(2, 0, 3, 0), CS_WAIT(1u << 0), 0, 0 };
        for (unsigned i = 0; i < 8; i++) rb[at / 8 + i] = prog[i];
        __asm__ volatile("dsb sy" ::: "memory");
        ri[2] = ro[0]; ri[3] = ro[1];
        ri[0] = (uint32_t)(at + 64); ri[1] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        *(volatile uint32_t *)dbq = 1;
        __asm__ volatile("dsb sy" ::: "memory");
        int c = 0;
        for (int t = 0; t < 100000 && !c; t++) { if (ro[0] >= at + 64) c = 1; else delay(10); }
        int good = c && w[r * 4] == v0 && w[r * 4 + 1] == v1;
        printf("tb375fc-mali: g3: job %u: %s: extract %u of %llu, data 0x%x 0x%x (wanted 0x%x 0x%x), cs ack 0x%x fault 0x%x fatal 0x%x, job raw 0x%x mmu raw 0x%x\n",
            r, good ? "OK" : "FAILED", ro[0], at + 64, w[r * 4], w[r * 4 + 1], v0, v1, co[0], co[32], co[33], G_REG(0x1000), G_REG(0x2000));
        if (!good) { g2_faults(); all = 0; }
    }
    printf("tb375fc-mali: g3 command streams %s\n", all ? "PASSED: the GPU wrote memory from a queue" : "FAILED");
    if (!all) return;

    /* RUN_COMPUTE: a one-thread shader storing a word, then FLUSH_CACHE2, then an end marker from the command stream.
     * Three dispatches: (0) target in DATA (GPU-NC page), (1) target in DATA2 (GPU-cached page), (2) only if both fail:
     * the shader program pointed at an unmapped address -- a thread that starts must fault in AS1 (Ken-u mali=5 probe). */
    const uint32_t DONE = 0xd0de0001;
    /* Shader Program descriptor (8 words): type 8, stage 1 compute, binary at word 2; Local Storage at +0x40: TLS 0, WLS instances field 0x1f */
    for (unsigned i = 0; i < 32; i++) dsc[i] = 0;
    dsc[0] = 8u | (1u << 4); dsc[2] = (uint32_t)CODE; dsc[3] = (uint32_t)(CODE >> 32);
    dsc[16 + 1] = 0x1f;
    printf("tb375fc-mali: g3: before compute: mmu raw 0x%x, AS1 fault status 0x%x addr 0x%x%08x; clearing\n",
        G_REG(0x2000), G_REG(AS_REG(1, 0x1c)), G_REG(AS_REG(1, 0x24)), G_REG(AS_REG(1, 0x20)));
    g_w(0x2004, 0xffffffffu);
    int any = 0;
    uint64_t at = 128;
    for (unsigned k = 0; k < 3; k++) {
        if (k == 2 && any) break;
        uint32_t magic = 0xc0ffee40 + k;
        uint64_t tgt = k == 1 ? DATA2 + 0x100 : DATA + 0x300;
        volatile uint32_t *tw = k == 1 ? &w2[64] : &w[192];
        sh[0] = VA_IADD_IMM(0, magic); sh[1] = VA_IADD_IMM(2, (uint32_t)tgt); sh[2] = VA_IADD_IMM(3, (uint32_t)(tgt >> 32)); sh[3] = VA_STORE_END;
        dsc[2] = k == 2 ? 0x30000000u : (uint32_t)CODE;
        *tw = 0xdeadbeef; w[128] = 0xdeadbeef;
        __asm__ volatile("dsb sy" ::: "memory");
        uint64_t prog[24] = {
            CS_REQRES(1), CS_SETSB(3, 0),
            CS_MOVE48(16, DESC), CS_MOVE48(24, DESC + 0x40), CS_MOVE48(0, 0), CS_MOVE48(8, 0),
            CS_MOVE32(32, 0), CS_MOVE32(33, 0), CS_MOVE32(34, 0), CS_MOVE32(35, 0), CS_MOVE32(36, 0),
            CS_MOVE32(37, 1), CS_MOVE32(38, 1), CS_MOVE32(39, 1),
            CS_RUNCOMP(1, 2), CS_WAIT(1u << 3),
            CS_MOVE32(44, 0), CS_FLUSH2(3, 3, 2, 44, 0), CS_WAIT(1u << 0),
            CS_MOVE48(40, DATA + 0x200), CS_MOVE32(42, DONE), CS_STORE(42, 40, 1, 0), CS_WAIT(1u << 0), 0 };
        for (unsigned i = 0; i < 24; i++) rb[at / 8 + i] = prog[i];
        __asm__ volatile("dsb sy" ::: "memory");
        ri[2] = ro[0]; ri[3] = ro[1];
        ri[0] = (uint32_t)(at + 192); ri[1] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        *(volatile uint32_t *)dbq = 1;
        __asm__ volatile("dsb sy" ::: "memory");
        int d = 0;
        for (int t = 0; t < 100000 && !d; t++) { if (ro[0] >= at + 192) d = 1; else delay(10); }
        delay(2000);
        int good = d && *tw == magic && w[128] == DONE;
        if (good && k < 2) any = 1;
        printf("tb375fc-mali: g3: compute %u (%s): %s: extract %u of %llu, shader word 0x%x (wanted 0x%x), end marker 0x%x, shader ready 0x%x, cs ack 0x%x fault 0x%x fatal 0x%x, job raw 0x%x mmu raw 0x%x AS1 fault 0x%x addr 0x%x%08x\n",
            k, k == 0 ? "NC target" : k == 1 ? "cached target" : "UNMAPPED shader probe", good ? "OK" : "no", ro[0], at + 192, *tw, magic, w[128],
            G_REG(0x140), co[0], co[32], co[33], G_REG(0x1000), G_REG(0x2000), G_REG(AS_REG(1, 0x1c)), G_REG(AS_REG(1, 0x24)), G_REG(AS_REG(1, 0x20)));
        printf("tb375fc-mali: g3: cs status scoreboards 0x%x blocked 0x%x wait 0x%x req_res 0x%x cmd ptr 0x%x%08x; csg state 0x%x ep current 0x%x\n",
            co[23], co[24], co[18], co[19], co[17], co[16], cgo[6], cgo[4]);
        at += 192;
        if (!d) break;
    }
    printf("tb375fc-mali: g3 compute %s\n", any ? "PASSED: a shader ran on the shader cores and wrote memory" : "FAILED");
}

static void
g2_run(void)
{
    vm_offset_t db = p_map(MALI_PHYS + 0x80000, 0x1000);
    if (!db) { printf("tb375fc-mali: g2: doorbell map refused\n"); return; }
    /* soft reset (Panthor panthor_gpu_soft_reset: GPU_CMD = RESET(1) | SOFT(1) << 8) */
    g_w(0x24, 0xffffffffu);
    g_w(0x30, 1u | (1u << 8));
    int ok = g2_wait(100000, 0x20, 1u << 8, 1u << 8);
    g_w(0x24, 0xffffffffu);
    printf("tb375fc-mali: g2: soft reset %s (raw 0x%x status 0x%x)\n", ok ? "done" : "TIMED OUT", G_REG(0x20), G_REG(0x34));
    if (!ok) return;
    /* coherency protocol before L2 (Panthor panthor_gpu_init: ACE_LITE 0 if coherent else NONE 31). Reset value read 0 (ACE-Lite);
     * our memory handling is non-coherent (WC/NC + PoC flushes), so default NONE. tbmali_coh=0 keeps ACE-Lite. */
    {
        uint32_t coh = 31;
        PE_parse_boot_argn("tbmali_coh", &coh, sizeof(coh));
        uint32_t before = G_REG(0x304);
        g_w(0x304, coh);
        printf("tb375fc-mali: g2: coherency features 0x%x, enable 0x%x -> 0x%x (wrote %u)\n", G_REG(0x300), before, G_REG(0x304), coh);
    }
    /* L2 (Panthor panthor_gpu_l2_power_on) */
    uint32_t l2 = G_REG(0x120);
    g_w(0x1a0, l2);
    ok = g2_wait(20000, 0x160, l2, l2);
    printf("tb375fc-mali: g2: L2 power-up %s (ready 0x%x trans 0x%x raw 0x%x)\n", ok ? "worked" : "FAILED", G_REG(0x160), G_REG(0x220), G_REG(0x20));
    if (!ok) return;
    if (!g2_load_fw()) return;
    /* AS0 for the MCU (Panthor panthor_mmu_as_enable) */
    unsigned vab = G_REG(0x14) & 0xff;
    g_w64(AS_REG(0, 0x10), 63);
    if (!g2_as_cmd(0, 2) || !g2_as_cmd(0, 5) || !g2_wait(100000, AS_REG(0, 0x28), 1, 0)) { printf("tb375fc-mali: g2: AS0 stuck\n"); g2_faults(); return; }
    uint64_t transcfg = (2ULL << 24) | (1ULL << 30) | 6 | ((uint64_t)(55 - vab) << 6);
    g_w64(AS_REG(0, 0x00), g2_pt_pa[0]);
    g_w64(AS_REG(0, 0x08), MEMATTR_AS);
    g_w64(AS_REG(0, 0x30), transcfg);
    if (!g2_as_cmd(0, 1) || !g2_wait(100000, AS_REG(0, 0x28), 1, 0)) { printf("tb375fc-mali: g2: AS0 update failed\n"); g2_faults(); return; }
    printf("tb375fc-mali: g2: AS0 enabled: transtab 0x%llx transcfg 0x%llx memattr 0x%llx; coherency features 0x%x enable 0x%x; root[0]=0x%llx\n",
        g2_pt_pa[0], transcfg, MEMATTR_AS, G_REG(0x300), G_REG(0x304), *(volatile uint64_t *)p_map(g2_pt_pa[0], 8));
    /* MCU (Ken-u startMcu): MCU_CONTROL AUTO, wait for the global interface interrupt (JOB_INT_RAW bit 31) */
    g_w(0x1004, 0xffffffffu); g_w(0x2004, 0xffffffffu); g_w(0x1008, 0);
    g_w(0x700, 2);
    ok = g2_wait(1000000, 0x1000, 1u << 31, 1u << 31);
    printf("tb375fc-mali: g2: MCU %s (MCU status %u, job raw 0x%x)\n", ok ? "BOOTED (global interface interrupt)" : "did NOT boot", G_REG(0x704), G_REG(0x1000));
    if (!ok) { g2_faults(); return; }
    /* global interface (panthor_fw.h; Ken-u globalInterface) */
    volatile uint32_t *ctl = g2_sp(0);
    uint32_t ver = ctl[0], in_va = ctl[2], out_va = ctl[3];
    printf("tb375fc-mali: g2: CSF interface v%u.%u.%u features 0x%x, %u groups (stride 0x%x), perfcnt 0x%x, instr 0x%x, input 0x%x output 0x%x\n",
        ver >> 24, (ver >> 16) & 0xff, ver & 0xffff, ctl[1], ctl[4], ctl[5], ctl[6], ctl[7], in_va, out_va);
    if (!ver || in_va < 0x04000000 || out_va < 0x04000000 || in_va - 0x04000000 >= g2_shared_size || out_va - 0x04000000 >= g2_shared_size) {
        printf("tb375fc-mali: g2: global interface not usable\n"); g2_faults(); return;
    }
    if (ctl[4]) {
        volatile uint32_t *csg = g2_sp(0x1000);
        printf("tb375fc-mali: g2: group 0: features 0x%x input 0x%x output 0x%x suspend 0x%x protm 0x%x, %u streams (stride 0x%x)\n",
            csg[0], csg[1], csg[2], csg[3], csg[4], csg[5], csg[6]);
    }
    volatile uint32_t *gin = g2_sp(in_va - 0x04000000);
    volatile uint32_t *gout = g2_sp(out_va - 0x04000000);
    /* GlbInput: req, ack_irq_mask, doorbell_req, res, progress_timer, poweroff_timer, core_en_mask(64) */
    gin[6] = G_REG(0x100); gin[7] = G_REG(0x104);
    gin[5] = 235;                                  /* poweroff timer, 10 ms of 24 MHz in 1024-cycle units */
    gin[4] = (5u * 500 * 1024 * 1024) >> 10;       /* progress timer */
    uint32_t tog = (1u << 2) | (1u << 3) | (1u << 1) | (1u << 8);   /* CFG_ALLOC_EN | CFG_POWEROFF | CFG_PROGRESS | PING */
    gin[1] = tog | (1u << 10) | (1u << 26);
    gin[0] = (gin[0] & ~tog) | ((gout[0] ^ tog) & tog);
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)db = 1;
    __asm__ volatile("dsb sy" ::: "memory");
    ok = 0;
    for (int t = 0; t < 100000 && !ok; t++) { if (((gin[0] ^ gout[0]) & tog) == 0) ok = 1; else delay(10); }
    printf("tb375fc-mali: g2: global config + ping %s (req 0x%x ack 0x%x, job raw 0x%x, MCU status %u)\n",
        ok ? "ACKNOWLEDGED" : "NOT acknowledged", gin[0], gout[0], G_REG(0x1000), G_REG(0x704));
    if (!ok) g2_faults();
    /* a second ping, to see the round trip again */
    if (ok) {
        uint64_t t0 = mach_absolute_time(), ns;
        gin[0] ^= (1u << 8);
        __asm__ volatile("dsb sy" ::: "memory");
        *(volatile uint32_t *)db = 1;
        int p = 0;
        for (int t = 0; t < 100000 && !p; t++) { if (((gin[0] ^ gout[0]) & (1u << 8)) == 0) p = 1; else delay(1); }
        absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
        printf("tb375fc-mali: g2: ping 2 %s after %llu us\n", p ? "answered" : "NOT answered", ns / 1000);
        if (p && m_level >= 5) g3_run(ctl, gin, gout);
    }
}

static void
g2_stop(void)
{
    if (!m_gpu || !g2_shared) return;
    g_w(0x700, 0);   /* MCU_CONTROL disable */
    int ok = g2_wait(200000, 0x704, 0xffffffffu, 0);
    printf("tb375fc-mali: g2: MCU stop %s (status %u)\n", ok ? "done" : "TIMED OUT", G_REG(0x704));
    g_w(0x24, 0xffffffffu);
    g_w(0x30, 1u | (1u << 8));
    ok = g2_wait(100000, 0x20, 1u << 8, 1u << 8);
    printf("tb375fc-mali: g2: soft reset before power off %s\n", ok ? "done" : "TIMED OUT");
}

/* G6 DVFS: vendor gpufreq_v2.c commit/active_sleep_control, with the
 * mainline mtk-mfg-pmdomain.c 8-word ABI and shared-status offsets. Only
 * firmware OPPs are selected; GPUEB owns voltage sequencing and limits. */
static void
m_freq_state(const char *why)
{
    if (!m_shm) return;
    printf("tb375fc-mali: DVFS %s opp=%d active=%u freq=%u kHz con1=%u kHz vgpu=%u vsram=%u (10uV) state=0x%x\n",
        why, (int32_t)p_r32(m_shm, 4), p_r32(m_shm, 0x2c), p_r32(m_shm, 0x44),
        p_r32(m_shm, 0x4c), p_r32(m_shm, 0x5c), p_r32(m_shm, 0x64), p_r32(m_shm, 0xd4));
}

/* Called with m_power_lock held, including during return/thermal shutdown. */
static int
m_commit(int idx, const char *why)
{
    int r = m_cmd("CMD_COMMIT", 8, 1, (uint32_t)idx, 0, 0);
    m_cur_idx = r == 0 ? (int32_t)p_r32(m_shm, 4) : -1;
    if (m_quiet && r == 0) return r;
    m_freq_state(why);
    if (!m_pll) m_pll = p_map(0x13fa0000, 0x1000);
    if (!m_top) m_top = p_map(0x10000000, 0x1000);
    if (m_pll && m_top) {
        uint32_t con1 = p_r32(m_pll, 0xc);
        uint64_t khz = ((uint64_t)(con1 & 0x3fffffu) * 26000 >> 14) >> ((con1 >> 24) & 7);
        printf("tb375fc-mali: PLL con1=0x%08x decoded=%llu kHz mux=0x%x\n", con1, khz, p_r32(m_top, 0x1f0));
    }
    return r;
}

static void
m_dvfs_init(void)
{
    if (!m_freq || !m_shm) return;
    m_lk_idx = (int32_t)p_r32(m_shm, 4);
    m_freq_state("before ACTIVE");
    int r = m_cmd("CMD_ACTIVE_SLEEP_CONTROL(ON)", 7, 0, 1, 0, 0);
    if (r < 0) return;
    m_active = 1;
    int idx = m_cmd("CMD_GET_OPPIDX_BY_FREQ", 3, 1, m_freq, 0, 0);
    if (idx < 0 || idx > 64) {
        printf("tb375fc-mali: DVFS no OPP for %u kHz (%d)\n", m_freq, idx);
        return;
    }
    m_target_idx = idx;
    /* the throttle ladder: the target OPP, then vendor OPPs at about these clocks below it, down to OPP 64 (265 MHz) */
    static const uint32_t rungs[] = { 1400000, 1300000, 1200000, 1100000, 1000000, 900000, 800000, 700000, 600000, 500000, 400000, 330000, 265000 };
    m_lad_n = 0; m_lad_idx[m_lad_n] = idx; m_lad_khz[m_lad_n++] = m_freq;
    for (unsigned i = 0; i < sizeof(rungs) / sizeof(rungs[0]) && m_lad_n < 16; i++) {
        if (rungs[i] >= m_freq) continue;
        int k = m_cmd("CMD_GET_OPPIDX_BY_FREQ", 3, 1, rungs[i], 0, 0);
        if (k < 0 || k > 64 || k <= m_lad_idx[m_lad_n - 1]) continue;
        m_lad_idx[m_lad_n] = k; m_lad_khz[m_lad_n++] = rungs[i];
    }
    if (m_lad_idx[m_lad_n - 1] != 64 && m_lad_n < 16) { m_lad_idx[m_lad_n] = 64; m_lad_khz[m_lad_n++] = 265000; }
    {
        char line[200]; int o = 0;
        for (int i = 0; i < m_lad_n; i++) o += snprintf(line + o, sizeof(line) - o, " %u:%u", m_lad_idx[i], m_lad_khz[i] / 1000);
        printf("tb375fc-mali: DVFS ladder (opp:MHz)%s\n", line);
    }
    m_rung = t_level ? m_lad_n - 1 : 0;
    m_commit(m_lad_idx[m_rung], "initial commit");
}

static volatile int m_suspended, m_auto_suspend;
static int m_opp_recheck;

static int
m_power_cb(int on)
{
    IOLockLock(m_power_lock);
    int r = 0;
    if (!on) {
        if (m_on) {
            m_on = 0;
            if (m_active) {
                if (m_lk_idx >= 0 && m_lk_idx <= 64) { m_quiet = 1; m_commit(m_lk_idx, "suspend opp"); m_quiet = 0; }
                m_cmd("CMD_ACTIVE_SLEEP_CONTROL(OFF)", 7, 0, 0, 0, 0);
                m_active = 0;
            }
            r = m_cmd("CMD_POWER_CONTROL(OFF)", 6, 0, 0, 0, 0);
            m_suspended = 1;
            printf("tb375fc-mali: runtime power OFF r=%d xpu=0x%x iso=0x%x\n", r,
                p_r32(g_spm, 0xfc0), p_r32(g_spm, 0xfa4));
        }
    } else {
        if (!m_on) {
            r = m_cmd("CMD_POWER_CONTROL(ON)", 6, 0, 1, 0, 0);
            if (r >= 0) {
                m_on = 1;
                m_suspended = 0;
                if (m_freq) {
                    int ar = m_cmd("CMD_ACTIVE_SLEEP_CONTROL(ON)", 7, 0, 1, 0, 0);
                    m_active = (ar >= 0);
                    m_cur_idx = -1;
                    /* buntOS 0191: GPUEB drops commits while DVFS_SLEEP(bit5)/POWEROFF(bit1) is set in shm+0xcc */
                    if (m_lad_n > 0) { m_quiet = 1; m_commit(m_lad_idx[m_rung], "resume opp"); m_quiet = 0; }
                    m_opp_recheck = 25;
                }
                r = 0;
            }
            printf("tb375fc-mali: runtime power ON r=%d xpu=0x%x iso=0x%x dvfs_sta=0x%x opp=%d\n", r,
                p_r32(g_spm, 0xfc0), p_r32(g_spm, 0xfa4), m_shm ? p_r32(m_shm, 0xcc) : 0, m_shm ? (int32_t)p_r32(m_shm, 4) : -1);
        }
    }
    IOLockUnlock(m_power_lock);
    return r;
}

static void
m_off(const char *why)
{
    IOLockLock(m_power_lock);
    if (!m_on) {
        if (m_suspended && m_level >= 6) {
            m_suspended = 0;
            IOLockUnlock(m_power_lock);
            mali_stop();
            return;
        }
        IOLockUnlock(m_power_lock);
        return;
    }
    m_on = 0;
    m_suspended = 0;
    if (m_level >= 6) mali_stop(); else g2_stop();
    if (m_active) {
        if (m_lk_idx >= 0 && m_lk_idx <= 64) m_commit(m_lk_idx, "restore initial OPP");
        m_cmd("CMD_ACTIVE_SLEEP_CONTROL(OFF)", 7, 0, 0, 0, 0);
        m_active = 0;
    }
    int r = m_cmd("CMD_POWER_CONTROL(OFF)", 6, 0, 0, 0, 0);
    printf("tb375fc-mali: power off (%s) returned %d\n", why, r);
    m_state("after OFF");
    if (k_pmif && !tb_stopping) { int held = k_hold; k_hold = 1; if (!held) IOSleep(40); gpu_state("after OFF"); if (!held) k_hold = 0; }
    char line[192];
    snprintf(line, sizeof(line), "tb375fc-mali: stopped (%s) off=%d power_count=%u active_count=%u opp=%d xpu=0x%x iso=0x%x\n",
        why, r, p_r32(m_shm, 0x1c), p_r32(m_shm, 0x2c), (int32_t)p_r32(m_shm, 4),
        p_r32(g_spm, 0xfc0), p_r32(g_spm, 0xfa4));
    loader_log_line(line);
    IOLockUnlock(m_power_lock);
}

static int
m_off_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = m_on ? 0 : 1;
    int r = sysctl_handle_int(oidp, &value, 0, req);
    if (r || !req->newptr) return r;
    if (value != 0 && value != 1) return EINVAL;
    if (tb_stopping) return ENXIO;
    if (m_level >= 6) {
        int rc = value ? mali_suspend() : mali_resume();
        return rc == -16 ? EBUSY : (rc ? EIO : 0);
    }
    if (value == 1) m_off("sysctl");
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, tbmali_off, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, m_off_sysctl, "I", "Reversible Mali/GPUEB suspend (1) / resume (0)");
SYSCTL_INT(_kern, OID_AUTO, tbmali_auto_suspend, CTLFLAG_RW | CTLFLAG_LOCKED,
    (int *)&m_auto_suspend, 0, "Auto-suspend Mali/GPUEB when display locked and idle >= 2s");

static void
m_thread_run(void)
{
    while (!tb_stopping && b_uptime_ms() / 1000 < m_at) IOSleep(500);
    if (tb_stopping) return;
    m_eb = p_map(EB_SLOTS_PHYS, 0x1000);
    m_mb = p_map(EB_MBREG_PHYS, 0x100);
    if (!m_eb || !m_mb) { printf("tb375fc-mali: map refused\n"); return; }
    k_hold = 1; IOSleep(60); gpu_state("before"); k_hold = 0;
    m_state("before");
    m_eb_status("before");
    m_dump_eb();
    if (m_level < 2) return;
    /* harmless first: OPP 0 frequency of TARGET_GPU (LOS: 1400000 kHz) */
    int r = m_cmd("CMD_GET_FREQ_BY_IDX(0)", 1, 1, 0, 0, 0);
    m_dump_eb();
    m_eb_status("after GET_FREQ");
    if (m_level < 3) return;
    /* LOS gpufreq_shared_memory_init: ioremap_wc + memset 0 of MEM_ID_GPUFREQ before CMD_INIT_SHARED_MEM */
    vm_offset_t shm = m_shm = p_map(0x7fe70000ULL, 0x4000);
    if (!shm) { printf("tb375fc-mali: map shared mem refused\n"); return; }
    for (uint32_t o = 0; o < 0x4000; o += 4) *(volatile uint32_t *)(shm + o) = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    r = m_cmd("CMD_INIT_SHARED_MEM", 0, 0, 0x7fe70000u, 0, 0x4000);
    if (r < 0 && r >= -2) return;
    IOSleep(20);
    {
        uint32_t nz = 0;
        for (uint32_t o = 0; o < 0x4000; o += 4) if (p_r32(shm, o)) nz++;
        printf("tb375fc-mali: shared mem after INIT: magic 0x%08x (%s), %u nonzero words; head", p_r32(shm, 0),
            p_r32(shm, 0) == 0xbabadadau ? "BABADADA ok" : "NOT initialised", nz);
        for (uint32_t o = 0; o < 0x80; o += 4) printf(" %08x", p_r32(shm, o));
        printf("\n");
    }
    m_eb_status("after INIT");
    r = m_cmd("CMD_GET_FREQ_BY_IDX(0) again", 1, 1, 0, 0, 0);
    IOLockLock(m_power_lock);
    if (tb_stopping || t_emerg) { IOLockUnlock(m_power_lock); return; }
    m_on = 1;
    r = m_cmd("CMD_POWER_CONTROL(ON)", 6, 0, 1, 0, 0);
    m_state("after ON");
    k_hold = 1; IOSleep(60); gpu_state("after ON"); k_hold = 0;
    if (r < 0) { printf("tb375fc-mali: POWER_CONTROL(ON) returned %d; not touching GPU registers\n", r); IOLockUnlock(m_power_lock); m_off("ON refused"); return; }
    printf("tb375fc-mali: POWER_CONTROL(ON) returned %d (power count); reading the GPU\n", r);
    m_ids();
    if (m_level >= 6) {
        /* G4: Ken-u/Mali port (tb375fc_mali.cpp): its own reset, L2, firmware, MCU, groups, IOKit service MaliService + MaliClient.
         * tbmali_ken: 7 = M3a + M3b kernel self-test + register (default), 8 = register only. Held until the return in resident mode. */
        uint32_t ken = 7;
        PE_parse_boot_argn("tbmali_ken", &ken, sizeof(ken));
        mali_set_power_cb(m_power_cb);
        mali_start(ken);
        if (tb_resident) m_hold = 0x7fffffff;
    } else if (m_level >= 4) g2_run();
    /* GPU reset makes GPUEB re-enter its lowest OPP; commit after the reset. */
    m_dvfs_init();
    IOLockUnlock(m_power_lock);
    int target_idx = m_target_idx;
    struct t_gov gov = { .avg = 1 };
    /*
     * The governor. Thermal (t_gov_step, every m_gov_ms): m_rung, the highest clock allowed. Load (tbmali_dvfs=1, every
     * m_win_ms = 16 ms): m_load, the clock the work asks for; the rung in effect is the lower clock of the two.
     * After UniXNU-sheng package/GpuPowerProbe.cpp (gpu-dcvs; abfc15a for what counts as rest) and Linux panthor_devfreq.c
     * (busy/idle time from the scheduler): a window's work is its busy share times the clock it ran at. Up at once to the
     * lowest rung that keeps that work under 60 % busy, to the top when the window was over 85 % busy; down one rung after
     * 4 windows in a row (5 right after a step up) that would stay under 80 % of that target one rung lower; to the lowest
     * rung after m_rest_ms = 80 ms without work, and to the top at the first submit after such a rest (the driver wakes
     * this thread from the submit, so the first job does not run a window at the floor).
     */
    int m_load = 0, down_run = 0, after_up = 0;
    uint32_t ld_ups = 0, ld_downs = 0, ld_boosts = 0, ld_rests = 0, ld_commits = 0, ld_fail = 0;
    uint64_t b0 = 0, n0 = 0, s0 = 0, idle_ticks = 0, busy_sum = 0, tick_sum = 0, tick_hz = 0;
    uint64_t next_freq_log = 0, last_gov = 0, last_res = b_uptime_ms(), end_ms = last_res + (uint64_t)m_hold * 1000;
    int pend = 0, load = m_dvfs && m_level >= 6 && m_freq && m_active && m_lad_n > 1;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(tick_hz));
    if (load) {
        mali_busy_sample(&b0, &n0, &s0, &pend);
        mali_busy_set_wake(m_gov_wake);
        printf("tb375fc-mali: load DVFS on: window %u ms, rest %u ms, %d rungs %u..%u MHz\n", m_win_ms, m_rest_ms, m_lad_n,
            m_lad_khz[m_lad_n - 1] / 1000, m_lad_khz[0] / 1000);
    }
    while (!tb_stopping && !t_emerg && b_uptime_ms() < end_ms) {
        if (m_suspended) {
            assert_wait_timeout((event_t)&m_gov_event, THREAD_UNINT, tb_display_awake ? 100 : 500, NSEC_PER_MSEC);
            thread_block(THREAD_CONTINUE_NULL);
            last_res = b_uptime_ms();
            continue;
        }
        if (load) {
            uint32_t wms = (!tb_display_awake && m_gov_resting) ? 200 : m_win_ms;
            assert_wait_timeout((event_t)&m_gov_event, THREAD_UNINT, wms, NSEC_PER_MSEC);
            thread_block(THREAD_CONTINUE_NULL);
        } else IOSleep(500);
        if (m_suspended) { last_res = b_uptime_ms(); continue; }
        if (!m_freq || !m_active || target_idx < 0 || target_idx > 64 || m_lad_n < 1) continue;
        IOLockLock(m_power_lock);
        if (m_suspended) { IOLockUnlock(m_power_lock); continue; }
        if (!m_on || tb_stopping || t_emerg) { IOLockUnlock(m_power_lock); break; }
        uint64_t now = b_uptime_ms();
        int eff = m_rung > m_load ? m_rung : m_load;
        m_res_ms[eff] += now - last_res; last_res = now;
        if (now - last_gov >= m_gov_ms) {
            last_gov = now;
            int d = t_gov_step(&gov, m_up_s * 1000), r = m_rung - d;
            if (r < 0) r = 0;
            if (r > m_lad_n - 1) r = m_lad_n - 1;
            if (r != m_rung) {
                printf("tb375fc-mali: gov %s %u -> %u MHz at avg %d mC (downs %u ups %u)\n", r > m_rung ? "down" : "up",
                    m_lad_khz[m_rung] / 1000, m_lad_khz[r] / 1000, t_avg_mc, gov.downs, gov.ups);
                m_rung = r;
            }
        }
        if (load) {
            uint64_t b1, n1, s1;
            mali_busy_sample(&b1, &n1, &s1, &pend);
            uint64_t dt = n1 - n0, db = b1 - b0;
            if (db > dt) db = dt;
            if (dt) {
                uint32_t pm = (uint32_t)(db * 1000 / dt);
                int work = pm >= 10 || pend || s1 != s0;   /* sheng abfc15a: a trace of busy time alone is rest */
                /* real load only: the idle home screen still composites ~12 fps at ~4 % busy (2026-11-19 power/auto) */
                if (m_dram_hook) m_dram_hook(pm >= 300 || m_lad_khz[eff] >= 600000, now);
                busy_sum += db; tick_sum += dt;
                if (now < __atomic_load_n(&m_boost_until, __ATOMIC_RELAXED)) {
                    if (m_load != 0) { ld_boosts++; m_load = 0; }
                    after_up = 1; down_run = 0; m_gov_resting = 0; idle_ticks = 0;
                } else if (!work) {
                    idle_ticks += dt;
                    if (!m_gov_resting && idle_ticks * 1000 >= (uint64_t)m_rest_ms * tick_hz) {
                        m_gov_resting = 1; ld_rests++; m_load = m_lad_n - 1; down_run = 0;
                    }
                } else {
                    uint64_t need = (uint64_t)pm * m_lad_khz[eff] / 600;   /* kHz that would have kept the window 60 % busy */
                    int want_rung = 0;
                    if (m_gov_resting || idle_ticks * 1000 >= (uint64_t)m_rest_ms * tick_hz) { ld_boosts++; after_up = 1; down_run = 0; m_load = 0; }
                    else {
                        if (pm < 850) for (int i = m_lad_n - 1; i > 0; i--) if (m_lad_khz[i] >= need) { want_rung = i; break; }
                        if (want_rung < m_load) { m_load = want_rung; ld_ups++; after_up = 1; down_run = 0; }
                        else if (m_load < m_lad_n - 1 && need * 10 <= (uint64_t)m_lad_khz[m_load + 1] * 8) {
                            if (++down_run >= (after_up ? 5 : 4)) { m_load++; ld_downs++; down_run = 0; after_up = 0; }
                        } else down_run = 0;
                    }
                    m_gov_resting = 0; idle_ticks = 0;
                }
                b0 = b1; n0 = n1; s0 = s1;
            }
            eff = m_rung > m_load ? m_rung : m_load;
        }
        int want = m_lad_idx[eff];
        /* buntOS 0191: once GPUEB clears DVFS_SLEEP(bit5)|POWEROFF(bit1) after resume, always re-commit OPP */
        if (m_opp_recheck > 0 && m_shm) {
            uint32_t dsta = p_r32(m_shm, 0xcc);
            if (!(dsta & 0x22u)) {
                int32_t cur_opp = (int32_t)p_r32(m_shm, 4);
                m_quiet = 1;
                if (m_commit(want, "post-wake 0191") == 0) ld_commits++; else ld_fail++;
                m_quiet = 0;
                printf("tb375fc-mali: buntOS-0191 post-wake OPP re-commit %d -> %d (dvfs_sta=0x%x)\n", cur_opp, want, dsta);
                m_opp_recheck = 0;
            } else {
                m_opp_recheck--;
            }
        }
        if (load) {
            /* one quiet IPI per change; the shared word is read back at the 30 s line */
            if (m_cur_idx != want) { m_quiet = 1; if (m_commit(want, "load") == 0) ld_commits++; else ld_fail++; m_quiet = 0; }
        } else if ((int32_t)p_r32(m_shm, 4) != want || m_cur_idx != want)
            m_commit(want, m_rung ? "thermal step" : "target");
        int do_auto_susp = (m_auto_suspend && !tb_display_awake && load && m_gov_resting && !pend &&
                            idle_ticks * 1000 >= 2000ULL * tick_hz);
        if (now >= next_freq_log) {
            char line[200]; int o = 0;
            for (int i = 0; i < m_lad_n; i++) if (m_res_ms[i]) o += snprintf(line + o, sizeof(line) - o, " %u:%llus", m_lad_khz[i] / 1000, m_res_ms[i] / 1000);
            printf("tb375fc-mali: gov at %llus rung %d (%u MHz) live %d avg %d mC batt %d mA; residency%s\n", now / 1000, eff,
                m_lad_khz[eff] / 1000, t_live_mc, t_avg_mc, b_last_ma, line);
            if (load)
                printf("tb375fc-mali: load busy %llu.%llu%% opp=%d ups %u downs %u boosts %u rests %u commits %u failed %u\n",
                    tick_sum ? busy_sum * 100 / tick_sum : 0, tick_sum ? busy_sum * 1000 / tick_sum % 10 : 0,
                    (int32_t)p_r32(m_shm, 4), ld_ups, ld_downs, ld_boosts, ld_rests, ld_commits, ld_fail);
            next_freq_log = now + 30000;
        }
        IOLockUnlock(m_power_lock);
        if (do_auto_susp) (void)mali_suspend();
    }
    if (load) {
        char line[256]; int o = 0;
        mali_busy_set_wake(0); m_gov_resting = 0;
        o = snprintf(line, sizeof(line), "tb375fc-mali: load DVFS end busy %llu.%llu%% ups %u downs %u boosts %u rests %u commits %u failed %u residency",
            tick_sum ? busy_sum * 100 / tick_sum : 0, tick_sum ? busy_sum * 1000 / tick_sum % 10 : 0, ld_ups, ld_downs, ld_boosts, ld_rests, ld_commits, ld_fail);
        for (int i = 0; i < m_lad_n && o < (int)sizeof(line) - 16; i++) if (m_res_ms[i]) o += snprintf(line + o, sizeof(line) - o, " %u:%llus", m_lad_khz[i] / 1000, m_res_ms[i] / 1000);
        if (o < (int)sizeof(line) - 1) { line[o++] = '\n'; line[o] = 0; }
        printf("%s", line); loader_log_line(line);
    }
    /* A thermal hook may already have powered off the GPU; do not read it. */
    IOLockLock(m_power_lock);
    if (m_on) m_ids();
    IOLockUnlock(m_power_lock);
    if (g2_shared) g2_faults();
    m_off("hold done");
    m_dump_eb();
}

static void
g_thread(void *p, wait_result_t w)
{
    if (m_level) m_thread_run(); else g_thread_run(p, w);
    gpu_worker = 0;
}
static void
tbgpu_start(void)
{
    thread_t th;
    PE_parse_boot_argn("tbgpu", &g_level, sizeof(g_level));
    PE_parse_boot_argn("tbgpu_at", &g_at, sizeof(g_at));
    if (tb_resident) g_until = 0;
    PE_parse_boot_argn("tbgpu_until", &g_until, sizeof(g_until));
    PE_parse_boot_argn("tbmali", &m_level, sizeof(m_level));
    PE_parse_boot_argn("tbmali_at", &m_at, sizeof(m_at));
    PE_parse_boot_argn("tbmali_hold", &m_hold, sizeof(m_hold));
    PE_parse_boot_argn("tbmali_freq", &m_freq, sizeof(m_freq));   /* kHz, 0 leaves LK clocks */
    PE_parse_boot_argn("tbmali_gov_ms", &m_gov_ms, sizeof(m_gov_ms));
    PE_parse_boot_argn("tbmali_dvfs", &m_dvfs, sizeof(m_dvfs));   /* 0: fixed tbmali_freq, thermal steps only */
    PE_parse_boot_argn("tbmali_up_s", &m_up_s, sizeof(m_up_s));
    if (m_gov_ms < 500) m_gov_ms = 500;
    if (m_up_s < 2) m_up_s = 2;
    if (m_freq && (m_freq < 265000 || m_freq > 1400000)) m_freq = 1400000;
    if ((!g_level && !m_level) || !k_pmif) return;
    m_power_lock = IOLockAlloc();
    if (!m_power_lock) return;
    if (g_at < 40) g_at = 40;
    g_spm = p_map(0x1c001000, 0x1000);
    if (!g_spm) return;
    t_hook_gpu = m_level ? m_off : g_restore;
    d_gpu_boost_hook = tb375fc_gpu_input_boost;
    gpu_worker = 1;
    if (kernel_thread_start_priority(g_thread, NULL, 90, &th) == KERN_SUCCESS) thread_deallocate(th);
    else gpu_worker = 0;
}
